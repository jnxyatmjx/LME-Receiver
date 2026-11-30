#include "helpers/packet_builder.h"

#include "lme/business/business_engine.h"
#include "lme/business/l2_book.h"

using namespace lme::md;
using namespace lme::md::test;

namespace {

constexpr int64_t px(int64_t whole) {
    return whole * kPriceScale;
}

// Encodes and verifies ALL 6 official examples (Examples 1-6) from Interface Spec v4.13 §7.4–§7.9!
void testOfficialSpecExamples1To6() {
    L2AggBookBuilder builder(5); // Spec Ch. 7 uses 5-level depth for concise table illustration

    // Seed the starting position from Interface Spec §7.2 (TradableInstrumentID = 1234):
    // Bids: L1=9730/700(3 exp 500 + 1 imp 200), L2=9720/350(1 exp), L3=9710/150(1 exp), L4=9700/250(1 exp)
    // Asks: L1=9760/500(3 exp 300 + 2 imp 200), L2=9770/300(2 exp), L3=9780/100(1 exp), L4=9790/150(1 exp)
    std::vector<AggBookEntry> init_entries = {
        {700, px(9730), 3, 500, 1, 200, 'B', 1, 0},
        {350, px(9720), 1, 350, 0,   0, 'B', 2, 0},
        {150, px(9710), 1, 150, 0,   0, 'B', 3, 0},
        {250, px(9700), 1, 250, 0,   0, 'B', 4, 0},
        {500, px(9760), 3, 300, 2, 200, 'S', 1, 0},
        {300, px(9770), 2, 300, 0,   0, 'S', 2, 0},
        {100, px(9780), 1, 100, 0,   0, 'S', 3, 0},
        {150, px(9790), 1, 150, 0,   0, 'S', 4, 0},
    };
    auto raw_init = buildAggregateOrderBookMsg(1234, init_entries);
    LME_ASSERT(builder.onBookMessage(kMsgTypeAggregateOrderBook, MessageSource::RefreshSnapshot,
                                     raw_init.data(), static_cast<uint16_t>(raw_init.size())));

    const L2Book* bk = builder.findBook(1234);
    LME_ASSERT(bk != nullptr);
    LME_ASSERT(bk->bid_depth == 4 && bk->ask_depth == 4);

    // §7.4 Example 1 – Quantity reduction and explicit addition:
    // Ask L2 (9770) reduced to 200 (UpdateAction=1), Ask L5 (9850/300) added (UpdateAction=0).
    auto ex1 = buildAggregateOrderBookMsg(1234, {
        {200, px(9770), 2, 200, 0, 0, 'S', 2, 1},
        {300, px(9850), 1, 300, 0, 0, 'S', 5, 0},
    });
    LME_ASSERT(ex1.size() == 109);
    LME_ASSERT(builder.onBookMessage(kMsgTypeAggregateOrderBook, MessageSource::Realtime,
                                     ex1.data(), static_cast<uint16_t>(ex1.size())));
    LME_ASSERT(bk->ask_depth == 5);
    LME_ASSERT(bk->asks[1].price == px(9770) && bk->asks[1].aggregate_volume == 200);
    LME_ASSERT(bk->asks[4].price == px(9850) && bk->asks[4].aggregate_volume == 300);

    // §7.5 Example 2 – Implicit level adjustments:
    // Bid L1 (9740/50) inserted; existing bids shift down to L2..L5 (9730 implied+explicit preserved at L2!).
    auto ex2 = buildAggregateOrderBookMsg(1234, {
        {50, px(9740), 1, 50, 0, 0, 'B', 1, 0},
    });
    LME_ASSERT(ex2.size() == 66);
    LME_ASSERT(builder.onBookMessage(kMsgTypeAggregateOrderBook, MessageSource::Realtime,
                                     ex2.data(), static_cast<uint16_t>(ex2.size())));
    LME_ASSERT(bk->bid_depth == 5);
    LME_ASSERT(bk->bids[0].price == px(9740) && bk->bids[0].aggregate_volume == 50);
    LME_ASSERT(bk->bids[1].price == px(9730) && bk->bids[1].aggregate_volume == 700 &&
               bk->bids[1].number_of_implied_orders == 1 && bk->bids[1].number_of_explicit_orders == 3);
    LME_ASSERT(bk->bids[2].price == px(9720) && bk->bids[2].aggregate_volume == 350);
    LME_ASSERT(bk->bids[3].price == px(9710) && bk->bids[3].aggregate_volume == 150);
    LME_ASSERT(bk->bids[4].price == px(9700) && bk->bids[4].aggregate_volume == 250);

    // §7.6 Example 3 – Implicit deletions:
    // Bid L1 (9750/250) inserted -> 9700/250 implicitly evicted from L5; 9710 is now at L5 and changed to 110!
    auto ex3 = buildAggregateOrderBookMsg(1234, {
        {250, px(9750), 1, 250, 0, 0, 'B', 1, 0},
        {110, px(9710), 1, 110, 0, 0, 'B', 5, 1},
    });
    LME_ASSERT(ex3.size() == 109);
    LME_ASSERT(builder.onBookMessage(kMsgTypeAggregateOrderBook, MessageSource::Realtime,
                                     ex3.data(), static_cast<uint16_t>(ex3.size())));
    LME_ASSERT(bk->bid_depth == 5);
    LME_ASSERT(bk->bids[0].price == px(9750) && bk->bids[0].aggregate_volume == 250);
    LME_ASSERT(bk->bids[1].price == px(9740) && bk->bids[1].aggregate_volume == 50);
    LME_ASSERT(bk->bids[2].price == px(9730) && bk->bids[2].aggregate_volume == 700);
    LME_ASSERT(bk->bids[3].price == px(9720) && bk->bids[3].aggregate_volume == 350);
    LME_ASSERT(bk->bids[4].price == px(9710) && bk->bids[4].aggregate_volume == 110);

    // §7.7 Example 4 – Explicit additions after Delete:
    // Bid L1 (9750) deleted -> L2..L5 shift up to L1..L4, and server reveals 9700/250 at L5 (New) in same msg!
    auto ex4 = buildAggregateOrderBookMsg(1234, {
        {250, px(9750), 1, 250, 0, 0, 'B', 1, 2},
        {250, px(9700), 1, 250, 0, 0, 'B', 5, 0},
    });
    LME_ASSERT(ex4.size() == 109);
    LME_ASSERT(builder.onBookMessage(kMsgTypeAggregateOrderBook, MessageSource::Realtime,
                                     ex4.data(), static_cast<uint16_t>(ex4.size())));
    LME_ASSERT(bk->bid_depth == 5);
    LME_ASSERT(bk->bids[0].price == px(9740) && bk->bids[0].aggregate_volume == 50);
    LME_ASSERT(bk->bids[3].price == px(9710) && bk->bids[3].aggregate_volume == 110);
    LME_ASSERT(bk->bids[4].price == px(9700) && bk->bids[4].aggregate_volume == 250);

    // §7.8 Example 5 – Additional order at an existing price level:
    // Ask L3 (9780) updated to AggVol=300, ExplicitOrders=2 (Change).
    auto ex5 = buildAggregateOrderBookMsg(1234, {
        {300, px(9780), 2, 300, 0, 0, 'S', 3, 1},
    });
    LME_ASSERT(builder.onBookMessage(kMsgTypeAggregateOrderBook, MessageSource::Realtime,
                                     ex5.data(), static_cast<uint16_t>(ex5.size())));
    LME_ASSERT(bk->asks[2].price == px(9780) && bk->asks[2].aggregate_volume == 300 &&
               bk->asks[2].number_of_explicit_orders == 2);

    // §7.9 Example 6 – Existing order quantity amended:
    // Ask L2 (9770) updated to AggVol=150, ExplicitOrders=2, ExplicitQty=150 (Change).
    auto ex6 = buildAggregateOrderBookMsg(1234, {
        {150, px(9770), 2, 150, 0, 0, 'S', 2, 1},
    });
    LME_ASSERT(builder.onBookMessage(kMsgTypeAggregateOrderBook, MessageSource::Realtime,
                                     ex6.data(), static_cast<uint16_t>(ex6.size())));
    LME_ASSERT(bk->asks[1].price == px(9770) && bk->asks[1].aggregate_volume == 150 &&
               bk->asks[1].number_of_explicit_orders == 2);
}

void testFull15LevelsAndInvariantViolationTriggersRfs() {
    auto cfg = makeStandardTestConfig();
    MetricsRegistry metrics;
    LogicalChannelIndex resync_requested_ch = kInvalidChannelIndex;

    BusinessCallbacks cb{};
    cb.request_channel_resync = [&](LogicalChannelIndex ch) {
        resync_requested_ch = ch;
    };
    BusinessEngine engine(cfg, metrics, nullptr, cb);
    const LogicalChannelIndex l2_ch = 3; // Core_FuturesL2_AggBook

    // Populate all 15 bid levels (negative Carry spread prices: -1.0 .. -15.0) and 15 ask levels (0.0 .. 14.0)
    std::vector<AggBookEntry> snap15;
    for (uint8_t lvl = 1; lvl <= 15; ++lvl) {
        snap15.push_back({10u * lvl, -static_cast<int64_t>(lvl) * kPriceScale, 1, 10u * lvl, 0, 0, 'B', lvl, 0});
        snap15.push_back({20u * lvl, static_cast<int64_t>(lvl - 1u) * kPriceScale, 1, 20u * lvl, 0, 0, 'S', lvl, 0});
    }
    auto snap_msg = buildAggregateOrderBookMsg(7777, snap15);
    engine.processEvent(makeSequencedMsgEvent(l2_ch, 612, MessageSource::RefreshSnapshot, 1, snap_msg));

    const L2Book* bk = engine.findL2Book(7777);
    LME_ASSERT(bk != nullptr && !bk->is_stale);
    LME_ASSERT(bk->bid_depth == 15 && bk->ask_depth == 15);
    LME_ASSERT(bk->bids[0].price == -1 * kPriceScale);
    LME_ASSERT(bk->bids[14].price == -15 * kPriceScale);
    LME_ASSERT(bk->asks[0].price == 0LL); // 0.000000 is valid non-Null price!
    LME_ASSERT(bk->asks[14].price == 14 * kPriceScale);

    // Insert new best bid at 0.0 -> shifts 14 levels down and implicitly evicts -15.0 from Level 15!
    auto ins_top = buildAggregateOrderBookMsg(7777, {
        {99, 0LL, 1, 99, 0, 0, 'B', 1, 0},
    });
    engine.processEvent(makeSequencedMsgEvent(l2_ch, 112, MessageSource::Realtime, 2, ins_top));
    LME_ASSERT(bk->bid_depth == 15 && !bk->is_stale);
    LME_ASSERT(bk->bids[0].price == 0LL && bk->bids[14].price == -14 * kPriceScale);

    // 327 Order Book Clear empties both sides
    auto clr = buildOrderBookClearMsg(7777);
    engine.processEvent(makeSequencedMsgEvent(l2_ch, 112, MessageSource::Realtime, 3, clr));
    LME_ASSERT(bk->bid_depth == 0 && bk->ask_depth == 0);

    // Inject an invariant violation: ExplicitQty (50) + ImpliedQty (10) != AggregateVolume (999)
    auto bad_inv = buildAggregateOrderBookMsg(7777, {
        {999, px(9500), 1, 50, 1, 10, 'B', 1, 0},
    });
    engine.processEvent(makeSequencedMsgEvent(l2_ch, 112, MessageSource::Realtime, 4, bad_inv));
    LME_ASSERT(bk->is_stale);
    LME_ASSERT(resync_requested_ch == l2_ch);
    LME_ASSERT(metrics.channels[l2_ch].l2_invariant_violations.load() == 1);
}

} // namespace

int main() {
    testOfficialSpecExamples1To6();
    testFull15LevelsAndInvariantViolationTriggersRfs();
    return 0;
}
