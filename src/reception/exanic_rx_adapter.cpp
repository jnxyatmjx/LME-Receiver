#include "lme/reception/exanic_rx_adapter.h"

#include <cstring>
#ifndef LME_EXANIC_STATIC_LINK
#include <dlfcn.h>
#endif

namespace lme::md {

namespace {
// Standard ExaNIC negative error return values from fifo_rx.h
constexpr ssize_t kExanicRxFrameCorrupt   = -1;
constexpr ssize_t kExanicRxFrameAborted   = -2;
constexpr ssize_t kExanicRxFrameSwovfl    = -3;
constexpr ssize_t kExanicRxFrameHwovfl    = -4;
constexpr ssize_t kExanicRxFrameTruncated = -5;
} // namespace

ExaNicRxAdapter::ExaNicRxAdapter(const ReceiverConfig& cfg,
                                 const EndpointRouter& router,
                                 IRawPacketSink& sink,
                                 MetricsRegistry& metrics,
                                 AsyncLogger* logger)
    : cfg_(cfg), router_(router), sink_(sink), metrics_(metrics), logger_(logger) {
#ifndef LME_EXANIC_STATIC_LINK
    (void)loadSymbols();
#endif
}

ExaNicRxAdapter::~ExaNicRxAdapter() {
    close();
#ifndef LME_EXANIC_STATIC_LINK
    if (dl_handle_) {
        ::dlclose(dl_handle_);
        dl_handle_ = nullptr;
    }
#endif
}

#ifndef LME_EXANIC_STATIC_LINK
bool ExaNicRxAdapter::loadSymbols() noexcept {
    if (dl_handle_) {
        return true;
    }

    const char* candidates[] = { "libexanic.so", "libexanic.so.2", "libexanic.so.1" };
    for (const char* soname : candidates) {
        dl_handle_ = ::dlopen(soname, RTLD_NOW | RTLD_LOCAL);
        if (dl_handle_) {
            break;
        }
    }
    if (!dl_handle_) {
        return false;
    }

    auto sym = [&](const char* name, auto& fn_out) -> bool {
        void* p = ::dlsym(dl_handle_, name);
        if (!p) return false;
        static_assert(sizeof(p) == sizeof(fn_out), "Function pointer size mismatch");
        std::memcpy(&fn_out, &p, sizeof(p));
        return true;
    };

    const bool ok =
        sym("exanic_acquire_handle", fn_acquire_handle_) &&
        sym("exanic_release_handle", fn_release_handle_) &&
        sym("exanic_acquire_rx_buffer", fn_acquire_rx_buffer_) &&
        sym("exanic_release_rx_buffer", fn_release_rx_buffer_) &&
        sym("exanic_receive_frame", fn_receive_frame_) &&
        sym("exanic_expand_timestamp", fn_expand_timestamp_) &&
        sym("exanic_cycles_to_timespec", fn_cycles_to_timespec_);

    if (!ok) {
        ::dlclose(dl_handle_);
        dl_handle_ = nullptr;
        return false;
    }
    return true;
}
#endif

bool ExaNicRxAdapter::open() {
    close();

#ifdef LME_EXANIC_STATIC_LINK
    exanic_ = ::exanic_acquire_handle(cfg_.exanic.device.c_str());
    if (!exanic_) {
        if (logger_) {
            logger_->log(AsyncLogger::Producer::Reception, LogSeverity::Error,
                         "ExaNicRxAdapter (static libexanic): exanic_acquire_handle('%s') failed",
                         cfg_.exanic.device.c_str());
        }
        return false;
    }

    exanic_rx_ = ::exanic_acquire_rx_buffer(exanic_, cfg_.exanic.rx_port, 0);
    if (!exanic_rx_) {
        if (logger_) {
            logger_->log(AsyncLogger::Producer::Reception, LogSeverity::Error,
                         "ExaNicRxAdapter (static libexanic): exanic_acquire_rx_buffer(device='%s', port=%d) failed",
                         cfg_.exanic.device.c_str(), cfg_.exanic.rx_port);
        }
        ::exanic_release_handle(exanic_);
        exanic_ = nullptr;
        return false;
    }

    if (logger_) {
        logger_->log(AsyncLogger::Producer::Reception, LogSeverity::Info,
                     "ExaNicRxAdapter (static libexanic) opened device=%s port=%d",
                     cfg_.exanic.device.c_str(), cfg_.exanic.rx_port);
    }
    return true;
#else
    if (!loadSymbols()) {
        if (logger_) {
            logger_->log(AsyncLogger::Producer::Reception, LogSeverity::Error,
                         "ExaNicRxAdapter unavailable: libexanic.so not found on system");
        }
        return false;
    }

    exanic_ = fn_acquire_handle_(cfg_.exanic.device.c_str());
    if (!exanic_) {
        if (logger_) {
            logger_->log(AsyncLogger::Producer::Reception, LogSeverity::Error,
                         "exanic_acquire_handle('%s') failed", cfg_.exanic.device.c_str());
        }
        return false;
    }

    exanic_rx_ = fn_acquire_rx_buffer_(exanic_, cfg_.exanic.rx_port, 0);
    if (!exanic_rx_) {
        if (logger_) {
            logger_->log(AsyncLogger::Producer::Reception, LogSeverity::Error,
                         "exanic_acquire_rx_buffer(device='%s', port=%d) failed",
                         cfg_.exanic.device.c_str(), cfg_.exanic.rx_port);
        }
        fn_release_handle_(exanic_);
        exanic_ = nullptr;
        return false;
    }

    if (logger_) {
        logger_->log(AsyncLogger::Producer::Reception, LogSeverity::Info,
                     "ExaNicRxAdapter opened device=%s port=%d",
                     cfg_.exanic.device.c_str(), cfg_.exanic.rx_port);
    }
    return true;
#endif
}

void ExaNicRxAdapter::close() {
#ifdef LME_EXANIC_STATIC_LINK
    if (exanic_rx_) {
        ::exanic_release_rx_buffer(exanic_rx_);
        exanic_rx_ = nullptr;
    }
    if (exanic_) {
        ::exanic_release_handle(exanic_);
        exanic_ = nullptr;
    }
#else
    if (exanic_rx_ && fn_release_rx_buffer_) {
        fn_release_rx_buffer_(exanic_rx_);
        exanic_rx_ = nullptr;
    }
    if (exanic_ && fn_release_handle_) {
        fn_release_handle_(exanic_);
        exanic_ = nullptr;
    }
#endif
}

size_t ExaNicRxAdapter::pollOnce(size_t max_frames) noexcept {
    if (!exanic_ || !exanic_rx_) {
        return 0;
    }

    size_t received = 0;
    char buf[2048];

    for (size_t i = 0; i < max_frames; ++i) {
        exanic_cycles32_t timestamp = 0;
#ifdef LME_EXANIC_STATIC_LINK
        const ssize_t sz = ::exanic_receive_frame(exanic_rx_, buf, sizeof(buf), &timestamp);
#else
        const ssize_t sz = fn_receive_frame_(exanic_rx_, buf, sizeof(buf), &timestamp);
#endif
        if (sz == 0) {
            break;
        }
        if (sz < 0) {
            if (sz == kExanicRxFrameSwovfl) {
                metrics_.exanic_rx_err_swovfl_total.fetch_add(1, std::memory_order_relaxed);
            } else if (sz == kExanicRxFrameHwovfl) {
                metrics_.exanic_rx_err_hwovfl_total.fetch_add(1, std::memory_order_relaxed);
            } else if (sz == kExanicRxFrameTruncated) {
                metrics_.exanic_rx_err_truncated_total.fetch_add(1, std::memory_order_relaxed);
            } else if (sz == kExanicRxFrameCorrupt || sz == kExanicRxFrameAborted) {
                metrics_.exanic_rx_err_corrupt_total.fetch_add(1, std::memory_order_relaxed);
            } else {
                metrics_.exanic_rx_err_corrupt_total.fetch_add(1, std::memory_order_relaxed);
            }
            continue;
        }
        if (static_cast<size_t>(sz) > sizeof(buf)) {
            metrics_.exanic_rx_err_truncated_total.fetch_add(1, std::memory_order_relaxed);
            continue;
        }

        ++received;
        metrics_.exanic_rx_frames_total.fetch_add(1, std::memory_order_relaxed);
        metrics_.exanic_rx_bytes_total.fetch_add(static_cast<uint64_t>(sz), std::memory_order_relaxed);

        StrippedUdpView view{};
        if (!stripEthernetIpv4Udp(reinterpret_cast<const uint8_t*>(buf),
                                  static_cast<size_t>(sz), view)) {
            metrics_.rx_unsubscribed_filtered_total.fetch_add(1, std::memory_order_relaxed);
            continue;
        }

        const EndpointRoute* route = router_.lookup(view.dst_ip_be, view.dst_port_be);
        if (!route) {
            metrics_.rx_unsubscribed_filtered_total.fetch_add(1, std::memory_order_relaxed);
            continue;
        }

#ifdef LME_EXANIC_STATIC_LINK
        const exanic_cycles_t timestamp_64 = ::exanic_expand_timestamp(exanic_, timestamp);
        struct timespec ts {};
        ::exanic_cycles_to_timespec(exanic_, timestamp_64, &ts);
#else
        const exanic_cycles_t timestamp_64 = fn_expand_timestamp_(exanic_, timestamp);
        struct timespec ts {};
        fn_cycles_to_timespec_(exanic_, timestamp_64, &ts);
#endif
        const uint64_t rx_hw_ns =
            static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL + static_cast<uint64_t>(ts.tv_nsec);
        const uint64_t mono_ns = monotonicNowNs();

        metrics_.endpoints[route->endpoint_idx].packets.fetch_add(1, std::memory_order_relaxed);
        metrics_.endpoints[route->endpoint_idx].last_seen_mono_ns.store(mono_ns, std::memory_order_relaxed);

        scratch_ev_.rx_hw_ns = rx_hw_ns;
        scratch_ev_.logical_channel_idx = route->logical_channel_idx;
        scratch_ev_.ch_id = route->ch_id;
        scratch_ev_.payload_len = view.payload_len;
        scratch_ev_.stream_role = route->stream_role;
        scratch_ev_.line_id = route->line_id;
        scratch_ev_.src_ip_be = view.src_ip_be;
        if (view.payload_len > 0) {
            std::memcpy(scratch_ev_.payload, view.payload_ptr, view.payload_len);
        }

        if (!sink_.tryPushRawPacket(scratch_ev_)) {
            metrics_.rx_queue_drops_total.fetch_add(1, std::memory_order_relaxed);
        }
    }

    return received;
}

} // namespace lme::md
