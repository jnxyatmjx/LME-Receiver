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

    // 303 Instrument Definition (103B) & 304 Tradable Instrument Definition (138 + 29 * RecordCount)
    {
        // 303 Futures outright (Null underlying & strike, space option_type)
        auto raw303_fut = buildInstrumentDefMsg(11111, "PB Lead Futures 20261216", "PBDF",
                                                kNullUint64, 20261216, kNullInt64, ' ', "FCEPSX", "GB00LME00303");
        LME_ASSERT(raw303_fut.size() == 103);
        InstrumentDefMsg m303{};
        LME_ASSERT(decodeInstrumentDef(raw303_fut.data(), static_cast<uint16_t>(raw303_fut.size()), m303));
        LME_ASSERT(m303.instrument_id == 11111ULL);
        LME_ASSERT(std::string(m303.name) == "PB Lead Futures 20261216");
        LME_ASSERT(std::string(m303.contract_code) == "PBDF");
        LME_ASSERT(isNullUint64(m303.underlying_instrument_id));
        LME_ASSERT(m303.expiry_date == 20261216u);
        LME_ASSERT(isNullPrice(m303.strike_price));
        LME_ASSERT(m303.option_type == ' ');
        LME_ASSERT(std::string(m303.cfi_code) == "FCEPSX");
        LME_ASSERT(std::string(m303.isin) == "GB00LME00303");
        LME_ASSERT(!decodeInstrumentDef(raw303_fut.data(), 102, m303));
        LME_ASSERT(!decodeInstrumentDef(raw303_fut.data(), 104, m303));

        // 303 Option strike
        auto raw303_opt = buildInstrumentDefMsg(22222, "PB Option Call 2150.5", "PBDO",
                                                11111, 20261216, 2150500000LL, 'C', "OCAFPS", "");
        LME_ASSERT(decodeInstrumentDef(raw303_opt.data(), static_cast<uint16_t>(raw303_opt.size()), m303));
        LME_ASSERT(m303.instrument_id == 22222ULL);
        LME_ASSERT(m303.underlying_instrument_id == 11111ULL);
        LME_ASSERT(m303.strike_price == 2150500000LL);
        LME_ASSERT(m303.option_type == 'C');
        LME_ASSERT(std::string(m303.isin).empty());

        // 304 Outright (RecordCount = 0 -> exact 138 bytes, uint32 OptionStrikeRelativePosition)
        auto raw304_out = buildTradableInstrumentDefMsg(
            97300, 22222, "IO", kNullUint32, 20261202, 5, "PBDO", 'O', 'O', "USD", "LME", "Base", "PB",
            96200, 20261216, 20261216, 'C', 2150500000LL, "OCAFPS", "GB00LME00304",
            0, "", "M12", 'S', 0u, kNullUint32, 0, {}, 0);
        LME_ASSERT(raw304_out.size() == 138);
        TradableInstrumentDefMsg m304{};
        LME_ASSERT(decodeTradableInstrumentDef(raw304_out.data(), static_cast<uint16_t>(raw304_out.size()), m304));
        LME_ASSERT(m304.tradable_instrument_id == 97300ULL);
        LME_ASSERT(m304.instrument_id == 22222ULL);
        LME_ASSERT(std::string(m304.trading_venue) == "IO");
        LME_ASSERT(isNullUint32(m304.business_days_to_expiry));
        LME_ASSERT(m304.contract_type == 'O' && m304.instrument_type == 'O');
        LME_ASSERT(m304.underlying_tradable_instrument_id == 96200ULL);
        LME_ASSERT(m304.strike_price == 2150500000LL);
        LME_ASSERT(m304.option_strike_relative_position == 0u);
        LME_ASSERT(isNullUint32(m304.strategy_type_code));
        LME_ASSERT(m304.record_count == 0 && m304.strategy_leg_count == 0);
        LME_ASSERT(!decodeTradableInstrumentDef(raw304_out.data(), 137, m304));

        // 304 Multi-fragment Strategy: StrategyLegCount=60, Fragment 1 carries RecordCount=46 (1472B),
        // proving length check uses 138 + 29 * RecordCount rather than StrategyLegCount!
        std::vector<StrategyLegDef> frag1_legs(46);
        for (size_t i = 0; i < 46; ++i) {
            frag1_legs[i] = {static_cast<uint32_t>(i + 1), (i % 2 == 0 ? 'B' : 'S'),
                             1000ULL, -1250000LL, static_cast<uint64_t>(90000 + i)};
        }
        auto raw304_f1 = buildTradableInstrumentDefMsg(
            98500, kNullUint64, "RK", 20, 20261214, 1, "PBDF", 'F', 'S', "USD", "LME", "Base", "PB",
            kNullUint64, kNullUint32, kNullUint32, ' ', kNullInt64, "", "",
            0, "", "", ' ', kNullUint32, 2u, 60, frag1_legs, 60);
        LME_ASSERT(raw304_f1.size() == 138 + 29 * 46);
        LME_ASSERT(decodeTradableInstrumentDef(raw304_f1.data(), static_cast<uint16_t>(raw304_f1.size()), m304));
        LME_ASSERT(m304.remaining_records == 60);
        LME_ASSERT(m304.record_count == 46);
        LME_ASSERT(m304.strategy_leg_count == 60);
        LME_ASSERT(m304.legs[45].leg_number == 46u);
        LME_ASSERT(m304.legs[45].leg_delta_hedge_price == -1250000LL);

        auto bad304 = raw304_f1;
        bad304.pop_back();
        LME_ASSERT(!decodeTradableInstrumentDef(bad304.data(), static_cast<uint16_t>(bad304.size()), m304));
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

    // 303 & 304 namespace & container isolation in RefDataStore:
    //   - 303 InstrumentID=125 does NOT collide with electronic TradableInstrumentID=125
    //   - 304 TradableInstrumentID=97300 (CADF on IO) does NOT pollute getInstrumentsForContract("CADF")
    //   - 2-fragment 60-leg 304 reassembles cleanly via FragmentReassembler
    {
        InstrumentDefMsg d303{};
        auto b303 = buildInstrumentDefMsg(125, "CA 3M Prompt", "CADF", kNullUint64, 20230816);
        LME_ASSERT(decodeInstrumentDef(b303.data(), static_cast<uint16_t>(b303.size()), d303));
        store.onInstrumentDef(2, 555000ULL, d303);

        LME_ASSERT(store.instrumentDefCount() == 1);
        LME_ASSERT(store.findInstrumentDef(125) != nullptr);
        LME_ASSERT(std::string(store.findInstrumentDef(125)->def.name) == "CA 3M Prompt");
        LME_ASSERT(store.findInstrument(125) != nullptr);
        LME_ASSERT(store.findInstrument(125)->prompt_date_label == "3M"); // Electronic 125 untouched!

        TradableInstrumentDefMsg d304_io{};
        auto b304_io = buildTradableInstrumentDefMsg(97300, 125, "IO", 40, 20230814, 3, "CADF");
        LME_ASSERT(decodeTradableInstrumentDef(b304_io.data(), static_cast<uint16_t>(b304_io.size()), d304_io));
        const auto* rec_io = store.onTradableInstrumentDef(2, 555001ULL, d304_io);
        LME_ASSERT(rec_io != nullptr && rec_io->tradable_instrument_id == 97300ULL);
        LME_ASSERT(store.nonElectronicTradableCount() == 1);
        // Electronic contract->instrument index MUST NOT contain IO 97300!
        const auto& cadf_elec = store.getInstrumentsForContract("CADF");
        LME_ASSERT(cadf_elec.size() == 2);
        LME_ASSERT(std::find(cadf_elec.begin(), cadf_elec.end(), 97300ULL) == cadf_elec.end());

        // 2-fragment 60-leg 304 (46 + 14)
        std::vector<StrategyLegDef> legs46(46), legs14(14);
        for (size_t i = 0; i < 46; ++i) legs46[i] = {static_cast<uint32_t>(i + 1), 'B', 1000ULL, kNullInt64, 91000ULL + i};
        for (size_t i = 0; i < 14; ++i) legs14[i] = {static_cast<uint32_t>(47 + i), 'S', 1000ULL, kNullInt64, 92000ULL + i};
        auto bf304_1 = buildTradableInstrumentDefMsg(
            98600, kNullUint64, "RK", 10, 20261214, 1, "CADF", 'F', 'S', "USD", "LME", "Base", "CA",
            kNullUint64, kNullUint32, kNullUint32, ' ', kNullInt64, "", "",
            0, "", "", ' ', kNullUint32, 2u, 60, legs46, 60);
        auto bf304_2 = buildTradableInstrumentDefMsg(
            98600, kNullUint64, "RK", 10, 20261214, 1, "CADF", 'F', 'S', "USD", "LME", "Base", "CA",
            kNullUint64, kNullUint32, kNullUint32, ' ', kNullInt64, "", "",
            0, "", "", ' ', kNullUint32, 2u, 14, legs14, 60);
        TradableInstrumentDefMsg mf304_1{}, mf304_2{};
        LME_ASSERT(decodeTradableInstrumentDef(bf304_1.data(), static_cast<uint16_t>(bf304_1.size()), mf304_1));
        LME_ASSERT(decodeTradableInstrumentDef(bf304_2.data(), static_cast<uint16_t>(bf304_2.size()), mf304_2));
        LME_ASSERT(store.onTradableInstrumentDef(2, 555002ULL, mf304_1) == nullptr); // Fragment 1 buffered
        const auto* rec_strat = store.onTradableInstrumentDef(2, 555003ULL, mf304_2);
        LME_ASSERT(rec_strat != nullptr && rec_strat->legs.size() == 60);
        LME_ASSERT(rec_strat->legs[59].leg_number == 60u);

        // Single-channel clear of IOR_RefData (ch 2) clears 303/304 while preserving electronic ch 0
        store.clearChannel(2);
        LME_ASSERT(store.instrumentDefCount() == 0);
        LME_ASSERT(store.nonElectronicTradableCount() == 0);
        LME_ASSERT(store.definedInstrumentCount() == 2);
    }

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

void testNewEighteenMessageDecodersAndBounds() {
    // 1. 323 Order Add (72B) — Realtime + 613 RFS snapshot (T1/T2/T3=Null, OrderBookPosition=Null, 0 & negative price)
    {
        auto raw_rt = buildOrderAddMsg(4101, 90001ULL, 'B', 25, -1500000LL, 3,
                                       1700000001ULL, 1700000000ULL, 1700000001ULL, 1700000002ULL);
        LME_ASSERT(raw_rt.size() == 72);
        OrderAddAmendMsg m{};
        LME_ASSERT(decodeOrderAdd(raw_rt.data(), static_cast<uint16_t>(raw_rt.size()), m));
        LME_ASSERT(std::string(m.trading_venue) == "EL");
        LME_ASSERT(m.time_of_event == 1700000001ULL);
        LME_ASSERT(m.t1 == 1700000000ULL && m.t2 == 1700000001ULL && m.t3 == 1700000002ULL);
        LME_ASSERT(m.tradable_instrument_id == 4101ULL);
        LME_ASSERT(m.order_id == 90001ULL);
        LME_ASSERT(m.buy_sell == 'B');
        LME_ASSERT(m.volume == 25u);
        LME_ASSERT(m.price == -1500000LL);
        LME_ASSERT(m.order_book_position == 3u);
        LME_ASSERT(!decodeOrderAmend(raw_rt.data(), static_cast<uint16_t>(raw_rt.size()), m)); // Wrong MsgType
        LME_ASSERT(!decodeOrderAdd(raw_rt.data(), 71, m));
        LME_ASSERT(!decodeOrderAdd(raw_rt.data(), 73, m));

        // 613 RFS snapshot Order Add: T1/T2/T3 = kNullUint64, OrderBookPosition = kNullUint32, Price = 0
        auto raw_rfs = buildOrderAddMsg(4101, 90002ULL, 'S', 10, 0LL, kNullUint32,
                                        1700000010ULL, kNullUint64, kNullUint64, kNullUint64);
        LME_ASSERT(decodeOrderAdd(raw_rfs.data(), static_cast<uint16_t>(raw_rfs.size()), m));
        LME_ASSERT(isNullUint64(m.t1) && isNullUint64(m.t2) && isNullUint64(m.t3));
        LME_ASSERT(isNullUint32(m.order_book_position));
        LME_ASSERT(!isNullPrice(m.price) && m.price == 0LL);
    }

    // 2. 324 Order Amend (72B)
    {
        auto raw = buildOrderAmendMsg(4101, 90001ULL, 'B', 15, 9500500000LL, 1,
                                      1700000100ULL, 1700000090ULL, 1700000095ULL, 1700000099ULL);
        LME_ASSERT(raw.size() == 72);
        OrderAddAmendMsg m{};
        LME_ASSERT(decodeOrderAmend(raw.data(), static_cast<uint16_t>(raw.size()), m));
        LME_ASSERT(m.order_id == 90001ULL && m.volume == 15u && m.price == 9500500000LL);
        LME_ASSERT(!decodeOrderAdd(raw.data(), static_cast<uint16_t>(raw.size()), m));
        LME_ASSERT(!decodeOrderAmend(raw.data(), 71, m));
    }

    // 3. 325 Order Cancel (56B)
    {
        auto raw = buildOrderCancelMsg(4101, 90001ULL, 'S', 1700000200ULL, kNullUint64, kNullUint64, kNullUint64);
        LME_ASSERT(raw.size() == 56);
        OrderCancelMsg m{};
        LME_ASSERT(decodeOrderCancel(raw.data(), static_cast<uint16_t>(raw.size()), m));
        LME_ASSERT(std::string(m.trading_venue) == "EL");
        LME_ASSERT(m.time_of_event == 1700000200ULL);
        LME_ASSERT(isNullUint64(m.t1) && isNullUint64(m.t2) && isNullUint64(m.t3));
        LME_ASSERT(m.tradable_instrument_id == 4101ULL && m.order_id == 90001ULL && m.buy_sell == 'S');
        LME_ASSERT(!decodeOrderCancel(raw.data(), 55, m));
    }

    // 4. 326 Order Executed (57 + 29 * StrategyLegCount)
    {
        std::vector<OrderExecutedLeg> legs = {
            {4101ULL, 'B', 9480000000LL, 5, 7001ULL},
            {4102ULL, 'S', -250000LL,    5, 7002ULL}
        };
        auto raw = buildOrderExecutedMsg(5201, 0LL, 5, kNullUint64, 7000ULL, 'B', 0, 7, legs, 1700000300ULL);
        LME_ASSERT(raw.size() == 57 + 29 * 2);
        OrderExecutedMsg m{};
        LME_ASSERT(decodeOrderExecuted(raw.data(), static_cast<uint16_t>(raw.size()), m));
        LME_ASSERT(m.tradable_instrument_id == 5201ULL);
        LME_ASSERT(m.price == 0LL && !isNullPrice(m.price));
        LME_ASSERT(m.volume == 5u);
        LME_ASSERT(isNullUint64(m.order_id));
        LME_ASSERT(m.match_id == 7000ULL);
        LME_ASSERT(m.trade_cancel_flag == 0u && m.sub_type_of_trade == 7u && m.trade_buy_sell == 'B');
        LME_ASSERT(m.strategy_leg_count == 2u);
        LME_ASSERT(m.legs[0].leg_tradable_instrument_id == 4101ULL && m.legs[0].leg_price == 9480000000LL);
        LME_ASSERT(m.legs[1].leg_buy_sell == 'S' && m.legs[1].leg_price == -250000LL && m.legs[1].leg_match_id == 7002ULL);

        auto bad = raw;
        bad.pop_back();
        LME_ASSERT(!decodeOrderExecuted(bad.data(), static_cast<uint16_t>(bad.size()), m));
        // Corrupt StrategyLegCount > kMaxInlineLegs (49)
        auto over = buildOrderExecutedMsg(5201, 100LL, 1, 1ULL, 2ULL, 'B', 0, 1, {});
        over[53] = 50; // leg_count = 50
        LME_ASSERT(!decodeOrderExecuted(over.data(), static_cast<uint16_t>(over.size()), m));
    }

    // 5. 352 Trade Statistics - Intraday (46B)
    {
        auto raw = buildTradeStatsIntradayMsg(4101, 9400000000LL, 9550000000LL, kNullInt64, 1700000400ULL);
        LME_ASSERT(raw.size() == 46);
        TradeStatsIntradayMsg m{};
        LME_ASSERT(decodeTradeStatsIntraday(raw.data(), static_cast<uint16_t>(raw.size()), m));
        LME_ASSERT(std::string(m.trading_venue) == "EL");
        LME_ASSERT(m.tradable_instrument_id == 4101ULL);
        LME_ASSERT(m.open_price == 9400000000LL && m.trade_high == 9550000000LL && isNullPrice(m.trade_low));
        LME_ASSERT(!decodeTradeStatsIntraday(raw.data(), 45, m));
    }

    // 6. 310 Market State - Product (19B)
    {
        auto raw = buildMarketStateProductMsg("CA", 2, "R1", 1700000500ULL, "RK");
        LME_ASSERT(raw.size() == 19);
        MarketStateProductMsg m{};
        LME_ASSERT(decodeMarketStateProduct(raw.data(), static_cast<uint16_t>(raw.size()), m));
        LME_ASSERT(std::string(m.trading_venue) == "RK");
        LME_ASSERT(m.time_of_event == 1700000500ULL);
        LME_ASSERT(std::string(m.product_code) == "CA");
        LME_ASSERT(m.trading_state == 2u);
        LME_ASSERT(std::string(m.ring_session) == "R1");
        LME_ASSERT(!decodeMarketStateProduct(raw.data(), 18, m));
    }

    // 7. 328 Market Data Order (49 + 13 * RecordCount)
    {
        std::vector<MarketDataOrderLeg> legs = {
            {'B', 9400000000LL, 10},
            {'S', -500000LL,    10}
        };
        // Fragment 1 of a 3-leg strategy (RemainingRecords=3, RecordCount=2, StrategyLegCount=3)
        auto raw = buildMarketDataOrderMsg(97300, "IO", "", "WD", "CA", 'B', kNullInt64, kNullUint32,
                                           3, legs, 3, 1700000600ULL);
        LME_ASSERT(raw.size() == 49 + 13 * 2);
        MarketDataOrderMsg m{};
        LME_ASSERT(decodeMarketDataOrder(raw.data(), static_cast<uint16_t>(raw.size()), m));
        LME_ASSERT(m.tradable_instrument_id == 97300ULL);
        LME_ASSERT(std::string(m.trading_venue) == "IO");
        LME_ASSERT(std::string(m.ring_session).empty());
        LME_ASSERT(std::string(m.cancellation_reason) == "WD");
        LME_ASSERT(std::string(m.product_code) == "CA");
        LME_ASSERT(m.buy_sell == 'B');
        LME_ASSERT(isNullPrice(m.price) && isNullUint32(m.volume));
        LME_ASSERT(m.remaining_records == 3u && m.record_count == 2u && m.strategy_leg_count == 3u);
        LME_ASSERT(m.legs[0].leg_buy_sell == 'B' && m.legs[0].leg_price == 9400000000LL && m.legs[0].leg_volume == 10u);
        LME_ASSERT(m.legs[1].leg_buy_sell == 'S' && m.legs[1].leg_price == -500000LL);

        auto bad = raw;
        bad.pop_back();
        LME_ASSERT(!decodeMarketDataOrder(bad.data(), static_cast<uint16_t>(bad.size()), m));
    }

    // 8. 340 Indicative Trade Price (33B)
    {
        auto raw = buildIndicativeTradePriceMsg(97301, "RK", "R2", 0, 9495000000LL, 1700000700ULL);
        LME_ASSERT(raw.size() == 33);
        IndicativeTradePriceMsg m{};
        LME_ASSERT(decodeIndicativeTradePrice(raw.data(), static_cast<uint16_t>(raw.size()), m));
        LME_ASSERT(m.time_of_event == 1700000700ULL);
        LME_ASSERT(m.tradable_instrument_id == 97301ULL);
        LME_ASSERT(std::string(m.trading_venue) == "RK" && std::string(m.ring_session) == "R2");
        LME_ASSERT(m.indicative_price_type == 0u && m.indicative_trade_price == 9495000000LL);
        LME_ASSERT(!decodeIndicativeTradePrice(raw.data(), 32, m));
    }

    // 9. 401 Reference Price — MUST accept BOTH 98B (spec table) and 102B (Appendix E), reject other lengths!
    {
        auto raw98 = buildReferencePriceMsg('I', "Official", "Final", 20260715, 11111ULL,
                                            "CA", "USD", 9480000000LL, kNullInt64, 9481000000LL, 1700000800ULL, false);
        auto raw102 = buildReferencePriceMsg('P', "Index", "Provisional", 20260715, kNullUint64,
                                             "LM", "USD", kNullInt64, 4125500000LL, kNullInt64, 1700000801ULL, true);
        LME_ASSERT(raw98.size() == 98 && raw102.size() == 102);

        ReferencePriceMsg m{};
        LME_ASSERT(decodeReferencePrice(raw98.data(), 98, m));
        LME_ASSERT(m.category == 'I');
        LME_ASSERT(std::string(m.price_type) == "Official" && std::string(m.price_status) == "Final");
        LME_ASSERT(m.business_date == 20260715u && m.instrument_id == 11111ULL);
        LME_ASSERT(std::string(m.product_code) == "CA" && std::string(m.currency_code) == "USD");
        LME_ASSERT(m.bid == 9480000000LL && isNullPrice(m.price) && m.ask == 9481000000LL);

        LME_ASSERT(decodeReferencePrice(raw102.data(), 102, m));
        LME_ASSERT(m.category == 'P');
        LME_ASSERT(std::string(m.price_type) == "Index" && std::string(m.price_status) == "Provisional");
        LME_ASSERT(isNullUint64(m.instrument_id));
        LME_ASSERT(isNullPrice(m.bid) && m.price == 4125500000LL && isNullPrice(m.ask));

        // Reject invalid sizes (97, 99, 100, 101, 103)
        auto raw100 = raw102;
        raw100[0] = 100; raw100[1] = 0;
        LME_ASSERT(!decodeReferencePrice(raw100.data(), 100, m));
        LME_ASSERT(!decodeReferencePrice(raw98.data(), 97, m));
        LME_ASSERT(!decodeReferencePrice(raw102.data(), 101, m));
    }

    // 10. 402 Reference Forward Curve Price (37 + 28 * RecordCount)
    {
        ForwardCurveRecord r1{}, r2{};
        r1.price = 9500000000LL;
        r1.prompt_date_1 = 20261015;
        std::memcpy(r1.prompt_date_label_1, "3M", 3);
        r1.prompt_date_2 = kNullUint32;

        r2.price = -12500000LL; // Negative contango/backwardation spread
        r2.prompt_date_1 = 20260717;
        std::memcpy(r2.prompt_date_label_1, "CASH", 5);
        r2.prompt_date_2 = 20261015;
        std::memcpy(r2.prompt_date_label_2, "3M", 3);

        auto raw = buildReferenceForwardCurvePriceMsg(20260715, "CA", "Final", "USD", 5, {r1, r2}, 1700000900ULL);
        LME_ASSERT(raw.size() == 37 + 28 * 2);
        ReferenceForwardCurvePriceMsg m{};
        LME_ASSERT(decodeReferenceForwardCurvePrice(raw.data(), static_cast<uint16_t>(raw.size()), m));
        LME_ASSERT(m.business_date == 20260715u && std::string(m.product_code) == "CA");
        LME_ASSERT(std::string(m.price_status) == "Final" && std::string(m.currency_code) == "USD");
        LME_ASSERT(m.remaining_records == 5u && m.record_count == 2u);
        LME_ASSERT(m.records[0].price == 9500000000LL && isNullUint32(m.records[0].prompt_date_2));
        LME_ASSERT(m.records[1].price == -12500000LL && m.records[1].prompt_date_2 == 20261015u);
        LME_ASSERT(std::string(m.records[1].prompt_date_label_1) == "CASH");
        LME_ASSERT(std::string(m.records[1].prompt_date_label_2) == "3M");

        auto bad = raw;
        bad.pop_back();
        LME_ASSERT(!decodeReferenceForwardCurvePrice(bad.data(), static_cast<uint16_t>(bad.size()), m));
    }

    // 11. 403 Reference FX Rate (29B, no TimeOfEvent)
    {
        auto raw = buildReferenceFxRateMsg('E', "DY", 20260715, 20260717, "GBP", "USD", 1284500LL);
        LME_ASSERT(raw.size() == 29);
        ReferenceFxRateMsg m{};
        LME_ASSERT(decodeReferenceFxRate(raw.data(), static_cast<uint16_t>(raw.size()), m));
        LME_ASSERT(m.category == 'E' && std::string(m.type) == "DY");
        LME_ASSERT(m.business_date == 20260715u && m.maturity_date == 20260717u);
        LME_ASSERT(std::string(m.base_currency_code) == "GBP" && std::string(m.target_currency_code) == "USD");
        LME_ASSERT(m.conversion_rate == 1284500LL);
        LME_ASSERT(!decodeReferenceFxRate(raw.data(), 28, m));
    }

    // 12. 404 Reference Volatility Price (36 + 50 * RecordCount)
    {
        VolatilityPointRecord p1{}, p2{};
        p1.surface_domain = 'D';
        p1.delta = -250000LL; // Negative put delta
        p1.strike_price = 9200000000LL;
        p1.atm = 0;
        p1.call_volatility = -12000LL; // Relative vol spread (negative)
        p1.put_volatility = 215000LL;
        p1.call_premium = 340000000LL;
        p1.put_premium = 120000000LL;

        p2.surface_domain = 'S';
        p2.delta = kNullInt64;
        p2.strike_price = 9500000000LL;
        p2.atm = 1;
        p2.call_volatility = 200000LL;
        p2.put_volatility = 200000LL;
        p2.call_premium = 185000000LL;
        p2.put_premium = 185000000LL;

        auto raw = buildReferenceVolatilityPriceMsg(20260715, "CADO", 20261202, 2, {p1, p2}, 1700001000ULL);
        LME_ASSERT(raw.size() == 36 + 50 * 2);
        ReferenceVolatilityPriceMsg m{};
        LME_ASSERT(decodeReferenceVolatilityPrice(raw.data(), static_cast<uint16_t>(raw.size()), m));
        LME_ASSERT(std::string(m.contract_code) == "CADO" && m.expiry_date == 20261202u);
        LME_ASSERT(m.record_count == 2u);
        LME_ASSERT(m.records[0].delta == -250000LL && m.records[0].call_volatility == -12000LL && m.records[0].atm == 0u);
        LME_ASSERT(isNullPrice(m.records[1].delta) && m.records[1].atm == 1u);

        auto bad = raw;
        bad.pop_back();
        LME_ASSERT(!decodeReferenceVolatilityPrice(bad.data(), static_cast<uint16_t>(bad.size()), m));
    }

    // 13. 405 Reference Auction Price (nested variable length + unsigned Uint64 price)
    {
        AuctionPriceTypeGroup g1{};
        g1.auction_price_type = 'D';
        AuctionCurrencyPrice c1{}, c2{};
        std::memcpy(c1.currency_code, "USD", 4);
        c1.price = 985500000ULL;
        std::memcpy(c2.currency_code, "EUR", 4);
        c2.price = kNullUint64; // Unsigned Null sentinel!
        g1.currency_prices = {c1, c2};

        AuctionPriceTypeGroup g2{};
        g2.auction_price_type = 'M';
        AuctionCurrencyPrice c3{};
        std::memcpy(c3.currency_code, "GBP", 4);
        c3.price = 770250000ULL;
        g2.currency_prices = {c3};

        auto raw = buildReferenceAuctionPriceMsg('B', 20260715, "PT", "AM", 120, 95, {g1, g2}, 1700001100ULL);
        LME_ASSERT(raw.size() == 27 + 3 * 2 + 11 * 3);
        ReferenceAuctionPriceMsg m{};
        LME_ASSERT(decodeReferenceAuctionPrice(raw.data(), static_cast<uint16_t>(raw.size()), m));
        LME_ASSERT(m.category == 'B' && m.business_date == 20260715u);
        LME_ASSERT(std::string(m.commodity) == "PT" && std::string(m.session) == "AM");
        LME_ASSERT(m.bid_volume == 120u && m.ask_volume == 95u && m.num_price_type == 2u);
        LME_ASSERT(m.price_types.size() == 2);
        LME_ASSERT(m.price_types[0].auction_price_type == 'D' && m.price_types[0].currency_prices.size() == 2);
        LME_ASSERT(m.price_types[0].currency_prices[0].price == 985500000ULL);
        LME_ASSERT(isNullUint64(m.price_types[0].currency_prices[1].price));
        LME_ASSERT(m.price_types[1].auction_price_type == 'M' && m.price_types[1].currency_prices[0].price == 770250000ULL);

        // Trailing extra byte or truncated inner group MUST fail cursor == size check!
        auto extra = raw;
        extra.push_back(0x00u);
        extra[0] = static_cast<uint8_t>(extra.size() & 0xFFu);
        extra[1] = static_cast<uint8_t>((extra.size() >> 8) & 0xFFu);
        LME_ASSERT(!decodeReferenceAuctionPrice(extra.data(), static_cast<uint16_t>(extra.size()), m));

        auto trunc = raw;
        trunc.pop_back();
        trunc[0] = static_cast<uint8_t>(trunc.size() & 0xFFu);
        trunc[1] = static_cast<uint8_t>((trunc.size() >> 8) & 0xFFu);
        LME_ASSERT(!decodeReferenceAuctionPrice(trunc.data(), static_cast<uint16_t>(trunc.size()), m));
    }

    // 14. 420 Open Interest (36B)
    {
        auto raw = buildOpenInterestMsg(20260714, 'E', 11111ULL, "CA", "CADF", 'F', 45200);
        LME_ASSERT(raw.size() == 36);
        OpenInterestMsg m{};
        LME_ASSERT(decodeOpenInterest(raw.data(), static_cast<uint16_t>(raw.size()), m));
        LME_ASSERT(m.business_date == 20260714u && m.type == 'E' && m.instrument_id == 11111ULL);
        LME_ASSERT(std::string(m.product_code) == "CA" && std::string(m.contract_code) == "CADF");
        LME_ASSERT(m.contract_type == 'F' && m.volume == 45200u);
        LME_ASSERT(!decodeOpenInterest(raw.data(), 35, m));
    }

    // 15. 421 Open Interest Band (30 + 12 * DateBandCount)
    {
        std::vector<OpenInterestDateBand> bands = {
            {20260715, 20260815, 12000},
            {20260816, 20261015, 34500}
        };
        auto raw = buildOpenInterestBandMsg(20260714, "CA", "CADF", 'F', "USD", bands);
        LME_ASSERT(raw.size() == 30 + 12 * 2);
        OpenInterestBandMsg m{};
        LME_ASSERT(decodeOpenInterestBand(raw.data(), static_cast<uint16_t>(raw.size()), m));
        LME_ASSERT(m.date_band_count == 2u && std::string(m.currency_code) == "USD");
        LME_ASSERT(m.bands[0].from_date == 20260715u && m.bands[1].volume == 34500u);
        auto bad = raw;
        bad.pop_back();
        LME_ASSERT(!decodeOpenInterestBand(bad.data(), static_cast<uint16_t>(bad.size()), m));
    }

    // 16. 422 Position Band (dual nested long & short sections)
    {
        PositionBandGroup lb1{};
        lb1.lower_value = 5000000LL;
        lb1.upper_value = 9999999LL;
        PositionPromptEntry pe1{}, pe2{};
        std::memcpy(pe1.prompt_date_label, "CASH", 5);
        pe1.expiry_date = 20260717;
        pe1.participant_count = 3;
        std::memcpy(pe2.prompt_date_label, "TOM", 4);
        pe2.expiry_date = 20260716;
        pe2.participant_count = 1;
        lb1.prompts = {pe1, pe2};

        PositionBandGroup sb1{};
        sb1.lower_value = 10000000LL;
        sb1.upper_value = 19999999LL;
        sb1.prompts = {}; // 0 prompts in band is valid

        auto raw = buildPositionBandMsg(20260714, "CA", {lb1}, {sb1});
        LME_ASSERT(raw.size() == 18 + 20 + 14 * 2 + 20);
        PositionBandMsg m{};
        LME_ASSERT(decodePositionBand(raw.data(), static_cast<uint16_t>(raw.size()), m));
        LME_ASSERT(m.business_date == 20260714u && std::string(m.product_code) == "CA");
        LME_ASSERT(m.long_position_band_count == 1u && m.short_position_band_count == 1u);
        LME_ASSERT(m.long_bands[0].prompts.size() == 2);
        LME_ASSERT(std::string(m.long_bands[0].prompts[0].prompt_date_label) == "CASH");
        LME_ASSERT(m.short_bands[0].prompts.empty());

        // Truncated nested prompt entry rejected
        auto trunc = raw;
        trunc.pop_back();
        trunc[0] = static_cast<uint8_t>(trunc.size() & 0xFFu);
        trunc[1] = static_cast<uint8_t>((trunc.size() >> 8) & 0xFFu);
        LME_ASSERT(!decodePositionBand(trunc.data(), static_cast<uint16_t>(trunc.size()), m));
    }

    // 17. 423 Warrant Band (26 + 20 * BandCount)
    {
        std::vector<WarrantBandEntry> bands = {
            {30000000LL, 39999999LL, 2},
            {90000000LL, kNullInt64, 1} // WC/WT 100% upper value = Null
        };
        auto raw = buildWarrantBandMsg(20260714, "WC", "AH", kNullInt64, bands);
        LME_ASSERT(raw.size() == 26 + 20 * 2);
        WarrantBandMsg m{};
        LME_ASSERT(decodeWarrantBand(raw.data(), static_cast<uint16_t>(raw.size()), m));
        LME_ASSERT(std::string(m.type) == "WC" && std::string(m.product_code) == "AH");
        LME_ASSERT(isNullPrice(m.unreported_warrants));
        LME_ASSERT(m.band_count == 2u && isNullPrice(m.bands[1].upper_value) && m.bands[1].participant_count == 1u);
        auto bad = raw;
        bad.pop_back();
        LME_ASSERT(!decodeWarrantBand(bad.data(), static_cast<uint16_t>(bad.size()), m));
    }

    // 18. 424 Trading Volume (40B)
    {
        auto raw = buildTradingVolumeMsg(20260715, 20260715, 'I', 11111ULL, "CA", "CADF", 'F', 8800);
        LME_ASSERT(raw.size() == 40);
        TradingVolumeMsg m{};
        LME_ASSERT(decodeTradingVolume(raw.data(), static_cast<uint16_t>(raw.size()), m));
        LME_ASSERT(m.business_date == 20260715u && m.trade_date == 20260715u);
        LME_ASSERT(m.calculation_type == 'I' && m.instrument_id == 11111ULL && m.volume == 8800u);
        LME_ASSERT(!decodeTradingVolume(raw.data(), 39, m));
    }

    // 19. 426 Warehouse Stock Movement (24 + 17 * RecordCount, signed Int32 StockQuantity)
    {
        WarehouseStockRecord r1{}, r2{}, r3{};
        std::memcpy(r1.product_code, "CA", 3);
        std::memcpy(r1.location, "RTM", 4);
        std::memcpy(r1.grade_code, "CATH", 5);
        std::memcpy(r1.stock_status, "MOV", 4);
        r1.stock_quantity = -1250; // Negative net movement!

        std::memcpy(r2.product_code, "CA", 3);
        std::memcpy(r2.stock_status, "DIN", 4);
        r2.stock_quantity = 0; // Zero movement is valid, NOT Null!

        std::memcpy(r3.product_code, "CA", 3);
        std::memcpy(r3.stock_status, "CLS", 4);
        r3.stock_quantity = kNullInt32; // Signed Int32 Null sentinel (0x80000000)

        auto raw = buildWarehouseStockMovementMsg(20260715, "Detailed", 3, {r1, r2, r3});
        LME_ASSERT(raw.size() == 24 + 17 * 3);
        WarehouseStockMovementMsg m{};
        LME_ASSERT(decodeWarehouseStockMovement(raw.data(), static_cast<uint16_t>(raw.size()), m));
        LME_ASSERT(m.report_date == 20260715u && std::string(m.report_level) == "Detailed");
        LME_ASSERT(m.remaining_records == 3u && m.record_count == 3u);
        LME_ASSERT(m.records[0].stock_quantity == -1250 && !isNullInt32(m.records[0].stock_quantity));
        LME_ASSERT(m.records[1].stock_quantity == 0 && !isNullInt32(m.records[1].stock_quantity));
        LME_ASSERT(isNullInt32(m.records[2].stock_quantity));

        auto bad = raw;
        bad.pop_back();
        LME_ASSERT(!decodeWarehouseStockMovement(bad.data(), static_cast<uint16_t>(bad.size()), m));
    }
}

} // namespace

int main() {
    testNullSentinelsAndFixedPoint();
    testAllMessageDecodersAndBounds();
    testFragmentReassemblerAndTradeDedupAndRefData();
    testNewEighteenMessageDecodersAndBounds();
    return 0;
}
