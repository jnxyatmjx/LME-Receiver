#include "helpers/packet_builder.h"

#include "lme/recovery/recovery_coordinator.h"

using namespace lme::md;
using namespace lme::md::test;

namespace {

// Reproduces Developer Guide §6.2.3 table verbatim:
//   - Anchor RefData channel via RFS Refresh Complete (LastSeqNum = 100) -> nextSeqNum = 101
//   - T1: pkt 101 received
//   - T2: pkt 102 received -> nextSeqNum = 103
//   - Synced Heartbeat (SeqNum = 102, MsgCount = 0) -> does NOT advance nextSeqNum, no gap
//   - T3: pkt 103 LOST on both lines
//   - T4: Heartbeat (SeqNum = 103, MsgCount = 0) -> immediately detects tail-loss [103..103] -> GAP_WAIT
//   - After gap_arbitration_wait_ms (50ms) timeout -> emits MarkChannelStale & escalates to RFS!
void testHeartbeatTailLossEscalationAndLineHeal() {
    auto cfg = makeStandardTestConfig();
    MetricsRegistry metrics;
    CapturedEventSink sink;
    RecoveryCoordinator coord(cfg, sink, metrics);

    const LogicalChannelIndex ref_ch = 0; // Core_Futures_RefData (115 / 615)
    uint64_t t_ns = 1000000000ULL;

    // First verify LastSeqNum == 0 SoD case: Heartbeat(SeqNum = 1) when nextSeqNum == 1 must NOT trigger gap!
    coord.processPacket(makeRawPacket(ref_ch, 615, StreamRole::Refresh, FeedLine::LineA,
                                      buildHeartbeatPayload(0, t_ns)), t_ns);
    coord.processPacket(makeRawPacket(ref_ch, 615, StreamRole::Refresh, FeedLine::LineA,
                                      buildXdpPacketPayload(1, t_ns, {buildRefreshCompleteMsg(0)})), t_ns);
    LME_ASSERT(coord.channel(ref_ch).state() == ChannelRuntimeState::Normal);
    LME_ASSERT(coord.channel(ref_ch).nextSeqNum() == 1u);

    // Send SoD Heartbeat with SeqNum = 1 while nextSeqNum == 1 -> no false gap!
    t_ns += 2000000ULL;
    coord.processPacket(makeRawPacket(ref_ch, 115, StreamRole::Realtime, FeedLine::LineA,
                                      buildHeartbeatPayload(1, t_ns)), t_ns);
    LME_ASSERT(coord.channel(ref_ch).state() == ChannelRuntimeState::Normal);
    LME_ASSERT(coord.channel(ref_ch).nextSeqNum() == 1u);
    LME_ASSERT(metrics.channels[ref_ch].gaps_detected.load() == 0);

    // Now simulate Developer Guide §6.2.3 starting at seq 101 (via single-channel RFS with LastSeqNum = 100)
    (void)coord.channel(ref_ch); // Trigger resync to anchor at 100
    coord.requestChannelResync(ref_ch);
    t_ns += 1000000ULL;
    coord.onTimerTick(t_ns);
    coord.processPacket(makeRawPacket(ref_ch, 615, StreamRole::Refresh, FeedLine::LineA,
                                      buildHeartbeatPayload(10, t_ns)), t_ns);
    coord.processPacket(makeRawPacket(ref_ch, 615, StreamRole::Refresh, FeedLine::LineA,
                                      buildXdpPacketPayload(11, t_ns, {buildRefreshCompleteMsg(100)})), t_ns);
    LME_ASSERT(coord.channel(ref_ch).state() == ChannelRuntimeState::Normal);
    LME_ASSERT(coord.channel(ref_ch).nextSeqNum() == 101u);

    // T1 & T2: receive 101 and 102
    t_ns += 1000000ULL;
    coord.processPacket(makeRawPacket(ref_ch, 115, StreamRole::Realtime, FeedLine::LineA,
                        buildXdpPacketPayload(101, t_ns, {buildPriceLimitsMsg(1, 100, 50)})), t_ns);
    t_ns += 1000000ULL;
    coord.processPacket(makeRawPacket(ref_ch, 115, StreamRole::Realtime, FeedLine::LineA,
                        buildXdpPacketPayload(102, t_ns, {buildPriceLimitsMsg(2, 100, 50)})), t_ns);
    LME_ASSERT(coord.channel(ref_ch).nextSeqNum() == 103u);

    // Normal idle Heartbeat with SeqNum == 102 (== nextSeqNum - 1) and stale Line B Heartbeat (SeqNum == 101)
    t_ns += 2000000ULL;
    coord.processPacket(makeRawPacket(ref_ch, 115, StreamRole::Realtime, FeedLine::LineA,
                                      buildHeartbeatPayload(102, t_ns)), t_ns);
    t_ns += 100000ULL;
    coord.processPacket(makeRawPacket(ref_ch, 115, StreamRole::Realtime, FeedLine::LineB,
                                      buildHeartbeatPayload(101, t_ns)), t_ns);
    LME_ASSERT(coord.channel(ref_ch).nextSeqNum() == 103u);
    LME_ASSERT(coord.channel(ref_ch).state() == ChannelRuntimeState::Normal);

    // Case A: Heartbeat(SeqNum = 103) detects tail-loss [103..103], then Line B delivers 103 within 50ms!
    t_ns += 2000000ULL;
    coord.processPacket(makeRawPacket(ref_ch, 115, StreamRole::Realtime, FeedLine::LineA,
                                      buildHeartbeatPayload(103, t_ns)), t_ns);
    LME_ASSERT(coord.channel(ref_ch).state() == ChannelRuntimeState::GapWait);
    LME_ASSERT(metrics.channels[ref_ch].gaps_detected.load() == 1);

    // Line B delivers delayed 103 10ms later -> heals to Normal!
    t_ns += 10000000ULL;
    coord.processPacket(makeRawPacket(ref_ch, 115, StreamRole::Realtime, FeedLine::LineB,
                        buildXdpPacketPayload(103, t_ns, {buildPriceLimitsMsg(3, 100, 50)})), t_ns);
    LME_ASSERT(coord.channel(ref_ch).state() == ChannelRuntimeState::Normal);
    LME_ASSERT(coord.channel(ref_ch).nextSeqNum() == 104u);
    LME_ASSERT(metrics.channels[ref_ch].gaps_healed_by_line.load() == 1);

    // Case B: Packet 104 lost on BOTH lines; Heartbeat(SeqNum = 104) detects tail-loss, 50ms elapses -> RFS!
    sink.clear();
    t_ns += 2000000ULL;
    coord.processPacket(makeRawPacket(ref_ch, 115, StreamRole::Realtime, FeedLine::LineA,
                                      buildHeartbeatPayload(104, t_ns)), t_ns);
    LME_ASSERT(coord.channel(ref_ch).state() == ChannelRuntimeState::GapWait);
    LME_ASSERT(metrics.channels[ref_ch].gaps_detected.load() == 2);

    t_ns += 55000000ULL; // +55 ms (> 50 ms gap_arbitration_wait_ms)
    coord.onTimerTick(t_ns);
    LME_ASSERT(coord.channel(ref_ch).state() == ChannelRuntimeState::Refreshing);
    LME_ASSERT(metrics.channels[ref_ch].gaps_escalated_rfs.load() == 1);
    LME_ASSERT(sink.countLifecycle(LifecycleAction::MarkChannelStale) == 1);
}

} // namespace

int main() {
    testHeartbeatTailLossEscalationAndLineHeal();
    return 0;
}
