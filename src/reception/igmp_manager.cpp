#include "lme/reception/igmp_manager.h"

#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <linux/filter.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

namespace lme::md {

IgmpManager::IgmpManager(const ReceiverConfig& cfg, AsyncLogger* logger)
    : cfg_(cfg), logger_(logger) {}

IgmpManager::~IgmpManager() {
    shutdown();
}

bool IgmpManager::initialize() {
    shutdown();

    ctrl_fd_ = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (ctrl_fd_ < 0) {
        if (logger_) {
            logger_->log(AsyncLogger::Producer::Control, LogSeverity::Error,
                         "IGMP control socket creation failed: %s", std::strerror(errno));
        }
        return false;
    }

    int reuse = 1;
    (void)::setsockopt(ctrl_fd_, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    // Attach classic BPF filter `ret #0` (BPF_RET | BPF_K, k = 0) per DESIGN 3.2:
    // rejects 100% of incoming packet bytes in kernel space while keeping IGMP state active.
    struct sock_filter bpf_code[] = {
        { 0x06, 0, 0, 0x00000000u } // ret #0
    };
    struct sock_fprog bpf_prog {};
    bpf_prog.len = 1;
    bpf_prog.filter = bpf_code;
    if (::setsockopt(ctrl_fd_, SOL_SOCKET, SO_ATTACH_FILTER, &bpf_prog, sizeof(bpf_prog)) == 0) {
        bpf_attached_ = true;
    } else if (logger_) {
        logger_->log(AsyncLogger::Producer::Control, LogSeverity::Warn,
                     "SO_ATTACH_FILTER on IGMP control socket failed: %s", std::strerror(errno));
    }

    iface_ip_be_ = htonl(INADDR_ANY);
    if (!cfg_.exanic.igmp_interface_ip.empty()) {
        in_addr iface_addr{};
        if (::inet_pton(AF_INET, cfg_.exanic.igmp_interface_ip.c_str(), &iface_addr) == 1) {
            iface_ip_be_ = iface_addr.s_addr;
        } else if (logger_) {
            logger_->log(AsyncLogger::Producer::Control, LogSeverity::Warn,
                         "igmp_interface_ip '%s' is a placeholder/non-IPv4; falling back to INADDR_ANY",
                         cfg_.exanic.igmp_interface_ip.c_str());
        }
    }

    const bool join_refresh_now =
        (cfg_.exanic.rfs_subscription_mode == RfsSubscriptionMode::AlwaysJoinedSoftGate);

    for (const auto& ep : cfg_.endpoints) {
        if (!ep.enabled) {
            continue;
        }
        if (ep.stream_role == StreamRole::Refresh && !join_refresh_now) {
            continue;
        }
        if (IN_MULTICAST(ntohl(ep.multicast_ip_be))) {
            (void)joinGroup(ep.multicast_ip_be, ep.multicast_ip);
        }
    }
    return true;
}

void IgmpManager::shutdown() {
    if (ctrl_fd_ >= 0) {
        for (uint32_t grp_be : joined_groups_) {
            struct ip_mreq mreq {};
            mreq.imr_multiaddr.s_addr = grp_be;
            mreq.imr_interface.s_addr = iface_ip_be_;
            (void)::setsockopt(ctrl_fd_, IPPROTO_IP, IP_DROP_MEMBERSHIP, &mreq, sizeof(mreq));
        }
        joined_groups_.clear();
        ::close(ctrl_fd_);
        ctrl_fd_ = -1;
        bpf_attached_ = false;
    }
}

void IgmpManager::setRefreshJoined(LogicalChannelIndex ch_idx, bool joined) {
    if (ctrl_fd_ < 0 || cfg_.exanic.rfs_subscription_mode != RfsSubscriptionMode::OnDemand) {
        return;
    }
    for (const auto& ep : cfg_.endpoints) {
        if (!ep.enabled || ep.logical_channel_idx != ch_idx || ep.stream_role != StreamRole::Refresh) {
            continue;
        }
        if (!IN_MULTICAST(ntohl(ep.multicast_ip_be))) {
            continue;
        }
        if (joined) {
            (void)joinGroup(ep.multicast_ip_be, ep.multicast_ip);
        } else {
            (void)leaveGroup(ep.multicast_ip_be, ep.multicast_ip);
        }
    }
}

bool IgmpManager::joinGroup(uint32_t mcast_ip_be, const std::string& ip_str) {
    if (ctrl_fd_ < 0) return false;
    if (joined_groups_.count(mcast_ip_be) > 0) return true;

    struct ip_mreq mreq {};
    mreq.imr_multiaddr.s_addr = mcast_ip_be;
    mreq.imr_interface.s_addr = iface_ip_be_;
    if (::setsockopt(ctrl_fd_, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq)) == 0) {
        joined_groups_.insert(mcast_ip_be);
        if (logger_) {
            logger_->log(AsyncLogger::Producer::Control, LogSeverity::Info,
                         "IGMP joined group %s", ip_str.c_str());
        }
        return true;
    }
    if (logger_) {
        logger_->log(AsyncLogger::Producer::Control, LogSeverity::Warn,
                     "IGMP join failed for %s: %s (continuing without NIC multicast route)",
                     ip_str.c_str(), std::strerror(errno));
    }
    return false;
}

bool IgmpManager::leaveGroup(uint32_t mcast_ip_be, const std::string& ip_str) {
    if (ctrl_fd_ < 0) return false;
    auto it = joined_groups_.find(mcast_ip_be);
    if (it == joined_groups_.end()) return true;

    struct ip_mreq mreq {};
    mreq.imr_multiaddr.s_addr = mcast_ip_be;
    mreq.imr_interface.s_addr = iface_ip_be_;
    (void)::setsockopt(ctrl_fd_, IPPROTO_IP, IP_DROP_MEMBERSHIP, &mreq, sizeof(mreq));
    joined_groups_.erase(it);
    if (logger_) {
        logger_->log(AsyncLogger::Producer::Control, LogSeverity::Info,
                     "IGMP left group %s", ip_str.c_str());
    }
    return true;
}

} // namespace lme::md
