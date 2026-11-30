#include "lme/reception/endpoint_router.h"

#include <arpa/inet.h>
#include <cstring>
#include <netinet/in.h>
#include <stdexcept>

namespace lme::md {

EndpointRouter::EndpointRouter(const ReceiverConfig& cfg) {
    build(cfg);
}

void EndpointRouter::build(const ReceiverConfig& cfg) {
    table_.fill(Bucket{});
    count_ = 0;

    for (size_t i = 0; i < cfg.endpoints.size(); ++i) {
        const auto& ep = cfg.endpoints[i];
        if (!ep.enabled) {
            continue;
        }
        const uint16_t port_be = htons(ep.port);
        const uint64_t key = makeKey(ep.multicast_ip_be, port_be);
        size_t slot = hashKey(key);
        for (size_t probe = 0; probe < kTableCapacity; ++probe) {
            Bucket& b = table_[slot];
            if (!b.occupied) {
                b.occupied = true;
                b.key = key;
                b.route.logical_channel_idx = ep.logical_channel_idx;
                b.route.ch_id = ep.ch_id;
                b.route.stream_role = ep.stream_role;
                b.route.line_id = ep.line;
                b.route.endpoint_idx = static_cast<uint16_t>(i);
                ++count_;
                break;
            }
            if (b.key == key) {
                throw std::runtime_error("Duplicate route key in EndpointRouter");
            }
            slot = (slot + 1) & (kTableCapacity - 1);
        }
    }
}

const EndpointRoute* EndpointRouter::lookup(uint32_t dst_ip_be, uint16_t dst_port_be) const noexcept {
    const uint64_t key = makeKey(dst_ip_be, dst_port_be);
    size_t slot = hashKey(key);
    for (size_t probe = 0; probe < kTableCapacity; ++probe) {
        const Bucket& b = table_[slot];
        if (!b.occupied) {
            return nullptr;
        }
        if (b.key == key) {
            return &b.route;
        }
        slot = (slot + 1) & (kTableCapacity - 1);
    }
    return nullptr;
}

bool stripEthernetIpv4Udp(const uint8_t* frame, size_t frame_len, StrippedUdpView& out) noexcept {
    if (!frame || frame_len < 14 + 20 + 8) {
        return false;
    }

    size_t offset = 12;
    uint16_t eth_type_be = 0;
    std::memcpy(&eth_type_be, frame + offset, 2);
    uint16_t eth_type = ntohs(eth_type_be);
    offset += 2;

    // Support up to two stacked 802.1Q (0x8100) / 802.1ad QinQ (0x88A8) VLAN tags.
    for (int vlan_depth = 0; vlan_depth < 2 && (eth_type == 0x8100u || eth_type == 0x88A8u); ++vlan_depth) {
        if (offset + 4 > frame_len) {
            return false;
        }
        std::memcpy(&eth_type_be, frame + offset + 2, 2);
        eth_type = ntohs(eth_type_be);
        offset += 4;
    }

    if (eth_type != 0x0800u) { // IPv4 only
        return false;
    }

    if (offset + 20 > frame_len) {
        return false;
    }
    const uint8_t* ip = frame + offset;
    const uint8_t version = (ip[0] >> 4) & 0x0Fu;
    const uint8_t ihl_words = ip[0] & 0x0Fu;
    if (version != 4 || ihl_words < 5) {
        return false;
    }

    const size_t ip_hdr_len = static_cast<size_t>(ihl_words) * 4u;
    if (offset + ip_hdr_len + 8 > frame_len) {
        return false;
    }

    uint16_t ip_tot_len_be = 0;
    std::memcpy(&ip_tot_len_be, ip + 2, 2);
    const size_t ip_tot_len = ntohs(ip_tot_len_be);
    if (ip_tot_len < ip_hdr_len + 8 || offset + ip_tot_len > frame_len) {
        return false;
    }

    uint16_t frag_be = 0;
    std::memcpy(&frag_be, ip + 6, 2);
    const uint16_t frag_flags_offset = ntohs(frag_be);
    // Reject fragmented IPv4 packets (MF=0x2000 or fragment offset != 0).
    if ((frag_flags_offset & 0x3FFFu) != 0) {
        return false;
    }

    if (ip[9] != static_cast<uint8_t>(IPPROTO_UDP)) {
        return false;
    }

    uint32_t src_ip_be = 0;
    uint32_t dst_ip_be = 0;
    std::memcpy(&src_ip_be, ip + 12, 4);
    std::memcpy(&dst_ip_be, ip + 16, 4);

    const uint8_t* udp = ip + ip_hdr_len;
    uint16_t dst_port_be = 0;
    uint16_t udp_len_be = 0;
    std::memcpy(&dst_port_be, udp + 2, 2);
    std::memcpy(&udp_len_be, udp + 4, 2);

    const size_t udp_len = ntohs(udp_len_be);
    if (udp_len < 8 || ip_hdr_len + udp_len > ip_tot_len) {
        return false;
    }

    const size_t payload_len = udp_len - 8;
    if (payload_len > kMaxUdpPayloadBytes) {
        return false;
    }

    out.src_ip_be = src_ip_be;
    out.dst_ip_be = dst_ip_be;
    out.dst_port_be = dst_port_be;
    out.payload_len = static_cast<uint16_t>(payload_len);
    out.payload_ptr = udp + 8;
    return true;
}

} // namespace lme::md
