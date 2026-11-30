#include "lme/reception/socket_rx_adapter.h"

#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <netinet/in.h>
#include <poll.h>
#include <set>
#include <sys/socket.h>
#include <unistd.h>

namespace lme::md {

SocketRxAdapter::SocketRxAdapter(const ReceiverConfig& cfg,
                                 const EndpointRouter& router,
                                 IRawPacketSink& sink,
                                 MetricsRegistry& metrics,
                                 AsyncLogger* logger)
    : cfg_(cfg), router_(router), sink_(sink), metrics_(metrics), logger_(logger) {}

SocketRxAdapter::~SocketRxAdapter() {
    close();
}

bool SocketRxAdapter::open() {
    close();

    iface_ip_be_ = htonl(INADDR_ANY);
    if (!cfg_.exanic.igmp_interface_ip.empty()) {
        in_addr addr{};
        if (::inet_pton(AF_INET, cfg_.exanic.igmp_interface_ip.c_str(), &addr) == 1) {
            iface_ip_be_ = addr.s_addr;
        }
    }

    // Group enabled endpoints by host port so shared multicast ports share a single socket
    // with IP_PKTINFO enabled, while distinct ports (e.g. loopback tests) get their own socket.
    std::map<uint16_t, std::vector<const EndpointConfig*>> by_port;
    for (const auto& ep : cfg_.endpoints) {
        if (ep.enabled) {
            by_port[ep.port].push_back(&ep);
        }
    }

    for (const auto& kv : by_port) {
        const uint16_t host_port = kv.first;
        const auto& eps = kv.second;

        int fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (fd < 0) {
            if (logger_) {
                logger_->log(AsyncLogger::Producer::Reception, LogSeverity::Error,
                             "SocketRxAdapter socket() failed on port %u: %s",
                             static_cast<unsigned>(host_port), std::strerror(errno));
            }
            close();
            return false;
        }

        int one = 1;
        (void)::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        (void)::setsockopt(fd, IPPROTO_IP, IP_PKTINFO, &one, sizeof(one));
        int rcvbuf = 4 * 1024 * 1024;
        (void)::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));

        sockaddr_in bind_addr{};
        bind_addr.sin_family = AF_INET;
        bind_addr.sin_addr.s_addr = htonl(INADDR_ANY);
        bind_addr.sin_port = htons(host_port);
        if (::bind(fd, reinterpret_cast<const sockaddr*>(&bind_addr), sizeof(bind_addr)) < 0) {
            if (logger_) {
                logger_->log(AsyncLogger::Producer::Reception, LogSeverity::Error,
                             "SocketRxAdapter bind(port=%u) failed: %s",
                             static_cast<unsigned>(host_port), std::strerror(errno));
            }
            ::close(fd);
            close();
            return false;
        }

        std::set<uint32_t> joined_on_fd;
        for (const EndpointConfig* ep : eps) {
            if (!IN_MULTICAST(ntohl(ep->multicast_ip_be))) {
                continue;
            }
            if (!joined_on_fd.insert(ep->multicast_ip_be).second) {
                continue;
            }
            struct ip_mreq mreq {};
            mreq.imr_multiaddr.s_addr = ep->multicast_ip_be;
            mreq.imr_interface.s_addr = iface_ip_be_;
            if (::setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq)) < 0) {
                if (logger_) {
                    logger_->log(AsyncLogger::Producer::Reception, LogSeverity::Warn,
                                 "SocketRxAdapter IP_ADD_MEMBERSHIP(%s:%u) failed: %s",
                                 ep->multicast_ip.c_str(), static_cast<unsigned>(host_port),
                                 std::strerror(errno));
                }
            }
        }

        BoundSocket bs{};
        bs.fd = fd;
        bs.port_be = htons(host_port);
        sockets_.push_back(bs);
    }

    return true;
}

void SocketRxAdapter::close() {
    for (auto& bs : sockets_) {
        if (bs.fd >= 0) {
            ::close(bs.fd);
            bs.fd = -1;
        }
    }
    sockets_.clear();
}

size_t SocketRxAdapter::pollOnce(int wait_ms) noexcept {
    if (sockets_.empty()) {
        return 0;
    }

    if (wait_ms > 0) {
        struct pollfd pfds[64];
        const size_t n = sockets_.size() < 64 ? sockets_.size() : 64;
        for (size_t i = 0; i < n; ++i) {
            pfds[i].fd = sockets_[i].fd;
            pfds[i].events = POLLIN;
            pfds[i].revents = 0;
        }
        if (::poll(pfds, static_cast<nfds_t>(n), wait_ms) <= 0) {
            return 0;
        }
    }

    size_t total_read = 0;
    uint8_t rx_buf[kMaxUdpPayloadBytes + 64];
    uint8_t cmsg_buf[CMSG_SPACE(sizeof(struct in_pktinfo))];

    for (const auto& bs : sockets_) {
        for (int burst = 0; burst < 64; ++burst) {
            sockaddr_in src_addr{};
            iovec iov{};
            iov.iov_base = rx_buf;
            iov.iov_len = sizeof(rx_buf);

            msghdr msg{};
            msg.msg_name = &src_addr;
            msg.msg_namelen = sizeof(src_addr);
            msg.msg_iov = &iov;
            msg.msg_iovlen = 1;
            msg.msg_control = cmsg_buf;
            msg.msg_controllen = sizeof(cmsg_buf);

            const ssize_t nbytes = ::recvmsg(bs.fd, &msg, MSG_DONTWAIT);
            if (nbytes < 0) {
                break;
            }
            ++total_read;
            metrics_.exanic_rx_frames_total.fetch_add(1, std::memory_order_relaxed);
            metrics_.exanic_rx_bytes_total.fetch_add(static_cast<uint64_t>(nbytes), std::memory_order_relaxed);

            if ((msg.msg_flags & MSG_TRUNC) != 0 ||
                static_cast<size_t>(nbytes) > kMaxUdpPayloadBytes) {
                metrics_.exanic_rx_err_truncated_total.fetch_add(1, std::memory_order_relaxed);
                continue;
            }

            uint32_t dst_ip_be = 0;
            for (cmsghdr* cmsg = CMSG_FIRSTHDR(&msg); cmsg != nullptr; cmsg = CMSG_NXTHDR(&msg, cmsg)) {
                if (cmsg->cmsg_level == IPPROTO_IP && cmsg->cmsg_type == IP_PKTINFO) {
                    struct in_pktinfo pktinfo {};
                    std::memcpy(&pktinfo, CMSG_DATA(cmsg), sizeof(pktinfo));
                    dst_ip_be = pktinfo.ipi_addr.s_addr;
                    break;
                }
            }

            const EndpointRoute* route = router_.lookup(dst_ip_be, bs.port_be);
            if (!route) {
                metrics_.rx_unsubscribed_filtered_total.fetch_add(1, std::memory_order_relaxed);
                continue;
            }

            const uint64_t hw_ns = realtimeNowNs();
            const uint64_t mono_ns = monotonicNowNs();
            metrics_.endpoints[route->endpoint_idx].packets.fetch_add(1, std::memory_order_relaxed);
            metrics_.endpoints[route->endpoint_idx].last_seen_mono_ns.store(mono_ns, std::memory_order_relaxed);

            scratch_ev_.rx_hw_ns = hw_ns;
            scratch_ev_.logical_channel_idx = route->logical_channel_idx;
            scratch_ev_.ch_id = route->ch_id;
            scratch_ev_.payload_len = static_cast<uint16_t>(nbytes);
            scratch_ev_.stream_role = route->stream_role;
            scratch_ev_.line_id = route->line_id;
            scratch_ev_.src_ip_be = src_addr.sin_addr.s_addr;
            if (nbytes > 0) {
                std::memcpy(scratch_ev_.payload, rx_buf, static_cast<size_t>(nbytes));
            }

            if (!sink_.tryPushRawPacket(scratch_ev_)) {
                metrics_.rx_queue_drops_total.fetch_add(1, std::memory_order_relaxed);
            }
        }
    }

    return total_read;
}

} // namespace lme::md
