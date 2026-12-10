#pragma once

#include "lme/async_logger.h"
#include "lme/common.h"
#include "lme/config.h"
#include "lme/metrics.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace lme::md {

enum class RfsSyncState : uint8_t {
    Idle            = 0,
    SeekingBoundary = 1, // REFRESHING_BOUNDARY (DESIGN 5.2 / Developer Guide 6.3.2.2.3)
    Collecting      = 2, // REFRESHING_COLLECTING
    CompletedHeld   = 3  // Complete snapshot ready in buffer, awaiting RefData gate release
};

enum class RfsPacketOutcome : uint8_t {
    None                  = 0,
    SnapshotReady         = 1,
    RoundAbortedGap       = 2,
    RefreshStreamSeqReset = 3,
    CorruptPacket         = 4
};

struct RfsBufferedMessageMeta {
    uint16_t ch_id;
    uint16_t msg_type;
    uint16_t msg_size;
    uint32_t seq_num;
    uint32_t arena_offset;
    uint64_t pkt_send_time_ns;
    uint64_t rx_hw_ns;
};

// Per-channel Refresh Service (RFS) snapshot synchronizer (DESIGN 4.2, 5.2, 5.3, 6.3, 6.6).
// Performs A/B message-level arbitration on the Refresh stream, detects snapshot cycle boundaries
// across all 3 official entry cases, buffers the full round in a preallocated contiguous arena,
// aborts the entire round on unrecovered RFS sequence gaps, and isolates Refresh-stream
// Sequence Reset (100) to the current snapshot buffer without triggering a market reset.
class RfsSynchronizer {
public:
    static constexpr size_t kDefaultSnapshotArenaBytes = 32u * 1024u * 1024u; // 32 MB per channel
    static constexpr size_t kDefaultMaxSnapshotMsgs    = 524288u;
    static constexpr size_t kReorderCapacity           = 256u; // Power of 2 for A/B reorder window

    RfsSynchronizer(LogicalChannelIndex ch_idx,
                    const std::string& channel_name,
                    const RecoveryPolicyConfig& policy,
                    MetricsRegistry& metrics,
                    AsyncLogger* logger = nullptr,
                    size_t arena_bytes = kDefaultSnapshotArenaBytes);
    ~RfsSynchronizer();

    RfsSynchronizer(const RfsSynchronizer&) = delete;
    RfsSynchronizer& operator=(const RfsSynchronizer&) = delete;

    void startSync(uint64_t mono_now_ns) noexcept;
    void ensureStartTimestamp(uint64_t mono_now_ns) noexcept {
        if (state_ != RfsSyncState::Idle && sync_start_mono_ns_ == 0) {
            sync_start_mono_ns_ = mono_now_ns;
        }
    }
    void stopSync() noexcept;

    RfsPacketOutcome onRefreshPacket(const RawPacketEvent& pkt, uint64_t mono_now_ns) noexcept;
    RfsPacketOutcome onTimerTick(uint64_t mono_now_ns) noexcept;

    RfsSyncState state() const noexcept { return state_; }
    bool isSyncActive() const noexcept { return state_ != RfsSyncState::Idle; }
    bool hasCompletedSnapshot() const noexcept { return state_ == RfsSyncState::CompletedHeld; }

    uint32_t completedLastSeqNum() const noexcept { return completed_last_seq_num_; }
    uint16_t completedChId() const noexcept { return completed_ch_id_; }
    uint64_t completedSendTimeNs() const noexcept { return completed_send_time_ns_; }
    uint64_t completedRxHwNs() const noexcept { return completed_rx_hw_ns_; }

    size_t bufferedMessageCount() const noexcept { return msg_count_; }
    const RfsBufferedMessageMeta& bufferedMessageMeta(size_t idx) const noexcept { return msg_meta_[idx]; }
    const uint8_t* bufferedMessageBytes(const RfsBufferedMessageMeta& meta) const noexcept {
        return arena_ + meta.arena_offset;
    }

    // Marks the completed snapshot as consumed, updates duration/success metrics, and transitions to Idle.
    void consumeCompletedSnapshot(uint64_t mono_now_ns) noexcept;

private:
    struct ReorderSlot {
        uint32_t seq_num = 0;
        uint16_t ch_id = 0;
        uint16_t msg_type = 0;
        uint16_t msg_size = 0;
        uint64_t pkt_send_time_ns = 0;
        uint64_t rx_hw_ns = 0;
        uint8_t  bytes[kMaxXdpMsgBytes];
    };

    void clearRoundBuffers() noexcept;
    RfsPacketOutcome abortCurrentRound(bool restart_from_203,
                                       uint32_t boundary_seq_203,
                                       uint64_t mono_now_ns = 0) noexcept;
    bool appendSnapshotMessage(uint16_t ch_id,
                               uint32_t seq_num,
                               uint64_t pkt_send_time_ns,
                               uint64_t rx_hw_ns,
                               uint16_t msg_type,
                               uint16_t msg_size,
                               const uint8_t* msg_bytes) noexcept;
    RfsPacketOutcome processOrderedCollectingMessage(uint16_t ch_id,
                                                     uint32_t seq_num,
                                                     uint64_t pkt_send_time_ns,
                                                     uint64_t rx_hw_ns,
                                                     uint16_t msg_type,
                                                     uint16_t msg_size,
                                                     const uint8_t* msg_bytes) noexcept;
    RfsPacketOutcome drainReorderSlots() noexcept;
    void insertReorderSlot(uint16_t ch_id,
                           uint32_t seq_num,
                           uint64_t pkt_send_time_ns,
                           uint64_t rx_hw_ns,
                           uint16_t msg_type,
                           uint16_t msg_size,
                           const uint8_t* msg_bytes,
                           uint64_t mono_now_ns) noexcept;
    bool isDuplicateRefreshReset(uint32_t pkt_seq, uint64_t send_time_ns, uint64_t mono_now_ns) const noexcept;

    const LogicalChannelIndex ch_idx_;
    const std::string         channel_name_;
    const uint64_t            reorder_wait_ns_;
    const uint64_t            cycle_timeout_ns_;
    const uint64_t            seq_reset_dedup_window_ns_;
    MetricsRegistry&          metrics_;
    AsyncLogger*              logger_;

    const size_t                         arena_capacity_;
    uint8_t*                             arena_ = nullptr;
    size_t                               arena_used_ = 0;
    std::vector<RfsBufferedMessageMeta>  msg_meta_;
    size_t                               msg_count_ = 0;

    std::array<ReorderSlot, kReorderCapacity> reorder_slots_{};
    size_t                                    reorder_count_ = 0;
    bool                                      reorder_gap_active_ = false;
    uint64_t                                  reorder_gap_start_mono_ns_ = 0;
    bool                                      reorder_has_203_ = false;
    uint32_t                                  reorder_203_seq_ = 0;

    RfsSyncState state_ = RfsSyncState::Idle;
    uint32_t     expected_seq_ = 0;
    bool         allow_seq_one_anchor_ = false;
    // Invariant: measures one anchored round (reset unconditionally on every SeekingBoundary ->
    // Collecting anchor and round re-anchor), not elapsed time since startSync(). Prior to the
    // first anchor (or after timeout resets to SeekingBoundary), bounds boundary search.
    uint64_t     sync_start_mono_ns_ = 0;
    uint32_t     consecutive_timeouts_ = 0;

    uint32_t completed_last_seq_num_ = 0;
    uint16_t completed_ch_id_ = 0;
    uint64_t completed_send_time_ns_ = 0;
    uint64_t completed_rx_hw_ns_ = 0;

    bool     has_last_rfs_reset_ = false;
    uint32_t last_rfs_reset_pkt_seq_ = 0;
    uint64_t last_rfs_reset_send_time_ns_ = 0;
    uint64_t last_rfs_reset_mono_ns_ = 0;
};

// Layer 2 XDP packet structural validator (16B PacketHeader + 4B MessageHeaders).
bool validateXdpPacket(const uint8_t* payload, uint16_t payload_len, XdpPacketHeader& out_hdr) noexcept;

} // namespace lme::md
