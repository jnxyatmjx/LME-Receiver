#include "helpers/packet_builder.h"

#include "lme/business/business_engine.h"
#include "lme/recovery/recovery_coordinator.h"

using namespace lme::md;
using namespace lme::md::test;

namespace {

void testL1OverwriteAndClear() {
    L1TopBookBuilder l1;

    auto m1 = buildTopOfBookMsg(1001, 9500000000LL, 120, 2, 100, 1, 20,
                                9505000000LL, 80, 1, 80, 0, 0, 1111ULL);
    LME_ASSERT(l1.onBookMessage(kMsgTypeTopOfBook, MessageSource::Realtime,
                                m1.data(), static_cast<uint16_t>(m1.size())));
    const L1Quote* q = l1.findQuote(1001);
    LME_ASSERT(q != nullptr && !q->is_stale);
    LME_ASSERT(q->hasBid() && q->bid_price == 9500000000LL && q->aggregate_bid_volume == 120);
    LME_ASSERT(q->hasAsk() && q->ask_price == 9505000000LL && q->aggregate_ask_volume == 80);

    // Overwrite with zero Carry bid and Null ask (ask side empty)
    auto m2 = buildTopOfBookMsg(1001, 0LL, 50, 1, 50, 0, 0,
                                kNullInt64, 0, 0, 0, 0, 0, 2222ULL);
    LME_ASSERT(l1.onBookMessage(kMsgTypeTopOfBook, MessageSource::Realtime,
                                m2.data(), static_cast<uint16_t>(m2.size())));
    LME_ASSERT(q->hasBid() && q->bid_price == 0LL && q->aggregate_bid_volume == 50);
    LME_ASSERT(!q->hasAsk() && isNullPrice(q->ask_price) && q->aggregate_ask_volume == 0);

    // 327 Order Book Clear sets both BidPrice and AskPrice to Null and zeroes all counts/volumes
    auto clr = buildOrderBookClearMsg(1001, 3333ULL);
    LME_ASSERT(l1.onBookMessage(kMsgTypeOrderBookClear, MessageSource::Realtime,
                                clr.data(), static_cast<uint16_t>(clr.size())));
    LME_ASSERT(!q->hasBid() && !q->hasAsk());
    LME_ASSERT(q->aggregate_bid_volume == 0 && q->aggregate_ask_volume == 0);
}

// Verifies DESIGN Section 10 Asymmetry when Refresh channels (611 vs 612) are disabled:
// - Degraded L1 (without 611): marks Stale on gap timeout, skips gap, and heals on next 321 overwrite.
// - Degraded L2 (without 612): marks Stale + P0 Alert on gap timeout, and MUST NEVER skip the gap!
void testL1VsL2NoRefreshAsymmetry() {
    auto cfg = makeStandardTestConfig();
    cfg.recovery_policy.startup_mode = "start_of_day";
    // Disable 611 (L1 Refresh) and 612 (L2 Refresh) in config
    for (auto& ep : cfg.endpoints) {
        if (ep.ch_id == 611 || ep.ch_id == 612) {
            ep.enabled = false;
        }
    }
    resolveAndValidateConfig(cfg);

    MetricsRegistry metrics;
    AsyncLogger logger;
    BusinessEngine biz(cfg, metrics, &logger);
    RecoveryCoordinator coord(cfg, biz, metrics, &logger);

    const LogicalChannelIndex l1_ch = 2; // Core_FuturesL1_TopBook
    const LogicalChannelIndex l2_ch = 3; // Core_FuturesL2_AggBook
    uint64_t now_ns = 1000000000ULL;

    // 1. Seed seq=1 on both L1 (111) and L2 (112)
    auto tob1 = buildTopOfBookMsg(2001, 9000000000LL, 10, 1, 10, 0, 0, 9010000000LL, 10, 1, 10, 0, 0);
    coord.processPacket(makeRawPacket(l1_ch, 111, StreamRole::Realtime, FeedLine::LineA,
                                      buildXdpPacketPayload(1, now_ns, {tob1})), now_ns);

    auto aob1 = buildAggregateOrderBookMsg(2001, {{10, 9000000000LL, 1, 10, 0, 0, 'B', 1, 0}});
    coord.processPacket(makeRawPacket(l2_ch, 112, StreamRole::Realtime, FeedLine::LineA,
                                      buildXdpPacketPayload(1, now_ns, {aob1})), now_ns);
    LME_ASSERT(biz.findL1Quote(2001)->bid_price == 9000000000LL);
    LME_ASSERT(biz.findL2Book(2001)->bid_depth == 1 && !biz.findL2Book(2001)->is_stale);

    // 2. Drop seq=2 on BOTH channels, inject seq=3 on both channels
    auto tob3 = buildTopOfBookMsg(2001, 9100000000LL, 25, 1, 25, 0, 0, 9110000000LL, 25, 1, 25, 0, 0);
    coord.processPacket(makeRawPacket(l1_ch, 111, StreamRole::Realtime, FeedLine::LineA,
                                      buildXdpPacketPayload(3, now_ns, {tob3})), now_ns);

    auto aob3 = buildAggregateOrderBookMsg(2001, {{25, 9100000000LL, 1, 25, 0, 0, 'B', 1, 0}});
    coord.processPacket(makeRawPacket(l2_ch, 112, StreamRole::Realtime, FeedLine::LineA,
                                      buildXdpPacketPayload(3, now_ns, {aob3})), now_ns);

    // Advance clock past gap_arbitration_wait_ms (50 ms -> +60 ms)
    now_ns += 60000000ULL;
    coord.onTimerTick(now_ns);

    // L1 without 611 skipped gap [2..2] after MarkChannelStale and healed 2001 with seq=3!
    const L1Quote* q = biz.findL1Quote(2001);
    LME_ASSERT(q != nullptr && !q->is_stale);
    LME_ASSERT(q->bid_price == 9100000000LL && q->aggregate_bid_volume == 25);
    LME_ASSERT(coord.channel(l1_ch).state() == ChannelRuntimeState::Normal);

    // L2 without 612 MUST stay Stale and MUST NOT apply seq=3 or seq=4!
    const L2Book* bk = biz.findL2Book(2001);
    LME_ASSERT(bk != nullptr && bk->is_stale);
    LME_ASSERT(bk->bids[0].price == 9000000000LL); // seq=3 delta was NEVER applied!

    auto aob4 = buildAggregateOrderBookMsg(2001, {{99, 9200000000LL, 1, 99, 0, 0, 'B', 1, 0}});
    coord.processPacket(makeRawPacket(l2_ch, 112, StreamRole::Realtime, FeedLine::LineA,
                                      buildXdpPacketPayload(4, now_ns, {aob4})), now_ns);
    LME_ASSERT(bk->is_stale && bk->bids[0].price == 9000000000LL);
}

} // namespace

int main() {
    testL1OverwriteAndClear();
    testL1VsL2NoRefreshAsymmetry();
    return 0;
}
