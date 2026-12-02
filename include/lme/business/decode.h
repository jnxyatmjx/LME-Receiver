#pragma once

#include "lme/common.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace lme::md {

// Electronic & Common Business MsgType constants (Interface Spec 3.3 / 3.7 / 4.x)
inline constexpr uint16_t kMsgTypeContractDef            = 300;
inline constexpr uint16_t kMsgTypeOutrightDef            = 301;
inline constexpr uint16_t kMsgTypeStrategyDef            = 302;
inline constexpr uint16_t kMsgTypeInstrumentDef          = 303;
inline constexpr uint16_t kMsgTypeTradableInstrumentDef  = 304;
inline constexpr uint16_t kMsgTypePriceLimits            = 305;
inline constexpr uint16_t kMsgTypeMarketStateContract    = 311;
inline constexpr uint16_t kMsgTypeMarketStateInstrument  = 312;
inline constexpr uint16_t kMsgTypeIndicativeOpeningPrice = 320;
inline constexpr uint16_t kMsgTypeTopOfBook              = 321;
inline constexpr uint16_t kMsgTypeAggregateOrderBook     = 322;
inline constexpr uint16_t kMsgTypeOrderAdd               = 323;
inline constexpr uint16_t kMsgTypeOrderAmend             = 324;
inline constexpr uint16_t kMsgTypeOrderCancel            = 325;
inline constexpr uint16_t kMsgTypeOrderExecuted          = 326;
inline constexpr uint16_t kMsgTypeOrderBookClear         = 327;
inline constexpr uint16_t kMsgTypeQuoteRequest           = 329;
inline constexpr uint16_t kMsgTypeMarketDataTrade        = 341;
inline constexpr uint16_t kMsgTypeOrderStatsIntraday     = 350;
inline constexpr uint16_t kMsgTypeTradeStatsEod          = 351;
inline constexpr uint16_t kMsgTypeTradeStatsIntraday     = 352;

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
