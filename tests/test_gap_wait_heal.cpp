#include "helpers/packet_builder.h"

#include "lme/recovery/null_retransmission_client.h"
#include "lme/recovery/recovery_coordinator.h"

using namespace lme::md;
using namespace lme::md::test;

namespace {

void testMultiGapWaitHealTimeoutAndLargeGapEscalation() {
    NullRetransmissionClient null_rts;
    LME_ASSERT(!null_rts.isAvailable());
    LME_ASSERT(!null_rts.requestRetransmit(115, 1, 5));

    auto cfg = makeStandardTestConfig();
    cfg.recovery_policy.startup_mode = "start_of_day";

    MetricsRegistry metrics;
    CapturedEventSink sink;
    RecoveryCoordinator coord(cfg, sink, metrics, nullptr, &null_rts);

    const LogicalChannelIndex ref_ch = 0; // 115 / 615
    const LogicalChannelIndex l2_ch  = 3; // 112 / 612 (already unlocked because ref_ch ready in start_of_day)
    uint64_t t_ns = 1000000000ULL;

    // 1. Deliver seq 1 on L2 (112)
    auto mkMsg = [](uint32_t id) {
        return buildOrderBookClearMsg(5000 + id);
    };
    coord.processPacket(makeRawPacket(l2_ch, 112, StreamRole::Realtime, FeedLine::LineA,
                                      buildXdpPacketPayload(1, t_ns, {mkMsg(1)})), t_ns);
    LME_ASSERT(coord.channel(l2_ch).nextSeqNum() == 2u);

    // 2. Inject TWO non-contiguous holes in GAP_WAIT:
    //    - Missing [2, 3]; arrive [4, 5] at t = +5ms
    //    - Missing [6];    arrive [7, 8] at t = +25ms
    t_ns += 5000000ULL;
    coord.processPacket(makeRawPacket(l2_ch, 112, StreamRole::Realtime, FeedLine::LineA,
                                      buildXdpPacketPayload(4, t_ns, {mkMsg(4), mkMsg(5)})), t_ns);
    t_ns += 20000000ULL;
    coord.processPacket(makeRawPacket(l2_ch, 112, StreamRole::Realtime, FeedLine::LineA,
                                      buildXdpPacketPayload(7, t_ns, {mkMsg(7), mkMsg(8)})), t_ns);

    LME_ASSERT(coord.channel(l2_ch).state() == ChannelRuntimeState::GapWait);
    // Strictly ZERO messages > 1 may leak past the missing hole [2, 3]!
    LME_ASSERT(sink.countMessages() == 1);

    // 3. Redundant Line B fills [2, 3] at t = +35ms (30ms after first hole -> < 50ms):
    //    Must drain 2, 3, 4, 5 ONLY, stop at missing [6], and STAY in GAP_WAIT!
    t_ns += 10000000ULL;
    coord.processPacket(makeRawPacket(l2_ch, 112, StreamRole::Realtime, FeedLine::LineB,
                                      buildXdpPacketPayload(2, t_ns, {mkMsg(2), mkMsg(3)})), t_ns);
    LME_ASSERT(coord.channel(l2_ch).nextSeqNum() == 6u);
    LME_ASSERT(coord.channel(l2_ch).state() == ChannelRuntimeState::GapWait);
    LME_ASSERT(sink.countMessages() == 5); // 1..5 delivered in strict sequence; 7,8 still held!

    // 4. Redundant Line B fills [6] 15ms later -> drains 6, 7, 8 and returns transparently to NORMAL!
    t_ns += 15000000ULL;
    coord.processPacket(makeRawPacket(l2_ch, 112, StreamRole::Realtime, FeedLine::LineB,
                                      buildXdpPacketPayload(6, t_ns, {mkMsg(6)})), t_ns);
    LME_ASSERT(coord.channel(l2_ch).nextSeqNum() == 9u);
    LME_ASSERT(coord.channel(l2_ch).state() == ChannelRuntimeState::Normal);
    LME_ASSERT(sink.countMessages() == 8);
    LME_ASSERT(sink.countLifecycle(LifecycleAction::MarkChannelStale) == 0);
    LME_ASSERT(metrics.channels[l2_ch].gaps_healed_by_line.load() == 2);

    // 5. Large gap (> max_small_gap_msgs = 128) on RefData (115):
    //    Inject seq = 200 when nextSeqNum == 1 -> gap_len = 199 > 128 -> straight to RFS without waiting!
    sink.clear();
    coord.processPacket(makeRawPacket(ref_ch, 115, StreamRole::Realtime, FeedLine::LineA,
                                      buildXdpPacketPayload(200, t_ns, {mkMsg(200)})), t_ns);
    LME_ASSERT(coord.channel(ref_ch).state() == ChannelRuntimeState::Refreshing);
    LME_ASSERT(metrics.channels[ref_ch].gaps_escalated_rfs.load() == 1);
    LME_ASSERT(sink.countLifecycle(LifecycleAction::MarkChannelStale) == 1);

    // 6. Small gap on L2 (missing seq 9, arrive seq 10) that NEVER heals within 50ms -> escalates to RFS
    //    AND wakes TradeReplay (614) for one-round trade collection!
    // First make sure TradeReplay (ch 4) is in IDLE_SYNCED (Normal)
    const LogicalChannelIndex tr_ch = 4;
    coord.processPacket(makeRawPacket(tr_ch, 614, StreamRole::Refresh, FeedLine::LineA,
                                      buildHeartbeatPayload(0, t_ns)), t_ns);
    coord.processPacket(makeRawPacket(tr_ch, 614, StreamRole::Refresh, FeedLine::LineA,
                                      buildXdpPacketPayload(1, t_ns, {buildRefreshCompleteMsg(0)})), t_ns);
    LME_ASSERT(coord.channel(tr_ch).state() == ChannelRuntimeState::Normal);

    coord.processPacket(makeRawPacket(l2_ch, 112, StreamRole::Realtime, FeedLine::LineA,
                                      buildXdpPacketPayload(10, t_ns, {mkMsg(10)})), t_ns);
    LME_ASSERT(coord.channel(l2_ch).state() == ChannelRuntimeState::GapWait);

    t_ns += 55000000ULL;
    coord.onTimerTick(t_ns);
    LME_ASSERT(coord.channel(l2_ch).state() == ChannelRuntimeState::Refreshing);
    LME_ASSERT(coord.channel(tr_ch).state() == ChannelRuntimeState::Refreshing); // Woken by L2 RFS!
}

} // namespace

int main() {
    testMultiGapWaitHealTimeoutAndLargeGapEscalation();
    return 0;
}
