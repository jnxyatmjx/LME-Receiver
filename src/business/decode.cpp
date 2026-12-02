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

} // namespace lme::md
