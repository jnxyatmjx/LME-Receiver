#include "helpers/packet_builder.h"

#include "lme/business/decode.h"
#include "lme/business/ref_data_store.h"
#include "lme/business/trade_dedup.h"

#include <algorithm>
#include <cstring>

using namespace lme::md;
using namespace lme::md::test;

namespace {

void testNullSentinelsAndFixedPoint() {
    // Verify two's-complement Null bit patterns per integer type (Interface Spec 3.1.1)
    LME_ASSERT(isNullInt8(static_cast<int8_t>(0x80)));
    LME_ASSERT(isNullInt16(static_cast<int16_t>(0x8000)));
    LME_ASSERT(isNullInt32(static_cast<int32_t>(0x80000000u)));
    LME_ASSERT(isNullInt64(static_cast<int64_t>(0x8000000000000000ULL)));
    LME_ASSERT(isNullUint8(0xFFu));
    LME_ASSERT(isNullUint16(0xFFFFu));
    LME_ASSERT(isNullUint32(0xFFFFFFFFu));
    LME_ASSERT(isNullUint64(0xFFFFFFFFFFFFFFFFULL));

    // CRITICAL: 0 and negative values MUST NEVER be treated as Null!
    LME_ASSERT(!isNullInt8(0));
    LME_ASSERT(!isNullInt8(-1));
    LME_ASSERT(!isNullInt32(0));
    LME_ASSERT(!isNullInt32(-100));
    LME_ASSERT(!isNullInt64(0));
    LME_ASSERT(!isNullPrice(0));
    LME_ASSERT(!isNullPrice(-1));
    LME_ASSERT(!isNullPrice(-500000));      // -0.500000
    LME_ASSERT(!isNullPrice(-9489500000LL)); // -9489.500000
    LME_ASSERT(!isNullUint8(0));
    LME_ASSERT(!isNullUint16(0));
    LME_ASSERT(!isNullUint32(0));
    LME_ASSERT(!isNullUint64(0));

    // 6-decimal PRICE and 3-decimal LegRatio formatting
    LME_ASSERT(formatPrice6(9489500000LL) == "9489.500000");
    LME_ASSERT(formatPrice6(123456789LL) == "123.456789");
    LME_ASSERT(formatPrice6(2LL) == "0.000002");
    LME_ASSERT(formatPrice6(0LL) == "0.000000");
    LME_ASSERT(formatPrice6(-500000LL) == "-0.500000");
    LME_ASSERT(formatPrice6(-12750000LL) == "-12.750000");
    LME_ASSERT(formatPrice6(kNullInt64).empty());
    LME_ASSERT(formatPrice6(kNullInt64, "NULL") == "NULL");

    LME_ASSERT(formatLegRatio3(413ULL) == "0.413");
    LME_ASSERT(formatLegRatio3(1000ULL) == "1.000");
    LME_ASSERT(formatLegRatio3(2500ULL) == "2.500");
    LME_ASSERT(formatLegRatio3(kNullUint64, "NULL") == "NULL");
}

void testAllMessageDecodersAndBounds() {
    // 300 Contract Definition (138B)
    {
        auto raw = buildContractDefMsg("CADF", "CA", "USD", 25, 20260102);
        LME_ASSERT(raw.size() == 138);
        ContractDefMsg m{};
        LME_ASSERT(decodeContractDef(raw.data(), static_cast<uint16_t>(raw.size()), m));
        LME_ASSERT(std::string(m.trading_venue) == "EL");
        LME_ASSERT(std::string(m.contract_code) == "CADF");
        LME_ASSERT(std::string(m.product_code) == "CA");
        LME_ASSERT(std::string(m.trading_currency) == "USD");
        LME_ASSERT(isNullInt8(m.exercise_style));
        LME_ASSERT(m.lot_size == 25);
        LME_ASSERT(m.first_trading_date == 20260102);
        LME_ASSERT(!decodeContractDef(raw.data(), 137, m));
    }

    // 301 Outright Definition (125B) + MergedTradableInstrumentID
    {
        auto raw = buildOutrightDefMsg(458, "CADF", "CA", "M3", 'S', 20260819, 125, kNullUint64);
        LME_ASSERT(raw.size() == 125);
        OutrightDefMsg m{};
        LME_ASSERT(decodeOutrightDef(raw.data(), static_cast<uint16_t>(raw.size()), m));
        LME_ASSERT(m.tradable_instrument_id == 458);
        LME_ASSERT(m.merged_tradable_instrument_id == 125);
        LME_ASSERT(isNullUint64(m.linked_tradable_instrument_id));
        LME_ASSERT(isNullPrice(m.strike_price));
        LME_ASSERT(isNullInt8(m.exercise_style));
        LME_ASSERT(std::string(m.prompt_date_label) == "M3");
        LME_ASSERT(m.prompt_type == 'S');
        LME_ASSERT(!decodeOutrightDef(raw.data(), 120, m));
    }

    // 302 Strategy Definition (87 + 29 * 2 = 145B)
    {
        std::vector<StrategyLegDef> legs(2);
        legs[0] = {1, 'B', 1000ULL, kNullInt64, 1001ULL};
        legs[1] = {2, 'S', 413ULL, 9500000000LL, 1002ULL};
        auto raw = buildStrategyDefMsg(5001, "CADF", 9, legs, 5000);
        LME_ASSERT(raw.size() == 145);
        StrategyDefMsg m{};
        LME_ASSERT(decodeStrategyDef(raw.data(), static_cast<uint16_t>(raw.size()), m));
        LME_ASSERT(m.tradable_instrument_id == 5001);
        LME_ASSERT(m.merged_tradable_instrument_id == 5000);
        LME_ASSERT(m.strategy_type_code == 9);
        LME_ASSERT(m.strategy_leg_count == 2);
        LME_ASSERT(m.legs[0].leg_buy_sell == 'B');
        LME_ASSERT(m.legs[0].leg_ratio == 1000ULL);
        LME_ASSERT(isNullPrice(m.legs[0].leg_delta_hedge_price));
        LME_ASSERT(m.legs[1].leg_buy_sell == 'S');
        LME_ASSERT(m.legs[1].leg_ratio == 413ULL);
        LME_ASSERT(m.legs[1].leg_delta_hedge_price == 9500000000LL);
        LME_ASSERT(m.legs[1].leg_tradable_instrument_id == 1002ULL);

        // Corrupt leg count / size mismatch rejected
        auto bad = raw;
        bad.pop_back();
        LME_ASSERT(!decodeStrategyDef(bad.data(), static_cast<uint16_t>(bad.size()), m));
    }

    // 305 Price Limits (36B)
    {
        auto raw = buildPriceLimitsMsg(125, 11000000000LL, 8000000000LL, 999888777ULL);
        LME_ASSERT(raw.size() == 36);
        PriceLimitsMsg m{};
        LME_ASSERT(decodePriceLimits(raw.data(), static_cast<uint16_t>(raw.size()), m));
        LME_ASSERT(m.tradable_instrument_id == 125);
        LME_ASSERT(m.upper_price_limit == 11000000000LL);
        LME_ASSERT(m.lower_price_limit == 8000000000LL);
        LME_ASSERT(m.transaction_time == 999888777ULL);
    }

    // 311 & 312 + BST cross-midnight UTC timestamp preservation (00:30 BST = 23:30 prev UTC day)
    {
        const uint64_t bst_0030_utc_ns = 1780183800ULL * 1000000000ULL + 123456000ULL;
        auto raw311 = buildMarketStateContractMsg("CADF", 2, ' ', bst_0030_utc_ns);
        LME_ASSERT(raw311.size() == 46);
        MarketStateContractMsg m311{};
        LME_ASSERT(decodeMarketStateContract(raw311.data(), static_cast<uint16_t>(raw311.size()), m311));
        LME_ASSERT(m311.time_of_event == bst_0030_utc_ns);
        LME_ASSERT(m311.trading_state == 2);

        auto raw312 = buildMarketStateInstrumentMsg(125, 3, 'P', bst_0030_utc_ns, 'M');
        LME_ASSERT(raw312.size() == 44);
        MarketStateInstrumentMsg m312{};
        LME_ASSERT(decodeMarketStateInstrument(raw312.data(), static_cast<uint16_t>(raw312.size()), m312));
        LME_ASSERT(m312.time_of_event == bst_0030_utc_ns);
        LME_ASSERT(m312.tradable_instrument_id == 125);
        LME_ASSERT(m312.timetable_control_type == 'M');
        LME_ASSERT(m312.trading_state == 3);
        LME_ASSERT(m312.trading_state_condition == 'P');
    }

    // 320, 321, 322, 327, 329, 341, 351
    {
        auto raw320 = buildIndicativeOpeningPriceMsg(125, 0LL, 15, kNullInt64); // 0 price carry IOP
        LME_ASSERT(raw320.size() == 44);
        IndicativeOpeningPriceMsg m320{};
        LME_ASSERT(decodeIndicativeOpeningPrice(raw320.data(), 44, m320));
        LME_ASSERT(!isNullPrice(m320.indicative_opening_price));
        LME_ASSERT(m320.indicative_opening_price == 0LL);
        LME_ASSERT(isNullPrice(m320.indicative_opening_mid_price));

        auto raw321 = buildTopOfBookMsg(125, -2500000LL, 40, 2, 30, 1, 10, 0LL, 20, 1, 20, 0, 0);
        LME_ASSERT(raw321.size() == 102);
        TopOfBookMsg m321{};
        LME_ASSERT(decodeTopOfBook(raw321.data(), 102, m321));
        LME_ASSERT(m321.bid_price == -2500000LL);
        LME_ASSERT(m321.ask_price == 0LL);

        auto raw327 = buildOrderBookClearMsg(125, 42ULL);
        LME_ASSERT(raw327.size() == 22);
        OrderBookClearMsg m327{};
        LME_ASSERT(decodeOrderBookClear(raw327.data(), 22, m327));
        LME_ASSERT(m327.tradable_instrument_id == 125);

        auto raw351 = buildTradeStatsEodMsg(125, 9400000000LL, 9550000000LL, 9380000000LL, 9510000000LL);
        LME_ASSERT(raw351.size() == 54);
        TradeStatsEodMsg m351{};
        LME_ASSERT(decodeTradeStatsEod(raw351.data(), 54, m351));
        LME_ASSERT(m351.closing_price == 9510000000LL);
    }
}

void testFragmentReassemblerAndTradeDedupAndRefData() {
    // Developer Guide 5.3 Example 2: 350 records across 4 messages (350/100, 250/100, 150/100, 50/50)
    FragmentReassembler<int> reasm;
    std::vector<int> chunk100(100, 7);
    std::vector<int> chunk50(50, 9);

    LME_ASSERT(reasm.pushFragment(350, 100, chunk100.data()) == FragmentReassembler<int>::Status::Accumulating);
    LME_ASSERT(reasm.pushFragment(250, 100, chunk100.data()) == FragmentReassembler<int>::Status::Accumulating);
    LME_ASSERT(reasm.pushFragment(150, 100, chunk100.data()) == FragmentReassembler<int>::Status::Accumulating);
    LME_ASSERT(reasm.pushFragment(50, 50, chunk50.data()) == FragmentReassembler<int>::Status::Complete);
    LME_ASSERT(reasm.completedRecords().size() == 350);
    LME_ASSERT(reasm.completedRecords().back() == 9);

    // RefDataStore MergedInstruments (Interface Spec 4.1.2.3.1: 3M=125 & M3=458 both merge -> 125)
    RefDataStore store;
    OutrightDefMsg o3m{}, om3{};
    auto b3m = buildOutrightDefMsg(125, "CADF", "CA", "3M", 'R', 20230816, 125);
    auto bm3 = buildOutrightDefMsg(458, "CADF", "CA", "M3", 'S', 20230816, 125);
    LME_ASSERT(decodeOutrightDef(b3m.data(), static_cast<uint16_t>(b3m.size()), o3m));
    LME_ASSERT(decodeOutrightDef(bm3.data(), static_cast<uint16_t>(bm3.size()), om3));
    store.onOutrightDef(0, o3m);
    store.onOutrightDef(0, om3);

    LME_ASSERT(store.definedInstrumentCount() == 2);
    LME_ASSERT(store.resolveActiveInstrumentId(125) == 125);
    LME_ASSERT(store.resolveActiveInstrumentId(458) == 125);
    auto constituents = store.getMergedConstituents(125);
    LME_ASSERT(constituents.size() == 2);

    // TradeDeduplicator 5-tuple dedup + TaS/TaR 'D' -> 'S' + TradeCancelFlag=1 + fragmented 341
    TradeDeduplicator dedup;
    MarketDataTradeMsg td_diff{}, td_sub{}, td_canc{};
    // Interface Spec Appendix G 15.1: TaR differential (Price=2, 'D') then substituted (Price=9872, 'S')
    auto b_diff = buildMarketDataTradeMsg(9999, 3456, 2LL, 10, "EL", 0, 'D');
    auto b_sub  = buildMarketDataTradeMsg(9999, 3456, 9872LL, 10, "IO", 0, 'S', 1, 0, {}, 0, 123455789ULL, 123466789ULL);
    auto b_canc = buildMarketDataTradeMsg(9999, 3456, 2LL, 10, "EL", 1, 'D');
    LME_ASSERT(decodeMarketDataTrade(b_diff.data(), static_cast<uint16_t>(b_diff.size()), td_diff));
    LME_ASSERT(decodeMarketDataTrade(b_sub.data(),  static_cast<uint16_t>(b_sub.size()),  td_sub));
    LME_ASSERT(decodeMarketDataTrade(b_canc.data(), static_cast<uint16_t>(b_canc.size()), td_canc));

    TradeRecord rec{};
    // Arrival on L1 (111) -> accepted
    LME_ASSERT(dedup.processTradeMessage(2, td_diff, rec) == TradeDeduplicator::ProcessStatus::AcceptedUnique);
    // Identical arrival on L2 (112) and TradeReplay (614) -> dropped as duplicate!
    LME_ASSERT(dedup.processTradeMessage(3, td_diff, rec) == TradeDeduplicator::ProcessStatus::DroppedDuplicate);
    LME_ASSERT(dedup.processTradeMessage(4, td_diff, rec) == TradeDeduplicator::ProcessStatus::DroppedDuplicate);
    LME_ASSERT(dedup.duplicateDroppedCount() == 2);

    // Substituted 'S' and TradeCancelFlag=1 -> distinct 5-tuple keys, both accepted!
    LME_ASSERT(dedup.processTradeMessage(2, td_sub, rec) == TradeDeduplicator::ProcessStatus::AcceptedUnique);
    LME_ASSERT(dedup.processTradeMessage(2, td_canc, rec) == TradeDeduplicator::ProcessStatus::AcceptedUnique);

    // Fragmented non-electronic strategy 341 across 2 fragments (Remaining=3/Count=2, Remaining=1/Count=1)
    std::vector<TradeLegRecord> f1 = {{100LL, 5, 901ULL, ' '}, {200LL, 5, 902ULL, ' '}};
    std::vector<TradeLegRecord> f2 = {{300LL, 5, 903ULL, ' '}};
    auto bf1 = buildMarketDataTradeMsg(8888, 7001, kNullInt64, kNullUint32, "IO", 0, ' ', 1, 3, f1, 3);
    auto bf2 = buildMarketDataTradeMsg(8888, 7001, kNullInt64, kNullUint32, "IO", 0, ' ', 1, 1, f2, 3);
    MarketDataTradeMsg mf1{}, mf2{};
    LME_ASSERT(decodeMarketDataTrade(bf1.data(), static_cast<uint16_t>(bf1.size()), mf1));
    LME_ASSERT(decodeMarketDataTrade(bf2.data(), static_cast<uint16_t>(bf2.size()), mf2));
    LME_ASSERT(dedup.processTradeMessage(2, mf1, rec) == TradeDeduplicator::ProcessStatus::FragmentBuffered);
    LME_ASSERT(dedup.processTradeMessage(2, mf2, rec) == TradeDeduplicator::ProcessStatus::AcceptedUnique);
    LME_ASSERT(rec.legs.size() == 3);
    LME_ASSERT(rec.legs[2].leg_match_id == 903ULL);
}

} // namespace

int main() {
    testNullSentinelsAndFixedPoint();
    testAllMessageDecodersAndBounds();
    testFragmentReassemblerAndTradeDedupAndRefData();
    return 0;
}
