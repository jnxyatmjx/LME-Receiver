#pragma once

#include "lme/common.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace lme::md {

// Electronic, IOR, and PRM Business MsgType constants (Interface Spec 3.3 / 3.7 / 4.x / 5.x)
inline constexpr uint16_t kMsgTypeContractDef                = 300;
inline constexpr uint16_t kMsgTypeOutrightDef                = 301;
inline constexpr uint16_t kMsgTypeStrategyDef                = 302;
inline constexpr uint16_t kMsgTypeInstrumentDef              = 303;
inline constexpr uint16_t kMsgTypeTradableInstrumentDef      = 304;
inline constexpr uint16_t kMsgTypePriceLimits                = 305;
inline constexpr uint16_t kMsgTypeMarketStateProduct         = 310;
inline constexpr uint16_t kMsgTypeMarketStateContract        = 311;
inline constexpr uint16_t kMsgTypeMarketStateInstrument      = 312;
inline constexpr uint16_t kMsgTypeIndicativeOpeningPrice     = 320;
inline constexpr uint16_t kMsgTypeTopOfBook                  = 321;
inline constexpr uint16_t kMsgTypeAggregateOrderBook         = 322;
inline constexpr uint16_t kMsgTypeOrderAdd                   = 323;
inline constexpr uint16_t kMsgTypeOrderAmend                 = 324;
inline constexpr uint16_t kMsgTypeOrderCancel                = 325;
inline constexpr uint16_t kMsgTypeOrderExecuted              = 326;
inline constexpr uint16_t kMsgTypeOrderBookClear             = 327;
inline constexpr uint16_t kMsgTypeMarketDataOrder            = 328;
inline constexpr uint16_t kMsgTypeQuoteRequest               = 329;
inline constexpr uint16_t kMsgTypeIndicativeTradePrice       = 340;
inline constexpr uint16_t kMsgTypeMarketDataTrade            = 341;
inline constexpr uint16_t kMsgTypeOrderStatsIntraday         = 350;
inline constexpr uint16_t kMsgTypeTradeStatsEod              = 351;
inline constexpr uint16_t kMsgTypeTradeStatsIntraday         = 352;
inline constexpr uint16_t kMsgTypeReferencePrice             = 401;
inline constexpr uint16_t kMsgTypeReferenceForwardCurvePrice = 402;
inline constexpr uint16_t kMsgTypeReferenceFxRate            = 403;
inline constexpr uint16_t kMsgTypeReferenceVolatilityPrice   = 404;
inline constexpr uint16_t kMsgTypeReferenceAuctionPrice      = 405;
inline constexpr uint16_t kMsgTypeOpenInterest               = 420;
inline constexpr uint16_t kMsgTypeOpenInterestBand           = 421;
inline constexpr uint16_t kMsgTypePositionBand               = 422;
inline constexpr uint16_t kMsgTypeWarrantBand                = 423;
inline constexpr uint16_t kMsgTypeTradingVolume              = 424;
inline constexpr uint16_t kMsgTypeWarehouseStockMovement     = 426;

// Two's-complement Null sentinel bit-patterns per integer type (Interface Spec 3.1.1 / DESIGN 7.1).
// CRITICAL: 0 and negative prices are valid values (e.g. Carry spreads, TaS/TaR differentials) and
// MUST NEVER be treated as Null!
inline constexpr int8_t   kNullInt8   = static_cast<int8_t>(-128);                   // 0x80
inline constexpr int16_t  kNullInt16  = static_cast<int16_t>(-32768);                // 0x8000
inline constexpr int32_t  kNullInt32  = static_cast<int32_t>(0x80000000u);           // INT32_MIN
inline constexpr int64_t  kNullInt64  = static_cast<int64_t>(0x8000000000000000ULL); // INT64_MIN
inline constexpr uint8_t  kNullUint8  = 0xFFu;
inline constexpr uint16_t kNullUint16 = 0xFFFFu;
inline constexpr uint32_t kNullUint32 = 0xFFFFFFFFu;
inline constexpr uint64_t kNullUint64 = 0xFFFFFFFFFFFFFFFFULL;

// Implied decimal scales (Interface Spec 3.1.2 & 4.1.2.2)
inline constexpr int64_t  kPriceScale    = 1000000LL; // 6 implied decimals
inline constexpr uint64_t kLegRatioScale = 1000ULL;   // 3 implied decimals

constexpr bool isNullInt8(int8_t v) noexcept     { return v == kNullInt8; }
constexpr bool isNullInt16(int16_t v) noexcept   { return v == kNullInt16; }
constexpr bool isNullInt32(int32_t v) noexcept   { return v == kNullInt32; }
constexpr bool isNullInt64(int64_t v) noexcept   { return v == kNullInt64; }
constexpr bool isNullUint8(uint8_t v) noexcept   { return v == kNullUint8; }
constexpr bool isNullUint16(uint16_t v) noexcept { return v == kNullUint16; }
constexpr bool isNullUint32(uint32_t v) noexcept { return v == kNullUint32; }
constexpr bool isNullUint64(uint64_t v) noexcept { return v == kNullUint64; }
constexpr bool isNullPrice(int64_t v) noexcept   { return v == kNullInt64; }

// Little-endian safe binary readers (DESIGN 7.1)
inline uint8_t readLeUint8(const uint8_t* p) noexcept { return p[0]; }
inline int8_t  readLeInt8(const uint8_t* p) noexcept  { return static_cast<int8_t>(p[0]); }

inline uint16_t readLeUint16(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(p[0]) |
           (static_cast<uint16_t>(p[1]) << 8);
}

inline int16_t readLeInt16(const uint8_t* p) noexcept {
    return static_cast<int16_t>(readLeUint16(p));
}

inline uint32_t readLeUint32(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

inline int32_t readLeInt32(const uint8_t* p) noexcept {
    return static_cast<int32_t>(readLeUint32(p));
}

inline uint64_t readLeUint64(const uint8_t* p) noexcept {
    return static_cast<uint64_t>(readLeUint32(p)) |
           (static_cast<uint64_t>(readLeUint32(p + 4)) << 32);
}

inline int64_t readLeInt64(const uint8_t* p) noexcept {
    return static_cast<int64_t>(readLeUint64(p));
}

// Trims right-padded ASCII spaces (0x20) and NUL bytes (Interface Spec 3.1).
std::string readAsciiTrimmed(const uint8_t* p, size_t len);
void readAsciiFixed(const uint8_t* p, size_t len, char* out_buf, size_t out_cap) noexcept;

// Pure integer fixed-point formatters (renders Null as null_repr, default "").
std::string formatPrice6(int64_t raw_price, const char* null_repr = "");
std::string formatLegRatio3(uint64_t raw_ratio, const char* null_repr = "");

// ============================================================================
// Decoded Domain Message Structures (Exact layouts from Interface Spec v4.13)
// ============================================================================

// 4.1.1 Contract Definition (300) — Fixed 138 bytes
struct ContractDefMsg {
    static constexpr uint16_t kFixedSize = 138;
    char     trading_venue[3]{};
    char     contract_code[13]{};
    char     name[65]{};
    char     contract_type = ' ';
    char     product_code[3]{};
    char     underlying_type = ' ';
    char     underlying_contract_code[13]{};
    char     trading_currency[4]{};
    char     settlement_type = ' ';
    char     settlement_pricing_method = ' ';
    int8_t   exercise_style = kNullInt8;
    char     lot_unit[21]{};
    uint64_t lot_size = 0;
    char     lot_size_type = ' ';
    char     price_type = ' ';
    uint32_t first_trading_date = 0;
};

// 4.1.2.1 Outright Definition (301) — Fixed 125 bytes
struct OutrightDefMsg {
    static constexpr uint16_t kFixedSize = 125;
    char     trading_venue[3]{};
    uint64_t tradable_instrument_id = 0;
    uint64_t merged_tradable_instrument_id = kNullUint64;
    uint64_t linked_tradable_instrument_id = kNullUint64;
    char     product_code[3]{};
    char     contract_type = ' ';
    char     trading_currency[4]{};
    char     contract_code[13]{};
    uint32_t expiry_date = 0;
    char     prompt_type = ' ';
    int64_t  strike_price = kNullInt64;
    char     option_type = ' ';
    int8_t   exercise_style = kNullInt8;
    char     prompt_date_label[7]{};
    char     price_code[3]{};
    char     isin[13]{};
    char     cfi_code[7]{};
    char     market_code[5]{};
    char     market_segment_code[13]{};
    uint32_t tick_size_id = 0;
    uint64_t lot_size = 0;
    char     lot_size_type = ' ';
    uint32_t last_trading_date = 0;
    char     settlement_type = ' ';
    char     settlement_pricing_method = ' ';
    char     underlying_type = ' ';
};

// 4.1.2.2 Strategy Definition (302) — 87 + 29 * StrategyLegCount bytes
struct StrategyLegDef {
    static constexpr size_t kByteSize = 29;
    uint32_t leg_number = 0;
    char     leg_buy_sell = ' ';
    uint64_t leg_ratio = 0;             // 3 implied decimals
    int64_t  leg_delta_hedge_price = kNullInt64; // 6 implied decimals
    uint64_t leg_tradable_instrument_id = 0;
};

struct StrategyDefMsg {
    static constexpr uint16_t kHeaderSize = 87;
    static constexpr size_t   kMaxInlineLegs = 48; // (1484 - 87) / 29 == 48
    char     trading_venue[3]{};
    uint64_t tradable_instrument_id = 0;
    uint64_t merged_tradable_instrument_id = kNullUint64;
    char     product_code[3]{};
    char     contract_type = ' ';
    char     trading_currency[4]{};
    uint32_t strategy_type_code = 0;
    char     contract_code[13]{};
    int8_t   exercise_style = kNullInt8;
    char     price_code[3]{};
    char     market_code[5]{};
    char     market_segment_code[13]{};
    uint32_t tick_size_id = 0;
    uint64_t lot_size = 0;
    char     lot_size_type = ' ';
    uint32_t last_trading_date = 0;
    char     settlement_type = ' ';
    char     settlement_pricing_method = ' ';
    char     underlying_type = ' ';
    uint32_t strategy_leg_count = 0;
    std::array<StrategyLegDef, kMaxInlineLegs> legs{};
};

// 4.1.3 Price Limits (305) — Fixed 36 bytes
struct PriceLimitsMsg {
    static constexpr uint16_t kFixedSize = 36;
    uint64_t tradable_instrument_id = 0;
    int64_t  upper_price_limit = kNullInt64;
    int64_t  lower_price_limit = kNullInt64;
    uint64_t transaction_time = 0;
};

// 5.1.1 Instrument Definition (303) — Fixed 103 bytes
struct InstrumentDefMsg {
    static constexpr uint16_t kFixedSize = 103;
    uint64_t instrument_id = 0;
    char     name[41]{};
    char     contract_code[13]{};
    uint64_t underlying_instrument_id = kNullUint64;
    uint32_t expiry_date = kNullUint32;
    int64_t  strike_price = kNullInt64;
    char     option_type = ' ';
    char     cfi_code[7]{};
    char     isin[13]{};
};

// 5.1.2 Tradable Instrument Definition (304) — 138 + 29 * RecordCount bytes
struct TradableInstrumentDefMsg {
    static constexpr uint16_t kHeaderSize = 138;
    static constexpr size_t   kMaxInlineLegs = 46; // (1484 - 138) / 29 == 46
    uint64_t tradable_instrument_id = 0;
    uint64_t instrument_id = kNullUint64;
    char     trading_venue[3]{};
    uint32_t business_days_to_expiry = kNullUint32;
    uint32_t last_trading_date = kNullUint32;
    uint32_t tick_size_id = kNullUint32;
    char     contract_code[13]{};
    char     contract_type = ' ';
    char     instrument_type = ' ';
    char     trading_currency[4]{};
    char     market_code[5]{};
    char     market_segment_code[13]{};
    char     product_code[3]{};
    uint64_t underlying_tradable_instrument_id = kNullUint64;
    uint32_t settlement_date = kNullUint32;
    uint32_t expiry_date = kNullUint32;
    char     option_type = ' ';
    int64_t  strike_price = kNullInt64;
    char     cfi_code[7]{};
    char     isin[13]{};
    uint8_t  trade_at_reference = 0;
    char     price_code[3]{};
    char     prompt_date_label[7]{};
    char     prompt_type = ' ';
    uint32_t option_strike_relative_position = kNullUint32;
    uint32_t strategy_type_code = kNullUint32;
    uint16_t remaining_records = 0;
    uint16_t record_count = 0;
    uint32_t strategy_leg_count = 0;
    std::array<StrategyLegDef, kMaxInlineLegs> legs{};
};

// 4.2.1 Market State - Contract (311) — Fixed 46 bytes
struct MarketStateContractMsg {
    static constexpr uint16_t kFixedSize = 46;
    char     trading_venue[3]{};
    uint64_t time_of_event = 0;
    char     contract_code[13]{};
    uint8_t  trading_state = 0;           // 1=Pre-Open, 2=Open, 3=Post Trade, 4=Close, 6=Technical Halt
    uint64_t start_time = 0;
    uint64_t end_time = 0;
    char     trading_state_condition = ' '; // 'P'=Pause, 'H'=Halt, ' '=Active
};

// 4.2.2 Market State - Instrument (312) — Fixed 44 bytes
struct MarketStateInstrumentMsg {
    static constexpr uint16_t kFixedSize = 44;
    char     trading_venue[3]{};
    uint64_t time_of_event = 0;
    uint64_t tradable_instrument_id = 0;
    char     timetable_control_type = ' '; // 'A'=Auto, 'M'=Manual
    uint8_t  trading_state = 0;
    uint64_t start_time = 0;
    uint64_t end_time = 0;
    char     trading_state_condition = ' ';
};

// 4.3.9 Indicative Opening Price (320) — Fixed 44 bytes
struct IndicativeOpeningPriceMsg {
    static constexpr uint16_t kFixedSize = 44;
    char     trading_venue[3]{};
    uint64_t time_of_event = 0;
    uint64_t tradable_instrument_id = 0;
    int64_t  indicative_opening_price = kNullInt64;
    uint32_t indicative_opening_volume = 0;
    int64_t  indicative_opening_mid_price = kNullInt64;
};

// 4.3.1 Top Of Book (321) — Fixed 102 bytes
struct TopOfBookMsg {
    static constexpr uint16_t kFixedSize = 102;
    char     trading_venue[3]{};
    uint64_t time_of_event = 0;
    uint64_t tradable_instrument_id = 0;
    uint64_t aggregate_bid_volume = 0;
    uint64_t aggregate_ask_volume = 0;
    int64_t  bid_price = kNullInt64;
    int64_t  ask_price = kNullInt64;
    uint32_t number_bid_explicit_orders = 0;
    uint64_t bid_qty_explicit_orders = 0;
    uint32_t number_ask_explicit_orders = 0;
    uint64_t ask_qty_explicit_orders = 0;
    uint32_t number_bid_implied_orders = 0;
    uint64_t bid_qty_implied_orders = 0;
    uint32_t number_ask_implied_orders = 0;
    uint64_t ask_qty_implied_orders = 0;
};

// 4.3.2 Aggregate Order Book (322) — 23 + 43 * NoEntries bytes
struct AggBookEntry {
    static constexpr size_t kByteSize = 43;
    uint64_t aggregate_volume = 0;
    int64_t  price = kNullInt64;
    uint32_t number_of_explicit_orders = 0;
    uint64_t total_qty_of_explicit_orders = 0;
    uint32_t number_of_implied_orders = 0;
    uint64_t total_qty_of_implied_orders = 0;
    char     buy_sell = ' ';     // 'B' or 'S'
    uint8_t  price_level = 0;    // 1..15
    uint8_t  update_action = 0;  // 0=New, 1=Change, 2=Delete
};

struct AggregateOrderBookMsg {
    static constexpr uint16_t kHeaderSize = 23;
    static constexpr size_t   kMaxInlineEntries = 34; // (1484 - 23) / 43 == 33
    char     trading_venue[3]{};
    uint64_t time_of_event = 0;
    uint64_t tradable_instrument_id = 0;
    uint8_t  no_entries = 0;
    std::array<AggBookEntry, kMaxInlineEntries> entries{};
};

// 4.3.7 Order Book Clear (327) — Fixed 22 bytes
struct OrderBookClearMsg {
    static constexpr uint16_t kFixedSize = 22;
    char     trading_venue[3]{};
    uint64_t time_of_event = 0;
    uint64_t tradable_instrument_id = 0;
};

// 4.3.8 Quote Request (329) — Fixed 30 bytes
struct QuoteRequestMsg {
    static constexpr uint16_t kFixedSize = 30;
    char     trading_venue[3]{};
    uint64_t time_of_event = 0;
    uint64_t tradable_instrument_id = 0;
    uint8_t  quote_request_type = 0;
    char     buy_sell = ' ';
    uint32_t volume = 0;
};

// 3.7.1 Market Data Trade (341) — 63 + 21 * RecordCount bytes
struct TradeLegRecord {
    static constexpr size_t kByteSize = 21;
    int64_t  leg_price = kNullInt64;
    uint32_t leg_volume = 0;
    uint64_t leg_match_id = 0;
    char     leg_trade_at_ref_price_type = ' ';
};

struct MarketDataTradeMsg {
    static constexpr uint16_t kHeaderSize = 63;
    static constexpr size_t   kMaxInlineLegs = 68; // (1484 - 63) / 21 == 67
    uint64_t time_of_event = 0;
    uint64_t tradable_instrument_id = 0;
    char     trading_venue[3]{};
    uint64_t matched_time = kNullUint64;
    char     ring_session[3]{};
    uint8_t  trade_cancel_flag = 0;
    int64_t  price = kNullInt64;
    uint32_t volume = kNullUint32;
    uint64_t match_id = 0;
    char     trade_at_reference_price_type = ' '; // 'D', 'S', or ' '
    uint8_t  sub_type_of_trade = 0;
    uint16_t remaining_records = 0;
    uint16_t record_count = 0;
    uint32_t strategy_leg_count = 0;
    std::array<TradeLegRecord, kMaxInlineLegs> legs{};
};

// 4.4.1 Trade Statistics - End of Day (351) — Fixed 54 bytes
struct TradeStatsEodMsg {
    static constexpr uint16_t kFixedSize = 54;
    char     trading_venue[3]{};
    uint64_t time_of_event = 0;
    uint64_t tradable_instrument_id = 0;
    int64_t  open_price = kNullInt64;
    int64_t  trade_high = kNullInt64;
    int64_t  trade_low = kNullInt64;
    int64_t  closing_price = kNullInt64;
};

// 4.3.3 Order Add (323) & 4.3.4 Order Amend (324) — Fixed 72 bytes (identical byte layout)
struct OrderAddAmendMsg {
    static constexpr uint16_t kFixedSize = 72;
    char     trading_venue[3]{};
    uint64_t time_of_event = 0;
    uint64_t t1 = kNullUint64;
    uint64_t t2 = kNullUint64;
    uint64_t t3 = kNullUint64;
    uint64_t tradable_instrument_id = 0;
    uint64_t order_id = 0;
    char     buy_sell = ' ';
    uint32_t volume = 0;
    int64_t  price = kNullInt64;
    uint32_t order_book_position = kNullUint32;
};

// 4.3.5 Order Cancel (325) — Fixed 56 bytes
struct OrderCancelMsg {
    static constexpr uint16_t kFixedSize = 56;
    char     trading_venue[3]{};
    uint64_t time_of_event = 0;
    uint64_t t1 = kNullUint64;
    uint64_t t2 = kNullUint64;
    uint64_t t3 = kNullUint64;
    uint64_t tradable_instrument_id = 0;
    uint64_t order_id = 0;
    char     buy_sell = ' ';
};

// 4.3.6 Order Executed (326) — 57 + 29 * StrategyLegCount bytes
struct OrderExecutedLeg {
    static constexpr size_t kByteSize = 29;
    uint64_t leg_tradable_instrument_id = 0;
    char     leg_buy_sell = ' ';
    int64_t  leg_price = kNullInt64;
    uint32_t leg_volume = 0;
    uint64_t leg_match_id = 0;
};

struct OrderExecutedMsg {
    static constexpr uint16_t kHeaderSize = 57;
    static constexpr size_t   kMaxInlineLegs = 49; // (1484 - 57) / 29 == 49
    char     trading_venue[3]{};
    uint64_t time_of_event = 0;
    uint64_t tradable_instrument_id = 0;
    int64_t  price = kNullInt64;
    uint32_t volume = 0;
    uint64_t order_id = kNullUint64;
    uint64_t match_id = 0;
    uint8_t  trade_cancel_flag = 0;
    uint8_t  sub_type_of_trade = 0;
    char     trade_buy_sell = ' ';
    uint32_t strategy_leg_count = 0;
    std::array<OrderExecutedLeg, kMaxInlineLegs> legs{};
};

// 4.4.2 Trade Statistics - Intraday (352) — Fixed 46 bytes
struct TradeStatsIntradayMsg {
    static constexpr uint16_t kFixedSize = 46;
    char     trading_venue[3]{};
    uint64_t time_of_event = 0;
    uint64_t tradable_instrument_id = 0;
    int64_t  open_price = kNullInt64;
    int64_t  trade_high = kNullInt64;
    int64_t  trade_low = kNullInt64;
};

// 5.2.1 Market State - Product (310) — Fixed 19 bytes
struct MarketStateProductMsg {
    static constexpr uint16_t kFixedSize = 19;
    char     trading_venue[3]{};
    uint64_t time_of_event = 0;
    char     product_code[3]{};
    uint8_t  trading_state = 0;
    char     ring_session[3]{};
};

// 5.3.1 Market Data Order (328) — 49 + 13 * RecordCount bytes
struct MarketDataOrderLeg {
    static constexpr size_t kByteSize = 13;
    char     leg_buy_sell = ' ';
    int64_t  leg_price = kNullInt64;
    uint32_t leg_volume = 0;
};

struct MarketDataOrderMsg {
    static constexpr uint16_t kHeaderSize = 49;
    static constexpr size_t   kMaxInlineLegs = 110; // (1484 - 49) / 13 == 110
    uint64_t time_of_event = 0;
    uint64_t tradable_instrument_id = 0;
    char     trading_venue[3]{};
    char     ring_session[3]{};
    char     cancellation_reason[3]{};
    char     product_code[3]{};
    char     buy_sell = ' ';
    int64_t  price = kNullInt64;
    uint32_t volume = kNullUint32;
    uint16_t remaining_records = 0;
    uint16_t record_count = 0;
    uint32_t strategy_leg_count = 0;
    std::array<MarketDataOrderLeg, kMaxInlineLegs> legs{};
};

struct MarketDataOrderRecord {
    uint64_t                        time_of_event = 0;
    uint64_t                        tradable_instrument_id = 0;
    char                            trading_venue[3]{};
    char                            ring_session[3]{};
    char                            cancellation_reason[3]{};
    char                            product_code[3]{};
    char                            buy_sell = ' ';
    int64_t                         price = kNullInt64;
    uint32_t                        volume = kNullUint32;
    uint32_t                        strategy_leg_count = 0;
    std::vector<MarketDataOrderLeg> legs;
};

// 5.3.2 Indicative Trade Price (340) — Fixed 33 bytes
struct IndicativeTradePriceMsg {
    static constexpr uint16_t kFixedSize = 33;
    uint64_t time_of_event = 0;
    uint64_t tradable_instrument_id = 0;
    char     trading_venue[3]{};
    char     ring_session[3]{};
    uint8_t  indicative_price_type = 0;
    int64_t  indicative_trade_price = kNullInt64;
};

// 5.4.1 Reference Price (401) — Fixed 98 bytes (also accepts 102 bytes ignoring trailing 4 bytes)
struct ReferencePriceMsg {
    static constexpr uint16_t kFixedSize    = 98;
    static constexpr uint16_t kAltFixedSize = 102;
    uint64_t time_of_event = 0;
    char     category = ' ';
    char     price_type[33]{};
    char     price_status[13]{};
    uint32_t business_date = 0;
    uint64_t instrument_id = kNullUint64;
    char     product_code[3]{};
    char     currency_code[4]{};
    int64_t  bid = kNullInt64;
    int64_t  price = kNullInt64;
    int64_t  ask = kNullInt64;
};

// 5.4.2 Reference Forward Curve Price (402) — 37 + 28 * RecordCount bytes
struct ForwardCurveRecord {
    static constexpr size_t kByteSize = 28;
    int64_t  price = kNullInt64;
    uint32_t prompt_date_1 = 0;
    char     prompt_date_label_1[7]{};
    uint32_t prompt_date_2 = kNullUint32;
    char     prompt_date_label_2[7]{};
};

struct ReferenceForwardCurvePriceMsg {
    static constexpr uint16_t kHeaderSize = 37;
    static constexpr size_t   kMaxInlineRecords = 51; // (1484 - 37) / 28 == 51
    uint64_t time_of_event = 0;
    uint32_t business_date = 0;
    char     product_code[3]{};
    char     price_status[13]{};
    char     currency_code[4]{};
    uint16_t remaining_records = 0;
    uint16_t record_count = 0;
    std::array<ForwardCurveRecord, kMaxInlineRecords> records{};
};

// 5.4.3 Reference FX Rate (403) — Fixed 29 bytes (no TimeOfEvent)
struct ReferenceFxRateMsg {
    static constexpr uint16_t kFixedSize = 29;
    char     category = ' ';
    char     type[3]{};
    uint32_t business_date = 0;
    uint32_t maturity_date = 0;
    char     base_currency_code[4]{};
    char     target_currency_code[4]{};
    int64_t  conversion_rate = kNullInt64;
};

// 5.4.4 Reference Volatility Price (404) — 36 + 50 * RecordCount bytes
struct VolatilityPointRecord {
    static constexpr size_t kByteSize = 50;
    char    surface_domain = ' ';
    int64_t delta = kNullInt64;
    int64_t strike_price = kNullInt64;
    uint8_t atm = 0;
    int64_t call_volatility = kNullInt64;
    int64_t put_volatility = kNullInt64;
    int64_t call_premium = kNullInt64;
    int64_t put_premium = kNullInt64;
};

struct ReferenceVolatilityPriceMsg {
    static constexpr uint16_t kHeaderSize = 36;
    static constexpr size_t   kMaxInlineRecords = 28; // (1484 - 36) / 50 == 28
    uint64_t time_of_event = 0;
    uint32_t business_date = 0;
    char     contract_code[13]{};
    uint32_t expiry_date = 0;
    uint16_t remaining_records = 0;
    uint16_t record_count = 0;
    std::array<VolatilityPointRecord, kMaxInlineRecords> records{};
};

// 5.4.5 Reference Auction Price (405) — 27 + 3 * NumPriceType + 11 * (sum NumCurrencyPrices) bytes
struct AuctionCurrencyPrice {
    static constexpr size_t kByteSize = 11;
    char     currency_code[4]{};
    uint64_t price = kNullUint64; // Spec 5.4.5: unsigned Uint64 (6 implied decimals)
};

struct AuctionPriceTypeGroup {
    static constexpr size_t kHeaderSize = 3;
    char                              auction_price_type = ' ';
    uint16_t                          num_currency_prices = 0;
    std::vector<AuctionCurrencyPrice> currency_prices;
};

struct ReferenceAuctionPriceMsg {
    static constexpr uint16_t kHeaderSize = 27;
    uint64_t                           time_of_event = 0;
    char                               category = ' ';
    uint32_t                           business_date = 0;
    char                               commodity[3]{};
    char                               session[3]{};
    uint16_t                           bid_volume = 0;
    uint16_t                           ask_volume = 0;
    uint16_t                           num_price_type = 0;
    std::vector<AuctionPriceTypeGroup> price_types;
};

// 5.5.1 Open Interest (420) — Fixed 36 bytes (no TimeOfEvent)
struct OpenInterestMsg {
    static constexpr uint16_t kFixedSize = 36;
    uint32_t business_date = 0;
    char     type = ' ';
    uint64_t instrument_id = 0;
    char     product_code[3]{};
    char     contract_code[13]{};
    char     contract_type = ' ';
    uint32_t volume = 0;
};

// 5.5.2 Open Interest Band (421) — 30 + 12 * DateBandCount bytes (no TimeOfEvent)
struct OpenInterestDateBand {
    static constexpr size_t kByteSize = 12;
    uint32_t from_date = 0;
    uint32_t to_date = 0;
    uint32_t volume = 0;
};

struct OpenInterestBandMsg {
    static constexpr uint16_t kHeaderSize = 30;
    static constexpr size_t   kMaxInlineBands = 121; // (1484 - 30) / 12 == 121
    uint32_t business_date = 0;
    char     product_code[3]{};
    char     contract_code[13]{};
    char     contract_type = ' ';
    char     currency_code[4]{};
    uint32_t date_band_count = 0;
    std::array<OpenInterestDateBand, kMaxInlineBands> bands{};
};

// 5.5.3 Position Band (422) — 18 + 20*L + 14*(sum LP_i) + 20*S + 14*(sum SP_j) bytes (no TimeOfEvent)
struct PositionPromptEntry {
    static constexpr size_t kByteSize = 14;
    char     prompt_date_label[7]{};
    uint32_t expiry_date = 0;
    uint32_t participant_count = 0;
};

struct PositionBandGroup {
    static constexpr size_t kHeaderSize = 20;
    int64_t                          lower_value = kNullInt64;
    int64_t                          upper_value = kNullInt64;
    uint32_t                         prompt_date_count = 0;
    std::vector<PositionPromptEntry> prompts;
};

struct PositionBandMsg {
    static constexpr uint16_t kHeaderSize = 18;
    uint32_t                       business_date = 0;
    char                           product_code[3]{};
    uint32_t                       long_position_band_count = 0;
    uint32_t                       short_position_band_count = 0;
    std::vector<PositionBandGroup> long_bands;
    std::vector<PositionBandGroup> short_bands;
};

// 5.5.4 Warrant Band (423) — 26 + 20 * BandCount bytes (no TimeOfEvent)
struct WarrantBandEntry {
    static constexpr size_t kByteSize = 20;
    int64_t  lower_value = kNullInt64;
    int64_t  upper_value = kNullInt64;
    uint32_t participant_count = 0;
};

struct WarrantBandMsg {
    static constexpr uint16_t kHeaderSize = 26;
    static constexpr size_t   kMaxInlineBands = 72; // (1484 - 26) / 20 == 72
    uint32_t business_date = 0;
    char     type[5]{};
    char     product_code[3]{};
    int64_t  unreported_warrants = kNullInt64;
    uint32_t band_count = 0;
    std::array<WarrantBandEntry, kMaxInlineBands> bands{};
};

// 5.5.5 Trading Volume (424) — Fixed 40 bytes (no TimeOfEvent)
struct TradingVolumeMsg {
    static constexpr uint16_t kFixedSize = 40;
    uint32_t business_date = 0;
    uint32_t trade_date = 0;
    char     calculation_type = ' ';
    uint64_t instrument_id = 0;
    char     product_code[3]{};
    char     contract_code[13]{};
    char     contract_type = ' ';
    uint32_t volume = 0;
};

// 5.5.6 Warehouse Stock Movement (426) — 24 + 17 * RecordCount bytes (no TimeOfEvent)
struct WarehouseStockRecord {
    static constexpr size_t kByteSize = 17;
    char    product_code[3]{};
    char    location[5]{};
    char    grade_code[5]{};
    char    stock_status[4]{};
    int32_t stock_quantity = kNullInt32; // Signed Int32 (MOV net movement can be negative)
};

struct WarehouseStockMovementMsg {
    static constexpr uint16_t kHeaderSize = 24;
    static constexpr size_t   kMaxInlineRecords = 85; // (1484 - 24) / 17 == 85
    uint32_t report_date = 0;
    char     report_level[13]{};
    uint16_t remaining_records = 0;
    uint16_t record_count = 0;
    std::array<WarehouseStockRecord, kMaxInlineRecords> records{};
};

// Strict length-checked decoders (all return false on truncated/malformed input)
bool decodeContractDef(const uint8_t* bytes, uint16_t size, ContractDefMsg& out) noexcept;
bool decodeOutrightDef(const uint8_t* bytes, uint16_t size, OutrightDefMsg& out) noexcept;
bool decodeStrategyDef(const uint8_t* bytes, uint16_t size, StrategyDefMsg& out) noexcept;
bool decodePriceLimits(const uint8_t* bytes, uint16_t size, PriceLimitsMsg& out) noexcept;
bool decodeInstrumentDef(const uint8_t* bytes, uint16_t size, InstrumentDefMsg& out) noexcept;
bool decodeTradableInstrumentDef(const uint8_t* bytes, uint16_t size, TradableInstrumentDefMsg& out) noexcept;
bool decodeMarketStateContract(const uint8_t* bytes, uint16_t size, MarketStateContractMsg& out) noexcept;
bool decodeMarketStateInstrument(const uint8_t* bytes, uint16_t size, MarketStateInstrumentMsg& out) noexcept;
bool decodeIndicativeOpeningPrice(const uint8_t* bytes, uint16_t size, IndicativeOpeningPriceMsg& out) noexcept;
bool decodeTopOfBook(const uint8_t* bytes, uint16_t size, TopOfBookMsg& out) noexcept;
bool decodeAggregateOrderBook(const uint8_t* bytes, uint16_t size, AggregateOrderBookMsg& out) noexcept;
bool decodeOrderBookClear(const uint8_t* bytes, uint16_t size, OrderBookClearMsg& out) noexcept;
bool decodeQuoteRequest(const uint8_t* bytes, uint16_t size, QuoteRequestMsg& out) noexcept;
bool decodeMarketDataTrade(const uint8_t* bytes, uint16_t size, MarketDataTradeMsg& out) noexcept;
bool decodeTradeStatsEod(const uint8_t* bytes, uint16_t size, TradeStatsEodMsg& out) noexcept;
bool decodeOrderAdd(const uint8_t* bytes, uint16_t size, OrderAddAmendMsg& out) noexcept;
bool decodeOrderAmend(const uint8_t* bytes, uint16_t size, OrderAddAmendMsg& out) noexcept;
bool decodeOrderCancel(const uint8_t* bytes, uint16_t size, OrderCancelMsg& out) noexcept;
bool decodeOrderExecuted(const uint8_t* bytes, uint16_t size, OrderExecutedMsg& out) noexcept;
bool decodeTradeStatsIntraday(const uint8_t* bytes, uint16_t size, TradeStatsIntradayMsg& out) noexcept;
bool decodeMarketStateProduct(const uint8_t* bytes, uint16_t size, MarketStateProductMsg& out) noexcept;
bool decodeMarketDataOrder(const uint8_t* bytes, uint16_t size, MarketDataOrderMsg& out) noexcept;
bool decodeIndicativeTradePrice(const uint8_t* bytes, uint16_t size, IndicativeTradePriceMsg& out) noexcept;
bool decodeReferencePrice(const uint8_t* bytes, uint16_t size, ReferencePriceMsg& out) noexcept;
bool decodeReferenceForwardCurvePrice(const uint8_t* bytes, uint16_t size, ReferenceForwardCurvePriceMsg& out) noexcept;
bool decodeReferenceFxRate(const uint8_t* bytes, uint16_t size, ReferenceFxRateMsg& out) noexcept;
bool decodeReferenceVolatilityPrice(const uint8_t* bytes, uint16_t size, ReferenceVolatilityPriceMsg& out) noexcept;
bool decodeReferenceAuctionPrice(const uint8_t* bytes, uint16_t size, ReferenceAuctionPriceMsg& out) noexcept;
bool decodeOpenInterest(const uint8_t* bytes, uint16_t size, OpenInterestMsg& out) noexcept;
bool decodeOpenInterestBand(const uint8_t* bytes, uint16_t size, OpenInterestBandMsg& out) noexcept;
bool decodePositionBand(const uint8_t* bytes, uint16_t size, PositionBandMsg& out) noexcept;
bool decodeWarrantBand(const uint8_t* bytes, uint16_t size, WarrantBandMsg& out) noexcept;
bool decodeTradingVolume(const uint8_t* bytes, uint16_t size, TradingVolumeMsg& out) noexcept;
bool decodeWarehouseStockMovement(const uint8_t* bytes, uint16_t size, WarehouseStockMovementMsg& out) noexcept;

// Generic Fragmented Message Reassembler (Developer Guide 5.3 / DESIGN 7.1 item 5):
// Accumulates multi-message record fragments until RemainingRecords == RecordCount.
template <typename RecordT>
class FragmentReassembler {
public:
    enum class Status : uint8_t {
        Accumulating = 0,
        Complete     = 1,
        Invalid      = 2
    };

    Status pushFragment(uint16_t remaining_records,
                        uint16_t record_count,
                        const RecordT* records) {
        if (record_count == 0) {
            if (remaining_records != 0 || active_) {
                reset();
                return Status::Invalid;
            }
            completed_.clear();
            return Status::Complete;
        }
        if (remaining_records < record_count) {
            reset();
            return Status::Invalid;
        }
        if (active_ && remaining_records != expected_remaining_) {
            reset();
            return Status::Invalid;
        }
        if (!active_) {
            accum_.clear();
            accum_.reserve(remaining_records);
            active_ = true;
        }
        for (uint16_t i = 0; i < record_count; ++i) {
            accum_.push_back(records[i]);
        }
        if (remaining_records == record_count) {
            completed_ = std::move(accum_);
            accum_.clear();
            active_ = false;
            expected_remaining_ = 0;
            return Status::Complete;
        }
        expected_remaining_ = static_cast<uint16_t>(remaining_records - record_count);
        return Status::Accumulating;
    }

    void reset() noexcept {
        accum_.clear();
        completed_.clear();
        active_ = false;
        expected_remaining_ = 0;
    }

    bool isActive() const noexcept { return active_; }
    const std::vector<RecordT>& completedRecords() const noexcept { return completed_; }

private:
    std::vector<RecordT> accum_;
    std::vector<RecordT> completed_;
    bool                 active_ = false;
    uint16_t             expected_remaining_ = 0;
};

} // namespace lme::md
