#pragma once

#include "lme/async_logger.h"
#include "lme/config.h"

#include <cstdint>
#include <set>
#include <vector>

namespace lme::md {

// Manages the Linux kernel IGMP control socket with a classic BPF `ret #0` filter
// (`SO_ATTACH_FILTER`) so the kernel responds to switch IGMP Queries while copying
// zero packet bytes into kernel socket buffers (DESIGN 3.2).
class IgmpManager {
public:
    IgmpManager(const ReceiverConfig& cfg, AsyncLogger* logger = nullptr);
    ~IgmpManager();

    IgmpManager(const IgmpManager&) = delete;
    IgmpManager& operator=(const IgmpManager&) = delete;

    // Opens the control socket, attaches classic BPF `ret #0`, and joins initial groups
    // according to rfs_subscription_mode (always_joined_soft_gate vs on_demand).
    bool initialize();
    void shutdown();

    // Dynamic RFS join/leave used when rfs_subscription_mode == OnDemand.
    void setRefreshJoined(LogicalChannelIndex ch_idx, bool joined);

    bool isControlSocketOpen() const noexcept { return ctrl_fd_ >= 0; }
    bool isBpfFilterAttached() const noexcept { return bpf_attached_; }
    size_t joinedGroupCount() const noexcept { return joined_groups_.size(); }

private:
    bool joinGroup(uint32_t mcast_ip_be, const std::string& ip_str);
    bool leaveGroup(uint32_t mcast_ip_be, const std::string& ip_str);

    const ReceiverConfig& cfg_;
    AsyncLogger*          logger_;
    int                   ctrl_fd_ = -1;
    bool                  bpf_attached_ = false;
    uint32_t              iface_ip_be_ = 0;
    std::set<uint32_t>    joined_groups_;
};

} // namespace lme::md
