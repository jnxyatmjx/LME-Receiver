#pragma once

#include "lme/async_logger.h"
#include "lme/common.h"
#include "lme/config.h"
#include "lme/metrics.h"
#include "lme/recovery/channel_arbitrator.h"
#include "lme/recovery/null_retransmission_client.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace lme::md {

// Layer 2 global coordinator driving all per-channel arbitrators, two-phase RefData gating,
// full-market Sequence Reset (100) coordination, Site Failover DR Signal (105) handling,
// Intraday Restart UPSTREAM_BLACKOUT recovery, TradeReplay (614) linkage, and SIGUSR1 resync.
// Single-threaded state ownership on ArbRecoveryThread with lock-free atomic control triggers.
class RecoveryCoordinator final : public IRawPacketSink {
public:
    RecoveryCoordinator(const ReceiverConfig& cfg,
                        ISequencedEventSink& sink,
                        MetricsRegistry& metrics,
                        AsyncLogger* logger = nullptr,
                        IRetransmissionClient* custom_rts_client = nullptr);
    ~RecoveryCoordinator() override = default;

    RecoveryCoordinator(const RecoveryCoordinator&) = delete;
    RecoveryCoordinator& operator=(const RecoveryCoordinator&) = delete;

    // IRawPacketSink implementation (for direct single-threaded testing; in multi-threaded mode,
    // RxEngine pushes to SpscQueue<RawPacketEvent> and ArbRecoveryThread calls processPacket).
    bool tryPushRawPacket(const RawPacketEvent& pkt) noexcept override;

    void processPacket(const RawPacketEvent& pkt, uint64_t mono_now_ns = 0) noexcept;
    void onTimerTick(uint64_t mono_now_ns = 0) noexcept;

    // Thread-safe asynchronous triggers callable from BizEngineThread / signal handlers / control thread.
    void requestChannelResync(LogicalChannelIndex ch_idx) noexcept;
    void requestForceFullResync() noexcept;

    // Synchronous execution on ArbRecoveryThread (also drained automatically by processPacket / onTimerTick).
    void pollAsyncRequests(uint64_t mono_now_ns) noexcept;

    size_t channelCount() const noexcept { return arbitrators_.size(); }
    const ChannelArbitrator& channel(LogicalChannelIndex idx) const noexcept { return *arbitrators_[idx]; }
    bool isHaltedDr() const noexcept { return in_halted_dr_; }
    bool isUpstreamBlackout() const noexcept { return upstream_blackout_; }
    uint32_t drSignalStatus() const noexcept {
        return metrics_.dr_signal_status.load(std::memory_order_relaxed);
    }

    // Desired dynamic RFS subscription state for OnDemand IGMP management on AsyncIoCtrlThread.
    bool isRefreshJoinDesired(LogicalChannelIndex ch_idx) const noexcept {
        if (ch_idx >= kMaxLogicalChannels) return false;
        return desired_rfs_join_[ch_idx].load(std::memory_order_relaxed);
    }

private:
    struct ChannelLiveness {
        uint64_t line_last_rx_mono_ns[2]{0, 0};
        bool     line_enabled[2]{false, false};
        bool     line_warned[2]{false, false};
        uint64_t channel_last_rx_mono_ns = 0;
        bool     channel_has_endpoints = false;
        bool     channel_blackout_marked = false;
    };

    void handleDrPacket(const RawPacketEvent& pkt, uint64_t mono_now_ns) noexcept;
    void handleRealtimeSeqReset(LogicalChannelIndex source_ch_idx,
                                uint32_t new_seq_no,
                                uint16_t ch_id,
                                uint64_t send_time_ns,
                                uint64_t rx_hw_ns,
                                uint64_t mono_now_ns) noexcept;
    void executeFullMarketResync(LifecycleAction reset_action,
                                 MessageSource src,
                                 uint16_t ch_id,
                                 uint16_t msg_type,
                                 uint32_t new_seq_no,
                                 uint64_t send_time_ns,
                                 uint64_t rx_hw_ns,
                                 uint64_t mono_now_ns) noexcept;
    void propagateRefDataReady(LogicalChannelIndex ref_ch_idx, uint64_t mono_now_ns) noexcept;
    void wakeTradeReplayForChannel(LogicalChannelIndex md_ch_idx, uint64_t mono_now_ns) noexcept;
    void syncDesiredRfsJoinFlags() noexcept;
    void emitGlobalLifecycle(LifecycleAction action,
                             MessageSource src,
                             LogicalChannelIndex ch_idx,
                             uint16_t ch_id,
                             uint16_t msg_type,
                             uint64_t send_time_ns,
                             uint64_t rx_hw_ns) noexcept;

    const ReceiverConfig&     cfg_;
    ISequencedEventSink&      sink_;
    MetricsRegistry&          metrics_;
    AsyncLogger*              logger_;
    NullRetransmissionClient  default_rts_client_;
    IRetransmissionClient&    rts_client_;

    const uint64_t line_silence_warn_ns_;
    const uint64_t channel_blackout_ns_;
    const uint64_t intraday_restart_blackout_ns_;
    const uint64_t seq_reset_dedup_window_ns_;

    std::vector<std::unique_ptr<ChannelArbitrator>> arbitrators_;
    std::vector<bool>                               is_dr_channel_;
    std::vector<ChannelLiveness>                    liveness_;

    uint64_t start_mono_ns_ = 0;
    uint64_t last_any_traffic_mono_ns_ = 0;
    bool     clock_initialized_ = false;
    bool     in_halted_dr_ = false;
    bool     dr_completed_handled_ = false;
    bool     upstream_blackout_ = false;

    uint64_t              active_seq_reset_epoch_ = 0;
    uint64_t              active_seq_reset_mono_ns_ = 0;
    std::vector<uint64_t> channel_seq_reset_epoch_;

    std::atomic<bool>                                 force_full_resync_req_{false};
    std::array<std::atomic<bool>, kMaxLogicalChannels> channel_resync_req_{};
    std::array<std::atomic<bool>, kMaxLogicalChannels> desired_rfs_join_{};

    SequencedEvent scratch_ev_{};
};

} // namespace lme::md
