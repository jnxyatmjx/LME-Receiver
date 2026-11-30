#pragma once

#include "lme/async_logger.h"
#include "lme/common.h"
#include "lme/config.h"
#include "lme/metrics.h"
#include "lme/recovery/rfs_synchronizer.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace lme::md {

enum class ChannelTopology : uint8_t {
    DualStream   = 0, // Realtime + Refresh (e.g. RefData, L1, L2)
    RefreshOnly  = 1, // Refresh only (e.g. TradeReplay 614)
    RealtimeOnly = 2  // Realtime/Control only (e.g. DR_Signal 81 or degraded L1/L2 without RFS)
};

enum class ChannelRuntimeState : uint8_t {
    WaitRefDep = 0, // Waiting on parent RefData channel (background RFS pre-collection allowed)
    Refreshing = 1, // Active RFS snapshot collection / cutover
    Normal     = 2, // Normal contiguous processing (or IDLE_SYNCED for RefreshOnly)
    GapWait    = 3, // Short wait for redundant line / out-of-order fill
    HaltedDr   = 4  // Site failover in progress (DRStatus == 1)
};

struct ArbitratorStepResult {
    bool realtime_seq_reset_detected = false;
    uint32_t seq_reset_new_seq_no = 1;
    bool became_ref_data_ready = false;
    bool escalated_to_single_channel_rfs = false;
    bool valid_packet_accepted = false;
};

// Preallocated O(1) message-level spool indexed by (seq_num & (capacity - 1)) backed by a
// contiguous circular byte arena (DESIGN 4.2, 6.1, 6.2, 10). Zero malloc on hot path.
class RealtimeMessageSpool {
public:
    static constexpr size_t kDefaultArenaBytes = 32u * 1024u * 1024u; // 32 MB virtual, demand-paged

    enum class InsertResult : uint8_t {
        Inserted       = 0,
        Duplicate      = 1,
        DroppedTooOld  = 2,
        EvictedOldest  = 3
    };

    struct SpooledMessageView {
        uint32_t       seq_num = 0;
        uint16_t       ch_id = 0;
        uint16_t       msg_type = 0;
        uint16_t       msg_size = 0;
        FeedLine       line_id = FeedLine::LineA;
        uint64_t       pkt_send_time_ns = 0;
        uint64_t       rx_hw_ns = 0;
        uint64_t       arrival_mono_ns = 0;
        const uint8_t* bytes = nullptr;
    };

    explicit RealtimeMessageSpool(size_t capacity_msgs = 262144u,
                                  size_t arena_bytes = kDefaultArenaBytes);
    ~RealtimeMessageSpool();

    RealtimeMessageSpool(const RealtimeMessageSpool&) = delete;
    RealtimeMessageSpool& operator=(const RealtimeMessageSpool&) = delete;

    InsertResult insert(uint32_t seq_num,
                        uint16_t ch_id,
                        FeedLine line_id,
                        uint64_t pkt_send_time_ns,
                        uint64_t rx_hw_ns,
                        uint64_t arrival_mono_ns,
                        uint16_t msg_type,
                        uint16_t msg_size,
                        const uint8_t* msg_bytes) noexcept;

    bool peek(uint32_t seq_num, SpooledMessageView& out) const noexcept;
    void erase(uint32_t seq_num) noexcept;
    void clear() noexcept;

    // Discards all spooled messages with seq_num <= last_seq_num (preserving MsgType 100 if any).
    void discardUpTo(uint32_t last_seq_num) noexcept;

    // Finds the smallest spooled sequence number > after_seq (returns 0 if none).
    // Also outputs that message's arrival_mono_ns if found.
    uint32_t findSmallestSeqAbove(uint32_t after_seq, uint64_t* out_arrival_mono_ns = nullptr) noexcept;

    size_t count() const noexcept { return count_; }
    size_t highWatermark() const noexcept { return high_watermark_; }
    size_t capacity() const noexcept { return capacity_; }
    bool empty() const noexcept { return count_ == 0; }
    bool hadOverflowEviction() const noexcept { return overflow_evicted_; }
    void clearOverflowFlag() noexcept { overflow_evicted_ = false; }

private:
    struct Slot {
        uint32_t seq_num; // 0 = empty (valid LME sequence numbers start at 1)
        uint16_t ch_id;
        uint16_t msg_type;
        uint16_t msg_size;
        uint8_t  line_id;
        uint8_t  pad;
        uint64_t arena_pos;
        uint64_t pkt_send_time_ns;
        uint64_t rx_hw_ns;
        uint64_t arrival_mono_ns;
    };

    struct HistoryEntry {
        uint32_t seq_num;
        uint32_t pad;
        uint64_t arena_pos;
        uint64_t arena_end;
    };

    static size_t roundUpPow2(size_t n) noexcept;
    void evictOldestHistoryEntry() noexcept;

    const size_t capacity_;
    const size_t mask_;
    const size_t arena_size_;
    const size_t arena_mask_;

    Slot*         slots_ = nullptr;
    uint8_t*      arena_ = nullptr;
    HistoryEntry* history_ = nullptr;
    size_t        history_cap_ = 0;
    size_t        history_mask_ = 0;
    uint64_t      history_head_ = 0;
    uint64_t      history_tail_ = 0;

    uint64_t arena_write_pos_ = 0;
    uint64_t arena_oldest_pos_ = 0;
    size_t   count_ = 0;
    size_t   high_watermark_ = 0;
    bool     overflow_evicted_ = false;
};

// Per-channel dual-line arbitrator & recovery state machine (DESIGN 5 & 6).
class ChannelArbitrator {
public:
    ChannelArbitrator(LogicalChannelIndex ch_idx,
                      const LogicalChannelConfig& ch_cfg,
                      ChannelTopology topology,
                      uint16_t primary_ch_id,
                      const RecoveryPolicyConfig& policy,
                      bool parent_ref_initially_ready,
                      ISequencedEventSink& sink,
                      IRetransmissionClient& rts_client,
                      MetricsRegistry& metrics,
                      AsyncLogger* logger = nullptr);

    ChannelArbitrator(const ChannelArbitrator&) = delete;
    ChannelArbitrator& operator=(const ChannelArbitrator&) = delete;

    ArbitratorStepResult onPacket(const RawPacketEvent& pkt, uint64_t mono_now_ns) noexcept;
    ArbitratorStepResult onTimerTick(uint64_t mono_now_ns) noexcept;

    // Called by RecoveryCoordinator when the parent RefData channel reaches REF_DATA_READY.
    ArbitratorStepResult onParentRefDataReady(uint64_t mono_now_ns) noexcept;

    // Resets channel state as part of a coordinated full-market Sequence Reset (100),
    // DR recovery, UPSTREAM_BLACKOUT recovery, or force_full_resync.
    void beginCoordinatedFullResync(uint32_t new_seq_no,
                                    bool parent_ref_ready,
                                    uint64_t mono_now_ns) noexcept;

    // Joins an already-active full-market Sequence Reset (100) epoch when this channel's own
    // 100 arrives slightly later than another channel's 100 (idempotent merge, DESIGN 6.6 item 4).
    void joinActiveSeqResetEpoch(uint32_t new_seq_no, uint64_t mono_now_ns) noexcept;

    // Halts channel on DRStatus == 1 and clears all realtime/refresh buffers.
    void enterHaltedDr() noexcept;

    // Triggers an intraday single-channel RFS refresh (e.g. L2 invariant failure or TradeReplay wakeup).
    bool triggerSingleChannelRfs(uint64_t mono_now_ns) noexcept;

    // Emits MarkChannelStale if not already stale (e.g. channel/upstream blackout).
    void markStaleExternal() noexcept;
    void seedInitialClock(uint64_t mono_now_ns) noexcept { rfs_.ensureStartTimestamp(mono_now_ns); }

    ChannelRuntimeState state() const noexcept { return state_; }
    ChannelTopology topology() const noexcept { return topology_; }
    const LogicalChannelConfig& config() const noexcept { return ch_cfg_; }
    LogicalChannelIndex channelIndex() const noexcept { return ch_idx_; }
    uint32_t nextSeqNum() const noexcept { return next_seq_num_; }
    bool isRefDataReady() const noexcept { return ref_data_ready_; }
    bool isRefreshSubscriptionDesired() const noexcept;
    const RealtimeMessageSpool& spool() const noexcept { return spool_; }

private:
    void setState(ChannelRuntimeState s) noexcept;
    void updateSpoolMetrics() noexcept;
    void emitLifecycle(LifecycleAction action,
                       MessageSource src,
                       uint16_t ch_id,
                       uint32_t seq_num = 0,
                       uint16_t msg_type = 0,
                       uint64_t send_time_ns = 0,
                       uint64_t rx_hw_ns = 0) noexcept;
    void emitOrderedMessage(MessageSource src,
                            uint16_t ch_id,
                            uint32_t seq_num,
                            uint64_t send_time_ns,
                            uint64_t rx_hw_ns,
                            uint16_t msg_type,
                            uint16_t msg_size,
                            const uint8_t* msg_bytes) noexcept;

    bool isDuplicateRealtimeSeqReset(uint32_t pkt_seq, uint64_t send_time_ns, uint64_t mono_now_ns) const noexcept;
    void recordRealtimeSeqReset(uint32_t pkt_seq, uint64_t send_time_ns, uint64_t mono_now_ns) noexcept;

    ArbitratorStepResult handleRealtimePacket(const RawPacketEvent& pkt,
                                              const XdpPacketHeader& hdr,
                                              uint64_t mono_now_ns) noexcept;
    ArbitratorStepResult handleRefreshPacket(const RawPacketEvent& pkt, uint64_t mono_now_ns) noexcept;

    void drainContiguousSpool() noexcept;
    void commitHeldSnapshotAndCutover(uint64_t mono_now_ns, ArbitratorStepResult& res) noexcept;
    void escalateGapToRecovery(uint64_t mono_now_ns, ArbitratorStepResult& res) noexcept;

    const LogicalChannelIndex ch_idx_;
    const LogicalChannelConfig ch_cfg_;
    const ChannelTopology     topology_;
    const uint16_t            primary_ch_id_;
    const RecoveryPolicyConfig policy_;
    const uint64_t            gap_wait_ns_;
    const uint64_t            seq_reset_dedup_window_ns_;

    ISequencedEventSink&    sink_;
    IRetransmissionClient&  rts_client_;
    MetricsRegistry&        metrics_;
    AsyncLogger*            logger_;

    RealtimeMessageSpool spool_;
    RfsSynchronizer      rfs_;

    ChannelRuntimeState state_ = ChannelRuntimeState::WaitRefDep;
    uint32_t            next_seq_num_ = 1;
    bool                parent_ref_ready_ = false;
    bool                ref_data_ready_ = false;
    bool                stale_emitted_ = false;
    bool                is_single_channel_rfs_ = false; // true = intraday single-channel gap RFS; false = cold/full reset
    bool                degraded_l2_unrecoverable_gap_ = false;

    uint32_t gap_missing_begin_ = 0;
    uint32_t gap_target_end_ = 0;
    uint64_t gap_start_mono_ns_ = 0;

    bool     has_last_rt_reset_ = false;
    uint32_t last_rt_reset_pkt_seq_ = 0;
    uint64_t last_rt_reset_send_time_ns_ = 0;
    uint64_t last_rt_reset_mono_ns_ = 0;

    SequencedEvent scratch_seq_ev_{};
};

} // namespace lme::md
