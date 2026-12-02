#include "lme/persistence/file_market_data_sink.h"

#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <string_view>
#include <system_error>

namespace lme::md {

namespace {

constexpr size_t kStreamStdioBufferBytes = 65536;

struct CivilDate {
    uint32_t year;
    uint32_t month; // 1..12
    uint32_t day;   // 1..31
};

// Proleptic Gregorian civil date from days since 1970-01-01 (Howard Hinnant's public-domain algorithm).
constexpr CivilDate civilFromDays(uint64_t days_since_epoch) noexcept {
    const uint64_t z = days_since_epoch + 719468ULL;
    const uint64_t era = z / 146097ULL;
    const uint64_t doe = z - era * 146097ULL;
    const uint64_t yoe = (doe - doe / 1460ULL + doe / 36524ULL - doe / 146096ULL) / 365ULL;
    const uint64_t y = yoe + era * 400ULL;
    const uint64_t doy = doe - (365ULL * yoe + yoe / 4ULL - yoe / 100ULL);
    const uint64_t mp = (5ULL * doy + 2ULL) / 153ULL;
    const uint64_t d = doy - (153ULL * mp + 2ULL) / 5ULL + 1ULL;
    const uint64_t m = (mp < 10ULL) ? (mp + 3ULL) : (mp - 9ULL);
    const uint64_t yr = y + (m <= 2ULL ? 1ULL : 0ULL);
    return CivilDate{static_cast<uint32_t>(yr), static_cast<uint32_t>(m), static_cast<uint32_t>(d)};
}

// Statutory UK / Europe/London GMT vs BST determination (Option (b)):
//   - BST (UTC+1) begins on the last Sunday of March at 01:00:00 UTC.
//   - BST (UTC+1) ends on the last Sunday of October at 01:00:00 UTC.
//   - GMT (UTC+0) applies at all other times.
constexpr bool isLondonBstAtUtc(uint64_t utc_days, const CivilDate& utc, uint64_t sec_of_day) noexcept {
    if (utc.month < 3u || utc.month > 10u) {
        return false;
    }
    if (utc.month > 3u && utc.month < 10u) {
        return true;
    }
    // Both March and October have 31 days. 1970-01-01 (utc_days == 0) was Thursday (4),
    // so (days + 4) % 7 yields day-of-week with 0 = Sunday .. 6 = Saturday.
    const uint64_t days_of_31st = utc_days + static_cast<uint64_t>(31u - utc.day);
    const uint32_t dow_of_31st = static_cast<uint32_t>((days_of_31st + 4ULL) % 7ULL);
    const uint32_t last_sunday_day = 31u - dow_of_31st;

    if (utc.month == 3u) {
        return (utc.day > last_sunday_day) || (utc.day == last_sunday_day && sec_of_day >= 3600ULL);
    }
    // October: BST before 01:00:00 UTC on the last Sunday, GMT from 01:00:00 UTC onward.
    return (utc.day < last_sunday_day) || (utc.day == last_sunday_day && sec_of_day < 3600ULL);
}

inline void sleepNs(uint64_t total_ns) noexcept {
    struct timespec ts {};
    ts.tv_sec = static_cast<time_t>(total_ns / 1000000000ULL);
    ts.tv_nsec = static_cast<long>(total_ns % 1000000000ULL);
    ::nanosleep(&ts, nullptr);
}

// Allocation-free stack CSV row formatter for hot-path producer callbacks.
class RowBuilder {
public:
    RowBuilder(char* buf, size_t cap) noexcept
        : buf_(buf), cap_(cap > 0 ? (cap - 1u) : 0u), pos_(0) {}

    void comma() noexcept {
        putChar(',');
    }

    void putChar(char c) noexcept {
        if (pos_ < cap_) {
            buf_[pos_++] = c;
        }
    }

    void putRaw(const char* s, size_t n) noexcept {
        if (!s || n == 0 || pos_ >= cap_) {
            return;
        }
        const size_t avail = cap_ - pos_;
        const size_t copy_len = (n < avail) ? n : avail;
        std::memcpy(buf_ + pos_, s, copy_len);
        pos_ += copy_len;
    }

    void putCleanStr(const char* s, size_t max_len) noexcept {
        if (!s || max_len == 0) {
            return;
        }
        size_t len = 0;
        while (len < max_len && s[len] != '\0') {
            ++len;
        }
        size_t begin = 0;
        while (begin < len && s[begin] == ' ') {
            ++begin;
        }
        while (len > begin && s[len - 1u] == ' ') {
            --len;
        }
        for (size_t i = begin; i < len; ++i) {
            const char c = s[i];
            if (c != ' ' && c != ',' && c != '\r' && c != '\n') {
                putChar(c);
            }
        }
    }

    void putCleanString(const std::string& s) noexcept {
        putCleanStr(s.data(), s.size());
    }

    void putStrSpacesToUnderscore(const char* s, size_t max_len) noexcept {
        if (!s || max_len == 0) {
            return;
        }
        size_t len = 0;
        while (len < max_len && s[len] != '\0') {
            ++len;
        }
        size_t begin = 0;
        while (begin < len && (s[begin] == ' ' || s[begin] == ',')) {
            ++begin;
        }
        while (len > begin && (s[len - 1u] == ' ' || s[len - 1u] == ',')) {
            --len;
        }
        for (size_t i = begin; i < len; ++i) {
            const char c = s[i];
            if (c == ' ') {
                putChar('_');
            } else if (c != ',' && c != '\r' && c != '\n') {
                putChar(c);
            }
        }
    }

    void putOptChar(char c) noexcept {
        if (c != '\0' && c != ' ' && c != ',' && c != '\r' && c != '\n') {
            putChar(c);
        }
    }

    void putBool01(bool v) noexcept {
        putChar(v ? '1' : '0');
    }

    void putUint64Raw(uint64_t v) noexcept {
        char tmp[24];
        size_t i = sizeof(tmp);
        do {
            tmp[--i] = static_cast<char>('0' + (v % 10ULL));
            v /= 10ULL;
        } while (v != 0ULL);
        putRaw(tmp + i, sizeof(tmp) - i);
    }

    void putInt64Raw(int64_t v) noexcept {
        if (v < 0) {
            putChar('-');
            const uint64_t mag = static_cast<uint64_t>(0) - static_cast<uint64_t>(v);
            putUint64Raw(mag);
        } else {
            putUint64Raw(static_cast<uint64_t>(v));
        }
    }

    void putPrice1e6(int64_t v) noexcept {
        if (!isNullPrice(v)) {
            putInt64Raw(v);
        }
    }

    void putOptU64(uint64_t v) noexcept {
        if (!isNullUint64(v)) {
            putUint64Raw(v);
        }
    }

    void putOptU32(uint32_t v) noexcept {
        if (!isNullUint32(v)) {
            putUint64Raw(v);
        }
    }

    void putOptU16(uint16_t v) noexcept {
        if (!isNullUint16(v)) {
            putUint64Raw(v);
        }
    }

    void putOptU8(uint8_t v) noexcept {
        if (!isNullUint8(v)) {
            putUint64Raw(v);
        }
    }

    void putOptI8(int8_t v) noexcept {
        if (!isNullInt8(v)) {
            putInt64Raw(static_cast<int64_t>(v));
        }
    }

    uint16_t finishWithNewline() noexcept {
        buf_[pos_++] = '\n';
        return static_cast<uint16_t>(pos_);
    }

private:
    char*  buf_;
    size_t cap_;
    size_t pos_;
};

std::string buildAggBookHeader() {
    std::string h = "ch_id,channel_name,time_of_event,tradable_instrument_id,bid_depth,ask_depth,is_stale";
    h.reserve(6000);
    for (size_t i = 1; i <= kMaxL2Depth; ++i) {
        const std::string p = ",bid_" + std::to_string(i) + "_";
        h += p + "price_1e6";
        h += p + "aggregate_volume";
        h += p + "number_of_explicit_orders";
        h += p + "total_qty_of_explicit_orders";
        h += p + "number_of_implied_orders";
        h += p + "total_qty_of_implied_orders";
    }
    for (size_t i = 1; i <= kMaxL2Depth; ++i) {
        const std::string p = ",ask_" + std::to_string(i) + "_";
        h += p + "price_1e6";
        h += p + "aggregate_volume";
        h += p + "number_of_explicit_orders";
        h += p + "total_qty_of_explicit_orders";
        h += p + "number_of_implied_orders";
        h += p + "total_qty_of_implied_orders";
    }
    return h;
}

void putStrategyLegs(RowBuilder& rb, const StrategyLegDef* legs, size_t count) noexcept {
    if (!legs || count == 0) {
        return;
    }
    for (size_t i = 0; i < count; ++i) {
        if (i > 0) {
            rb.putChar(';');
        }
        const StrategyLegDef& leg = legs[i];
        rb.putOptU32(leg.leg_number);
        rb.putChar(':');
        rb.putOptChar(leg.leg_buy_sell);
        rb.putChar(':');
        rb.putOptU64(leg.leg_ratio);
        rb.putChar(':');
        rb.putPrice1e6(leg.leg_delta_hedge_price);
        rb.putChar(':');
        rb.putOptU64(leg.leg_tradable_instrument_id);
    }
}

constexpr bool isRefDataStream(PersistStream stream) noexcept {
    switch (stream) {
        case PersistStream::ContractDef:
        case PersistStream::OutrightDef:
        case PersistStream::StrategyDef:
        case PersistStream::PriceLimits:
        case PersistStream::InstrumentDef:
        case PersistStream::TradableInstrumentDef:
            return true;
        default:
            return false;
    }
}

// Extracts the primary key and canonical business payload (everything after ch_id,channel_name,pkt_send_time,)
// from a formatted reference-data CSV data row for intraday primary-key deduplication.
bool extractRefDataKeyAndPayload(PersistStream stream,
                                 std::string_view raw_line,
                                 std::string_view& out_pk,
                                 std::string_view& out_payload) noexcept {
    while (!raw_line.empty() && (raw_line.back() == '\n' || raw_line.back() == '\r')) {
        raw_line.remove_suffix(1);
    }
    const size_t c1 = raw_line.find(',');
    if (c1 == std::string_view::npos) return false;
    const size_t c2 = raw_line.find(',', c1 + 1u);
    if (c2 == std::string_view::npos) return false;
    const size_t c3 = raw_line.find(',', c2 + 1u);
    if (c3 == std::string_view::npos) return false;

    out_payload = raw_line.substr(c3 + 1u);

    const bool pk_is_second_biz_col =
        (stream == PersistStream::ContractDef ||
         stream == PersistStream::OutrightDef ||
         stream == PersistStream::StrategyDef);

    if (!pk_is_second_biz_col) {
        const size_t end0 = out_payload.find(',');
        out_pk = (end0 == std::string_view::npos) ? out_payload : out_payload.substr(0, end0);
    } else {
        const size_t p1 = out_payload.find(',');
        if (p1 == std::string_view::npos) return false;
        const size_t p2 = out_payload.find(',', p1 + 1u);
        out_pk = (p2 == std::string_view::npos)
                     ? out_payload.substr(p1 + 1u)
                     : out_payload.substr(p1 + 1u, p2 - (p1 + 1u));
    }
    return !out_pk.empty();
}

void seedRefDataDedupFromExistingFile(PersistStream stream,
                                      const std::filesystem::path& file_path,
                                      std::unordered_map<std::string, std::string>& dedup_map) noexcept {
    std::ifstream ifs(file_path);
    if (!ifs) {
        return;
    }
    std::string line;
    if (!std::getline(ifs, line)) {
        return; // Skip header row
    }
    while (std::getline(ifs, line)) {
        std::string_view pk_sv;
        std::string_view payload_sv;
        if (extractRefDataKeyAndPayload(stream, line, pk_sv, payload_sv)) {
            dedup_map[std::string(pk_sv)] = std::string(payload_sv);
        }
    }
}

} // namespace

uint32_t londonTradingDateYyyymmdd(uint64_t event_time_ns, uint64_t fallback_wall_now_ns) noexcept {
    uint64_t effective_ns = event_time_ns;
    if (effective_ns == 0ULL || isNullUint64(effective_ns)) {
        effective_ns = (fallback_wall_now_ns != 0ULL && !isNullUint64(fallback_wall_now_ns))
                           ? fallback_wall_now_ns
                           : realtimeNowNs();
    }

    const uint64_t utc_sec = effective_ns / 1000000000ULL;
    const uint64_t utc_days = utc_sec / 86400ULL;
    const uint64_t sec_of_day = utc_sec % 86400ULL;
    const CivilDate utc_date = civilFromDays(utc_days);

    const bool bst = isLondonBstAtUtc(utc_days, utc_date, sec_of_day);
    const uint64_t london_sec = utc_sec + (bst ? 3600ULL : 0ULL);
    const CivilDate london_date = civilFromDays(london_sec / 86400ULL);

    return london_date.year * 10000u + london_date.month * 100u + london_date.day;
}

FileMarketDataSink::FileMarketDataSink(const ReceiverConfig& cfg,
                                       MetricsRegistry* metrics)
    : persistence_cfg_(cfg.persistence),
      metrics_(metrics),
      queue_(cfg.persistence.queue_capacity > 0 ? cfg.persistence.queue_capacity : kDefaultLayerQueueCapacity) {
    const size_t num_ch = cfg.logical_channels.size();
    channel_labels_.resize(num_ch);

    for (size_t i = 0; i < num_ch; ++i) {
        channel_labels_[i].name = cfg.logical_channels[i].name;

        uint16_t enabled_rt_id = 0;
        uint16_t enabled_other_id = 0;
        uint16_t disabled_rt_id = 0;
        uint16_t disabled_other_id = 0;

        for (const auto& ep : cfg.endpoints) {
            if (ep.logical_channel_idx != static_cast<LogicalChannelIndex>(i)) {
                continue;
            }
            if (ep.enabled) {
                if (ep.stream_role == StreamRole::Realtime) {
                    if (enabled_rt_id == 0) enabled_rt_id = ep.ch_id;
                } else {
                    if (enabled_other_id == 0) enabled_other_id = ep.ch_id;
                }
            } else {
                if (ep.stream_role == StreamRole::Realtime) {
                    if (disabled_rt_id == 0) disabled_rt_id = ep.ch_id;
                } else {
                    if (disabled_other_id == 0) disabled_other_id = ep.ch_id;
                }
            }
        }

        if (enabled_rt_id != 0) channel_labels_[i].ch_id = enabled_rt_id;
        else if (enabled_other_id != 0) channel_labels_[i].ch_id = enabled_other_id;
        else if (disabled_rt_id != 0) channel_labels_[i].ch_id = disabled_rt_id;
        else channel_labels_[i].ch_id = disabled_other_id;
    }
}

FileMarketDataSink::~FileMarketDataSink() {
    stop();
}

BusinessCallbacks FileMarketDataSink::makeCallbacks() {
    BusinessCallbacks cb{};
    if (!persistence_cfg_.enabled) {
        return cb;
    }
    if (persistence_cfg_.l1) {
        cb.on_l1_quote = [this](LogicalChannelIndex ch, const L1Quote& q) { onL1Quote(ch, q); };
    }
    if (persistence_cfg_.l2) {
        cb.on_l2_book = [this](LogicalChannelIndex ch, const L2Book& b) { onL2Book(ch, b); };
    }
    if (persistence_cfg_.trade) {
        cb.on_trade = [this](LogicalChannelIndex ch, const TradeRecord& t) { onTrade(ch, t); };
    }
    if (persistence_cfg_.instrument_state) {
        cb.on_instrument_state = [this](LogicalChannelIndex ch, const InstrumentMarketState& s) {
            onInstrumentState(ch, s);
        };
    }
    if (persistence_cfg_.indicative_open) {
        cb.on_indicative_open = [this](LogicalChannelIndex ch, const IndicativeOpeningState& s) {
            onIndicativeOpen(ch, s);
        };
    }
    if (persistence_cfg_.eod_stats) {
        cb.on_eod_stats = [this](LogicalChannelIndex ch, const EodTradeStats& s) { onEodStats(ch, s); };
    }
    if (persistence_cfg_.contract_def) {
        cb.on_contract_def = [this](LogicalChannelIndex ch, uint64_t ts, const ContractDefMsg& m) {
            onContractDef(ch, ts, m);
        };
    }
    if (persistence_cfg_.outright_def) {
        cb.on_outright_def = [this](LogicalChannelIndex ch, uint64_t ts, const OutrightDefMsg& m) {
            onOutrightDef(ch, ts, m);
        };
    }
    if (persistence_cfg_.strategy_def) {
        cb.on_strategy_def = [this](LogicalChannelIndex ch, uint64_t ts, const StrategyDefMsg& m) {
            onStrategyDef(ch, ts, m);
        };
    }
    if (persistence_cfg_.price_limits) {
        cb.on_price_limits = [this](LogicalChannelIndex ch, uint64_t ts, const PriceLimitsMsg& m) {
            onPriceLimits(ch, ts, m);
        };
    }
    if (persistence_cfg_.instrument_def) {
        cb.on_instrument_def = [this](LogicalChannelIndex ch, const InstrumentDefRecord& r) {
            onInstrumentDef(ch, r);
        };
    }
    if (persistence_cfg_.tradable_instrument_def) {
        cb.on_tradable_instrument_def = [this](LogicalChannelIndex ch, const TradableInstrumentDefRecord& r) {
            onTradableInstrumentDef(ch, r);
        };
    }
    return cb;
}

bool FileMarketDataSink::start() {
    if (!persistence_cfg_.enabled) {
        return true;
    }
    if (running_.exchange(true, std::memory_order_acq_rel)) {
        return true;
    }
    writer_thread_ = std::thread(&FileMarketDataSink::writerThreadLoop, this);
    return true;
}

void FileMarketDataSink::stop() {
    if (!running_.exchange(false, std::memory_order_acq_rel)) {
        return;
    }
    if (writer_thread_.joinable()) {
        writer_thread_.join();
    }
}

const char* FileMarketDataSink::fileNameForStream(PersistStream stream) noexcept {
    switch (stream) {
        case PersistStream::TopOfBook:             return "TopOfBook.csv";
        case PersistStream::AggBook:               return "AggBook.csv";
        case PersistStream::MarketDataTrade:       return "MarketDataTrade.csv";
        case PersistStream::InstrumentState:       return "InstrumentState.csv";
        case PersistStream::IndicativeOpen:        return "IndicativeOpen.csv";
        case PersistStream::EodStats:              return "EodStats.csv";
        case PersistStream::ContractDef:           return "ContractDefinition.csv";
        case PersistStream::OutrightDef:           return "OutrightDefinition.csv";
        case PersistStream::StrategyDef:           return "StrategyDefinition.csv";
        case PersistStream::PriceLimits:           return "PriceLimits.csv";
        case PersistStream::InstrumentDef:         return "InstrumentDefinition.csv";
        case PersistStream::TradableInstrumentDef: return "TradableInstrumentDefinition.csv";
    }
    return "Unknown.csv";
}

const std::string& FileMarketDataSink::headerForStream(PersistStream stream) {
    // Note: All *_1e6 price columns store raw LME int64 fixed-point integers with 6 implied decimals (scale 10^6).
    static const std::string kTopOfBookHeader =
        "ch_id,channel_name,time_of_event,tradable_instrument_id,trading_venue,"
        "bid_price_1e6,ask_price_1e6,aggregate_bid_volume,aggregate_ask_volume,"
        "number_bid_explicit_orders,bid_qty_explicit_orders,"
        "number_ask_explicit_orders,ask_qty_explicit_orders,"
        "number_bid_implied_orders,bid_qty_implied_orders,"
        "number_ask_implied_orders,ask_qty_implied_orders,is_stale";

    static const std::string kAggBookHeader = buildAggBookHeader();

    static const std::string kTradeHeader =
        "ch_id,channel_name,time_of_event,tradable_instrument_id,trading_venue,"
        "matched_time,ring_session,trade_cancel_flag,price_1e6,volume,match_id,"
        "trade_at_reference_price_type,sub_type_of_trade,strategy_leg_count,legs";

    static const std::string kInstrumentStateHeader =
        "ch_id,channel_name,time_of_event,tradable_instrument_id,contract_code,"
        "source_channel_idx,trading_state,trading_state_condition,"
        "timetable_control_type,start_time,end_time,has_instrument_override_312";

    static const std::string kIndicativeOpenHeader =
        "ch_id,channel_name,time_of_event,tradable_instrument_id,iop_1e6,iomp_1e6,volume,active";

    static const std::string kEodStatsHeader =
        "ch_id,channel_name,time_of_event,tradable_instrument_id,"
        "open_price_1e6,trade_high_1e6,trade_low_1e6,closing_price_1e6";

    static const std::string kContractDefHeader =
        "ch_id,channel_name,pkt_send_time,trading_venue,contract_code,name,"
        "contract_type,product_code,underlying_type,underlying_contract_code,"
        "trading_currency,settlement_type,settlement_pricing_method,exercise_style,"
        "lot_unit,lot_size,lot_size_type,price_type,first_trading_date";

    static const std::string kOutrightDefHeader =
        "ch_id,channel_name,pkt_send_time,trading_venue,tradable_instrument_id,"
        "merged_tradable_instrument_id,linked_tradable_instrument_id,product_code,"
        "contract_type,trading_currency,contract_code,expiry_date,prompt_type,"
        "strike_price_1e6,option_type,exercise_style,prompt_date_label,price_code,"
        "isin,cfi_code,market_code,market_segment_code,tick_size_id,lot_size,"
        "lot_size_type,last_trading_date,settlement_type,settlement_pricing_method,underlying_type";

    static const std::string kStrategyDefHeader =
        "ch_id,channel_name,pkt_send_time,trading_venue,tradable_instrument_id,"
        "merged_tradable_instrument_id,product_code,contract_type,trading_currency,"
        "strategy_type_code,contract_code,exercise_style,price_code,market_code,"
        "market_segment_code,tick_size_id,lot_size,lot_size_type,last_trading_date,"
        "settlement_type,settlement_pricing_method,underlying_type,strategy_leg_count,legs";

    static const std::string kPriceLimitsHeader =
        "ch_id,channel_name,pkt_send_time,tradable_instrument_id,"
        "upper_price_limit_1e6,lower_price_limit_1e6,transaction_time";

    static const std::string kInstrumentDefHeader =
        "ch_id,channel_name,pkt_send_time,instrument_id,name,contract_code,"
        "underlying_instrument_id,expiry_date,strike_price_1e6,option_type,cfi_code,isin";

    static const std::string kTradableInstrumentDefHeader =
        "ch_id,channel_name,pkt_send_time,tradable_instrument_id,instrument_id,"
        "trading_venue,business_days_to_expiry,last_trading_date,tick_size_id,"
        "contract_code,contract_type,instrument_type,trading_currency,market_code,"
        "market_segment_code,product_code,underlying_tradable_instrument_id,"
        "settlement_date,expiry_date,option_type,strike_price_1e6,cfi_code,isin,"
        "trade_at_reference,price_code,prompt_date_label,prompt_type,"
        "option_strike_relative_position,strategy_type_code,strategy_leg_count,legs";

    switch (stream) {
        case PersistStream::TopOfBook:             return kTopOfBookHeader;
        case PersistStream::AggBook:               return kAggBookHeader;
        case PersistStream::MarketDataTrade:       return kTradeHeader;
        case PersistStream::InstrumentState:       return kInstrumentStateHeader;
        case PersistStream::IndicativeOpen:        return kIndicativeOpenHeader;
        case PersistStream::EodStats:              return kEodStatsHeader;
        case PersistStream::ContractDef:           return kContractDefHeader;
        case PersistStream::OutrightDef:           return kOutrightDefHeader;
        case PersistStream::StrategyDef:           return kStrategyDefHeader;
        case PersistStream::PriceLimits:           return kPriceLimitsHeader;
        case PersistStream::InstrumentDef:         return kInstrumentDefHeader;
        case PersistStream::TradableInstrumentDef: return kTradableInstrumentDefHeader;
    }
    return kTopOfBookHeader;
}

void FileMarketDataSink::enqueueRecord(const PersistedRecord& rec) noexcept {
    if (queue_.tryPush(rec)) {
        enqueued_count_.fetch_add(1, std::memory_order_relaxed);
    } else {
        dropped_count_.fetch_add(1, std::memory_order_relaxed);
        if (MetricsRegistry* m = metrics_.load(std::memory_order_relaxed)) {
            m->persistence_queue_drops_total.fetch_add(1, std::memory_order_relaxed);
        }
    }
}

void FileMarketDataSink::onL1Quote(LogicalChannelIndex ch_idx, const L1Quote& q) noexcept {
    if (!persistence_cfg_.enabled || !persistence_cfg_.l1) {
        return;
    }
    PersistedRecord rec{};
    rec.event_time_ns = q.time_of_event;
    rec.stream = PersistStream::TopOfBook;

    RowBuilder rb(rec.line, sizeof(rec.line));
    if (ch_idx < channel_labels_.size()) {
        rb.putUint64Raw(channel_labels_[ch_idx].ch_id);
        rb.comma();
        rb.putCleanString(channel_labels_[ch_idx].name);
    } else {
        rb.putUint64Raw(0);
        rb.comma();
    }
    rb.comma(); rb.putOptU64(q.time_of_event);
    rb.comma(); rb.putOptU64(q.tradable_instrument_id);
    rb.comma(); rb.putCleanStr(q.trading_venue, sizeof(q.trading_venue));
    rb.comma(); rb.putPrice1e6(q.bid_price);
    rb.comma(); rb.putPrice1e6(q.ask_price);
    rb.comma(); rb.putOptU64(q.aggregate_bid_volume);
    rb.comma(); rb.putOptU64(q.aggregate_ask_volume);
    rb.comma(); rb.putOptU32(q.number_bid_explicit_orders);
    rb.comma(); rb.putOptU64(q.bid_qty_explicit_orders);
    rb.comma(); rb.putOptU32(q.number_ask_explicit_orders);
    rb.comma(); rb.putOptU64(q.ask_qty_explicit_orders);
    rb.comma(); rb.putOptU32(q.number_bid_implied_orders);
    rb.comma(); rb.putOptU64(q.bid_qty_implied_orders);
    rb.comma(); rb.putOptU32(q.number_ask_implied_orders);
    rb.comma(); rb.putOptU64(q.ask_qty_implied_orders);
    rb.comma(); rb.putBool01(q.is_stale);
    rec.len = rb.finishWithNewline();

    enqueueRecord(rec);
}

void FileMarketDataSink::onL2Book(LogicalChannelIndex ch_idx, const L2Book& book) noexcept {
    if (!persistence_cfg_.enabled || !persistence_cfg_.l2) {
        return;
    }
    PersistedRecord rec{};
    rec.event_time_ns = book.last_time_of_event;
    rec.stream = PersistStream::AggBook;

    RowBuilder rb(rec.line, sizeof(rec.line));
    if (ch_idx < channel_labels_.size()) {
        rb.putUint64Raw(channel_labels_[ch_idx].ch_id);
        rb.comma();
        rb.putCleanString(channel_labels_[ch_idx].name);
    } else {
        rb.putUint64Raw(0);
        rb.comma();
    }
    rb.comma(); rb.putOptU64(book.last_time_of_event);
    rb.comma(); rb.putOptU64(book.tradable_instrument_id);
    rb.comma(); rb.putOptU8(book.bid_depth);
    rb.comma(); rb.putOptU8(book.ask_depth);
    rb.comma(); rb.putBool01(book.is_stale);

    for (size_t i = 0; i < kMaxL2Depth; ++i) {
        if (i < book.bid_depth && !isNullPrice(book.bids[i].price)) {
            const L2PriceLevel& lvl = book.bids[i];
            rb.comma(); rb.putPrice1e6(lvl.price);
            rb.comma(); rb.putOptU64(lvl.aggregate_volume);
            rb.comma(); rb.putOptU32(lvl.number_of_explicit_orders);
            rb.comma(); rb.putOptU64(lvl.total_qty_of_explicit_orders);
            rb.comma(); rb.putOptU32(lvl.number_of_implied_orders);
            rb.comma(); rb.putOptU64(lvl.total_qty_of_implied_orders);
        } else {
            rb.putRaw(",,,,,,", 6);
        }
    }

    for (size_t i = 0; i < kMaxL2Depth; ++i) {
        if (i < book.ask_depth && !isNullPrice(book.asks[i].price)) {
            const L2PriceLevel& lvl = book.asks[i];
            rb.comma(); rb.putPrice1e6(lvl.price);
            rb.comma(); rb.putOptU64(lvl.aggregate_volume);
            rb.comma(); rb.putOptU32(lvl.number_of_explicit_orders);
            rb.comma(); rb.putOptU64(lvl.total_qty_of_explicit_orders);
            rb.comma(); rb.putOptU32(lvl.number_of_implied_orders);
            rb.comma(); rb.putOptU64(lvl.total_qty_of_implied_orders);
        } else {
            rb.putRaw(",,,,,,", 6);
        }
    }

    rec.len = rb.finishWithNewline();
    enqueueRecord(rec);
}

void FileMarketDataSink::onTrade(LogicalChannelIndex ch_idx, const TradeRecord& t) noexcept {
    if (!persistence_cfg_.enabled || !persistence_cfg_.trade) {
        return;
    }
    PersistedRecord rec{};
    rec.event_time_ns = t.time_of_event;
    rec.stream = PersistStream::MarketDataTrade;

    RowBuilder rb(rec.line, sizeof(rec.line));
    if (ch_idx < channel_labels_.size()) {
        rb.putUint64Raw(channel_labels_[ch_idx].ch_id);
        rb.comma();
        rb.putCleanString(channel_labels_[ch_idx].name);
    } else {
        rb.putUint64Raw(0);
        rb.comma();
    }
    rb.comma(); rb.putOptU64(t.time_of_event);
    rb.comma(); rb.putOptU64(t.tradable_instrument_id);
    rb.comma(); rb.putCleanStr(t.trading_venue, sizeof(t.trading_venue));
    rb.comma(); rb.putOptU64(t.matched_time);
    rb.comma(); rb.putCleanStr(t.ring_session, sizeof(t.ring_session));
    rb.comma(); rb.putOptU8(t.trade_cancel_flag);
    rb.comma(); rb.putPrice1e6(t.price);
    rb.comma(); rb.putOptU32(t.volume);
    rb.comma(); rb.putOptU64(t.match_id);
    rb.comma(); rb.putOptChar(t.trade_at_reference_price_type);
    rb.comma(); rb.putOptU8(t.sub_type_of_trade);
    rb.comma(); rb.putOptU32(t.strategy_leg_count);
    rb.comma();
    for (size_t i = 0; i < t.legs.size(); ++i) {
        if (i > 0) {
            rb.putChar(';');
        }
        const TradeLegRecord& leg = t.legs[i];
        rb.putPrice1e6(leg.leg_price);
        rb.putChar(':');
        rb.putOptU32(leg.leg_volume);
        rb.putChar(':');
        rb.putOptU64(leg.leg_match_id);
        rb.putChar(':');
        rb.putOptChar(leg.leg_trade_at_ref_price_type);
    }
    rec.len = rb.finishWithNewline();

    enqueueRecord(rec);
}

void FileMarketDataSink::onInstrumentState(LogicalChannelIndex ch_idx, const InstrumentMarketState& s) noexcept {
    if (!persistence_cfg_.enabled || !persistence_cfg_.instrument_state) {
        return;
    }
    PersistedRecord rec{};
    rec.event_time_ns = s.time_of_event;
    rec.stream = PersistStream::InstrumentState;

    RowBuilder rb(rec.line, sizeof(rec.line));
    if (ch_idx < channel_labels_.size()) {
        rb.putUint64Raw(channel_labels_[ch_idx].ch_id);
        rb.comma();
        rb.putCleanString(channel_labels_[ch_idx].name);
    } else {
        rb.putUint64Raw(0);
        rb.comma();
    }
    rb.comma(); rb.putOptU64(s.time_of_event);
    rb.comma(); rb.putOptU64(s.tradable_instrument_id);
    rb.comma(); rb.putCleanString(s.contract_code);
    rb.comma(); rb.putOptU16(s.source_channel_idx);
    rb.comma(); rb.putOptU8(s.trading_state);
    rb.comma(); rb.putOptChar(s.trading_state_condition);
    rb.comma(); rb.putOptChar(s.timetable_control_type);
    rb.comma(); rb.putOptU64(s.start_time);
    rb.comma(); rb.putOptU64(s.end_time);
    rb.comma(); rb.putBool01(s.has_instrument_override_312);
    rec.len = rb.finishWithNewline();

    enqueueRecord(rec);
}

void FileMarketDataSink::onIndicativeOpen(LogicalChannelIndex ch_idx, const IndicativeOpeningState& s) noexcept {
    if (!persistence_cfg_.enabled || !persistence_cfg_.indicative_open) {
        return;
    }
    PersistedRecord rec{};
    rec.event_time_ns = s.time_of_event;
    rec.stream = PersistStream::IndicativeOpen;

    RowBuilder rb(rec.line, sizeof(rec.line));
    if (ch_idx < channel_labels_.size()) {
        rb.putUint64Raw(channel_labels_[ch_idx].ch_id);
        rb.comma();
        rb.putCleanString(channel_labels_[ch_idx].name);
    } else {
        rb.putUint64Raw(0);
        rb.comma();
    }
    rb.comma(); rb.putOptU64(s.time_of_event);
    rb.comma(); rb.putOptU64(s.tradable_instrument_id);
    rb.comma(); rb.putPrice1e6(s.iop);
    rb.comma(); rb.putPrice1e6(s.iomp);
    rb.comma(); rb.putOptU32(s.volume);
    rb.comma(); rb.putBool01(s.active);
    rec.len = rb.finishWithNewline();

    enqueueRecord(rec);
}

void FileMarketDataSink::onEodStats(LogicalChannelIndex ch_idx, const EodTradeStats& s) noexcept {
    if (!persistence_cfg_.enabled || !persistence_cfg_.eod_stats) {
        return;
    }
    PersistedRecord rec{};
    rec.event_time_ns = s.time_of_event;
    rec.stream = PersistStream::EodStats;

    RowBuilder rb(rec.line, sizeof(rec.line));
    if (ch_idx < channel_labels_.size()) {
        rb.putUint64Raw(channel_labels_[ch_idx].ch_id);
        rb.comma();
        rb.putCleanString(channel_labels_[ch_idx].name);
    } else {
        rb.putUint64Raw(0);
        rb.comma();
    }
    rb.comma(); rb.putOptU64(s.time_of_event);
    rb.comma(); rb.putOptU64(s.tradable_instrument_id);
    rb.comma(); rb.putPrice1e6(s.open_price);
    rb.comma(); rb.putPrice1e6(s.trade_high);
    rb.comma(); rb.putPrice1e6(s.trade_low);
    rb.comma(); rb.putPrice1e6(s.closing_price);
    rec.len = rb.finishWithNewline();

    enqueueRecord(rec);
}

void FileMarketDataSink::onContractDef(LogicalChannelIndex ch_idx,
                                       uint64_t pkt_send_time_ns,
                                       const ContractDefMsg& m) noexcept {
    if (!persistence_cfg_.enabled || !persistence_cfg_.contract_def) {
        return;
    }
    PersistedRecord rec{};
    rec.event_time_ns = pkt_send_time_ns;
    rec.stream = PersistStream::ContractDef;

    RowBuilder rb(rec.line, sizeof(rec.line));
    if (ch_idx < channel_labels_.size()) {
        rb.putUint64Raw(channel_labels_[ch_idx].ch_id);
        rb.comma();
        rb.putCleanString(channel_labels_[ch_idx].name);
    } else {
        rb.putUint64Raw(0);
        rb.comma();
    }
    rb.comma(); rb.putOptU64(pkt_send_time_ns);
    rb.comma(); rb.putCleanStr(m.trading_venue, sizeof(m.trading_venue));
    rb.comma(); rb.putCleanStr(m.contract_code, sizeof(m.contract_code));
    rb.comma(); rb.putStrSpacesToUnderscore(m.name, sizeof(m.name));
    rb.comma(); rb.putOptChar(m.contract_type);
    rb.comma(); rb.putCleanStr(m.product_code, sizeof(m.product_code));
    rb.comma(); rb.putOptChar(m.underlying_type);
    rb.comma(); rb.putCleanStr(m.underlying_contract_code, sizeof(m.underlying_contract_code));
    rb.comma(); rb.putCleanStr(m.trading_currency, sizeof(m.trading_currency));
    rb.comma(); rb.putOptChar(m.settlement_type);
    rb.comma(); rb.putOptChar(m.settlement_pricing_method);
    rb.comma(); rb.putOptI8(m.exercise_style);
    rb.comma(); rb.putStrSpacesToUnderscore(m.lot_unit, sizeof(m.lot_unit));
    rb.comma(); rb.putOptU64(m.lot_size);
    rb.comma(); rb.putOptChar(m.lot_size_type);
    rb.comma(); rb.putOptChar(m.price_type);
    rb.comma(); rb.putOptU32(m.first_trading_date);
    rec.len = rb.finishWithNewline();

    enqueueRecord(rec);
}

void FileMarketDataSink::onOutrightDef(LogicalChannelIndex ch_idx,
                                       uint64_t pkt_send_time_ns,
                                       const OutrightDefMsg& m) noexcept {
    if (!persistence_cfg_.enabled || !persistence_cfg_.outright_def) {
        return;
    }
    PersistedRecord rec{};
    rec.event_time_ns = pkt_send_time_ns;
    rec.stream = PersistStream::OutrightDef;

    RowBuilder rb(rec.line, sizeof(rec.line));
    if (ch_idx < channel_labels_.size()) {
        rb.putUint64Raw(channel_labels_[ch_idx].ch_id);
        rb.comma();
        rb.putCleanString(channel_labels_[ch_idx].name);
    } else {
        rb.putUint64Raw(0);
        rb.comma();
    }
    rb.comma(); rb.putOptU64(pkt_send_time_ns);
    rb.comma(); rb.putCleanStr(m.trading_venue, sizeof(m.trading_venue));
    rb.comma(); rb.putOptU64(m.tradable_instrument_id);
    rb.comma(); rb.putOptU64(m.merged_tradable_instrument_id);
    rb.comma(); rb.putOptU64(m.linked_tradable_instrument_id);
    rb.comma(); rb.putCleanStr(m.product_code, sizeof(m.product_code));
    rb.comma(); rb.putOptChar(m.contract_type);
    rb.comma(); rb.putCleanStr(m.trading_currency, sizeof(m.trading_currency));
    rb.comma(); rb.putCleanStr(m.contract_code, sizeof(m.contract_code));
    rb.comma(); rb.putOptU32(m.expiry_date);
    rb.comma(); rb.putOptChar(m.prompt_type);
    rb.comma(); rb.putPrice1e6(m.strike_price);
    rb.comma(); rb.putOptChar(m.option_type);
    rb.comma(); rb.putOptI8(m.exercise_style);
    rb.comma(); rb.putCleanStr(m.prompt_date_label, sizeof(m.prompt_date_label));
    rb.comma(); rb.putCleanStr(m.price_code, sizeof(m.price_code));
    rb.comma(); rb.putCleanStr(m.isin, sizeof(m.isin));
    rb.comma(); rb.putCleanStr(m.cfi_code, sizeof(m.cfi_code));
    rb.comma(); rb.putCleanStr(m.market_code, sizeof(m.market_code));
    rb.comma(); rb.putCleanStr(m.market_segment_code, sizeof(m.market_segment_code));
    rb.comma(); rb.putOptU32(m.tick_size_id);
    rb.comma(); rb.putOptU64(m.lot_size);
    rb.comma(); rb.putOptChar(m.lot_size_type);
    rb.comma(); rb.putOptU32(m.last_trading_date);
    rb.comma(); rb.putOptChar(m.settlement_type);
    rb.comma(); rb.putOptChar(m.settlement_pricing_method);
    rb.comma(); rb.putOptChar(m.underlying_type);
    rec.len = rb.finishWithNewline();

    enqueueRecord(rec);
}

void FileMarketDataSink::onStrategyDef(LogicalChannelIndex ch_idx,
                                       uint64_t pkt_send_time_ns,
                                       const StrategyDefMsg& m) noexcept {
    if (!persistence_cfg_.enabled || !persistence_cfg_.strategy_def) {
        return;
    }
    PersistedRecord rec{};
    rec.event_time_ns = pkt_send_time_ns;
    rec.stream = PersistStream::StrategyDef;

    RowBuilder rb(rec.line, sizeof(rec.line));
    if (ch_idx < channel_labels_.size()) {
        rb.putUint64Raw(channel_labels_[ch_idx].ch_id);
        rb.comma();
        rb.putCleanString(channel_labels_[ch_idx].name);
    } else {
        rb.putUint64Raw(0);
        rb.comma();
    }
    rb.comma(); rb.putOptU64(pkt_send_time_ns);
    rb.comma(); rb.putCleanStr(m.trading_venue, sizeof(m.trading_venue));
    rb.comma(); rb.putOptU64(m.tradable_instrument_id);
    rb.comma(); rb.putOptU64(m.merged_tradable_instrument_id);
    rb.comma(); rb.putCleanStr(m.product_code, sizeof(m.product_code));
    rb.comma(); rb.putOptChar(m.contract_type);
    rb.comma(); rb.putCleanStr(m.trading_currency, sizeof(m.trading_currency));
    rb.comma(); rb.putOptU32(m.strategy_type_code);
    rb.comma(); rb.putCleanStr(m.contract_code, sizeof(m.contract_code));
    rb.comma(); rb.putOptI8(m.exercise_style);
    rb.comma(); rb.putCleanStr(m.price_code, sizeof(m.price_code));
    rb.comma(); rb.putCleanStr(m.market_code, sizeof(m.market_code));
    rb.comma(); rb.putCleanStr(m.market_segment_code, sizeof(m.market_segment_code));
    rb.comma(); rb.putOptU32(m.tick_size_id);
    rb.comma(); rb.putOptU64(m.lot_size);
    rb.comma(); rb.putOptChar(m.lot_size_type);
    rb.comma(); rb.putOptU32(m.last_trading_date);
    rb.comma(); rb.putOptChar(m.settlement_type);
    rb.comma(); rb.putOptChar(m.settlement_pricing_method);
    rb.comma(); rb.putOptChar(m.underlying_type);
    rb.comma(); rb.putOptU32(m.strategy_leg_count);
    rb.comma(); putStrategyLegs(rb, m.legs.data(), m.strategy_leg_count);
    rec.len = rb.finishWithNewline();

    enqueueRecord(rec);
}

void FileMarketDataSink::onPriceLimits(LogicalChannelIndex ch_idx,
                                       uint64_t pkt_send_time_ns,
                                       const PriceLimitsMsg& m) noexcept {
    if (!persistence_cfg_.enabled || !persistence_cfg_.price_limits) {
        return;
    }
    PersistedRecord rec{};
    rec.event_time_ns = pkt_send_time_ns;
    rec.stream = PersistStream::PriceLimits;

    RowBuilder rb(rec.line, sizeof(rec.line));
    if (ch_idx < channel_labels_.size()) {
        rb.putUint64Raw(channel_labels_[ch_idx].ch_id);
        rb.comma();
        rb.putCleanString(channel_labels_[ch_idx].name);
    } else {
        rb.putUint64Raw(0);
        rb.comma();
    }
    rb.comma(); rb.putOptU64(pkt_send_time_ns);
    rb.comma(); rb.putOptU64(m.tradable_instrument_id);
    rb.comma(); rb.putPrice1e6(m.upper_price_limit);
    rb.comma(); rb.putPrice1e6(m.lower_price_limit);
    rb.comma(); rb.putOptU64(m.transaction_time);
    rec.len = rb.finishWithNewline();

    enqueueRecord(rec);
}

void FileMarketDataSink::onInstrumentDef(LogicalChannelIndex ch_idx,
                                         const InstrumentDefRecord& r) noexcept {
    if (!persistence_cfg_.enabled || !persistence_cfg_.instrument_def) {
        return;
    }
    const InstrumentDefMsg& m = r.def;
    PersistedRecord rec{};
    rec.event_time_ns = r.pkt_send_time_ns;
    rec.stream = PersistStream::InstrumentDef;

    RowBuilder rb(rec.line, sizeof(rec.line));
    if (ch_idx < channel_labels_.size()) {
        rb.putUint64Raw(channel_labels_[ch_idx].ch_id);
        rb.comma();
        rb.putCleanString(channel_labels_[ch_idx].name);
    } else {
        rb.putUint64Raw(0);
        rb.comma();
    }
    rb.comma(); rb.putOptU64(r.pkt_send_time_ns);
    rb.comma(); rb.putOptU64(m.instrument_id);
    rb.comma(); rb.putStrSpacesToUnderscore(m.name, sizeof(m.name));
    rb.comma(); rb.putCleanStr(m.contract_code, sizeof(m.contract_code));
    rb.comma(); rb.putOptU64(m.underlying_instrument_id);
    rb.comma(); rb.putOptU32(m.expiry_date);
    rb.comma(); rb.putPrice1e6(m.strike_price);
    rb.comma(); rb.putOptChar(m.option_type);
    rb.comma(); rb.putCleanStr(m.cfi_code, sizeof(m.cfi_code));
    rb.comma(); rb.putCleanStr(m.isin, sizeof(m.isin));
    rec.len = rb.finishWithNewline();

    enqueueRecord(rec);
}

void FileMarketDataSink::onTradableInstrumentDef(LogicalChannelIndex ch_idx,
                                                 const TradableInstrumentDefRecord& r) noexcept {
    if (!persistence_cfg_.enabled || !persistence_cfg_.tradable_instrument_def) {
        return;
    }
    PersistedRecord rec{};
    rec.event_time_ns = r.pkt_send_time_ns;
    rec.stream = PersistStream::TradableInstrumentDef;

    RowBuilder rb(rec.line, sizeof(rec.line));
    if (ch_idx < channel_labels_.size()) {
        rb.putUint64Raw(channel_labels_[ch_idx].ch_id);
        rb.comma();
        rb.putCleanString(channel_labels_[ch_idx].name);
    } else {
        rb.putUint64Raw(0);
        rb.comma();
    }
    rb.comma(); rb.putOptU64(r.pkt_send_time_ns);
    rb.comma(); rb.putOptU64(r.tradable_instrument_id);
    rb.comma(); rb.putOptU64(r.instrument_id);
    rb.comma(); rb.putCleanStr(r.trading_venue, sizeof(r.trading_venue));
    rb.comma(); rb.putOptU32(r.business_days_to_expiry);
    rb.comma(); rb.putOptU32(r.last_trading_date);
    rb.comma(); rb.putOptU32(r.tick_size_id);
    rb.comma(); rb.putCleanStr(r.contract_code, sizeof(r.contract_code));
    rb.comma(); rb.putOptChar(r.contract_type);
    rb.comma(); rb.putOptChar(r.instrument_type);
    rb.comma(); rb.putCleanStr(r.trading_currency, sizeof(r.trading_currency));
    rb.comma(); rb.putCleanStr(r.market_code, sizeof(r.market_code));
    rb.comma(); rb.putCleanStr(r.market_segment_code, sizeof(r.market_segment_code));
    rb.comma(); rb.putCleanStr(r.product_code, sizeof(r.product_code));
    rb.comma(); rb.putOptU64(r.underlying_tradable_instrument_id);
    rb.comma(); rb.putOptU32(r.settlement_date);
    rb.comma(); rb.putOptU32(r.expiry_date);
    rb.comma(); rb.putOptChar(r.option_type);
    rb.comma(); rb.putPrice1e6(r.strike_price);
    rb.comma(); rb.putCleanStr(r.cfi_code, sizeof(r.cfi_code));
    rb.comma(); rb.putCleanStr(r.isin, sizeof(r.isin));
    rb.comma(); rb.putOptU8(r.trade_at_reference);
    rb.comma(); rb.putCleanStr(r.price_code, sizeof(r.price_code));
    rb.comma(); rb.putCleanStr(r.prompt_date_label, sizeof(r.prompt_date_label));
    rb.comma(); rb.putOptChar(r.prompt_type);
    rb.comma(); rb.putOptU32(r.option_strike_relative_position);
    rb.comma(); rb.putOptU32(r.strategy_type_code);
    rb.comma(); rb.putOptU32(r.strategy_leg_count);
    rb.comma(); putStrategyLegs(rb, r.legs.data(), r.legs.size());
    rec.len = rb.finishWithNewline();

    enqueueRecord(rec);
}

std::FILE* FileMarketDataSink::ensureStreamFileOpen(PersistStream stream, uint32_t yyyymmdd) noexcept {
    const size_t idx = static_cast<size_t>(stream);
    if (idx >= kPersistStreamCount) {
        return nullptr;
    }
    StreamFileState& st = files_[idx];
    if (st.fp != nullptr && st.open_yyyymmdd == yyyymmdd) {
        return st.fp;
    }

    if (st.fp != nullptr) {
        std::fflush(st.fp);
        std::fclose(st.fp);
        st.fp = nullptr;
        st.open_yyyymmdd = 0;
    }
    st.ref_dedup.clear();

    char date_buf[16];
    std::snprintf(date_buf, sizeof(date_buf), "%08u", static_cast<unsigned>(yyyymmdd));

    std::error_code ec;
    const std::filesystem::path dir_path = std::filesystem::path(persistence_cfg_.base_dir) / date_buf;
    std::filesystem::create_directories(dir_path, ec);
    if (ec) {
        std::fprintf(stderr, "[ERROR] Persistence failed to create directory '%s': %s\n",
                     dir_path.string().c_str(), ec.message().c_str());
        return nullptr;
    }

    const std::filesystem::path file_path = dir_path / fileNameForStream(stream);
    if (isRefDataStream(stream) && std::filesystem::exists(file_path, ec)) {
        seedRefDataDedupFromExistingFile(stream, file_path, st.ref_dedup);
    }

    std::FILE* fp = std::fopen(file_path.c_str(), "ab");
    if (!fp) {
        std::fprintf(stderr, "[ERROR] Persistence failed to open file '%s' for append\n",
                     file_path.string().c_str());
        return nullptr;
    }

    if (!st.io_buf) {
        st.io_buf = std::make_unique<char[]>(kStreamStdioBufferBytes);
    }
    std::setvbuf(fp, st.io_buf.get(), _IOFBF, kStreamStdioBufferBytes);

    bool need_header = true;
    if (std::fseek(fp, 0, SEEK_END) == 0) {
        const long cur_pos = std::ftell(fp);
        if (cur_pos > 0) {
            need_header = false;
        }
    }

    if (need_header) {
        const std::string& hdr = headerForStream(stream);
        std::fwrite(hdr.data(), 1, hdr.size(), fp);
        std::fputc('\n', fp);
    }

    st.fp = fp;
    st.open_yyyymmdd = yyyymmdd;
    return st.fp;
}

void FileMarketDataSink::writeRecordOnWriterThread(const PersistedRecord& rec) noexcept {
    const uint32_t trading_day = londonTradingDateYyyymmdd(rec.event_time_ns);
    std::FILE* fp = ensureStreamFileOpen(rec.stream, trading_day);
    if (!fp) {
        return;
    }
    if (rec.len > 0) {
        if (isRefDataStream(rec.stream)) {
            StreamFileState& st = files_[static_cast<size_t>(rec.stream)];
            std::string_view pk_sv;
            std::string_view payload_sv;
            if (extractRefDataKeyAndPayload(rec.stream, std::string_view(rec.line, rec.len), pk_sv, payload_sv)) {
                std::string pk_key(pk_sv);
                auto it = st.ref_dedup.find(pk_key);
                if (it != st.ref_dedup.end() && it->second == payload_sv) {
                    dedup_skipped_count_.fetch_add(1, std::memory_order_relaxed);
                    return;
                }
                const size_t written = std::fwrite(rec.line, 1, rec.len, fp);
                if (written == rec.len) {
                    written_count_.fetch_add(1, std::memory_order_relaxed);
                    if (it != st.ref_dedup.end()) {
                        it->second.assign(payload_sv.data(), payload_sv.size());
                    } else {
                        st.ref_dedup.emplace(std::move(pk_key), std::string(payload_sv));
                    }
                }
                return;
            }
        }
        const size_t written = std::fwrite(rec.line, 1, rec.len, fp);
        if (written == rec.len) {
            written_count_.fetch_add(1, std::memory_order_relaxed);
        }
    }
}

void FileMarketDataSink::flushAllOpenFiles() noexcept {
    for (auto& st : files_) {
        if (st.fp != nullptr) {
            std::fflush(st.fp);
        }
    }
}

void FileMarketDataSink::closeAllOpenFiles() noexcept {
    for (auto& st : files_) {
        if (st.fp != nullptr) {
            std::fflush(st.fp);
            std::fclose(st.fp);
            st.fp = nullptr;
            st.open_yyyymmdd = 0;
        }
        st.ref_dedup.clear();
    }
}

void FileMarketDataSink::writerThreadLoop() noexcept {
    PersistedRecord rec{};
    const uint64_t flush_interval_ns = persistence_cfg_.flush_interval_ms * 1000000ULL;
    uint64_t last_flush_ns = monotonicNowNs();
    bool dirty_since_flush = false;

    while (running_.load(std::memory_order_acquire)) {
        size_t batch = 0;
        for (size_t i = 0; i < 512; ++i) {
            if (!queue_.tryPop(rec)) {
                break;
            }
            writeRecordOnWriterThread(rec);
            dirty_since_flush = true;
            ++batch;
        }

        const uint64_t now_ns = monotonicNowNs();
        if (dirty_since_flush && (flush_interval_ns == 0ULL || (now_ns - last_flush_ns) >= flush_interval_ns)) {
            flushAllOpenFiles();
            last_flush_ns = now_ns;
            dirty_since_flush = false;
        }

        if (batch == 0) {
            sleepNs(1000000ULL); // 1 ms idle sleep when queue is empty
        }
    }

    // Shutdown drain: exhaust all queued records after upstream BusinessEngine has stopped.
    while (queue_.tryPop(rec)) {
        writeRecordOnWriterThread(rec);
    }
    closeAllOpenFiles();
}

} // namespace lme::md
