#include "helpers/packet_builder.h"

#include "lme/business/business_engine.h"
#include "lme/recovery/recovery_coordinator.h"

using namespace lme::md;
using namespace lme::md::test;

namespace {

// Tests all 3 RFS cycle-start boundary cases (Developer Guide 6.3.2.2.3), mid-round packet loss
// abort + next-round recovery, LastSeqNum cutover (drop <= K, deliver > K, LastSeqNum == 0),
// rfs_cycle_timeout_ms, and 614 TradeReplay one-round collection.
void testThreeRfsBoundaryCasesAndMidRoundLossAndCutover() {
    auto cfg = makeStandardTestConfig();
    MetricsRegistry metrics;
    AsyncLogger logger;
    BusinessEngine biz(cfg, metrics, &logger);
    RecoveryCoordinator coord(cfg, biz, metrics, &logger);

    const LogicalChannelIndex ref_ch = 0; // Core_Futures_RefData (115/615)
    const LogicalChannelIndex g_ch   = 1; // Growth_Futures_RefData (135/635)
    const LogicalChannelIndex l1_ch  = 2; // Core_FuturesL1_TopBook (111/611)
    const LogicalChannelIndex l2_ch  = 3; // Core_FuturesL2_AggBook (112/612)
    const LogicalChannelIndex tr_ch  = 4; // Core_Futures_TradeReplay (614)
    uint64_t t_ns = 1000000000ULL;

    // ------------------------------------------------------------------------
    // Case 1 (First packet is Heartbeat) on Core_Futures_RefData (615) + Cutover:
    // Buffer realtime 115 seqs 49, 50 (<= LastSeqNum=50 -> dropped) and 51, 52 (> 50 -> delivered!)
    // ------------------------------------------------------------------------
    for (uint32_t s = 49; s <= 52; ++s) {
        coord.processPacket(makeRawPacket(ref_ch, 115, StreamRole::Realtime, FeedLine::LineA,
                            buildXdpPacketPayload(s, t_ns, {buildOutrightDefMsg(1000 + s, "CADF")})), t_ns);
    }

    // 615 Heartbeat(SeqNum=10) -> snapshot msg(seq=11, inst=1050) -> 203(seq=12, LastSeqNum=50)
    coord.processPacket(makeRawPacket(ref_ch, 615, StreamRole::Refresh, FeedLine::LineA,
                                      buildHeartbeatPayload(10, t_ns)), t_ns);
    coord.processPacket(makeRawPacket(ref_ch, 615, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(11, t_ns, {buildOutrightDefMsg(1050, "CADF")})), t_ns);
    coord.processPacket(makeRawPacket(ref_ch, 615, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(12, t_ns, {buildRefreshCompleteMsg(50)})), t_ns);

    LME_ASSERT(coord.channel(ref_ch).state() == ChannelRuntimeState::Normal);
    LME_ASSERT(coord.channel(ref_ch).nextSeqNum() == 53u);
    LME_ASSERT(biz.refData().findInstrument(1049) == nullptr); // seq 49 <= 50 dropped!
    LME_ASSERT(biz.refData().findInstrument(1050) != nullptr); // from RFS snapshot!
    LME_ASSERT(biz.refData().findInstrument(1051) != nullptr); // seq 51 > 50 delivered!
    LME_ASSERT(biz.refData().findInstrument(1052) != nullptr); // seq 52 > 50 delivered!

    // ------------------------------------------------------------------------
    // Case 2 (First packet is Refresh Complete 203) + LastSeqNum == 0 on Growth_Futures_RefData (635):
    // First 203(seq=20) ignored, idle Heartbeat(seq=20) ignored, next round [21, 22=203(LastSeqNum=0)]!
    // ------------------------------------------------------------------------
    coord.processPacket(makeRawPacket(g_ch, 635, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(20, t_ns, {buildRefreshCompleteMsg(0)})), t_ns);
    LME_ASSERT(coord.channel(g_ch).state() == ChannelRuntimeState::Refreshing);

    coord.processPacket(makeRawPacket(g_ch, 635, StreamRole::Refresh, FeedLine::LineA,
                                      buildHeartbeatPayload(20, t_ns)), t_ns);
    coord.processPacket(makeRawPacket(g_ch, 635, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(21, t_ns, {buildOutrightDefMsg(2001, "FECF", "FE")})), t_ns);
    coord.processPacket(makeRawPacket(g_ch, 635, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(22, t_ns, {buildRefreshCompleteMsg(0)})), t_ns);
    LME_ASSERT(coord.channel(g_ch).state() == ChannelRuntimeState::Normal);
    LME_ASSERT(coord.channel(g_ch).nextSeqNum() == 1u); // LastSeqNum == 0 -> nextSeqNum = 1!
    LME_ASSERT(biz.refData().findInstrument(2001) != nullptr);

    // ------------------------------------------------------------------------
    // Case 3 (Entry mid-snapshot) + Mid-round RFS packet loss on Round 1 + Back-to-back Round 2 on L2 (612):
    // ------------------------------------------------------------------------
    // Mid-snapshot packets (seq 30, 31) discarded until first 203(seq=32)!
    coord.processPacket(makeRawPacket(l2_ch, 612, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(30, t_ns, {
                            buildAggregateOrderBookMsg(1050, {{10, 9000000000LL, 1, 10, 0, 0, 'B', 1, 0}})
                        })), t_ns);
    LME_ASSERT(biz.findL2Book(1050) == nullptr); // Mid-cycle discarded!

    // First 203(seq=32) anchors Round 1 at seq=33 (with NO Heartbeat before Round 1!)
    coord.processPacket(makeRawPacket(l2_ch, 612, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(32, t_ns, {buildRefreshCompleteMsg(80)})), t_ns);

    // Round 1: seq=33 arrives, seq=34 is LOST on both lines, seq=35 & seq=36(203) arrive!
    coord.processPacket(makeRawPacket(l2_ch, 612, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(33, t_ns, {
                            buildAggregateOrderBookMsg(1050, {{15, 9100000000LL, 1, 15, 0, 0, 'B', 1, 0}})
                        })), t_ns);
    // Drop seq=34! Inject seq=35 & seq=36(203)
    coord.processPacket(makeRawPacket(l2_ch, 612, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(35, t_ns, {
                            buildAggregateOrderBookMsg(1051, {{20, 9200000000LL, 1, 20, 0, 0, 'B', 1, 0}}),
                            buildRefreshCompleteMsg(85)
                        })), t_ns);
    t_ns += 20000000ULL; // +20ms (> 10ms rfs_reorder_wait_ms)
    coord.onTimerTick(t_ns);

    // Verify Round 1 was cleanly aborted without leaking partial snapshot to BusinessEngine!
    LME_ASSERT(metrics.channels[l2_ch].rfs_aborted_gap.load() == 1);
    LME_ASSERT(biz.findL2Book(1050) == nullptr);
    LME_ASSERT(coord.channel(l2_ch).state() == ChannelRuntimeState::Refreshing);

    // Spool realtime L2 seq 90 (<=90) and seq 91 (>90)
    coord.processPacket(makeRawPacket(l2_ch, 112, StreamRole::Realtime, FeedLine::LineA,
                        buildXdpPacketPayload(90, t_ns, {
                            buildAggregateOrderBookMsg(1050, {{999, 8000000000LL, 1, 999, 0, 0, 'B', 1, 0}})
                        })), t_ns);
    coord.processPacket(makeRawPacket(l2_ch, 112, StreamRole::Realtime, FeedLine::LineA,
                        buildXdpPacketPayload(91, t_ns, {
                            buildAggregateOrderBookMsg(1050, {{30, 9350000000LL, 1, 30, 0, 0, 'B', 1, 0}})
                        })), t_ns);

    // Round 2 starts right at seq=37 (anchored by Round 1's 203 at seq=36!):
    coord.processPacket(makeRawPacket(l2_ch, 612, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(37, t_ns, {
                            buildAggregateOrderBookMsg(1050, {{25, 9300000000LL, 1, 25, 0, 0, 'B', 1, 0}}),
                            buildRefreshCompleteMsg(90)
                        })), t_ns);

    LME_ASSERT(coord.channel(l2_ch).state() == ChannelRuntimeState::Normal);
    LME_ASSERT(metrics.channels[l2_ch].rfs_succeeded.load() == 1);
    // Snapshot built 9300@L1, then realtime seq=91 inserted 9350@L1 pushing 9300->L2!
    const L2Book* bk = biz.findL2Book(1050);
    LME_ASSERT(bk != nullptr && !bk->is_stale && bk->bid_depth == 2);
    LME_ASSERT(bk->bids[0].price == 9350000000LL && bk->bids[1].price == 9300000000LL);

    // ------------------------------------------------------------------------
    // rfs_cycle_timeout_ms test on L1 (611) + TradeReplay (614) one-round IDLE_SYNCED:
    // Advance 105s in 15s steps while keeping RefData (115) heartbeats alive so upstream blackout
    // (30s all-channel silence) is not triggered while L1 (611) RFS times out (> 100s)!
    // ------------------------------------------------------------------------
    for (int step = 0; step < 7; ++step) {
        t_ns += 15000000000ULL; // +15s
        coord.processPacket(makeRawPacket(ref_ch, 115, StreamRole::Realtime, FeedLine::LineA,
                                          buildHeartbeatPayload(52, t_ns)), t_ns);
        coord.onTimerTick(t_ns);
    }
    LME_ASSERT(metrics.channels[l1_ch].rfs_timeout.load() >= 1);

    // Complete TradeReplay (614) one round: delivers trade MatchID=5555, then enters IDLE_SYNCED (Normal)
    coord.processPacket(makeRawPacket(tr_ch, 614, StreamRole::Refresh, FeedLine::LineA,
                                      buildHeartbeatPayload(1, t_ns)), t_ns);
    coord.processPacket(makeRawPacket(tr_ch, 614, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(2, t_ns, {
                            buildMarketDataTradeMsg(1050, 5555, 9350000000LL, 5),
                            buildRefreshCompleteMsg(0)
                        })), t_ns);
    LME_ASSERT(coord.channel(tr_ch).state() == ChannelRuntimeState::Normal);
    LME_ASSERT(biz.tradeDedup().uniqueTradeCount() == 1);

    // Subsequent 614 rounds while IDLE_SYNCED are ignored by soft gate!
    coord.processPacket(makeRawPacket(tr_ch, 614, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(4, t_ns, {
                            buildMarketDataTradeMsg(1050, 5556, 9360000000LL, 5),
                            buildRefreshCompleteMsg(0)
                        })), t_ns);
    LME_ASSERT(biz.tradeDedup().uniqueTradeCount() == 1); // Ignored while IDLE_SYNCED!
}

} // namespace

int main() {
    testThreeRfsBoundaryCasesAndMidRoundLossAndCutover();
    return 0;
}
