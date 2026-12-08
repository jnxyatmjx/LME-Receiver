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

void testL3ChannelStateOwnershipIsolationAnd311MemoryOnly() {
    auto cfg = makeStandardTestConfig(29600);
    // Append Core_FuturesL3_OrderbyOrder (113/613) with book_level = L3
    cfg.logical_channels.push_back(
        {"Core_FuturesL3_OrderbyOrder", ChannelCategory::MarketData, BookLevel::L3, "C3", "Core_Futures_RefData"});
    EndpointConfig ep_rt{};
    ep_rt.channel_name = "Core_FuturesL3_OrderbyOrder";
    ep_rt.ch_id = 113;
    ep_rt.multicast_ip = "127.0.0.1";
    ep_rt.port = 29650;
    ep_rt.stream_role = StreamRole::Realtime;
    ep_rt.line = FeedLine::LineA;
    ep_rt.enabled = true;
    cfg.endpoints.push_back(ep_rt);

    EndpointConfig ep_rf = ep_rt;
    ep_rf.ch_id = 613;
    ep_rf.port = 29651;
    ep_rf.stream_role = StreamRole::Refresh;
    cfg.endpoints.push_back(ep_rf);
    resolveAndValidateConfig(cfg);

    const LogicalChannelIndex ref_ch = 0; // Core_Futures_RefData (115)
    const LogicalChannelIndex l2_ch  = 3; // Core_FuturesL2_AggBook (112)
    const LogicalChannelIndex l3_ch  = 6; // Core_FuturesL3_OrderbyOrder (113/613)

    size_t inst_state_cb_count = 0;
    LogicalChannelIndex last_inst_state_ch = kInvalidChannelIndex;
    size_t iop_cb_count = 0;
    LogicalChannelIndex last_iop_ch = kInvalidChannelIndex;
    size_t l3_book_clear_cb_count = 0;

    BusinessCallbacks cb{};
    cb.on_instrument_state = [&](LogicalChannelIndex ch, const InstrumentMarketState&) {
        ++inst_state_cb_count;
        last_inst_state_ch = ch;
    };
    cb.on_indicative_open = [&](LogicalChannelIndex ch, const IndicativeOpeningState&) {
        ++iop_cb_count;
        last_iop_ch = ch;
    };
    cb.on_order_book_clear = [&](LogicalChannelIndex, MessageSource, const OrderBookClearMsg&) {
        ++l3_book_clear_cb_count;
    };

    MetricsRegistry metrics;
    BusinessEngine biz(cfg, metrics, nullptr, cb);

    biz.processEvent(makeSequencedMsgEvent(ref_ch, 115, MessageSource::Realtime, 1,
                     buildOutrightDefMsg(101, "CADF", "CA", "3M", 'R')));

    // 1. 311 on L2 and L3 is strictly memory-only (NEVER invokes on_instrument_state callback!)
    biz.processEvent(makeSequencedMsgEvent(l2_ch, 112, MessageSource::Realtime, 1,
                     buildMarketStateContractMsg("CADF", 2, ' ', 1000ULL)));
    biz.processEvent(makeSequencedMsgEvent(l3_ch, 113, MessageSource::Realtime, 1,
                     buildMarketStateContractMsg("CADF", 2, ' ', 1000ULL)));
    LME_ASSERT(inst_state_cb_count == 0);

    // 2. L2 establishes 312 override & 320 IOP ownership, plus active L2 book
    biz.processEvent(makeSequencedMsgEvent(l2_ch, 112, MessageSource::Realtime, 2,
                     buildMarketStateInstrumentMsg(101, 3, 'P', 2000ULL)));
    biz.processEvent(makeSequencedMsgEvent(l2_ch, 112, MessageSource::Realtime, 3,
                     buildIndicativeOpeningPriceMsg(101, 9500000000LL, 20, kNullInt64, 2000ULL)));
    biz.processEvent(makeSequencedMsgEvent(l2_ch, 112, MessageSource::Realtime, 4,
                     buildAggregateOrderBookMsg(101, {{50, 9500000000LL, 1, 50, 0, 0, 'B', 1, 0}}, 2000ULL)));
    LME_ASSERT(inst_state_cb_count == 1 && last_inst_state_ch == l2_ch);
    LME_ASSERT(iop_cb_count == 1 && last_iop_ch == l2_ch);
    LME_ASSERT(biz.findL2Book(101)->bid_depth == 1);

    // 3. L3 (113) subsequently receives 312, 320, and 327:
    //    - Persistence callbacks MUST fire with ch == l3_ch
    //    - L3 327 MUST NOT clear L2's order book!
    biz.processEvent(makeSequencedMsgEvent(l3_ch, 113, MessageSource::Realtime, 2,
                     buildMarketStateInstrumentMsg(101, 3, 'P', 2001ULL)));
    biz.processEvent(makeSequencedMsgEvent(l3_ch, 113, MessageSource::Realtime, 3,
                     buildIndicativeOpeningPriceMsg(101, 9500000000LL, 20, kNullInt64, 2001ULL)));
    biz.processEvent(makeSequencedMsgEvent(l3_ch, 113, MessageSource::Realtime, 4,
                     buildOrderBookClearMsg(101, 2002ULL)));
    LME_ASSERT(inst_state_cb_count == 2 && last_inst_state_ch == l3_ch);
    LME_ASSERT(iop_cb_count == 2 && last_iop_ch == l3_ch);
    LME_ASSERT(l3_book_clear_cb_count == 1);
    LME_ASSERT(biz.findL2Book(101)->bid_depth == 1); // L2 book untouched by L3 327!

    // 4. Single-channel RFS ResetChannelState on L3 MUST NOT wipe L2's 312 override or IOP state!
    SequencedEvent l3_reset{};
    l3_reset.is_lifecycle_event = true;
    l3_reset.lifecycle_action = LifecycleAction::ResetChannelState;
    l3_reset.msg_source = MessageSource::RefreshSnapshot;
    l3_reset.logical_channel_idx = l3_ch;
    l3_reset.msg_type = kMsgTypeRefreshComplete;
    biz.processEvent(l3_reset);

    LME_ASSERT(biz.marketState().findInstrumentState(101) != nullptr);
    LME_ASSERT(biz.marketState().findInstrumentState(101)->has_instrument_override_312);
    LME_ASSERT(biz.marketState().findInstrumentState(101)->source_channel_idx == l2_ch);
    LME_ASSERT(biz.findIndicativeOpen(101) != nullptr && biz.findIndicativeOpen(101)->active);

    // 5. 327 on L2 clears L2 book and MUST NOT fire L3 on_order_book_clear callback!
    biz.processEvent(makeSequencedMsgEvent(l2_ch, 112, MessageSource::Realtime, 5,
                     buildOrderBookClearMsg(101, 3000ULL)));
    LME_ASSERT(biz.findL2Book(101)->bid_depth == 0);
    LME_ASSERT(l3_book_clear_cb_count == 1);
}

} // namespace

int main() {
    test312Overrides311AndSnapshotOrderAndPauseVsHalt();
    testL3ChannelStateOwnershipIsolationAnd311MemoryOnly();
    return 0;
}
