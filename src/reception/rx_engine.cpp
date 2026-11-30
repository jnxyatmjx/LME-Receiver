#include "lme/reception/rx_engine.h"

#include <cstring>

namespace lme::md {

RxEngine::RxEngine(const ReceiverConfig& cfg,
                   IRawPacketSink& sink,
                   MetricsRegistry& metrics,
                   AsyncLogger* logger)
    : cfg_(cfg),
      sink_(sink),
      metrics_(metrics),
      router_(cfg),
      socket_adapter_(cfg, router_, sink, metrics, logger),
      exanic_adapter_(cfg, router_, sink, metrics, logger) {}

RxEngine::~RxEngine() {
    stop();
}

bool RxEngine::start() {
    if (cfg_.receiver_mode == ReceiverMode::Exanic) {
        return exanic_adapter_.open();
    }
    return socket_adapter_.open();
}

void RxEngine::stop() {
    exanic_adapter_.close();
    socket_adapter_.close();
}

size_t RxEngine::pollOnce(int socket_wait_ms) noexcept {
    if (cfg_.receiver_mode == ReceiverMode::Exanic) {
        return exanic_adapter_.pollOnce(64);
    }
    return socket_adapter_.pollOnce(socket_wait_ms);
}

bool RxEngine::processEthernetFrame(const uint8_t* frame,
                                    size_t frame_len,
                                    uint64_t rx_hw_ns,
                                    uint64_t mono_now_ns) noexcept {
    metrics_.exanic_rx_frames_total.fetch_add(1, std::memory_order_relaxed);
    metrics_.exanic_rx_bytes_total.fetch_add(frame_len, std::memory_order_relaxed);

    StrippedUdpView view{};
    if (!stripEthernetIpv4Udp(frame, frame_len, view)) {
        metrics_.rx_unsubscribed_filtered_total.fetch_add(1, std::memory_order_relaxed);
        return false;
    }

    const EndpointRoute* route = router_.lookup(view.dst_ip_be, view.dst_port_be);
    if (!route) {
        metrics_.rx_unsubscribed_filtered_total.fetch_add(1, std::memory_order_relaxed);
        return false;
    }

    const uint64_t mono_ns = (mono_now_ns != 0) ? mono_now_ns : monotonicNowNs();
    metrics_.endpoints[route->endpoint_idx].packets.fetch_add(1, std::memory_order_relaxed);
    metrics_.endpoints[route->endpoint_idx].last_seen_mono_ns.store(mono_ns, std::memory_order_relaxed);

    inject_scratch_.rx_hw_ns = rx_hw_ns;
    inject_scratch_.logical_channel_idx = route->logical_channel_idx;
    inject_scratch_.ch_id = route->ch_id;
    inject_scratch_.payload_len = view.payload_len;
    inject_scratch_.stream_role = route->stream_role;
    inject_scratch_.line_id = route->line_id;
    inject_scratch_.src_ip_be = view.src_ip_be;
    if (view.payload_len > 0) {
        std::memcpy(inject_scratch_.payload, view.payload_ptr, view.payload_len);
    }

    if (!sink_.tryPushRawPacket(inject_scratch_)) {
        metrics_.rx_queue_drops_total.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    return true;
}

} // namespace lme::md
