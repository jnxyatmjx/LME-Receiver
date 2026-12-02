#include "lme/receiver.h"

#include <ctime>

namespace lme::md {

namespace {

inline void shortSleepNs(long ns) noexcept {
    struct timespec ts {};
    ts.tv_sec = 0;
    ts.tv_nsec = ns;
    ::nanosleep(&ts, nullptr);
}

} // namespace

LmeReceiver::LmeReceiver(const ReceiverConfig& cfg,
                         BusinessCallbacks callbacks)
    : LmeReceiver(cfg,
                  std::move(callbacks),
                  kDefaultLayerQueueCapacity,
                  kDefaultArbToBizQueueCapacity) {}

LmeReceiver::LmeReceiver(const ReceiverConfig& cfg,
                         BusinessCallbacks callbacks,
                         size_t rx_queue_capacity,
                         size_t arb_to_biz_queue_capacity)
    : cfg_(cfg),
      metrics_(),
      logger_(4096),
      rx_to_arb_queue_(rx_queue_capacity),
      arb_to_biz_queue_(arb_to_biz_queue_capacity > 0 ? arb_to_biz_queue_capacity : rx_queue_capacity),
      raw_sink_(rx_to_arb_queue_, metrics_),
      seq_sink_(arb_to_biz_queue_, metrics_),
      igmp_manager_(cfg_, &logger_),
      rx_engine_(cfg_, raw_sink_, metrics_, &logger_),
      coordinator_(cfg_, seq_sink_, metrics_, &logger_),
      biz_engine_(cfg_, metrics_, &logger_, [&]() {
          if (!callbacks.request_channel_resync) {
              callbacks.request_channel_resync = [this](LogicalChannelIndex ch_idx) {
                  coordinator_.requestChannelResync(ch_idx);
              };
          }
          return std::move(callbacks);
      }()) {}

LmeReceiver::~LmeReceiver() {
    stop();
}

bool LmeReceiver::start() {
    if (running_.load(std::memory_order_acquire)) {
        return true;
    }

    logger_.log(AsyncLogger::Producer::Control, LogSeverity::Info,
                "Starting LME Market Data Receiver (mode=%s, channels=%zu, endpoints=%zu)",
                cfg_.receiver_mode == ReceiverMode::Exanic ? "exanic" : "socket",
                cfg_.logical_channels.size(),
                cfg_.endpoints.size());

    // Initialize kernel IGMP control socket (with BPF ret #0 filter).
    (void)igmp_manager_.initialize();

    if (!rx_engine_.start()) {
        logger_.log(AsyncLogger::Producer::Control, LogSeverity::Error,
                    "RxEngine failed to start; aborting receiver startup");
        igmp_manager_.shutdown();
        logger_.drainToStreams();
        return false;
    }

    running_.store(true, std::memory_order_release);
    ctrl_active_.store(true, std::memory_order_release);
    biz_active_.store(true, std::memory_order_release);
    arb_active_.store(true, std::memory_order_release);
    rx_active_.store(true, std::memory_order_release);

    ctrl_thread_ = std::thread(&LmeReceiver::ctrlThreadLoop, this);
    biz_thread_  = std::thread(&LmeReceiver::bizThreadLoop, this);
    arb_thread_  = std::thread(&LmeReceiver::arbThreadLoop, this);
    rx_thread_   = std::thread(&LmeReceiver::rxThreadLoop, this);

    return true;
}

void LmeReceiver::stop() {
    if (!running_.exchange(false, std::memory_order_acq_rel)) {
        return;
    }

    logger_.log(AsyncLogger::Producer::Control, LogSeverity::Info,
                "Stopping LME Market Data Receiver pipeline...");

    // 1. Stop Layer 1 reception first
    rx_active_.store(false, std::memory_order_release);
    if (rx_thread_.joinable()) {
        rx_thread_.join();
    }
    rx_engine_.stop();

    // 2. Drain RxToArbQueue and stop Layer 2 arbitration/recovery
    arb_active_.store(false, std::memory_order_release);
    if (arb_thread_.joinable()) {
        arb_thread_.join();
    }

    // 3. Drain ArbToBizQueue and stop Layer 3 business engine
    biz_active_.store(false, std::memory_order_release);
    if (biz_thread_.joinable()) {
        biz_thread_.join();
    }

    // 4. Stop control/logging thread, leave IGMP groups, and flush remaining log entries
    ctrl_active_.store(false, std::memory_order_release);
    if (ctrl_thread_.joinable()) {
        ctrl_thread_.join();
    }
    igmp_manager_.shutdown();

    const MetricsSnapshot final_snap =
        metrics_.snapshot(cfg_.endpoints.size(), cfg_.logical_channels.size());
    const std::string summary = MetricsRegistry::formatSummaryLine(final_snap);
    logger_.log(AsyncLogger::Producer::Control, LogSeverity::Info, "%s", summary.c_str());
    logger_.log(AsyncLogger::Producer::Control, LogSeverity::Info,
                "LME Market Data Receiver stopped cleanly.");
    logger_.drainToStreams();
}

bool LmeReceiver::injectEthernetFrameSync(const uint8_t* frame,
                                          size_t frame_len,
                                          uint64_t rx_hw_ns,
                                          uint64_t mono_now_ns) noexcept {
    const bool routed = rx_engine_.processEthernetFrame(frame, frame_len, rx_hw_ns, mono_now_ns);
    pumpQueuesSync(mono_now_ns);
    return routed;
}

void LmeReceiver::pumpQueuesSync(uint64_t mono_now_ns) noexcept {
    RawPacketEvent raw_ev{};
    while (rx_to_arb_queue_.tryPop(raw_ev)) {
        coordinator_.processPacket(raw_ev, mono_now_ns);
    }
    if (mono_now_ns != 0) {
        coordinator_.onTimerTick(mono_now_ns);
    }
    SequencedEvent seq_ev{};
    while (arb_to_biz_queue_.tryPop(seq_ev)) {
        biz_engine_.processEvent(seq_ev);
    }
}

void LmeReceiver::rxThreadLoop() noexcept {
    while (rx_active_.load(std::memory_order_relaxed)) {
        // In ExaNIC mode RxEngine busy-spins; in Socket mode waits up to 1ms via poll().
        (void)rx_engine_.pollOnce(1);
    }
}

void LmeReceiver::arbThreadLoop() noexcept {
    RawPacketEvent pkt{};
    uint64_t last_tick_ns = monotonicNowNs();
    constexpr uint64_t kTickIntervalNs = 1000000ULL; // 1 ms timer resolution

    while (arb_active_.load(std::memory_order_acquire)) {
        size_t processed = 0;
        for (int burst = 0; burst < 256; ++burst) {
            if (!rx_to_arb_queue_.tryPop(pkt)) {
                break;
            }
            coordinator_.processPacket(pkt, 0);
            ++processed;
        }

        const uint64_t now_ns = monotonicNowNs();
        if (now_ns - last_tick_ns >= kTickIntervalNs) {
            coordinator_.onTimerTick(now_ns);
            last_tick_ns = now_ns;
        }

        if (processed == 0) {
            shortSleepNs(50000L); // 50 us idle sleep when ring is empty
        }
    }

    // Drain any remaining packets queued before RxThread stopped
    while (rx_to_arb_queue_.tryPop(pkt)) {
        coordinator_.processPacket(pkt, 0);
    }
}

void LmeReceiver::bizThreadLoop() noexcept {
    SequencedEvent ev{};
    while (biz_active_.load(std::memory_order_acquire)) {
        size_t processed = 0;
        for (int burst = 0; burst < 256; ++burst) {
            if (!arb_to_biz_queue_.tryPop(ev)) {
                break;
            }
            biz_engine_.processEvent(ev);
            ++processed;
        }
        if (processed == 0) {
            shortSleepNs(50000L); // 50 us idle sleep when ring is empty
        }
    }

    // Drain any remaining events queued before ArbRecoveryThread stopped
    while (arb_to_biz_queue_.tryPop(ev)) {
        biz_engine_.processEvent(ev);
    }
}

void LmeReceiver::ctrlThreadLoop() noexcept {
    std::vector<bool> applied_rfs_join(cfg_.logical_channels.size(), false);
    uint64_t last_metrics_log_ns = monotonicNowNs();
    constexpr uint64_t kMetricsLogIntervalNs = 10000000000ULL; // 10 s periodic summary

    while (ctrl_active_.load(std::memory_order_acquire)) {
        // 1. Reconcile dynamic RFS IGMP membership when OnDemand mode is configured
        if (cfg_.exanic.rfs_subscription_mode == RfsSubscriptionMode::OnDemand) {
            for (size_t i = 0; i < cfg_.logical_channels.size(); ++i) {
                const bool want = coordinator_.isRefreshJoinDesired(static_cast<LogicalChannelIndex>(i));
                if (want != applied_rfs_join[i]) {
                    igmp_manager_.setRefreshJoined(static_cast<LogicalChannelIndex>(i), want);
                    applied_rfs_join[i] = want;
                }
            }
        }

        // 2. Periodic metrics snapshot log
        const uint64_t now_ns = monotonicNowNs();
        if (now_ns - last_metrics_log_ns >= kMetricsLogIntervalNs) {
            const MetricsSnapshot snap =
                metrics_.snapshot(cfg_.endpoints.size(), cfg_.logical_channels.size());
            const std::string line = MetricsRegistry::formatSummaryLine(snap);
            logger_.log(AsyncLogger::Producer::Control, LogSeverity::Info, "%s", line.c_str());
            last_metrics_log_ns = now_ns;
        }

        // 3. Batch-drain async log queues to stdout/stderr
        logger_.drainToStreams();

        shortSleepNs(10000000L); // 10 ms control loop cadence
    }
}

} // namespace lme::md
