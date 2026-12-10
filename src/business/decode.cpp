#include "lme/business/decode.h"

#include <cstdio>
#include <cstring>

namespace lme::md {

std::string readAsciiTrimmed(const uint8_t* p, size_t len) {
    if (!p || len == 0) {
        return {};
    }
    size_t actual_len = 0;
    while (actual_len < len && p[actual_len] != '\0') {
        ++actual_len;
    }
    while (actual_len > 0 && p[actual_len - 1] == ' ') {
        --actual_len;
    }
    return std::string(reinterpret_cast<const char*>(p), actual_len);
}

void readAsciiFixed(const uint8_t* p, size_t len, char* out_buf, size_t out_cap) noexcept {
    if (!out_buf || out_cap == 0) {
        return;
    }
    if (!p || len == 0) {
        out_buf[0] = '\0';
        return;
    }
    const size_t max_copy = (len < (out_cap - 1u)) ? len : (out_cap - 1u);
    size_t n = 0;
    while (n < max_copy && p[n] != '\0') {
        out_buf[n] = static_cast<char>(p[n]);
        ++n;
    }
    while (n > 0 && out_buf[n - 1] == ' ') {
        --n;
    }
    out_buf[n] = '\0';
}

std::string formatPrice6(int64_t raw_price, const char* null_repr) {
    if (isNullPrice(raw_price)) {
        return null_repr ? std::string(null_repr) : std::string();
    }
    const bool neg = (raw_price < 0);
    // Safe unsigned negation (raw_price != INT64_MIN because INT64_MIN is kNullInt64)
    const uint64_t mag = neg ? static_cast<uint64_t>(-raw_price) : static_cast<uint64_t>(raw_price);
    const unsigned long long whole = static_cast<unsigned long long>(mag / 1000000ULL);
    const unsigned long long frac  = static_cast<unsigned long long>(mag % 1000000ULL);
    char buf[48];
    std::snprintf(buf, sizeof(buf), "%s%llu.%06llu", neg ? "-" : "", whole, frac);
    return std::string(buf);
}

std::string formatLegRatio3(uint64_t raw_ratio, const char* null_repr) {
    if (isNullUint64(raw_ratio)) {
        return null_repr ? std::string(null_repr) : std::string();
    }
    const unsigned long long whole = static_cast<unsigned long long>(raw_ratio / 1000ULL);
    const unsigned long long frac  = static_cast<unsigned long long>(raw_ratio % 1000ULL);
    char buf[48];
    std::snprintf(buf, sizeof(buf), "%llu.%03llu", whole, frac);
    return std::string(buf);
}

namespace {

inline bool checkHeader(const uint8_t* bytes, uint16_t size, uint16_t expected_type, uint16_t min_size) noexcept {
    if (!bytes || size < min_size) {
        return false;
    }
    return readLeUint16(bytes + 0) == size && readLeUint16(bytes + 2) == expected_type;
}

inline char readAsciiChar(const uint8_t* p) noexcept {
    return static_cast<char>(p[0]);
}

} // namespace

bool decodeContractDef(const uint8_t* bytes, uint16_t size, ContractDefMsg& out) noexcept {
    if (!checkHeader(bytes, size, kMsgTypeContractDef, ContractDefMsg::kFixedSize) ||
        size != ContractDefMsg::kFixedSize) {
        return false;
    }
    readAsciiFixed(bytes + 4,   2,  out.trading_venue, sizeof(out.trading_venue));
    readAsciiFixed(bytes + 6,   12, out.contract_code, sizeof(out.contract_code));
    readAsciiFixed(bytes + 18,  64, out.name, sizeof(out.name));
    out.contract_type = readAsciiChar(bytes + 82);
    readAsciiFixed(bytes + 83,  2,  out.product_code, sizeof(out.product_code));
    out.underlying_type = readAsciiChar(bytes + 85);
    readAsciiFixed(bytes + 86,  12, out.underlying_contract_code, sizeof(out.underlying_contract_code));
    readAsciiFixed(bytes + 98,  3,  out.trading_currency, sizeof(out.trading_currency));
    out.settlement_type = readAsciiChar(bytes + 101);
    out.settlement_pricing_method = readAsciiChar(bytes + 102);
    out.exercise_style = readLeInt8(bytes + 103);
    readAsciiFixed(bytes + 104, 20, out.lot_unit, sizeof(out.lot_unit));
    out.lot_size = readLeUint64(bytes + 124);
    out.lot_size_type = readAsciiChar(bytes + 132);
    out.price_type = readAsciiChar(bytes + 133);
    out.first_trading_date = readLeUint32(bytes + 134);
    return true;
}

bool decodeOutrightDef(const uint8_t* bytes, uint16_t size, OutrightDefMsg& out) noexcept {
    if (!checkHeader(bytes, size, kMsgTypeOutrightDef, OutrightDefMsg::kFixedSize) ||
        size != OutrightDefMsg::kFixedSize) {
        return false;
    }
    readAsciiFixed(bytes + 4,   2,  out.trading_venue, sizeof(out.trading_venue));
    out.tradable_instrument_id        = readLeUint64(bytes + 6);
    out.merged_tradable_instrument_id = readLeUint64(bytes + 14);
    out.linked_tradable_instrument_id = readLeUint64(bytes + 22);
    readAsciiFixed(bytes + 30,  2,  out.product_code, sizeof(out.product_code));
    out.contract_type = readAsciiChar(bytes + 32);
    readAsciiFixed(bytes + 33,  3,  out.trading_currency, sizeof(out.trading_currency));
    readAsciiFixed(bytes + 36,  12, out.contract_code, sizeof(out.contract_code));
    out.expiry_date  = readLeUint32(bytes + 48);
    out.prompt_type  = readAsciiChar(bytes + 52);
    out.strike_price = readLeInt64(bytes + 53);
    out.option_type  = readAsciiChar(bytes + 61);
    out.exercise_style = readLeInt8(bytes + 62);
    readAsciiFixed(bytes + 63,  6,  out.prompt_date_label, sizeof(out.prompt_date_label));
    readAsciiFixed(bytes + 69,  2,  out.price_code, sizeof(out.price_code));
    readAsciiFixed(bytes + 71,  12, out.isin, sizeof(out.isin));
    readAsciiFixed(bytes + 83,  6,  out.cfi_code, sizeof(out.cfi_code));
    readAsciiFixed(bytes + 89,  4,  out.market_code, sizeof(out.market_code));
    readAsciiFixed(bytes + 93,  12, out.market_segment_code, sizeof(out.market_segment_code));
    out.tick_size_id      = readLeUint32(bytes + 105);
    out.lot_size          = readLeUint64(bytes + 109);
    out.lot_size_type     = readAsciiChar(bytes + 117);
    out.last_trading_date = readLeUint32(bytes + 118);
    out.settlement_type   = readAsciiChar(bytes + 122);
    out.settlement_pricing_method = readAsciiChar(bytes + 123);
    out.underlying_type   = readAsciiChar(bytes + 124);
    return true;
}

bool decodeStrategyDef(const uint8_t* bytes, uint16_t size, StrategyDefMsg& out) noexcept {
    if (!checkHeader(bytes, size, kMsgTypeStrategyDef, StrategyDefMsg::kHeaderSize)) {
        return false;
    }
    const uint32_t leg_count = readLeUint32(bytes + 83);
    if (leg_count > StrategyDefMsg::kMaxInlineLegs) {
        return false;
    }
    const uint64_t expected_bytes =
        static_cast<uint64_t>(StrategyDefMsg::kHeaderSize) +
        static_cast<uint64_t>(leg_count) * StrategyLegDef::kByteSize;
    if (expected_bytes != size) {
        return false;
    }

    readAsciiFixed(bytes + 4,  2,  out.trading_venue, sizeof(out.trading_venue));
    out.tradable_instrument_id        = readLeUint64(bytes + 6);
    out.merged_tradable_instrument_id = readLeUint64(bytes + 14);
    readAsciiFixed(bytes + 22, 2,  out.product_code, sizeof(out.product_code));
    out.contract_type = readAsciiChar(bytes + 24);
    readAsciiFixed(bytes + 25, 3,  out.trading_currency, sizeof(out.trading_currency));
    out.strategy_type_code = readLeUint32(bytes + 28);
    readAsciiFixed(bytes + 32, 12, out.contract_code, sizeof(out.contract_code));
    out.exercise_style = readLeInt8(bytes + 44);
    readAsciiFixed(bytes + 45, 2,  out.price_code, sizeof(out.price_code));
    readAsciiFixed(bytes + 47, 4,  out.market_code, sizeof(out.market_code));
    readAsciiFixed(bytes + 51, 12, out.market_segment_code, sizeof(out.market_segment_code));
    out.tick_size_id      = readLeUint32(bytes + 63);
    out.lot_size          = readLeUint64(bytes + 67);
    out.lot_size_type     = readAsciiChar(bytes + 75);
    out.last_trading_date = readLeUint32(bytes + 76);
    out.settlement_type   = readAsciiChar(bytes + 80);
    out.settlement_pricing_method = readAsciiChar(bytes + 81);
    out.underlying_type   = readAsciiChar(bytes + 82);
    out.strategy_leg_count = leg_count;

    size_t off = StrategyDefMsg::kHeaderSize;
    for (uint32_t i = 0; i < leg_count; ++i) {
        StrategyLegDef& leg = out.legs[i];
        leg.leg_number                 = readLeUint32(bytes + off + 0);
        leg.leg_buy_sell               = readAsciiChar(bytes + off + 4);
        leg.leg_ratio                  = readLeUint64(bytes + off + 5);
        leg.leg_delta_hedge_price      = readLeInt64(bytes + off + 13);
        leg.leg_tradable_instrument_id = readLeUint64(bytes + off + 21);
        off += StrategyLegDef::kByteSize;
    }
    return true;
}

bool decodePriceLimits(const uint8_t* bytes, uint16_t size, PriceLimitsMsg& out) noexcept {
    if (!checkHeader(bytes, size, kMsgTypePriceLimits, PriceLimitsMsg::kFixedSize) ||
        size != PriceLimitsMsg::kFixedSize) {
        return false;
    }
    out.tradable_instrument_id = readLeUint64(bytes + 4);
    out.upper_price_limit      = readLeInt64(bytes + 12);
    out.lower_price_limit      = readLeInt64(bytes + 20);
    out.transaction_time       = readLeUint64(bytes + 28);
    return true;
}

bool decodeInstrumentDef(const uint8_t* bytes, uint16_t size, InstrumentDefMsg& out) noexcept {
    if (!checkHeader(bytes, size, kMsgTypeInstrumentDef, InstrumentDefMsg::kFixedSize) ||
        size != InstrumentDefMsg::kFixedSize) {
        return false;
    }
    out.instrument_id = readLeUint64(bytes + 4);
    readAsciiFixed(bytes + 12, 40, out.name, sizeof(out.name));
    readAsciiFixed(bytes + 52, 12, out.contract_code, sizeof(out.contract_code));
    out.underlying_instrument_id = readLeUint64(bytes + 64);
    out.expiry_date  = readLeUint32(bytes + 72);
    out.strike_price = readLeInt64(bytes + 76);
    out.option_type  = readAsciiChar(bytes + 84);
    readAsciiFixed(bytes + 85, 6,  out.cfi_code, sizeof(out.cfi_code));
    readAsciiFixed(bytes + 91, 12, out.isin, sizeof(out.isin));
    return true;
}

bool decodeTradableInstrumentDef(const uint8_t* bytes, uint16_t size, TradableInstrumentDefMsg& out) noexcept {
    if (!checkHeader(bytes, size, kMsgTypeTradableInstrumentDef, TradableInstrumentDefMsg::kHeaderSize)) {
        return false;
    }
    const uint16_t record_count = readLeUint16(bytes + 132);
    if (record_count > TradableInstrumentDefMsg::kMaxInlineLegs) {
        return false;
    }
    const uint64_t expected_bytes =
        static_cast<uint64_t>(TradableInstrumentDefMsg::kHeaderSize) +
        static_cast<uint64_t>(record_count) * StrategyLegDef::kByteSize;
    if (expected_bytes != size) {
        return false;
    }

    out.tradable_instrument_id = readLeUint64(bytes + 4);
    out.instrument_id          = readLeUint64(bytes + 12);
    readAsciiFixed(bytes + 20, 2,  out.trading_venue, sizeof(out.trading_venue));
    out.business_days_to_expiry = readLeUint32(bytes + 22);
    out.last_trading_date       = readLeUint32(bytes + 26);
    out.tick_size_id            = readLeUint32(bytes + 30);
    readAsciiFixed(bytes + 34, 12, out.contract_code, sizeof(out.contract_code));
    out.contract_type   = readAsciiChar(bytes + 46);
    out.instrument_type = readAsciiChar(bytes + 47);
    readAsciiFixed(bytes + 48, 3,  out.trading_currency, sizeof(out.trading_currency));
    readAsciiFixed(bytes + 51, 4,  out.market_code, sizeof(out.market_code));
    readAsciiFixed(bytes + 55, 12, out.market_segment_code, sizeof(out.market_segment_code));
    readAsciiFixed(bytes + 67, 2,  out.product_code, sizeof(out.product_code));
    out.underlying_tradable_instrument_id = readLeUint64(bytes + 69);
    out.settlement_date                   = readLeUint32(bytes + 77);
    out.expiry_date                       = readLeUint32(bytes + 81);
    out.option_type                       = readAsciiChar(bytes + 85);
    out.strike_price                      = readLeInt64(bytes + 86);
    readAsciiFixed(bytes + 94,  6,  out.cfi_code, sizeof(out.cfi_code));
    readAsciiFixed(bytes + 100, 12, out.isin, sizeof(out.isin));
    out.trade_at_reference = readLeUint8(bytes + 112);
    readAsciiFixed(bytes + 113, 2, out.price_code, sizeof(out.price_code));
    readAsciiFixed(bytes + 115, 6, out.prompt_date_label, sizeof(out.prompt_date_label));
    out.prompt_type                     = readAsciiChar(bytes + 121);
    out.option_strike_relative_position = readLeUint32(bytes + 122);
    out.strategy_type_code              = readLeUint32(bytes + 126);
    out.remaining_records               = readLeUint16(bytes + 130);
    out.record_count                    = record_count;
    out.strategy_leg_count              = readLeUint32(bytes + 134);

    size_t off = TradableInstrumentDefMsg::kHeaderSize;
    for (uint16_t i = 0; i < record_count; ++i) {
        StrategyLegDef& leg = out.legs[i];
        leg.leg_number                 = readLeUint32(bytes + off + 0);
        leg.leg_buy_sell               = readAsciiChar(bytes + off + 4);
        leg.leg_ratio                  = readLeUint64(bytes + off + 5);
        leg.leg_delta_hedge_price      = readLeInt64(bytes + off + 13);
        leg.leg_tradable_instrument_id = readLeUint64(bytes + off + 21);
        off += StrategyLegDef::kByteSize;
    }
    return true;
}

bool decodeMarketStateContract(const uint8_t* bytes, uint16_t size, MarketStateContractMsg& out) noexcept {
    if (!checkHeader(bytes, size, kMsgTypeMarketStateContract, MarketStateContractMsg::kFixedSize) ||
        size != MarketStateContractMsg::kFixedSize) {
        return false;
    }
    readAsciiFixed(bytes + 4,  2,  out.trading_venue, sizeof(out.trading_venue));
    out.time_of_event = readLeUint64(bytes + 6);
    readAsciiFixed(bytes + 14, 12, out.contract_code, sizeof(out.contract_code));
    out.trading_state           = readLeUint8(bytes + 26);
    out.start_time              = readLeUint64(bytes + 27);
    out.end_time                = readLeUint64(bytes + 35);
    out.trading_state_condition = readAsciiChar(bytes + 43);
    return true;
}

bool decodeMarketStateInstrument(const uint8_t* bytes, uint16_t size, MarketStateInstrumentMsg& out) noexcept {
    if (!checkHeader(bytes, size, kMsgTypeMarketStateInstrument, MarketStateInstrumentMsg::kFixedSize) ||
        size != MarketStateInstrumentMsg::kFixedSize) {
        return false;
    }
    readAsciiFixed(bytes + 4, 2, out.trading_venue, sizeof(out.trading_venue));
    out.time_of_event           = readLeUint64(bytes + 6);
    out.tradable_instrument_id  = readLeUint64(bytes + 14);
    out.timetable_control_type  = readAsciiChar(bytes + 22);
    out.trading_state           = readLeUint8(bytes + 23);
    out.start_time              = readLeUint64(bytes + 24);
    out.end_time                = readLeUint64(bytes + 32);
    out.trading_state_condition = readAsciiChar(bytes + 40);
    return true;
}

bool decodeIndicativeOpeningPrice(const uint8_t* bytes, uint16_t size, IndicativeOpeningPriceMsg& out) noexcept {
    if (!checkHeader(bytes, size, kMsgTypeIndicativeOpeningPrice, IndicativeOpeningPriceMsg::kFixedSize) ||
        size != IndicativeOpeningPriceMsg::kFixedSize) {
        return false;
    }
    readAsciiFixed(bytes + 4, 2, out.trading_venue, sizeof(out.trading_venue));
    out.time_of_event                = readLeUint64(bytes + 6);
    out.tradable_instrument_id       = readLeUint64(bytes + 14);
    out.indicative_opening_price     = readLeInt64(bytes + 22);
    out.indicative_opening_volume    = readLeUint32(bytes + 30);
    out.indicative_opening_mid_price = readLeInt64(bytes + 34);
    return true;
}

bool decodeTopOfBook(const uint8_t* bytes, uint16_t size, TopOfBookMsg& out) noexcept {
    if (!checkHeader(bytes, size, kMsgTypeTopOfBook, TopOfBookMsg::kFixedSize) ||
        size != TopOfBookMsg::kFixedSize) {
        return false;
    }
    readAsciiFixed(bytes + 4, 2, out.trading_venue, sizeof(out.trading_venue));
    out.time_of_event              = readLeUint64(bytes + 6);
    out.tradable_instrument_id     = readLeUint64(bytes + 14);
    out.aggregate_bid_volume       = readLeUint64(bytes + 22);
    out.aggregate_ask_volume       = readLeUint64(bytes + 30);
    out.bid_price                  = readLeInt64(bytes + 38);
    out.ask_price                  = readLeInt64(bytes + 46);
    out.number_bid_explicit_orders = readLeUint32(bytes + 54);
    out.bid_qty_explicit_orders    = readLeUint64(bytes + 58);
    out.number_ask_explicit_orders = readLeUint32(bytes + 66);
    out.ask_qty_explicit_orders    = readLeUint64(bytes + 70);
    out.number_bid_implied_orders  = readLeUint32(bytes + 78);
    out.bid_qty_implied_orders     = readLeUint64(bytes + 82);
    out.number_ask_implied_orders  = readLeUint32(bytes + 90);
    out.ask_qty_implied_orders     = readLeUint64(bytes + 94);
    return true;
}

bool decodeAggregateOrderBook(const uint8_t* bytes, uint16_t size, AggregateOrderBookMsg& out) noexcept {
    if (!checkHeader(bytes, size, kMsgTypeAggregateOrderBook, AggregateOrderBookMsg::kHeaderSize)) {
        return false;
    }
    const uint8_t no_entries = readLeUint8(bytes + 22);
    if (no_entries > AggregateOrderBookMsg::kMaxInlineEntries) {
        return false;
    }
    const uint64_t expected_bytes =
        static_cast<uint64_t>(AggregateOrderBookMsg::kHeaderSize) +
        static_cast<uint64_t>(no_entries) * AggBookEntry::kByteSize;
    if (expected_bytes != size) {
        return false;
    }

    readAsciiFixed(bytes + 4, 2, out.trading_venue, sizeof(out.trading_venue));
    out.time_of_event          = readLeUint64(bytes + 6);
    out.tradable_instrument_id = readLeUint64(bytes + 14);
    out.no_entries             = no_entries;

    size_t off = AggregateOrderBookMsg::kHeaderSize;
    for (uint8_t i = 0; i < no_entries; ++i) {
        AggBookEntry& e = out.entries[i];
        e.aggregate_volume             = readLeUint64(bytes + off + 0);
        e.price                        = readLeInt64(bytes + off + 8);
        e.number_of_explicit_orders    = readLeUint32(bytes + off + 16);
        e.total_qty_of_explicit_orders = readLeUint64(bytes + off + 20);
        e.number_of_implied_orders     = readLeUint32(bytes + off + 28);
        e.total_qty_of_implied_orders  = readLeUint64(bytes + off + 32);
        e.buy_sell                     = readAsciiChar(bytes + off + 40);
        e.price_level                  = readLeUint8(bytes + off + 41);
        e.update_action                = readLeUint8(bytes + off + 42);
        off += AggBookEntry::kByteSize;
    }
    return true;
}

bool decodeOrderBookClear(const uint8_t* bytes, uint16_t size, OrderBookClearMsg& out) noexcept {
    if (!checkHeader(bytes, size, kMsgTypeOrderBookClear, OrderBookClearMsg::kFixedSize) ||
        size != OrderBookClearMsg::kFixedSize) {
        return false;
    }
    readAsciiFixed(bytes + 4, 2, out.trading_venue, sizeof(out.trading_venue));
    out.time_of_event          = readLeUint64(bytes + 6);
    out.tradable_instrument_id = readLeUint64(bytes + 14);
    return true;
}

bool decodeQuoteRequest(const uint8_t* bytes, uint16_t size, QuoteRequestMsg& out) noexcept {
    if (!checkHeader(bytes, size, kMsgTypeQuoteRequest, QuoteRequestMsg::kFixedSize) ||
        size != QuoteRequestMsg::kFixedSize) {
        return false;
    }
    readAsciiFixed(bytes + 4, 2, out.trading_venue, sizeof(out.trading_venue));
    out.time_of_event          = readLeUint64(bytes + 6);
    out.tradable_instrument_id = readLeUint64(bytes + 14);
    out.quote_request_type     = readLeUint8(bytes + 22);
    out.buy_sell               = readAsciiChar(bytes + 23);
    out.volume                 = readLeUint32(bytes + 24);
    return true;
}

bool decodeMarketDataTrade(const uint8_t* bytes, uint16_t size, MarketDataTradeMsg& out) noexcept {
    if (!checkHeader(bytes, size, kMsgTypeMarketDataTrade, MarketDataTradeMsg::kHeaderSize)) {
        return false;
    }
    const uint16_t record_count = readLeUint16(bytes + 57);
    if (record_count > MarketDataTradeMsg::kMaxInlineLegs) {
        return false;
    }
    const uint64_t expected_bytes =
        static_cast<uint64_t>(MarketDataTradeMsg::kHeaderSize) +
        static_cast<uint64_t>(record_count) * TradeLegRecord::kByteSize;
    if (expected_bytes != size) {
        return false;
    }

    out.time_of_event          = readLeUint64(bytes + 4);
    out.tradable_instrument_id = readLeUint64(bytes + 12);
    readAsciiFixed(bytes + 20, 2, out.trading_venue, sizeof(out.trading_venue));
    out.matched_time           = readLeUint64(bytes + 22);
    readAsciiFixed(bytes + 30, 2, out.ring_session, sizeof(out.ring_session));
    out.trade_cancel_flag      = readLeUint8(bytes + 32);
    out.price                  = readLeInt64(bytes + 33);
    out.volume                 = readLeUint32(bytes + 41);
    out.match_id               = readLeUint64(bytes + 45);
    out.trade_at_reference_price_type = readAsciiChar(bytes + 53);
    out.sub_type_of_trade      = readLeUint8(bytes + 54);
    out.remaining_records      = readLeUint16(bytes + 55);
    out.record_count           = record_count;
    out.strategy_leg_count     = readLeUint32(bytes + 59);

    size_t off = MarketDataTradeMsg::kHeaderSize;
    for (uint16_t i = 0; i < record_count; ++i) {
        TradeLegRecord& l = out.legs[i];
        l.leg_price                   = readLeInt64(bytes + off + 0);
        l.leg_volume                  = readLeUint32(bytes + off + 8);
        l.leg_match_id                = readLeUint64(bytes + off + 12);
        l.leg_trade_at_ref_price_type = readAsciiChar(bytes + off + 20);
        off += TradeLegRecord::kByteSize;
    }
    return true;
}

bool decodeTradeStatsEod(const uint8_t* bytes, uint16_t size, TradeStatsEodMsg& out) noexcept {
    if (!checkHeader(bytes, size, kMsgTypeTradeStatsEod, TradeStatsEodMsg::kFixedSize) ||
        size != TradeStatsEodMsg::kFixedSize) {
        return false;
    }
    readAsciiFixed(bytes + 4, 2, out.trading_venue, sizeof(out.trading_venue));
    out.time_of_event          = readLeUint64(bytes + 6);
    out.tradable_instrument_id = readLeUint64(bytes + 14);
    out.open_price             = readLeInt64(bytes + 22);
    out.trade_high             = readLeInt64(bytes + 30);
    out.trade_low              = readLeInt64(bytes + 38);
    out.closing_price          = readLeInt64(bytes + 46);
    return true;
}

namespace {

bool decodeOrderAddAmendImpl(const uint8_t* bytes,
                             uint16_t size,
                             uint16_t expected_type,
                             OrderAddAmendMsg& out) noexcept {
    if (!checkHeader(bytes, size, expected_type, OrderAddAmendMsg::kFixedSize) ||
        size != OrderAddAmendMsg::kFixedSize) {
        return false;
    }
    readAsciiFixed(bytes + 4, 2, out.trading_venue, sizeof(out.trading_venue));
    out.time_of_event          = readLeUint64(bytes + 6);
    out.t1                     = readLeUint64(bytes + 14);
    out.t2                     = readLeUint64(bytes + 22);
    out.t3                     = readLeUint64(bytes + 30);
    out.tradable_instrument_id = readLeUint64(bytes + 38);
    out.order_id               = readLeUint64(bytes + 46);
    out.buy_sell               = readAsciiChar(bytes + 54);
    out.volume                 = readLeUint32(bytes + 55);
    out.price                  = readLeInt64(bytes + 59);
    out.order_book_position    = readLeUint32(bytes + 67);
    return true;
}

bool decodePositionBandSection(const uint8_t* bytes,
                               uint16_t size,
                               size_t& cursor,
                               uint32_t band_count,
                               std::vector<PositionBandGroup>& out_bands) noexcept {
    out_bands.clear();
    if (static_cast<uint64_t>(band_count) * PositionBandGroup::kHeaderSize >
        static_cast<uint64_t>(size - cursor)) {
        return false;
    }
    out_bands.reserve(band_count);
    for (uint32_t i = 0; i < band_count; ++i) {
        if (cursor + PositionBandGroup::kHeaderSize > size) {
            out_bands.clear();
            return false;
        }
        PositionBandGroup grp{};
        grp.lower_value       = readLeInt64(bytes + cursor + 0);
        grp.upper_value       = readLeInt64(bytes + cursor + 8);
        grp.prompt_date_count = readLeUint32(bytes + cursor + 16);
        cursor += PositionBandGroup::kHeaderSize;

        if (static_cast<uint64_t>(grp.prompt_date_count) * PositionPromptEntry::kByteSize >
            static_cast<uint64_t>(size - cursor)) {
            out_bands.clear();
            return false;
        }
        grp.prompts.reserve(grp.prompt_date_count);
        for (uint32_t k = 0; k < grp.prompt_date_count; ++k) {
            PositionPromptEntry pe{};
            readAsciiFixed(bytes + cursor + 0, 6, pe.prompt_date_label, sizeof(pe.prompt_date_label));
            pe.expiry_date       = readLeUint32(bytes + cursor + 6);
            pe.participant_count = readLeUint32(bytes + cursor + 10);
            cursor += PositionPromptEntry::kByteSize;
            grp.prompts.push_back(pe);
        }
        out_bands.push_back(std::move(grp));
    }
    return true;
}

} // namespace

bool decodeOrderAdd(const uint8_t* bytes, uint16_t size, OrderAddAmendMsg& out) noexcept {
    return decodeOrderAddAmendImpl(bytes, size, kMsgTypeOrderAdd, out);
}

bool decodeOrderAmend(const uint8_t* bytes, uint16_t size, OrderAddAmendMsg& out) noexcept {
    return decodeOrderAddAmendImpl(bytes, size, kMsgTypeOrderAmend, out);
}

bool decodeOrderCancel(const uint8_t* bytes, uint16_t size, OrderCancelMsg& out) noexcept {
    if (!checkHeader(bytes, size, kMsgTypeOrderCancel, OrderCancelMsg::kFixedSize) ||
        size != OrderCancelMsg::kFixedSize) {
        return false;
    }
    readAsciiFixed(bytes + 4, 2, out.trading_venue, sizeof(out.trading_venue));
    out.time_of_event          = readLeUint64(bytes + 6);
    out.t1                     = readLeUint64(bytes + 14);
    out.t2                     = readLeUint64(bytes + 22);
    out.t3                     = readLeUint64(bytes + 30);
    out.tradable_instrument_id = readLeUint64(bytes + 38);
    out.order_id               = readLeUint64(bytes + 46);
    out.buy_sell               = readAsciiChar(bytes + 54);
    return true;
}

bool decodeOrderExecuted(const uint8_t* bytes, uint16_t size, OrderExecutedMsg& out) noexcept {
    if (!checkHeader(bytes, size, kMsgTypeOrderExecuted, OrderExecutedMsg::kHeaderSize)) {
        return false;
    }
    const uint32_t leg_count = readLeUint32(bytes + 53);
    if (leg_count > OrderExecutedMsg::kMaxInlineLegs) {
        return false;
    }
    const uint64_t expected_bytes =
        static_cast<uint64_t>(OrderExecutedMsg::kHeaderSize) +
        static_cast<uint64_t>(leg_count) * OrderExecutedLeg::kByteSize;
    if (expected_bytes != size) {
        return false;
    }

    readAsciiFixed(bytes + 4, 2, out.trading_venue, sizeof(out.trading_venue));
    out.time_of_event          = readLeUint64(bytes + 6);
    out.tradable_instrument_id = readLeUint64(bytes + 14);
    out.price                  = readLeInt64(bytes + 22);
    out.volume                 = readLeUint32(bytes + 30);
    out.order_id               = readLeUint64(bytes + 34);
    out.match_id               = readLeUint64(bytes + 42);
    out.trade_cancel_flag      = readLeUint8(bytes + 50);
    out.sub_type_of_trade      = readLeUint8(bytes + 51);
    out.trade_buy_sell         = readAsciiChar(bytes + 52);
    out.strategy_leg_count     = leg_count;

    size_t off = OrderExecutedMsg::kHeaderSize;
    for (uint32_t i = 0; i < leg_count; ++i) {
        OrderExecutedLeg& leg = out.legs[i];
        leg.leg_tradable_instrument_id = readLeUint64(bytes + off + 0);
        leg.leg_buy_sell               = readAsciiChar(bytes + off + 8);
        leg.leg_price                  = readLeInt64(bytes + off + 9);
        leg.leg_volume                 = readLeUint32(bytes + off + 17);
        leg.leg_match_id               = readLeUint64(bytes + off + 21);
        off += OrderExecutedLeg::kByteSize;
    }
    return true;
}

bool decodeTradeStatsIntraday(const uint8_t* bytes, uint16_t size, TradeStatsIntradayMsg& out) noexcept {
    if (!checkHeader(bytes, size, kMsgTypeTradeStatsIntraday, TradeStatsIntradayMsg::kFixedSize) ||
        size != TradeStatsIntradayMsg::kFixedSize) {
        return false;
    }
    readAsciiFixed(bytes + 4, 2, out.trading_venue, sizeof(out.trading_venue));
    out.time_of_event          = readLeUint64(bytes + 6);
    out.tradable_instrument_id = readLeUint64(bytes + 14);
    out.open_price             = readLeInt64(bytes + 22);
    out.trade_high             = readLeInt64(bytes + 30);
    out.trade_low              = readLeInt64(bytes + 38);
    return true;
}

bool decodeMarketStateProduct(const uint8_t* bytes, uint16_t size, MarketStateProductMsg& out) noexcept {
    if (!checkHeader(bytes, size, kMsgTypeMarketStateProduct, MarketStateProductMsg::kFixedSize) ||
        size != MarketStateProductMsg::kFixedSize) {
        return false;
    }
    readAsciiFixed(bytes + 4, 2, out.trading_venue, sizeof(out.trading_venue));
    out.time_of_event = readLeUint64(bytes + 6);
    readAsciiFixed(bytes + 14, 2, out.product_code, sizeof(out.product_code));
    out.trading_state = readLeUint8(bytes + 16);
    readAsciiFixed(bytes + 17, 2, out.ring_session, sizeof(out.ring_session));
    return true;
}

bool decodeMarketDataOrder(const uint8_t* bytes, uint16_t size, MarketDataOrderMsg& out) noexcept {
    if (!checkHeader(bytes, size, kMsgTypeMarketDataOrder, MarketDataOrderMsg::kHeaderSize)) {
        return false;
    }
    const uint16_t record_count = readLeUint16(bytes + 43);
    if (record_count > MarketDataOrderMsg::kMaxInlineLegs) {
        return false;
    }
    const uint64_t expected_bytes =
        static_cast<uint64_t>(MarketDataOrderMsg::kHeaderSize) +
        static_cast<uint64_t>(record_count) * MarketDataOrderLeg::kByteSize;
    if (expected_bytes != size) {
        return false;
    }

    out.time_of_event          = readLeUint64(bytes + 4);
    out.tradable_instrument_id = readLeUint64(bytes + 12);
    readAsciiFixed(bytes + 20, 2, out.trading_venue, sizeof(out.trading_venue));
    readAsciiFixed(bytes + 22, 2, out.ring_session, sizeof(out.ring_session));
    readAsciiFixed(bytes + 24, 2, out.cancellation_reason, sizeof(out.cancellation_reason));
    readAsciiFixed(bytes + 26, 2, out.product_code, sizeof(out.product_code));
    out.buy_sell               = readAsciiChar(bytes + 28);
    out.price                  = readLeInt64(bytes + 29);
    out.volume                 = readLeUint32(bytes + 37);
    out.remaining_records      = readLeUint16(bytes + 41);
    out.record_count           = record_count;
    out.strategy_leg_count     = readLeUint32(bytes + 45);

    size_t off = MarketDataOrderMsg::kHeaderSize;
    for (uint16_t i = 0; i < record_count; ++i) {
        MarketDataOrderLeg& leg = out.legs[i];
        leg.leg_buy_sell = readAsciiChar(bytes + off + 0);
        leg.leg_price    = readLeInt64(bytes + off + 1);
        leg.leg_volume   = readLeUint32(bytes + off + 9);
        off += MarketDataOrderLeg::kByteSize;
    }
    return true;
}

bool decodeIndicativeTradePrice(const uint8_t* bytes, uint16_t size, IndicativeTradePriceMsg& out) noexcept {
    if (!checkHeader(bytes, size, kMsgTypeIndicativeTradePrice, IndicativeTradePriceMsg::kFixedSize) ||
        size != IndicativeTradePriceMsg::kFixedSize) {
        return false;
    }
    out.time_of_event          = readLeUint64(bytes + 4);
    out.tradable_instrument_id = readLeUint64(bytes + 12);
    readAsciiFixed(bytes + 20, 2, out.trading_venue, sizeof(out.trading_venue));
    readAsciiFixed(bytes + 22, 2, out.ring_session, sizeof(out.ring_session));
    out.indicative_price_type  = readLeUint8(bytes + 24);
    out.indicative_trade_price = readLeInt64(bytes + 25);
    return true;
}

bool decodeReferencePrice(const uint8_t* bytes, uint16_t size, ReferencePriceMsg& out) noexcept {
    if (!checkHeader(bytes, size, kMsgTypeReferencePrice, ReferencePriceMsg::kFixedSize) ||
        (size != ReferencePriceMsg::kFixedSize && size != ReferencePriceMsg::kAltFixedSize)) {
        return false;
    }
    out.time_of_event = readLeUint64(bytes + 4);
    out.category      = readAsciiChar(bytes + 12);
    readAsciiFixed(bytes + 13, 32, out.price_type, sizeof(out.price_type));
    readAsciiFixed(bytes + 45, 12, out.price_status, sizeof(out.price_status));
    out.business_date = readLeUint32(bytes + 57);
    out.instrument_id = readLeUint64(bytes + 61);
    readAsciiFixed(bytes + 69, 2, out.product_code, sizeof(out.product_code));
    readAsciiFixed(bytes + 71, 3, out.currency_code, sizeof(out.currency_code));
    out.bid           = readLeInt64(bytes + 74);
    out.price         = readLeInt64(bytes + 82);
    out.ask           = readLeInt64(bytes + 90);
    // If size == 102 (Appendix E example length), trailing 4 bytes [98..101] are ignored.
    return true;
}

bool decodeReferenceForwardCurvePrice(const uint8_t* bytes,
                                      uint16_t size,
                                      ReferenceForwardCurvePriceMsg& out) noexcept {
    if (!checkHeader(bytes, size, kMsgTypeReferenceForwardCurvePrice, ReferenceForwardCurvePriceMsg::kHeaderSize)) {
        return false;
    }
    const uint16_t record_count = readLeUint16(bytes + 35);
    if (record_count > ReferenceForwardCurvePriceMsg::kMaxInlineRecords) {
        return false;
    }
    const uint64_t expected_bytes =
        static_cast<uint64_t>(ReferenceForwardCurvePriceMsg::kHeaderSize) +
        static_cast<uint64_t>(record_count) * ForwardCurveRecord::kByteSize;
    if (expected_bytes != size) {
        return false;
    }

    out.time_of_event = readLeUint64(bytes + 4);
    out.business_date = readLeUint32(bytes + 12);
    readAsciiFixed(bytes + 16, 2,  out.product_code, sizeof(out.product_code));
    readAsciiFixed(bytes + 18, 12, out.price_status, sizeof(out.price_status));
    readAsciiFixed(bytes + 30, 3,  out.currency_code, sizeof(out.currency_code));
    out.remaining_records = readLeUint16(bytes + 33);
    out.record_count      = record_count;

    size_t off = ReferenceForwardCurvePriceMsg::kHeaderSize;
    for (uint16_t i = 0; i < record_count; ++i) {
        ForwardCurveRecord& r = out.records[i];
        r.price         = readLeInt64(bytes + off + 0);
        r.prompt_date_1 = readLeUint32(bytes + off + 8);
        readAsciiFixed(bytes + off + 12, 6, r.prompt_date_label_1, sizeof(r.prompt_date_label_1));
        r.prompt_date_2 = readLeUint32(bytes + off + 18);
        readAsciiFixed(bytes + off + 22, 6, r.prompt_date_label_2, sizeof(r.prompt_date_label_2));
        off += ForwardCurveRecord::kByteSize;
    }
    return true;
}

bool decodeReferenceFxRate(const uint8_t* bytes, uint16_t size, ReferenceFxRateMsg& out) noexcept {
    if (!checkHeader(bytes, size, kMsgTypeReferenceFxRate, ReferenceFxRateMsg::kFixedSize) ||
        size != ReferenceFxRateMsg::kFixedSize) {
        return false;
    }
    out.category = readAsciiChar(bytes + 4);
    readAsciiFixed(bytes + 5, 2, out.type, sizeof(out.type));
    out.business_date = readLeUint32(bytes + 7);
    out.maturity_date = readLeUint32(bytes + 11);
    readAsciiFixed(bytes + 15, 3, out.base_currency_code, sizeof(out.base_currency_code));
    readAsciiFixed(bytes + 18, 3, out.target_currency_code, sizeof(out.target_currency_code));
    out.conversion_rate = readLeInt64(bytes + 21);
    return true;
}

bool decodeReferenceVolatilityPrice(const uint8_t* bytes,
                                    uint16_t size,
                                    ReferenceVolatilityPriceMsg& out) noexcept {
    if (!checkHeader(bytes, size, kMsgTypeReferenceVolatilityPrice, ReferenceVolatilityPriceMsg::kHeaderSize)) {
        return false;
    }
    const uint16_t record_count = readLeUint16(bytes + 34);
    if (record_count > ReferenceVolatilityPriceMsg::kMaxInlineRecords) {
        return false;
    }
    const uint64_t expected_bytes =
        static_cast<uint64_t>(ReferenceVolatilityPriceMsg::kHeaderSize) +
        static_cast<uint64_t>(record_count) * VolatilityPointRecord::kByteSize;
    if (expected_bytes != size) {
        return false;
    }

    out.time_of_event = readLeUint64(bytes + 4);
    out.business_date = readLeUint32(bytes + 12);
    readAsciiFixed(bytes + 16, 12, out.contract_code, sizeof(out.contract_code));
    out.expiry_date       = readLeUint32(bytes + 28);
    out.remaining_records = readLeUint16(bytes + 32);
    out.record_count      = record_count;

    size_t off = ReferenceVolatilityPriceMsg::kHeaderSize;
    for (uint16_t i = 0; i < record_count; ++i) {
        VolatilityPointRecord& p = out.records[i];
        p.surface_domain  = readAsciiChar(bytes + off + 0);
        p.delta           = readLeInt64(bytes + off + 1);
        p.strike_price    = readLeInt64(bytes + off + 9);
        p.atm             = readLeUint8(bytes + off + 17);
        p.call_volatility = readLeInt64(bytes + off + 18);
        p.put_volatility  = readLeInt64(bytes + off + 26);
        p.call_premium    = readLeInt64(bytes + off + 34);
        p.put_premium     = readLeInt64(bytes + off + 42);
        off += VolatilityPointRecord::kByteSize;
    }
    return true;
}

bool decodeReferenceAuctionPrice(const uint8_t* bytes, uint16_t size, ReferenceAuctionPriceMsg& out) noexcept {
    out.price_types.clear();
    if (!checkHeader(bytes, size, kMsgTypeReferenceAuctionPrice, ReferenceAuctionPriceMsg::kHeaderSize)) {
        return false;
    }

    const uint16_t num_price_type = readLeUint16(bytes + 25);
    size_t cursor = ReferenceAuctionPriceMsg::kHeaderSize;
    if (static_cast<uint64_t>(num_price_type) * AuctionPriceTypeGroup::kHeaderSize >
        static_cast<uint64_t>(size - cursor)) {
        return false;
    }

    std::vector<AuctionPriceTypeGroup> groups;
    groups.reserve(num_price_type);
    for (uint16_t p = 0; p < num_price_type; ++p) {
        if (cursor + AuctionPriceTypeGroup::kHeaderSize > size) {
            return false;
        }
        AuctionPriceTypeGroup grp{};
        grp.auction_price_type  = readAsciiChar(bytes + cursor + 0);
        grp.num_currency_prices = readLeUint16(bytes + cursor + 1);
        cursor += AuctionPriceTypeGroup::kHeaderSize;

        if (static_cast<uint64_t>(grp.num_currency_prices) * AuctionCurrencyPrice::kByteSize >
            static_cast<uint64_t>(size - cursor)) {
            return false;
        }
        grp.currency_prices.reserve(grp.num_currency_prices);
        for (uint16_t c = 0; c < grp.num_currency_prices; ++c) {
            AuctionCurrencyPrice cp{};
            readAsciiFixed(bytes + cursor + 0, 3, cp.currency_code, sizeof(cp.currency_code));
            cp.price = readLeUint64(bytes + cursor + 3);
            cursor += AuctionCurrencyPrice::kByteSize;
            grp.currency_prices.push_back(cp);
        }
        groups.push_back(std::move(grp));
    }

    if (cursor != size) {
        return false;
    }

    out.time_of_event  = readLeUint64(bytes + 4);
    out.category       = readAsciiChar(bytes + 12);
    out.business_date  = readLeUint32(bytes + 13);
    readAsciiFixed(bytes + 17, 2, out.commodity, sizeof(out.commodity));
    readAsciiFixed(bytes + 19, 2, out.session, sizeof(out.session));
    out.bid_volume     = readLeUint16(bytes + 21);
    out.ask_volume     = readLeUint16(bytes + 23);
    out.num_price_type = num_price_type;
    out.price_types    = std::move(groups);
    return true;
}

bool decodeOpenInterest(const uint8_t* bytes, uint16_t size, OpenInterestMsg& out) noexcept {
    if (!checkHeader(bytes, size, kMsgTypeOpenInterest, OpenInterestMsg::kFixedSize) ||
        size != OpenInterestMsg::kFixedSize) {
        return false;
    }
    out.business_date = readLeUint32(bytes + 4);
    out.type          = readAsciiChar(bytes + 8);
    out.instrument_id = readLeUint64(bytes + 9);
    readAsciiFixed(bytes + 17, 2,  out.product_code, sizeof(out.product_code));
    readAsciiFixed(bytes + 19, 12, out.contract_code, sizeof(out.contract_code));
    out.contract_type = readAsciiChar(bytes + 31);
    out.volume        = readLeUint32(bytes + 32);
    return true;
}

bool decodeOpenInterestBand(const uint8_t* bytes, uint16_t size, OpenInterestBandMsg& out) noexcept {
    if (!checkHeader(bytes, size, kMsgTypeOpenInterestBand, OpenInterestBandMsg::kHeaderSize)) {
        return false;
    }
    const uint32_t band_count = readLeUint32(bytes + 26);
    if (band_count > OpenInterestBandMsg::kMaxInlineBands) {
        return false;
    }
    const uint64_t expected_bytes =
        static_cast<uint64_t>(OpenInterestBandMsg::kHeaderSize) +
        static_cast<uint64_t>(band_count) * OpenInterestDateBand::kByteSize;
    if (expected_bytes != size) {
        return false;
    }

    out.business_date = readLeUint32(bytes + 4);
    readAsciiFixed(bytes + 8,  2,  out.product_code, sizeof(out.product_code));
    readAsciiFixed(bytes + 10, 12, out.contract_code, sizeof(out.contract_code));
    out.contract_type = readAsciiChar(bytes + 22);
    readAsciiFixed(bytes + 23, 3,  out.currency_code, sizeof(out.currency_code));
    out.date_band_count = band_count;

    size_t off = OpenInterestBandMsg::kHeaderSize;
    for (uint32_t i = 0; i < band_count; ++i) {
        OpenInterestDateBand& b = out.bands[i];
        b.from_date = readLeUint32(bytes + off + 0);
        b.to_date   = readLeUint32(bytes + off + 4);
        b.volume    = readLeUint32(bytes + off + 8);
        off += OpenInterestDateBand::kByteSize;
    }
    return true;
}

bool decodePositionBand(const uint8_t* bytes, uint16_t size, PositionBandMsg& out) noexcept {
    out.long_bands.clear();
    out.short_bands.clear();
    if (!checkHeader(bytes, size, kMsgTypePositionBand, PositionBandMsg::kHeaderSize)) {
        return false;
    }

    const uint32_t long_count  = readLeUint32(bytes + 10);
    const uint32_t short_count = readLeUint32(bytes + 14);
    size_t cursor = PositionBandMsg::kHeaderSize;
    if ((static_cast<uint64_t>(long_count) + static_cast<uint64_t>(short_count)) *
            PositionBandGroup::kHeaderSize >
        static_cast<uint64_t>(size - cursor)) {
        return false;
    }

    std::vector<PositionBandGroup> long_groups;
    std::vector<PositionBandGroup> short_groups;
    if (!decodePositionBandSection(bytes, size, cursor, long_count, long_groups)) {
        return false;
    }
    if (!decodePositionBandSection(bytes, size, cursor, short_count, short_groups)) {
        return false;
    }
    if (cursor != size) {
        return false;
    }

    out.business_date = readLeUint32(bytes + 4);
    readAsciiFixed(bytes + 8, 2, out.product_code, sizeof(out.product_code));
    out.long_position_band_count  = long_count;
    out.short_position_band_count = short_count;
    out.long_bands  = std::move(long_groups);
    out.short_bands = std::move(short_groups);
    return true;
}

bool decodeWarrantBand(const uint8_t* bytes, uint16_t size, WarrantBandMsg& out) noexcept {
    if (!checkHeader(bytes, size, kMsgTypeWarrantBand, WarrantBandMsg::kHeaderSize)) {
        return false;
    }
    const uint32_t band_count = readLeUint32(bytes + 22);
    if (band_count > WarrantBandMsg::kMaxInlineBands) {
        return false;
    }
    const uint64_t expected_bytes =
        static_cast<uint64_t>(WarrantBandMsg::kHeaderSize) +
        static_cast<uint64_t>(band_count) * WarrantBandEntry::kByteSize;
    if (expected_bytes != size) {
        return false;
    }

    out.business_date = readLeUint32(bytes + 4);
    readAsciiFixed(bytes + 8,  4, out.type, sizeof(out.type));
    readAsciiFixed(bytes + 12, 2, out.product_code, sizeof(out.product_code));
    out.unreported_warrants = readLeInt64(bytes + 14);
    out.band_count          = band_count;

    size_t off = WarrantBandMsg::kHeaderSize;
    for (uint32_t i = 0; i < band_count; ++i) {
        WarrantBandEntry& b = out.bands[i];
        b.lower_value       = readLeInt64(bytes + off + 0);
        b.upper_value       = readLeInt64(bytes + off + 8);
        b.participant_count = readLeUint32(bytes + off + 16);
        off += WarrantBandEntry::kByteSize;
    }
    return true;
}

bool decodeTradingVolume(const uint8_t* bytes, uint16_t size, TradingVolumeMsg& out) noexcept {
    if (!checkHeader(bytes, size, kMsgTypeTradingVolume, TradingVolumeMsg::kFixedSize) ||
        size != TradingVolumeMsg::kFixedSize) {
        return false;
    }
    out.business_date    = readLeUint32(bytes + 4);
    out.trade_date       = readLeUint32(bytes + 8);
    out.calculation_type = readAsciiChar(bytes + 12);
    out.instrument_id    = readLeUint64(bytes + 13);
    readAsciiFixed(bytes + 21, 2,  out.product_code, sizeof(out.product_code));
    readAsciiFixed(bytes + 23, 12, out.contract_code, sizeof(out.contract_code));
    out.contract_type    = readAsciiChar(bytes + 35);
    out.volume           = readLeUint32(bytes + 36);
    return true;
}

bool decodeWarehouseStockMovement(const uint8_t* bytes, uint16_t size, WarehouseStockMovementMsg& out) noexcept {
    if (!checkHeader(bytes, size, kMsgTypeWarehouseStockMovement, WarehouseStockMovementMsg::kHeaderSize)) {
        return false;
    }
    const uint16_t record_count = readLeUint16(bytes + 22);
    if (record_count > WarehouseStockMovementMsg::kMaxInlineRecords) {
        return false;
    }
    const uint64_t expected_bytes =
        static_cast<uint64_t>(WarehouseStockMovementMsg::kHeaderSize) +
        static_cast<uint64_t>(record_count) * WarehouseStockRecord::kByteSize;
    if (expected_bytes != size) {
        return false;
    }

    out.report_date = readLeUint32(bytes + 4);
    readAsciiFixed(bytes + 8, 12, out.report_level, sizeof(out.report_level));
    out.remaining_records = readLeUint16(bytes + 20);
    out.record_count      = record_count;

    size_t off = WarehouseStockMovementMsg::kHeaderSize;
    for (uint16_t i = 0; i < record_count; ++i) {
        WarehouseStockRecord& r = out.records[i];
        readAsciiFixed(bytes + off + 0,  2, r.product_code, sizeof(r.product_code));
        readAsciiFixed(bytes + off + 2,  4, r.location, sizeof(r.location));
        readAsciiFixed(bytes + off + 6,  4, r.grade_code, sizeof(r.grade_code));
        readAsciiFixed(bytes + off + 10, 3, r.stock_status, sizeof(r.stock_status));
        r.stock_quantity = readLeInt32(bytes + off + 13);
        off += WarehouseStockRecord::kByteSize;
    }
    return true;
}

} // namespace lme::md
