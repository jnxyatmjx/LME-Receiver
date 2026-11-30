#pragma once

#include "lme/async_logger.h"
#include "lme/common.h"
#include "lme/config.h"
#include "lme/metrics.h"
#include "lme/reception/endpoint_router.h"
#include "lme/reception/exanic_rx_adapter.h"
#include "lme/reception/socket_rx_adapter.h"

#include <cstddef>
#include <cstdint>

namespace lme::md {

// Layer 1 Reception Engine owning EndpointRouter and the configured reception adapter
// (SocketRxAdapter or ExaNicRxAdapter), plus frame-injection entry point for unit testing.
class RxEngine {
public:
    RxEngine(const ReceiverConfig& cfg,
             IRawPacketSink& sink,
             MetricsRegistry& metrics,
             AsyncLogger* logger = nullptr);
    ~RxEngine();

    RxEngine(const RxEngine&) = delete;
    RxEngine& operator=(const RxEngine&) = delete;

    bool start();
    void stop();
    size_t pollOnce(int socket_wait_ms = 1) noexcept;

    // Direct raw Ethernet frame processing for deterministic Layer 1 tests and PCAP replay.
    bool processEthernetFrame(const uint8_t* frame,
                              size_t frame_len,
                              uint64_t rx_hw_ns,
                              uint64_t mono_now_ns = 0) noexcept;

    const EndpointRouter& router() const noexcept { return router_; }
    const ExaNicRxAdapter& exanicAdapter() const noexcept { return exanic_adapter_; }
    const SocketRxAdapter& socketAdapter() const noexcept { return socket_adapter_; }

private:
    const ReceiverConfig& cfg_;
    IRawPacketSink&       sink_;
    MetricsRegistry&      metrics_;
    EndpointRouter        router_;
    SocketRxAdapter       socket_adapter_;
    ExaNicRxAdapter       exanic_adapter_;
    RawPacketEvent        inject_scratch_{};
};

} // namespace lme::md
