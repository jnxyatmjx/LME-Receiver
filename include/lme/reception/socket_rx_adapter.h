#pragma once

#include "lme/async_logger.h"
#include "lme/common.h"
#include "lme/config.h"
#include "lme/metrics.h"
#include "lme/reception/endpoint_router.h"

#include <cstdint>
#include <vector>

namespace lme::md {

// Plain non-blocking UDP socket adapter for running and testing without ExaNIC hardware.
// Uses SO_REUSEADDR, IP_PKTINFO (exact IPv4 destination address extraction), and IP_ADD_MEMBERSHIP,
// routing all incoming datagrams through EndpointRouter into RawPacketEvent (DESIGN 11/12).
class SocketRxAdapter {
public:
    SocketRxAdapter(const ReceiverConfig& cfg,
                    const EndpointRouter& router,
                    IRawPacketSink& sink,
                    MetricsRegistry& metrics,
                    AsyncLogger* logger = nullptr);
    ~SocketRxAdapter();

    SocketRxAdapter(const SocketRxAdapter&) = delete;
    SocketRxAdapter& operator=(const SocketRxAdapter&) = delete;

    bool open();
    void close();

    // Non-blocking poll of bound UDP sockets; returns number of packets read.
    // Wait up to wait_ms (0 = immediate non-blocking drain).
    size_t pollOnce(int wait_ms = 0) noexcept;

    bool isOpen() const noexcept { return !sockets_.empty(); }

private:
    struct BoundSocket {
        int      fd = -1;
        uint16_t port_be = 0;
    };

    const ReceiverConfig&     cfg_;
    const EndpointRouter&     router_;
    IRawPacketSink&           sink_;
    MetricsRegistry&          metrics_;
    AsyncLogger*              logger_;
    uint32_t                  iface_ip_be_ = 0;
    std::vector<BoundSocket>  sockets_;
    RawPacketEvent            scratch_ev_{};
};

} // namespace lme::md
