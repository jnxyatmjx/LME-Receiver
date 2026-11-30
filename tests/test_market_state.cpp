#include "helpers/packet_builder.h"

#include "lme/business/business_engine.h"

using namespace lme::md;
using namespace lme::md::test;

namespace {

void test312Overrides311AndSnapshotOrderAndPauseVsHalt() {
    auto cfg = makeStandardTestConfig();
    MetricsRegistry metrics;
    BusinessEngine biz(cfg, metrics);

    const LogicalChannelIndex ref_ch = 0; // Core_Futures_RefData
    const LogicalChannelIndex l2_ch  = 3; // Core_FuturesL2_AggBook

    // Register two instruments under ContractCode "CADF": TOM (id=101) and 3M (id=102),
    // plus one instrument under Growth RefData "FECF" (id=201 on channel 1).
    biz.processEvent(makeSequencedMsgEvent(ref_ch, 115, MessageSource::Realtime, 1,
                     buildOutrightDefMsg(101, "CADF", "CA", "TOM", 'R')));
    biz.processEvent(makeSequencedMsgEvent(ref_ch, 115, MessageSource::Realtime, 2,
                     buildOutrightDefMsg(102, "CADF", "CA", "3M", 'R')));
    biz.processEvent(makeSequencedMsgEvent(1, 135, MessageSource::Realtime, 1,
                     buildOutrightDefMsg(201, "FECF", "FE", "M1", 'S')));

    // 1. Contract 311 sets CADF to Open (2) at T=1000
    biz.processEvent(makeSequencedMsgEvent(l2_ch, 112, MessageSource::Realtime, 1,
                     buildMarketStateContractMsg("CADF", 2, ' ', 1000ULL)));
    LME_ASSERT(biz.marketState().findInstrumentState(101)->trading_state == 2);
    LME_ASSERT(biz.marketState().findInstrumentState(102)->trading_state == 2);

    // 2. Instrument 312 for TOM (101) with SAME TimeOfEvent (T=1000) sets Post-Trade (3) (Spec 4.2.3)!
    biz.processEvent(makeSequencedMsgEvent(l2_ch, 112, MessageSource::Realtime, 2,
                     buildMarketStateInstrumentMsg(101, 3, ' ', 1000ULL)));
    LME_ASSERT(biz.marketState().findInstrumentState(101)->trading_state == 3);
    LME_ASSERT(biz.marketState().findInstrumentState(101)->has_instrument_override_312);

    // 3. Subsequent Contract 311 for CADF at T=5000 (e.g. Pre-Open=1 or Close=4) MUST be ignored for 101
    //    for the rest of the day, while 102 updates normally!
    biz.processEvent(makeSequencedMsgEvent(l2_ch, 112, MessageSource::Realtime, 3,
                     buildMarketStateContractMsg("CADF", 4, ' ', 5000ULL)));
    LME_ASSERT(biz.marketState().findInstrumentState(101)->trading_state == 3); // 312 preserved!
    LME_ASSERT(biz.marketState().findInstrumentState(102)->trading_state == 4); // 311 applied!

    // 4. RFS Snapshot order test (Spec 6.4.1 & 6.4.3.1: 312 arrives BEFORE 311 in RFS snapshot):
    //    First trigger single-channel ResetChannelState(RefreshSnapshot) on l2_ch; verify Growth state (ch 1)
    //    is untouched while l2_ch's 312 override is cleared!
    biz.processEvent(makeSequencedMsgEvent(1, 135, MessageSource::Realtime, 2,
                     buildMarketStateInstrumentMsg(201, 2, ' ', 2000ULL)));
    LME_ASSERT(biz.marketState().findInstrumentState(201)->has_instrument_override_312);

    SequencedEvent single_reset{};
    single_reset.is_lifecycle_event = true;
    single_reset.lifecycle_action = LifecycleAction::ResetChannelState;
    single_reset.msg_source = MessageSource::RefreshSnapshot;
    single_reset.logical_channel_idx = l2_ch;
    single_reset.msg_type = kMsgTypeRefreshComplete;
    biz.processEvent(single_reset);

    LME_ASSERT(biz.marketState().findInstrumentState(101) == nullptr);
    LME_ASSERT(biz.marketState().findInstrumentState(201) != nullptr &&
               biz.marketState().findInstrumentState(201)->has_instrument_override_312);

    // Now feed RFS snapshot: 312 (101 -> Post-Trade=3) FIRST, then 311 (CADF -> Open=2)!
    biz.processEvent(makeSequencedMsgEvent(l2_ch, 612, MessageSource::RefreshSnapshot, 10,
                     buildMarketStateInstrumentMsg(101, 3, ' ', 6000ULL)));
    biz.processEvent(makeSequencedMsgEvent(l2_ch, 612, MessageSource::RefreshSnapshot, 11,
                     buildMarketStateContractMsg("CADF", 2, ' ', 6000ULL)));
    LME_ASSERT(biz.marketState().findInstrumentState(101)->trading_state == 3);
    LME_ASSERT(biz.marketState().findInstrumentState(102)->trading_state == 2);

    // 5. Pause ('P') MUST NOT clear order book; Technical Halt (6) clears order book!
    biz.processEvent(makeSequencedMsgEvent(l2_ch, 112, MessageSource::Realtime, 12,
                     buildAggregateOrderBookMsg(102, {{50, 9500000000LL, 1, 50, 0, 0, 'B', 1, 0}})));
    LME_ASSERT(biz.findL2Book(102)->bid_depth == 1);

    biz.processEvent(makeSequencedMsgEvent(l2_ch, 112, MessageSource::Realtime, 13,
                     buildMarketStateInstrumentMsg(102, 2, 'P', 7000ULL)));
    LME_ASSERT(biz.findL2Book(102)->bid_depth == 1); // Active book preserved on Pause!

    biz.processEvent(makeSequencedMsgEvent(l2_ch, 112, MessageSource::Realtime, 14,
                     buildMarketStateInstrumentMsg(102, 6, 'H', 8000ULL)));
    LME_ASSERT(biz.findL2Book(102)->bid_depth == 0); // Cleared on Technical Halt!

    // 6. 320 Indicative Opening Price mutual exclusion & Open clear + 351 EOD stats before Post-Trade
    biz.processEvent(makeSequencedMsgEvent(l2_ch, 112, MessageSource::Realtime, 15,
                     buildIndicativeOpeningPriceMsg(102, 9450000000LL, 30, kNullInt64)));
    LME_ASSERT(biz.findIndicativeOpen(102)->active && biz.findIndicativeOpen(102)->iop == 9450000000LL);
    LME_ASSERT(isNullPrice(biz.findIndicativeOpen(102)->iomp));

    // Clear 320 on transition to Open (both Null + volume 0)
    biz.processEvent(makeSequencedMsgEvent(l2_ch, 112, MessageSource::Realtime, 16,
                     buildIndicativeOpeningPriceMsg(102, kNullInt64, 0, kNullInt64)));
    LME_ASSERT(!biz.findIndicativeOpen(102)->active);

    // 351 arrives while 201 is still in Open (2) -> recorded directly without filtering!
    biz.processEvent(makeSequencedMsgEvent(ref_ch, 115, MessageSource::Realtime, 3,
                     buildTradeStatsEodMsg(201, 500000000LL, 520000000LL, 490000000LL, 515000000LL)));
    LME_ASSERT(biz.findEodStats(201) != nullptr && biz.findEodStats(201)->closing_price == 515000000LL);

    // 7. Full-market Sequence Reset (100) clears ALL channels' market states and 312 overrides!
    SequencedEvent full_reset{};
    full_reset.is_lifecycle_event = true;
    full_reset.lifecycle_action = LifecycleAction::ResetChannelState;
    full_reset.msg_source = MessageSource::Realtime;
    full_reset.msg_type = kMsgTypeSequenceReset;
    biz.processEvent(full_reset);

    LME_ASSERT(biz.marketState().findInstrumentState(101) == nullptr);
    LME_ASSERT(biz.marketState().findInstrumentState(201) == nullptr);
}

} // namespace

int main() {
    test312Overrides311AndSnapshotOrderAndPauseVsHalt();
    return 0;
}
