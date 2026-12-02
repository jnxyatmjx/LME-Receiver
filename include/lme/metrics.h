#pragma once

#include "lme/common.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <sstream>
#include <string>
#include <vector>

namespace lme::md {

// Reported channel state enum for metrics (DESIGN 9.1)
enum class MetricChannelState : uint8_t {
    Normal     = 0,
    GapWait    = 1,
    Refreshing = 2,
    WaitRefDep = 3,
    HaltedDr   = 4
};

struct ChannelMetricsSnapshot {
    MetricChannelState state = MetricChannelState::WaitRefDep;
    uint64_t           line_a_first_arrival = 0;
    uint64_t           line_b_first_arrival = 0;
    uint64_t           dup_packets_skipped = 0;
    uint64_t           dup_msgs_skipped = 0;
    uint64_t           corrupt_xdp_packets = 0;
    uint64_t           gaps_detected = 0;
    uint64_t           gaps_healed_by_line = 0;
    uint64_t           gaps_escalated_rfs = 0;
    uint64_t           rfs_started = 0;
    uint64_t           rfs_succeeded = 0;
    uint64_t           rfs_aborted_gap = 0;
    uint64_t           rfs_timeout = 0;
    uint64_t           rfs_last_duration_ms = 0;
    uint64_t           spool_occupancy_msgs = 0;
    uint64_t           spool_high_watermark = 0;
    uint64_t           biz_msgs_processed = 0;
    uint64_t           l2_invariant_violations = 0;
};

struct MetricsSnapshot {
    uint64_t                           exanic_rx_frames_total = 0;
    uint64_t                           exanic_rx_bytes_total = 0;
    uint64_t                           exanic_rx_err_swovfl_total = 0;
    uint64_t                           exanic_rx_err_hwovfl_total = 0;
    uint64_t                           exanic_rx_err_corrupt_total = 0;
    uint64_t                           exanic_rx_err_truncated_total = 0;
    uint64_t                           rx_unsubscribed_filtered_total = 0;
    uint64_t                           rx_queue_drops_total = 0;
    uint64_t                           arb_queue_drops_total = 0;
    uint64_t                           persistence_queue_drops_total = 0;
    uint32_t                           dr_signal_status = 0;
    uint64_t                           biz_instruments_registered = 0;
    uint64_t                           biz_trade_dedup_dropped_total = 0;
    uint64_t                           biz_unhandled_msg_type_total = 0;
    std::vector<uint64_t>              endpoint_packets;
    std::vector<uint64_t>              endpoint_last_seen_mono_ns;
    std::vector<ChannelMetricsSnapshot> channels;
};

// Lock-free atomic metrics registry (DESIGN 9.1).
// All hot-path updates use memory_order_relaxed.
struct MetricsRegistry {
    struct alignas(64) EndpointCounters {
        std::atomic<uint64_t> packets{0};
        std::atomic<uint64_t> last_seen_mono_ns{0};
    };

    struct alignas(64) ChannelCounters {
        std::atomic<uint8_t>  state{static_cast<uint8_t>(MetricChannelState::WaitRefDep)};
        std::atomic<uint64_t> line_first_arrival[2]{{0}, {0}};
        std::atomic<uint64_t> dup_packets_skipped{0};
        std::atomic<uint64_t> dup_msgs_skipped{0};
        std::atomic<uint64_t> corrupt_xdp_packets{0};
        std::atomic<uint64_t> gaps_detected{0};
        std::atomic<uint64_t> gaps_healed_by_line{0};
        std::atomic<uint64_t> gaps_escalated_rfs{0};
        std::atomic<uint64_t> rfs_started{0};
        std::atomic<uint64_t> rfs_succeeded{0};
        std::atomic<uint64_t> rfs_aborted_gap{0};
        std::atomic<uint64_t> rfs_timeout{0};
        std::atomic<uint64_t> rfs_last_duration_ms{0};
        std::atomic<uint64_t> spool_occupancy_msgs{0};
        std::atomic<uint64_t> spool_high_watermark{0};
        std::atomic<uint64_t> biz_msgs_processed{0};
        std::atomic<uint64_t> l2_invariant_violations{0};
    };

    std::atomic<uint64_t> exanic_rx_frames_total{0};
    std::atomic<uint64_t> exanic_rx_bytes_total{0};
    std::atomic<uint64_t> exanic_rx_err_swovfl_total{0};
    std::atomic<uint64_t> exanic_rx_err_hwovfl_total{0};
    std::atomic<uint64_t> exanic_rx_err_corrupt_total{0};
    std::atomic<uint64_t> exanic_rx_err_truncated_total{0};
    std::atomic<uint64_t> rx_unsubscribed_filtered_total{0};
    std::atomic<uint64_t> rx_queue_drops_total{0};
    std::atomic<uint64_t> arb_queue_drops_total{0};
    std::atomic<uint64_t> persistence_queue_drops_total{0};
    std::atomic<uint32_t> dr_signal_status{0};
    std::atomic<uint64_t> biz_instruments_registered{0};
    std::atomic<uint64_t> biz_trade_dedup_dropped_total{0};
    std::atomic<uint64_t> biz_unhandled_msg_type_total{0};

    std::array<EndpointCounters, kMaxEndpoints>      endpoints{};
    std::array<ChannelCounters, kMaxLogicalChannels> channels{};

    MetricsSnapshot snapshot(size_t num_endpoints, size_t num_channels) const {
        MetricsSnapshot s;
        s.exanic_rx_frames_total = exanic_rx_frames_total.load(std::memory_order_relaxed);
        s.exanic_rx_bytes_total = exanic_rx_bytes_total.load(std::memory_order_relaxed);
        s.exanic_rx_err_swovfl_total = exanic_rx_err_swovfl_total.load(std::memory_order_relaxed);
        s.exanic_rx_err_hwovfl_total = exanic_rx_err_hwovfl_total.load(std::memory_order_relaxed);
        s.exanic_rx_err_corrupt_total = exanic_rx_err_corrupt_total.load(std::memory_order_relaxed);
        s.exanic_rx_err_truncated_total = exanic_rx_err_truncated_total.load(std::memory_order_relaxed);
        s.rx_unsubscribed_filtered_total = rx_unsubscribed_filtered_total.load(std::memory_order_relaxed);
        s.rx_queue_drops_total = rx_queue_drops_total.load(std::memory_order_relaxed);
        s.arb_queue_drops_total = arb_queue_drops_total.load(std::memory_order_relaxed);
        s.persistence_queue_drops_total = persistence_queue_drops_total.load(std::memory_order_relaxed);
        s.dr_signal_status = dr_signal_status.load(std::memory_order_relaxed);
        s.biz_instruments_registered = biz_instruments_registered.load(std::memory_order_relaxed);
        s.biz_trade_dedup_dropped_total = biz_trade_dedup_dropped_total.load(std::memory_order_relaxed);
        s.biz_unhandled_msg_type_total = biz_unhandled_msg_type_total.load(std::memory_order_relaxed);

        const size_t ep_cnt = num_endpoints < kMaxEndpoints ? num_endpoints : kMaxEndpoints;
        s.endpoint_packets.resize(ep_cnt);
        s.endpoint_last_seen_mono_ns.resize(ep_cnt);
        for (size_t i = 0; i < ep_cnt; ++i) {
            s.endpoint_packets[i] = endpoints[i].packets.load(std::memory_order_relaxed);
            s.endpoint_last_seen_mono_ns[i] = endpoints[i].last_seen_mono_ns.load(std::memory_order_relaxed);
        }

        const size_t ch_cnt = num_channels < kMaxLogicalChannels ? num_channels : kMaxLogicalChannels;
        s.channels.resize(ch_cnt);
        for (size_t i = 0; i < ch_cnt; ++i) {
            auto& dst = s.channels[i];
            const auto& src = channels[i];
            dst.state = static_cast<MetricChannelState>(src.state.load(std::memory_order_relaxed));
            dst.line_a_first_arrival = src.line_first_arrival[0].load(std::memory_order_relaxed);
            dst.line_b_first_arrival = src.line_first_arrival[1].load(std::memory_order_relaxed);
            dst.dup_packets_skipped = src.dup_packets_skipped.load(std::memory_order_relaxed);
            dst.dup_msgs_skipped = src.dup_msgs_skipped.load(std::memory_order_relaxed);
            dst.corrupt_xdp_packets = src.corrupt_xdp_packets.load(std::memory_order_relaxed);
            dst.gaps_detected = src.gaps_detected.load(std::memory_order_relaxed);
            dst.gaps_healed_by_line = src.gaps_healed_by_line.load(std::memory_order_relaxed);
            dst.gaps_escalated_rfs = src.gaps_escalated_rfs.load(std::memory_order_relaxed);
            dst.rfs_started = src.rfs_started.load(std::memory_order_relaxed);
            dst.rfs_succeeded = src.rfs_succeeded.load(std::memory_order_relaxed);
            dst.rfs_aborted_gap = src.rfs_aborted_gap.load(std::memory_order_relaxed);
            dst.rfs_timeout = src.rfs_timeout.load(std::memory_order_relaxed);
            dst.rfs_last_duration_ms = src.rfs_last_duration_ms.load(std::memory_order_relaxed);
            dst.spool_occupancy_msgs = src.spool_occupancy_msgs.load(std::memory_order_relaxed);
            dst.spool_high_watermark = src.spool_high_watermark.load(std::memory_order_relaxed);
            dst.biz_msgs_processed = src.biz_msgs_processed.load(std::memory_order_relaxed);
            dst.l2_invariant_violations = src.l2_invariant_violations.load(std::memory_order_relaxed);
        }
        return s;
    }

    static std::string formatSummaryLine(const MetricsSnapshot& s) {
        uint64_t total_ep_pkts = 0;
        for (uint64_t v : s.endpoint_packets) total_ep_pkts += v;
        uint64_t dup_pkts = 0, dup_msgs = 0, gaps = 0, healed = 0, esc = 0;
        uint64_t rfs_ok = 0, rfs_ab = 0, rfs_to = 0, biz_msgs = 0;
        for (const auto& c : s.channels) {
            dup_pkts += c.dup_packets_skipped;
            dup_msgs += c.dup_msgs_skipped;
            gaps += c.gaps_detected;
            healed += c.gaps_healed_by_line;
            esc += c.gaps_escalated_rfs;
            rfs_ok += c.rfs_succeeded;
            rfs_ab += c.rfs_aborted_gap;
            rfs_to += c.rfs_timeout;
            biz_msgs += c.biz_msgs_processed;
        }
        std::ostringstream oss;
        oss << "[METRICS] rx_frames=" << s.exanic_rx_frames_total
            << " rx_routed_pkts=" << total_ep_pkts
            << " rx_filtered=" << s.rx_unsubscribed_filtered_total
            << " dup_pkt=" << dup_pkts
            << " dup_msg=" << dup_msgs
            << " gaps(det=" << gaps << ",healed=" << healed << ",rfs=" << esc << ")"
            << " rfs(ok=" << rfs_ok << ",abort=" << rfs_ab << ",timeout=" << rfs_to << ")"
            << " biz_msgs=" << biz_msgs
            << " instruments=" << s.biz_instruments_registered
            << " trade_dedup=" << s.biz_trade_dedup_dropped_total
            << " persist_drops=" << s.persistence_queue_drops_total
            << " dr_status=" << s.dr_signal_status;
        return oss.str();
    }
};

} // namespace lme::md
