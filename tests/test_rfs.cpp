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
    // Advance 615s in 15s steps while keeping RefData (115) heartbeats alive so upstream blackout
    // (30s all-channel silence) is not triggered while L1 (611) RFS times out (> 600s; 705 refresh
    // round measured 480s on 2026-12-09 must NOT time out)!
    // ------------------------------------------------------------------------
    for (int step = 0; step < 41; ++step) {
        t_ns += 15000000000ULL; // +15s
        coord.processPacket(makeRawPacket(ref_ch, 115, StreamRole::Realtime, FeedLine::LineA,
                                          buildHeartbeatPayload(52, t_ns)), t_ns);
        coord.onTimerTick(t_ns);
        if (step == 31) {
            LME_ASSERT(metrics.channels[l1_ch].rfs_timeout.load() == 0); // 480s < 600s: no timeout
        }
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

// Regression test for IOR_RefData (200/700) ~150s and Ch-ID 705 480s (measured 2026-12-09) RFS rounds
// and anchor-clock reset under rfs_cycle_timeout_ms = 600000 (600s):
// 1. Phase 1 verifies a ~150s IOR_RefData (700) round completes cleanly (< 600s timeout).
// 2. Phase 2 spends 360s in SeekingBoundary (discarding mid-round packets), then anchors a 480s round
//    (> 300s old timeout, < 600s new timeout; total 360s + 480s = 840s > 600s) across all four anchor
//    paths: 203 anchor (IOR_RefData 700), Heartbeat anchor (Growth_RefData 635), Refresh-stream
//    Sequence Reset 100 anchor (L1 611), and restart_from_203 gap-abort re-anchor (L2 612), advancing
//    time in 15s steps with 115 heartbeat keepalives.
// 3. Verifies every round completes cleanly (Normal, snapshot instruments visible)
//    with ZERO RFS timeouts (rfs_timeout == 0).
void testLongRefreshRoundAndAnchorResetNoLivelock() {
    auto cfg = makeStandardTestConfig(29600);
    // Append IOR_RefData (logical channel index 6) with Realtime 200 & Refresh 700
    cfg.logical_channels.push_back(
        {"IOR_RefData", ChannelCategory::RefData, BookLevel::None, "C1,C2,C3,G1,G2,G3", ""});
    uint16_t p = 29700;
    for (FeedLine ln : {FeedLine::LineA, FeedLine::LineB}) {
        EndpointConfig ep_rt{};
        ep_rt.channel_name = "IOR_RefData";
        ep_rt.ch_id = 200;
        ep_rt.multicast_ip = "127.0.0.1";
        ep_rt.port = p++;
        ep_rt.stream_role = StreamRole::Realtime;
        ep_rt.line = ln;
        ep_rt.enabled = true;
        cfg.endpoints.push_back(ep_rt);

        EndpointConfig ep_rf{};
        ep_rf.channel_name = "IOR_RefData";
        ep_rf.ch_id = 700;
        ep_rf.multicast_ip = "127.0.0.1";
        ep_rf.port = p++;
        ep_rf.stream_role = StreamRole::Refresh;
        ep_rf.line = ln;
        ep_rf.enabled = true;
        cfg.endpoints.push_back(ep_rf);
    }
    resolveAndValidateConfig(cfg);

    MetricsRegistry metrics;
    AsyncLogger logger;
    BusinessEngine biz(cfg, metrics, &logger);
    RecoveryCoordinator coord(cfg, biz, metrics, &logger);

    const LogicalChannelIndex ref_ch = 0; // Core_Futures_RefData (115/615)
    const LogicalChannelIndex g_ch   = 1; // Growth_Futures_RefData (135/635)
    const LogicalChannelIndex l1_ch  = 2; // Core_FuturesL1_TopBook (111/611)
    const LogicalChannelIndex l2_ch  = 3; // Core_FuturesL2_AggBook (112/612)
    const LogicalChannelIndex tr_ch  = 4; // Core_Futures_TradeReplay (614)
    const LogicalChannelIndex ior_ch = 6; // IOR_RefData (200/700)
    uint64_t t_ns = 1000000000ULL;

    auto advanceIn15sSteps = [&](int steps) {
        for (int s = 0; s < steps; ++s) {
            t_ns += 15000000000ULL; // +15s
            coord.processPacket(makeRawPacket(ref_ch, 115, StreamRole::Realtime, FeedLine::LineA,
                                              buildHeartbeatPayload(1, t_ns)), t_ns);
            coord.onTimerTick(t_ns);
        }
    };

    // Bring Core_Futures_RefData (115/615) and TradeReplay (614) to Normal at t0 so dependent L1/L2
    // enter Refreshing and 115 can provide 15s keepalive heartbeats throughout the test.
    coord.processPacket(makeRawPacket(ref_ch, 615, StreamRole::Refresh, FeedLine::LineA,
                                      buildHeartbeatPayload(0, t_ns)), t_ns);
    coord.processPacket(makeRawPacket(ref_ch, 615, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(1, t_ns, {
                            buildOutrightDefMsg(8101, "CADF"),
                            buildRefreshCompleteMsg(0)
                        })), t_ns);
    coord.processPacket(makeRawPacket(tr_ch, 614, StreamRole::Refresh, FeedLine::LineA,
                                      buildHeartbeatPayload(0, t_ns)), t_ns);
    coord.processPacket(makeRawPacket(tr_ch, 614, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(1, t_ns, {buildRefreshCompleteMsg(0)})), t_ns);

    // Seed L2 (612) Round 1 in Collecting at t0 so we can exercise restart_from_203 re-anchor later.
    coord.processPacket(makeRawPacket(l2_ch, 612, StreamRole::Refresh, FeedLine::LineA,
                                      buildHeartbeatPayload(1, t_ns)), t_ns);

    // ------------------------------------------------------------------------
    // Phase 1: IOR_RefData (700) ~150s round (< 600s timeout):
    // Anchor at t0 via 203, snapshot messages at t0+60s, closing 203 at t0+150s.
    // ------------------------------------------------------------------------
    coord.processPacket(makeRawPacket(ior_ch, 700, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(50, t_ns, {
                            buildInstrumentDefMsg(33300, "PB MidRound", "PBDF")
                        })), t_ns);
    coord.processPacket(makeRawPacket(ior_ch, 700, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(51, t_ns, {buildRefreshCompleteMsg(0)})), t_ns);

    advanceIn15sSteps(4); // t0 + 60s
    coord.processPacket(makeRawPacket(ior_ch, 700, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(52, t_ns, {
                            buildInstrumentDefMsg(33301, "PB 3M", "PBDF"),
                            buildTradableInstrumentDefMsg(97301, 33301, "IO"),
                            buildOrderStatsIntradayStubMsg(28)
                        })), t_ns);

    advanceIn15sSteps(6); // t0 + 150s
    coord.processPacket(makeRawPacket(ior_ch, 700, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(55, t_ns, {buildRefreshCompleteMsg(0)})), t_ns);

    LME_ASSERT(coord.channel(ior_ch).state() == ChannelRuntimeState::Normal);
    LME_ASSERT(coord.channel(ior_ch).isRefDataReady());
    LME_ASSERT(biz.refData().findInstrumentDef(33300) == nullptr);
    LME_ASSERT(biz.refData().findInstrumentDef(33301) != nullptr);
    LME_ASSERT(biz.refData().findNonElectronicTradableInstrument(97301) != nullptr);
    LME_ASSERT(metrics.channels[ior_ch].rfs_succeeded.load() == 1);
    LME_ASSERT(metrics.channels[ior_ch].rfs_timeout.load() == 0);

    // ------------------------------------------------------------------------
    // Phase 2: Prove 480s round (705 measured 480s on 2026-12-09; > 300s old timeout, < 600s new timeout)
    // and anchor-clock reset across all 4 anchor sites when boundary search (360s) + round (480s) = 840s > 600s!
    // Trigger resync on IOR_RefData at t1=t0+150s; g_ch, l1_ch, l2_ch have been syncing since t0.
    // ------------------------------------------------------------------------
    coord.requestChannelResync(ior_ch);
    coord.onTimerTick(t_ns); // ior_ch starts SeekingBoundary at t1 = t0 + 150s
    LME_ASSERT(coord.channel(ior_ch).state() == ChannelRuntimeState::Refreshing);

    // Advance +210s (t0 + 360s): g_ch, l1_ch, l2_ch have now spent 360s since startSync(t0) (< 600s).
    advanceIn15sSteps(14);

    // Anchor Site 2 (Heartbeat anchor): Growth_Futures_RefData (635) anchors at t0+360s
    coord.processPacket(makeRawPacket(g_ch, 635, StreamRole::Refresh, FeedLine::LineA,
                                      buildHeartbeatPayload(10, t_ns)), t_ns);

    // Anchor Site 3 (Refresh Sequence Reset 100 anchor): L1 (611) anchors via 100(NewSeqNo=5) at t0+360s
    coord.processPacket(makeRawPacket(l1_ch, 611, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(1, t_ns, {buildSequenceResetMsg(5)})), t_ns);

    // Anchor Site 4 (abortCurrentRound restart_from_203=true): L2 (612) drops seq=2, sees seq=3 & 4(203)
    coord.processPacket(makeRawPacket(l2_ch, 612, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(3, t_ns, {
                            buildAggregateOrderBookMsg(8101, {{10, 9100 * kPriceScale, 1, 10, 0, 0, 'B', 1, 0}}),
                            buildRefreshCompleteMsg(0)
                        })), t_ns);
    t_ns += 20000000ULL; // +20ms (> 10ms rfs_reorder_wait_ms) -> aborts Round 1, anchors Round 2 at seq=5
    coord.onTimerTick(t_ns);
    LME_ASSERT(metrics.channels[l2_ch].rfs_aborted_gap.load() == 1);

    // Advance +150s into g_ch/l1_ch/l2_ch rounds (t0+510s = anchor+150s; ior_ch at t1+360s in SeekingBoundary)
    advanceIn15sSteps(10);
    coord.processPacket(makeRawPacket(g_ch, 635, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(11, t_ns, {
                            buildOutrightDefMsg(2201, "FECF", "FE")
                        })), t_ns);
    coord.processPacket(makeRawPacket(l1_ch, 611, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(5, t_ns, {
                            buildTopOfBookMsg(8101, 9500 * kPriceScale, 10, 1, 10, 0, 0,
                                              9505 * kPriceScale, 10, 1, 10, 0, 0, t_ns)
                        })), t_ns);
    coord.processPacket(makeRawPacket(l2_ch, 612, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(5, t_ns, {
                            buildAggregateOrderBookMsg(8101, {{25, 9500 * kPriceScale, 1, 25, 0, 0, 'B', 1, 0}})
                        })), t_ns);

    // Anchor Site 1 (203 anchor after 360s SeekingBoundary): ior_ch anchors at t1+360s (t0+510s)
    coord.processPacket(makeRawPacket(ior_ch, 700, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(100, t_ns, {buildRefreshCompleteMsg(0)})), t_ns);

    // Advance +330s to g_ch/l1_ch/l2_ch anchor+480s (t0+840s > 600s!; ior_ch at anchor+330s, t1+690s > 600s!)
    advanceIn15sSteps(22);
    LME_ASSERT(metrics.channels[g_ch].rfs_timeout.load() == 0);
    LME_ASSERT(metrics.channels[l1_ch].rfs_timeout.load() == 0);
    LME_ASSERT(metrics.channels[l2_ch].rfs_timeout.load() == 0);
    LME_ASSERT(metrics.channels[ior_ch].rfs_timeout.load() == 0);

    // Close g_ch, l1_ch, l2_ch 480s rounds at anchor+480s (t0+840s)
    coord.processPacket(makeRawPacket(g_ch, 635, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(12, t_ns, {buildRefreshCompleteMsg(0)})), t_ns);
    coord.processPacket(makeRawPacket(l1_ch, 611, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(6, t_ns, {buildRefreshCompleteMsg(0)})), t_ns);
    coord.processPacket(makeRawPacket(l2_ch, 612, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(6, t_ns, {buildRefreshCompleteMsg(0)})), t_ns);

    // Feed ior_ch snapshot data at anchor+330s and advance +150s to close its 480s round at t1+840s (> 600s!)
    coord.processPacket(makeRawPacket(ior_ch, 700, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(101, t_ns, {
                            buildInstrumentDefMsg(33302, "PB 6M", "PBDF"),
                            buildTradableInstrumentDefMsg(97302, 33302, "IO")
                        })), t_ns);
    advanceIn15sSteps(10); // t1 + 840s (anchor + 480s; 840s > 600s since resync start!)
    LME_ASSERT(metrics.channels[ior_ch].rfs_timeout.load() == 0);
    coord.processPacket(makeRawPacket(ior_ch, 700, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(103, t_ns, {buildRefreshCompleteMsg(0)})), t_ns);

    // Every channel must reach Normal with its snapshot visible and rfs_timeout == 0
    LME_ASSERT(coord.channel(ior_ch).state() == ChannelRuntimeState::Normal);
    LME_ASSERT(metrics.channels[ior_ch].rfs_succeeded.load() == 2);
    LME_ASSERT(metrics.channels[ior_ch].rfs_timeout.load() == 0);
    LME_ASSERT(biz.refData().findInstrumentDef(33302) != nullptr);
    LME_ASSERT(biz.refData().findNonElectronicTradableInstrument(97302) != nullptr);

    LME_ASSERT(coord.channel(g_ch).state() == ChannelRuntimeState::Normal);
    LME_ASSERT(metrics.channels[g_ch].rfs_succeeded.load() == 1);
    LME_ASSERT(metrics.channels[g_ch].rfs_timeout.load() == 0);
    LME_ASSERT(biz.refData().findInstrument(2201) != nullptr);

    LME_ASSERT(coord.channel(l1_ch).state() == ChannelRuntimeState::Normal);
    LME_ASSERT(metrics.channels[l1_ch].rfs_succeeded.load() == 1);
    LME_ASSERT(metrics.channels[l1_ch].rfs_timeout.load() == 0);
    LME_ASSERT(biz.findL1Quote(8101) != nullptr);

    LME_ASSERT(coord.channel(l2_ch).state() == ChannelRuntimeState::Normal);
    LME_ASSERT(metrics.channels[l2_ch].rfs_succeeded.load() == 1);
    LME_ASSERT(metrics.channels[l2_ch].rfs_timeout.load() == 0);
    LME_ASSERT(biz.findL2Book(8101) != nullptr);
}

} // namespace

int main() {
    testThreeRfsBoundaryCasesAndMidRoundLossAndCutover();
    testLongRefreshRoundAndAnchorResetNoLivelock();
    return 0;
}
