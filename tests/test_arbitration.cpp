#include "helpers/packet_builder.h"

#include "lme/recovery/recovery_coordinator.h"

#include <vector>

using namespace lme::md;
using namespace lme::md::test;

namespace {

// Tests heterogeneous packet framing (Line A: 2 msgs/pkt, Line B: 3 msgs/pkt) with out-of-order
// arrival, single-line component failover & recovery, and corrupt XDP packet rejection (DESIGN 6.1 & 12.1).
void testHeterogeneousFramingAndComponentFailover() {
    auto cfg = makeStandardTestConfig();
    cfg.recovery_policy.startup_mode = "start_of_day";

    MetricsRegistry metrics;
    CapturedEventSink sink;
    RecoveryCoordinator coord(cfg, sink, metrics);

    const LogicalChannelIndex ref_ch = 0; // Core_Futures_RefData (115)
    constexpr uint32_t kTotalMsgs = 30;

    std::vector<std::vector<uint8_t>> msgs;
    msgs.reserve(kTotalMsgs);
    for (uint32_t s = 1; s <= kTotalMsgs; ++s) {
        msgs.push_back(buildPriceLimitsMsg(1000 + s, static_cast<int64_t>(s) * kPriceScale, 0));
    }

    // Build Line A packets (2 messages per packet: [1,2], [3,4], ..., [29,30])
    std::vector<RawPacketEvent> pkts_a;
    for (uint32_t i = 0; i < kTotalMsgs; i += 2) {
        pkts_a.push_back(makeRawPacket(ref_ch, 115, StreamRole::Realtime, FeedLine::LineA,
                         buildXdpPacketPayload(i + 1, 1000000ULL + i, {msgs[i], msgs[i + 1]})));
    }

    // Build Line B packets (3 messages per packet: [1,2,3], [4,5,6], ..., [28,29,30])
    std::vector<RawPacketEvent> pkts_b;
    for (uint32_t i = 0; i < kTotalMsgs; i += 3) {
        pkts_b.push_back(makeRawPacket(ref_ch, 115, StreamRole::Realtime, FeedLine::LineB,
                         buildXdpPacketPayload(i + 1, 1000000ULL + i, {msgs[i], msgs[i + 1], msgs[i + 2]})));
    }

    uint64_t t_ns = 1000000000ULL;

    // Inject corrupt XDP packet on Line A first -> rejected, corrupt counter incremented
    std::vector<uint8_t> corrupt = {0x14, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00,
                                    0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0x00, 0x2C, 0x01}; // msg_size 255 > pkt_size 20
    coord.processPacket(makeRawPacket(ref_ch, 115, StreamRole::Realtime, FeedLine::LineA, corrupt), t_ns);
    LME_ASSERT(metrics.channels[ref_ch].corrupt_xdp_packets.load() == 1);

    // Interleave A and B with reordering and simulated Line A mid-stream component outage (drop A pkts 4..8):
    // B[0]=[1,2,3], A[0]=[1,2](full dup), A[1]=[3,4](partial overlap: 3 dup, 4 new!),
    // A[2]=[5,6], B[2]=[7,8,9], B[1]=[4,5,6](full dup),
    // B[4]=[13,14,15](out-of-order ahead of B[3]!), B[3]=[10,11,12](heals gap!),
    // Line A offline for [10..20], B[5]=[16,17,18], B[6]=[19,20,21],
    // Line A recovers at current seq without replaying: A[10]=[21,22] (21 dup, 22 new!),
    // A[11]=[23,24], B[8]=[25,26,27], A[14]=[29,30](out-of-order), B[9]=[28,29,30](heals 28, skips 29,30)!
    coord.processPacket(pkts_b[0], t_ns += 100000ULL);
    coord.processPacket(pkts_a[0], t_ns += 100000ULL);
    coord.processPacket(pkts_a[1], t_ns += 100000ULL);
    coord.processPacket(pkts_a[2], t_ns += 100000ULL);
    coord.processPacket(pkts_b[2], t_ns += 100000ULL);
    coord.processPacket(pkts_b[1], t_ns += 100000ULL);
    coord.processPacket(pkts_b[4], t_ns += 100000ULL); // [13,14,15] arrives before [10,11,12]
    coord.processPacket(pkts_b[3], t_ns += 100000ULL); // [10,11,12] heals gap seamlessly
    coord.processPacket(pkts_b[5], t_ns += 100000ULL);
    coord.processPacket(pkts_b[6], t_ns += 100000ULL);
    coord.processPacket(pkts_a[10], t_ns += 100000ULL); // Line A resumes at [21,22]
    coord.processPacket(pkts_a[11], t_ns += 100000ULL);
    coord.processPacket(pkts_b[8], t_ns += 100000ULL);
    coord.processPacket(pkts_a[14], t_ns += 100000ULL); // [29,30] arrives before 28
    coord.processPacket(pkts_b[9], t_ns += 100000ULL);  // [28,29,30] fills 28, skips dup 29,30

    // Verify strictly monotonic 1..30 delivery, zero duplicates, zero MarkChannelStale!
    LME_ASSERT(sink.countLifecycle(LifecycleAction::MarkChannelStale) == 0);
    std::vector<uint32_t> delivered_seqs;
    for (const auto& ev : sink.events) {
        if (!ev.is_lifecycle_event) {
            delivered_seqs.push_back(ev.msg_seq_num);
            PriceLimitsMsg pl{};
            LME_ASSERT(decodePriceLimits(ev.msg_bytes, ev.msg_size, pl));
            LME_ASSERT(pl.tradable_instrument_id == 1000 + ev.msg_seq_num);
        }
    }
    LME_ASSERT(delivered_seqs.size() == kTotalMsgs);
    for (uint32_t i = 0; i < kTotalMsgs; ++i) {
        LME_ASSERT(delivered_seqs[i] == i + 1u);
    }

    const auto snap = metrics.snapshot(cfg.endpoints.size(), cfg.logical_channels.size());
    LME_ASSERT(snap.channels[ref_ch].dup_packets_skipped >= 2);
    LME_ASSERT(snap.channels[ref_ch].dup_msgs_skipped >= 2);
    LME_ASSERT(snap.channels[ref_ch].line_a_first_arrival > 0);
    LME_ASSERT(snap.channels[ref_ch].line_b_first_arrival > 0);
    LME_ASSERT(snap.channels[ref_ch].line_a_first_arrival +
               snap.channels[ref_ch].line_b_first_arrival == kTotalMsgs);
    LME_ASSERT(snap.channels[ref_ch].gaps_healed_by_line == 2);
    LME_ASSERT(coord.channel(ref_ch).state() == ChannelRuntimeState::Normal);
}

} // namespace

int main() {
    testHeterogeneousFramingAndComponentFailover();
    return 0;
}
