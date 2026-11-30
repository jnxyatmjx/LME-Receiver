#include "helpers/packet_builder.h"

#include "lme/business/business_engine.h"
#include "lme/recovery/recovery_coordinator.h"

using namespace lme::md;
using namespace lme::md::test;

namespace {

void syncRefAndL2Helper(RecoveryCoordinator& coord,
                        uint64_t& t_ns,
                        uint64_t ref_inst_id,
                        uint64_t g_inst_id,
                        int64_t l2_bid_px) {
    // Sync Core RefData (0)
    coord.processPacket(makeRawPacket(0, 615, StreamRole::Refresh, FeedLine::LineA,
                                      buildHeartbeatPayload(0, t_ns)), t_ns);
    coord.processPacket(makeRawPacket(0, 615, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(1, t_ns, {
                            buildOutrightDefMsg(ref_inst_id, "CADF"),
                            buildRefreshCompleteMsg(10)
                        })), t_ns);

    // Sync Growth RefData (1)
    coord.processPacket(makeRawPacket(1, 635, StreamRole::Refresh, FeedLine::LineA,
                                      buildHeartbeatPayload(0, t_ns)), t_ns);
    coord.processPacket(makeRawPacket(1, 635, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(1, t_ns, {
                            buildOutrightDefMsg(g_inst_id, "FECF", "FE"),
                            buildRefreshCompleteMsg(5)
                        })), t_ns);

    // Sync L1 (2) and L2 (3)
    coord.processPacket(makeRawPacket(2, 611, StreamRole::Refresh, FeedLine::LineA,
                                      buildHeartbeatPayload(0, t_ns)), t_ns);
    coord.processPacket(makeRawPacket(2, 611, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(1, t_ns, {
                            buildTopOfBookMsg(ref_inst_id, l2_bid_px, 10, 1, 10, 0, 0,
                                              l2_bid_px + kPriceScale, 10, 1, 10, 0, 0),
                            buildRefreshCompleteMsg(10)
                        })), t_ns);

    coord.processPacket(makeRawPacket(3, 612, StreamRole::Refresh, FeedLine::LineA,
                                      buildHeartbeatPayload(0, t_ns)), t_ns);
    coord.processPacket(makeRawPacket(3, 612, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(1, t_ns, {
                            buildMarketStateInstrumentMsg(ref_inst_id, 3, ' ', t_ns),
                            buildAggregateOrderBookMsg(ref_inst_id, {{10, l2_bid_px, 1, 10, 0, 0, 'B', 1, 0}}),
                            buildRefreshCompleteMsg(10)
                        })), t_ns);
}

void testRealtimeFullMarketResetDedupMergeAndRefreshStreamIsolation() {
    auto cfg = makeStandardTestConfig();
    MetricsRegistry metrics;
    BusinessEngine biz(cfg, metrics);
    RecoveryCoordinator coord(cfg, biz, metrics);

    uint64_t t_ns = 1000000000ULL;

    // 1. Populate initial market: RefData (1001, 2001), 312 override on 1001, L1 & L2 books!
    syncRefAndL2Helper(coord, t_ns, 1001, 2001, 9000 * kPriceScale);
    LME_ASSERT(biz.refData().definedInstrumentCount() == 2);
    LME_ASSERT(biz.marketState().findInstrumentState(1001)->has_instrument_override_312);
    LME_ASSERT(biz.findL1Quote(1001) != nullptr);
    LME_ASSERT(biz.findL2Book(1001) != nullptr);

    // 2. Verify ordinary SINGLE-CHANNEL gap on L2 (112) stays SINGLE-CHANNEL RFS (does NOT clear RefData or L1!):
    t_ns += 1000000ULL;
    coord.processPacket(makeRawPacket(3, 112, StreamRole::Realtime, FeedLine::LineA,
                        buildXdpPacketPayload(300, t_ns, {buildOrderBookClearMsg(1001)})), t_ns);
    LME_ASSERT(coord.channel(3).state() == ChannelRuntimeState::Refreshing);
    LME_ASSERT(coord.channel(0).state() == ChannelRuntimeState::Normal);
    LME_ASSERT(coord.channel(2).state() == ChannelRuntimeState::Normal);
    LME_ASSERT(biz.refData().definedInstrumentCount() == 2);
    LME_ASSERT(biz.findL1Quote(1001) != nullptr);

    // 3. Verify Sequence Reset (100) on a REFRESH stream (612) ONLY clears 612's rfs_snapshot_buffer,
    //    NEVER triggering a market reset!
    coord.processPacket(makeRawPacket(3, 612, StreamRole::Refresh, FeedLine::LineA,
                                      buildHeartbeatPayload(10, t_ns)), t_ns);
    coord.processPacket(makeRawPacket(3, 612, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(11, t_ns, {
                            buildAggregateOrderBookMsg(1001, {{99, 8888 * kPriceScale, 1, 99, 0, 0, 'B', 1, 0}})
                        })), t_ns);
    const uint64_t full_resets_before = biz.fullMarketResetsCount();
    // Inject 100 on Refresh 612 (both Line A and duplicate Line B)
    const uint64_t rfs100_send_ns = t_ns + 500ULL;
    coord.processPacket(makeRawPacket(3, 612, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(1, rfs100_send_ns, {buildSequenceResetMsg(1)})), t_ns);
    coord.processPacket(makeRawPacket(3, 612, StreamRole::Refresh, FeedLine::LineB,
                        buildXdpPacketPayload(1, rfs100_send_ns, {buildSequenceResetMsg(1)})), t_ns);

    LME_ASSERT(biz.fullMarketResetsCount() == full_resets_before); // NO market reset!
    LME_ASSERT(biz.refData().definedInstrumentCount() == 2);       // RefData untouched!
    LME_ASSERT(biz.findL1Quote(1001) != nullptr);                  // L1 untouched!

    // Finish 612 post-100 round starting at seq=1: verifies old buffered 8888 was wiped and 9100 commits!
    coord.processPacket(makeRawPacket(3, 612, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(1, t_ns, {
                            buildAggregateOrderBookMsg(1001, {{12, 9100 * kPriceScale, 1, 12, 0, 0, 'B', 1, 0}}),
                            buildRefreshCompleteMsg(300)
                        })), t_ns);
    LME_ASSERT(coord.channel(3).state() == ChannelRuntimeState::Normal);
    LME_ASSERT(biz.findL2Book(1001)->bids[0].price == 9100 * kPriceScale);

    // 4. Now inject Sequence Reset (100) on REALTIME stream 112 (Line A):
    //    MUST trigger FULL-MARKET reset clearing ALL instruments (RefData, 312 overrides, L1, L2)
    //    and putting all channels into two-phase RFS!
    t_ns += 10000000ULL;
    const uint64_t rt100_send_ns = 777777777ULL;
    coord.processPacket(makeRawPacket(3, 112, StreamRole::Realtime, FeedLine::LineA,
                        buildXdpPacketPayload(1, rt100_send_ns, {buildSequenceResetMsg(1)})), t_ns);

    LME_ASSERT(biz.fullMarketResetsCount() == full_resets_before + 1);
    LME_ASSERT(biz.refData().definedInstrumentCount() == 0);
    LME_ASSERT(biz.marketState().findInstrumentState(1001) == nullptr);
    LME_ASSERT(biz.findL1Quote(1001) == nullptr);
    LME_ASSERT(biz.findL2Book(1001) == nullptr);
    LME_ASSERT(coord.channel(0).state() == ChannelRuntimeState::Refreshing); // RefData Phase 1
    LME_ASSERT(coord.channel(1).state() == ChannelRuntimeState::Refreshing);
    LME_ASSERT(coord.channel(2).state() == ChannelRuntimeState::WaitRefDep); // Held by RefData gate!
    LME_ASSERT(coord.channel(3).state() == ChannelRuntimeState::WaitRefDep);
    LME_ASSERT(coord.channel(4).state() == ChannelRuntimeState::WaitRefDep);

    // Buffer new-session realtime packet seq=11 on 112, then inject Line B duplicate 100 (same pkt_seq & send_time):
    // Line B duplicate 100 MUST be suppressed without wiping spooled seq=11!
    coord.processPacket(makeRawPacket(3, 112, StreamRole::Realtime, FeedLine::LineA,
                        buildXdpPacketPayload(11, t_ns, {
                            buildAggregateOrderBookMsg(3001, {{40, 9600 * kPriceScale, 1, 40, 0, 0, 'B', 1, 0}})
                        })), t_ns);
    LME_ASSERT(coord.channel(3).spool().count() == 1);

    t_ns += 2000000ULL; // +2ms within 5s dedup window
    coord.processPacket(makeRawPacket(3, 112, StreamRole::Realtime, FeedLine::LineB,
                        buildXdpPacketPayload(1, rt100_send_ns, {buildSequenceResetMsg(1)})), t_ns);
    LME_ASSERT(biz.fullMarketResetsCount() == full_resets_before + 1);
    LME_ASSERT(coord.channel(3).spool().count() == 1); // Spooled seq=11 preserved!

    // 5. Staggered concurrent 100s arriving on 115, 135, and 111 within the same reset window:
    //    MUST merge idempotently into the active reset epoch without emitting extra full-market resets!
    t_ns += 5000000ULL;
    coord.processPacket(makeRawPacket(0, 115, StreamRole::Realtime, FeedLine::LineA,
                        buildXdpPacketPayload(1, rt100_send_ns + 100, {buildSequenceResetMsg(1)})), t_ns);
    coord.processPacket(makeRawPacket(1, 135, StreamRole::Realtime, FeedLine::LineA,
                        buildXdpPacketPayload(1, rt100_send_ns + 200, {buildSequenceResetMsg(1)})), t_ns);
    coord.processPacket(makeRawPacket(2, 111, StreamRole::Realtime, FeedLine::LineA,
                        buildXdpPacketPayload(1, rt100_send_ns + 300, {buildSequenceResetMsg(1)})), t_ns);
    LME_ASSERT(biz.fullMarketResetsCount() == full_resets_before + 1); // Idempotently merged!

    // Complete two-phase RFS rebuild for the new session (new instrument 3001)
    syncRefAndL2Helper(coord, t_ns, 3001, 4001, 9500 * kPriceScale);
    LME_ASSERT(coord.channel(0).state() == ChannelRuntimeState::Normal);
    LME_ASSERT(coord.channel(3).state() == ChannelRuntimeState::Normal);
    LME_ASSERT(biz.refData().findInstrument(3001) != nullptr);
    // Spooled seq=11 (> LastSeqNum=10) inserted 9600@L1 above snapshot 9500!
    LME_ASSERT(biz.findL2Book(3001)->bids[0].price == 9600 * kPriceScale);

    // 6. Second Start-of-Day (DESIGN 6.4 item 1): 112 receives a SECOND 100 with a NEW send_time ->
    //    starts a brand-new reset epoch!
    t_ns += 1000000ULL;
    coord.processPacket(makeRawPacket(3, 112, StreamRole::Realtime, FeedLine::LineA,
                        buildXdpPacketPayload(1, rt100_send_ns + 999999ULL, {buildSequenceResetMsg(1)})), t_ns);
    LME_ASSERT(biz.fullMarketResetsCount() == full_resets_before + 2);
    LME_ASSERT(biz.refData().definedInstrumentCount() == 0);
}

} // namespace

int main() {
    testRealtimeFullMarketResetDedupMergeAndRefreshStreamIsolation();
    return 0;
}
