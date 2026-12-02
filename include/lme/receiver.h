#pragma once

#include "lme/async_logger.h"
#include "lme/business/business_engine.h"
#include "lme/common.h"
#include "lme/config.h"
#include "lme/metrics.h"
#include "lme/reception/igmp_manager.h"
#include "lme/reception/rx_engine.h"
#include "lme/recovery/recovery_coordinator.h"
#include "lme/spsc_queue.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <thread>
#include <vector>

namespace lme::md {

// Top-level 4-thread lock-free SPSC pipeline orchestrator (DESIGN 2.1 & 4.1):
//   1. RxThread          -> Layer 1 Reception (ExaNIC busy-spin or UDP Socket)
//   2. ArbRecoveryThread -> Layer 2 Arbitration & RFS Recovery
//   3. BizEngineThread   -> Layer 3 Decoding, RefData, MarketState, L1/L2 Books & Trade Dedup
//   4. AsyncIoCtrlThread -> IGMP Membership, Async Log Drain & Periodic Metrics Sampling
class LmeReceiver {
public:
    explicit LmeReceiver(const ReceiverConfig& cfg,
                         BusinessCallbacks callbacks = {});
    LmeReceiver(const ReceiverConfig& cfg,
                BusinessCallbacks callbacks,
                size_t rx_queue_capacity,
                size_t arb_to_biz_queue_capacity = 0);
    ~LmeReceiver();

    LmeReceiver(const LmeReceiver&) = delete;
    LmeReceiver& operator=(const LmeReceiver&) = delete;

    bool start();
    void stop();
    bool isRunning() const noexcept { return running_.load(std::memory_order_acquire); }

    // Async-safe trigger for SIGUSR1 / operator resync.
    void requestForceFullResync() noexcept { coordinator_.requestForceFullResync(); }

    // Direct synchronous pipeline pump for deterministic integration tests without spawning threads.
    bool injectEthernetFrameSync(const uint8_t* frame,
                                 size_t frame_len,
                                 uint64_t rx_hw_ns,
                                 uint64_t mono_now_ns = 0) noexcept;
    void pumpQueuesSync(uint64_t mono_now_ns = 0) noexcept;

    const ReceiverConfig& config() const noexcept { return cfg_; }
    MetricsRegistry& metrics() noexcept { return metrics_; }
    const MetricsRegistry& metrics() const noexcept { return metrics_; }
    AsyncLogger& logger() noexcept { return logger_; }
    RxEngine& rxEngine() noexcept { return rx_engine_; }
    RecoveryCoordinator& recoveryCoordinator() noexcept { return coordinator_; }
    BusinessEngine& businessEngine() noexcept { return biz_engine_; }
    size_t rxToArbQueueCapacity() const noexcept { return rx_to_arb_queue_.capacity(); }
    size_t arbToBizQueueCapacity() const noexcept { return arb_to_biz_queue_.capacity(); }

private:
    class RawQueueSink final : public IRawPacketSink {
    public:
        RawQueueSink(SpscQueue<RawPacketEvent>& q, MetricsRegistry& m) : q_(q), m_(m) {}
        bool tryPushRawPacket(const RawPacketEvent& pkt) noexcept override {
            if (!q_.tryPush(pkt)) {
                m_.rx_queue_drops_total.fetch_add(1, std::memory_order_relaxed);
                return false;
            }
            return true;
        }
    private:
        SpscQueue<RawPacketEvent>& q_;
        MetricsRegistry&           m_;
    };

    class SeqQueueSink final : public ISequencedEventSink {
    public:
        SeqQueueSink(SpscQueue<SequencedEvent>& q, MetricsRegistry& m) : q_(q), m_(m) {}
        bool tryPushSequencedEvent(const SequencedEvent& ev) noexcept override {
            if (!q_.tryPush(ev)) {
                m_.arb_queue_drops_total.fetch_add(1, std::memory_order_relaxed);
                return false;
            }
            return true;
        }
    private:
        SpscQueue<SequencedEvent>& q_;
        MetricsRegistry&           m_;
    };

    void rxThreadLoop() noexcept;
    void arbThreadLoop() noexcept;
    void bizThreadLoop() noexcept;
    void ctrlThreadLoop() noexcept;

    ReceiverConfig             cfg_;
    MetricsRegistry            metrics_;
    AsyncLogger                logger_;

    SpscQueue<RawPacketEvent>  rx_to_arb_queue_;
    SpscQueue<SequencedEvent>  arb_to_biz_queue_;
    RawQueueSink               raw_sink_;
    SeqQueueSink               seq_sink_;

    IgmpManager                igmp_manager_;
    RxEngine                   rx_engine_;
    RecoveryCoordinator        coordinator_;
    BusinessEngine             biz_engine_;

    std::atomic<bool>          running_{false};
    std::atomic<bool>          rx_active_{false};
    std::atomic<bool>          arb_active_{false};
    std::atomic<bool>          biz_active_{false};
    std::atomic<bool>          ctrl_active_{false};

    std::thread                rx_thread_;
    std::thread                arb_thread_;
    std::thread                biz_thread_;
    std::thread                ctrl_thread_;
};

} // namespace lme::md
