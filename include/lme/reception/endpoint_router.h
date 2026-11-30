#pragma once

#include "lme/common.h"
#include "lme/config.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace lme::md {

struct EndpointRoute {
    LogicalChannelIndex logical_channel_idx = kInvalidChannelIndex;
    uint16_t            ch_id = 0;
    StreamRole          stream_role = StreamRole::Realtime;
    FeedLine            line_id = FeedLine::LineA;
    uint16_t            endpoint_idx = 0;
};

// Open-addressing O(1) route lookup table keyed by (dst_ip_be32, dst_port_be16).
// Zero virtual functions, zero heap allocations, zero string comparisons in hot path (DESIGN 3.1).
class EndpointRouter {
public:
    static constexpr size_t kTableCapacity = 512; // Power of 2, > 2 * kMaxEndpoints

    EndpointRouter() = default;
    explicit EndpointRouter(const ReceiverConfig& cfg);

    void build(const ReceiverConfig& cfg);

    // dst_ip_be and dst_port_be are both in network byte order.
    const EndpointRoute* lookup(uint32_t dst_ip_be, uint16_t dst_port_be) const noexcept;

    size_t routeCount() const noexcept { return count_; }

private:
    struct Bucket {
        uint64_t      key = 0;
        bool          occupied = false;
        EndpointRoute route{};
    };

    static uint64_t makeKey(uint32_t dst_ip_be, uint16_t dst_port_be) noexcept {
        return (static_cast<uint64_t>(dst_ip_be) << 16) | static_cast<uint64_t>(dst_port_be);
    }

    static size_t hashKey(uint64_t k) noexcept {
        k ^= k >> 33;
        k *= 0xff51afd7ed558ccdULL;
        k ^= k >> 33;
        k *= 0xc4ceb9fe1a85ec53ULL;
        k ^= k >> 33;
        return static_cast<size_t>(k) & (kTableCapacity - 1);
    }

    std::array<Bucket, kTableCapacity> table_{};
    size_t                             count_ = 0;
};

struct StrippedUdpView {
    uint32_t       src_ip_be = 0;
    uint32_t       dst_ip_be = 0;
    uint16_t       dst_port_be = 0;
    uint16_t       payload_len = 0;
    const uint8_t* payload_ptr = nullptr;
};

// Layer 1 Ethernet (incl. optional 802.1Q/802.1ad VLAN tags) + IPv4 (dynamic IHL & tot_len)
// + UDP (exact uh_ulen payload, excluding Ethernet 64B padding or trailing FCS) stripper.
// Strictly forbidden from reading XDP headers or message contents (DESIGN 2.2 / 2.3.2).
bool stripEthernetIpv4Udp(const uint8_t* frame, size_t frame_len, StrippedUdpView& out) noexcept;

} // namespace lme::md
