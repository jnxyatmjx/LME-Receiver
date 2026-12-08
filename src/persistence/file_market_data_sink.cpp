#include "lme/persistence/file_market_data_sink.h"

#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <initializer_list>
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

    void putPriceU64_1e6(uint64_t v) noexcept {
        if (!isNullUint64(v)) {
            putUint64Raw(v);
        }
    }

    void putMsgSource(MessageSource src) noexcept {
        putChar(src == MessageSource::RefreshSnapshot ? '1' : '0');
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

    void putOptI32(int32_t v) noexcept {
        if (!isNullInt32(v)) {
            putInt64Raw(static_cast<int64_t>(v));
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

constexpr bool isStateDedupStream(PersistStream stream) noexcept {
    switch (stream) {
        case PersistStream::ContractDef:
        case PersistStream::OutrightDef:
        case PersistStream::StrategyDef:
        case PersistStream::PriceLimits:
        case PersistStream::InstrumentDef:
        case PersistStream::TradableInstrumentDef:
        case PersistStream::FuturesIntradayStats:
        case PersistStream::PrmRefPrices:
        case PersistStream::PrmDailySummaryPositions:
        case PersistStream::PrmDailySummaryWarrants:
            return true;
        default:
            return false;
    }
}

size_t splitCsvColumnsView(std::string_view line,
                           std::string_view* cols,
                           size_t* col_offsets,
                           size_t max_cols) noexcept {
    size_t count = 0;
    size_t start = 0;
    for (size_t i = 0; i <= line.size() && count < max_cols; ++i) {
        if (i == line.size() || line[i] == ',') {
            col_offsets[count] = start;
            cols[count] = line.substr(start, i - start);
            ++count;
            start = i + 1u;
        }
    }
    return count;
}

void buildCompositeKey(std::string& out_pk, std::initializer_list<std::string_view> parts) {
    size_t total = 0;
    for (const auto& p : parts) {
        total += p.size() + 1u;
    }
    out_pk.clear();
    out_pk.reserve(total);
    bool first = true;
    for (const auto& p : parts) {
        if (!first) {
            out_pk.push_back('|');
        }
        first = false;
        out_pk.append(p.data(), p.size());
    }
}

// Extracts the primary key and canonical business payload (excluding packet/event timestamps, channel prefix,
// and msg_source) from a formatted state-like or reference-data CSV data row for intraday deduplication.
bool extractStateKeyAndPayload(PersistStream stream,
                               std::string_view raw_line,
                               std::string& out_pk,
                               std::string_view& out_payload) {
    while (!raw_line.empty() && (raw_line.back() == '\n' || raw_line.back() == '\r')) {
        raw_line.remove_suffix(1);
    }

    // Original 6 reference-data streams (6..11): untouched extraction logic.
    if (stream >= PersistStream::ContractDef && stream <= PersistStream::TradableInstrumentDef) {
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

        std::string_view pk_sv;
        if (!pk_is_second_biz_col) {
            const size_t end0 = out_payload.find(',');
            pk_sv = (end0 == std::string_view::npos) ? out_payload : out_payload.substr(0, end0);
        } else {
            const size_t p1 = out_payload.find(',');
            if (p1 == std::string_view::npos) return false;
            const size_t p2 = out_payload.find(',', p1 + 1u);
            pk_sv = (p2 == std::string_view::npos)
                        ? out_payload.substr(p1 + 1u)
                        : out_payload.substr(p1 + 1u, p2 - (p1 + 1u));
        }
        if (pk_sv.empty()) {
            return false;
        }
        out_pk.assign(pk_sv.data(), pk_sv.size());
        return true;
    }

    std::string_view cols[42];
    size_t col_offsets[42];
    const size_t n = splitCsvColumnsView(raw_line, cols, col_offsets, 42);

    switch (stream) {
        case PersistStream::FuturesIntradayStats: {
            if (n != 10 || cols[3] != "352" || cols[6].empty()) {
                return false;
            }
            out_payload = raw_line.substr(col_offsets[5]);
            buildCompositeKey(out_pk, {cols[3], cols[6]});
            return true;
        }

        case PersistStream::PrmRefPrices: {
            if (n != 40) {
                return false;
            }
            out_payload = raw_line.substr(col_offsets[6]);
            const std::string_view mt = cols[4];
            if (mt == "401") {
                buildCompositeKey(out_pk, {mt, cols[6], cols[7], cols[8], cols[9], cols[11], cols[12], cols[16]});
                return true;
            }
            if (mt == "402") {
                buildCompositeKey(out_pk, {mt, cols[6], cols[12], cols[9], cols[16], cols[23], cols[25]});
                return true;
            }
            if (mt == "403") {
                buildCompositeKey(out_pk, {mt, cols[6], cols[7], cols[10], cols[15], cols[17], cols[18]});
                return true;
            }
            if (mt == "404") {
                buildCompositeKey(out_pk, {mt, cols[6], cols[13], cols[14], cols[27], cols[28], cols[29], cols[30]});
                return true;
            }
            if (mt == "405") {
                buildCompositeKey(out_pk, {mt, cols[6], cols[7], cols[35], cols[36], cols[39], cols[16]});
                return true;
            }
            return false;
        }

        case PersistStream::PrmDailySummaryPositions: {
            if (n != 25) {
                return false;
            }
            out_payload = raw_line.substr(col_offsets[5]);
            const std::string_view mt = cols[3];
            if (mt == "420") {
                buildCompositeKey(out_pk, {mt, cols[5], cols[7], cols[10]});
                return true;
            }
            if (mt == "421") {
                buildCompositeKey(out_pk, {mt, cols[5], cols[12]});
                return true;
            }
            if (mt == "422") {
                buildCompositeKey(out_pk, {mt, cols[5], cols[11]});
                return true;
            }
            if (mt == "423") {
                buildCompositeKey(out_pk, {mt, cols[5], cols[8], cols[11]});
                return true;
            }
            if (mt == "424") {
                buildCompositeKey(out_pk, {mt, cols[5], cols[6], cols[9], cols[10]});
                return true;
            }
            return false;
        }

        case PersistStream::PrmDailySummaryWarrants: {
            if (n != 12 || cols[3] != "426") {
                return false;
            }
            out_payload = raw_line.substr(col_offsets[5]);
            buildCompositeKey(out_pk, {cols[3], cols[5], cols[6], cols[7], cols[8], cols[9], cols[10]});
            return true;
        }

        default:
            return false;
    }
}

void seedStateDedupFromExistingFile(PersistStream stream,
                                    const std::filesystem::path& file_path,
                                    std::unordered_map<std::string, std::string>& dedup_map) noexcept {
    try {
        std::ifstream ifs(file_path);
        if (!ifs) {
            return;
        }
        std::string line;
        if (!std::getline(ifs, line)) {
            return; // Skip header row
        }
        std::string pk;
        while (std::getline(ifs, line)) {
            std::string_view payload_sv;
            if (extractStateKeyAndPayload(stream, line, pk, payload_sv)) {
                dedup_map[pk] = std::string(payload_sv);
            }
        }
    } catch (...) {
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
    if (persistence_cfg_.futures_l3_order_by_order) {
        cb.on_order_add = [this](LogicalChannelIndex ch, MessageSource src, const OrderAddAmendMsg& m) {
            onOrderAdd(ch, src, m);
        };
        cb.on_order_amend = [this](LogicalChannelIndex ch, MessageSource src, const OrderAddAmendMsg& m) {
            onOrderAmend(ch, src, m);
        };
        cb.on_order_cancel = [this](LogicalChannelIndex ch, MessageSource src, const OrderCancelMsg& m) {
            onOrderCancel(ch, src, m);
        };
        cb.on_order_executed = [this](LogicalChannelIndex ch, MessageSource src, const OrderExecutedMsg& m) {
            onOrderExecuted(ch, src, m);
        };
        cb.on_order_book_clear = [this](LogicalChannelIndex ch, MessageSource src, const OrderBookClearMsg& m) {
            onOrderBookClear(ch, src, m);
        };
    }
    if (persistence_cfg_.futures_intraday_stats) {
        cb.on_intraday_stats = [this](LogicalChannelIndex ch, MessageSource src, const TradeStatsIntradayMsg& m) {
            onIntradayStats(ch, src, m);
        };
    }
    if (persistence_cfg_.ior_status_orders_trade) {
        cb.on_product_state = [this](LogicalChannelIndex ch, MessageSource src, const MarketStateProductMsg& m) {
            onProductState(ch, src, m);
        };
        cb.on_market_data_order = [this](LogicalChannelIndex ch, MessageSource src, const MarketDataOrderRecord& r) {
            onMarketDataOrder(ch, src, r);
        };
        cb.on_indicative_trade_price = [this](LogicalChannelIndex ch, MessageSource src, const IndicativeTradePriceMsg& m) {
            onIndicativeTradePrice(ch, src, m);
        };
    }
    if (persistence_cfg_.prm_ref_prices) {
        cb.on_reference_price = [this](LogicalChannelIndex ch, MessageSource src, uint64_t ts, const ReferencePriceMsg& m) {
            onReferencePrice(ch, src, ts, m);
        };
        cb.on_reference_forward_curve_price =
            [this](LogicalChannelIndex ch, MessageSource src, uint64_t ts, const ReferenceForwardCurvePriceMsg& m) {
                onReferenceForwardCurvePrice(ch, src, ts, m);
            };
        cb.on_reference_fx_rate = [this](LogicalChannelIndex ch, MessageSource src, uint64_t ts, const ReferenceFxRateMsg& m) {
            onReferenceFxRate(ch, src, ts, m);
        };
        cb.on_reference_volatility_price =
            [this](LogicalChannelIndex ch, MessageSource src, uint64_t ts, const ReferenceVolatilityPriceMsg& m) {
                onReferenceVolatilityPrice(ch, src, ts, m);
            };
        cb.on_reference_auction_price =
            [this](LogicalChannelIndex ch, MessageSource src, uint64_t ts, const ReferenceAuctionPriceMsg& m) {
                onReferenceAuctionPrice(ch, src, ts, m);
            };
    }
    if (persistence_cfg_.prm_daily_summary_positions) {
        cb.on_open_interest = [this](LogicalChannelIndex ch, MessageSource src, uint64_t ts, const OpenInterestMsg& m) {
            onOpenInterest(ch, src, ts, m);
        };
        cb.on_open_interest_band =
            [this](LogicalChannelIndex ch, MessageSource src, uint64_t ts, const OpenInterestBandMsg& m) {
                onOpenInterestBand(ch, src, ts, m);
            };
        cb.on_position_band = [this](LogicalChannelIndex ch, MessageSource src, uint64_t ts, const PositionBandMsg& m) {
            onPositionBand(ch, src, ts, m);
        };
        cb.on_warrant_band = [this](LogicalChannelIndex ch, MessageSource src, uint64_t ts, const WarrantBandMsg& m) {
            onWarrantBand(ch, src, ts, m);
        };
        cb.on_trading_volume = [this](LogicalChannelIndex ch, MessageSource src, uint64_t ts, const TradingVolumeMsg& m) {
            onTradingVolume(ch, src, ts, m);
        };
    }
    if (persistence_cfg_.prm_daily_summary_warrants) {
        cb.on_warehouse_stock_movement =
            [this](LogicalChannelIndex ch, MessageSource src, uint64_t ts, const WarehouseStockMovementMsg& m) {
                onWarehouseStockMovement(ch, src, ts, m);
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
        case PersistStream::InstrumentDef:            return "InstrumentDefinition.csv";
        case PersistStream::TradableInstrumentDef:    return "TradableInstrumentDefinition.csv";
        case PersistStream::FuturesL3OrderByOrder:    return "FuturesL3OrderByOrder.csv";
        case PersistStream::FuturesIntradayStats:     return "FuturesIntradayStats.csv";
        case PersistStream::IorStatusOrdersTrade:     return "IorStatusOrdersTrade.csv";
        case PersistStream::PrmRefPrices:             return "PrmRefPrices.csv";
        case PersistStream::PrmDailySummaryPositions: return "PrmDailySummaryPositions.csv";
        case PersistStream::PrmDailySummaryWarrants:  return "PrmDailySummaryWarrants.csv";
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

    static const std::string kFuturesL3OrderByOrderHeader =
        "ch_id,channel_name,time_of_event,msg_type,msg_source,trading_venue,"
        "tradable_instrument_id,t1,t2,t3,order_id,buy_sell,price_1e6,volume,"
        "order_book_position,match_id,trade_cancel_flag,sub_type_of_trade,strategy_leg_count,legs";

    static const std::string kFuturesIntradayStatsHeader =
        "ch_id,channel_name,time_of_event,msg_type,msg_source,trading_venue,"
        "tradable_instrument_id,open_price_1e6,trade_high_1e6,trade_low_1e6";

    static const std::string kIorStatusOrdersTradeHeader =
        "ch_id,channel_name,time_of_event,msg_type,msg_source,trading_venue,"
        "product_code,ring_session,tradable_instrument_id,trading_state,cancellation_reason,"
        "buy_sell,price_1e6,volume,indicative_price_type,indicative_trade_price_1e6,"
        "strategy_leg_count,legs";

    static const std::string kPrmRefPricesHeader =
        "ch_id,channel_name,pkt_send_time,time_of_event,msg_type,msg_source,"
        "business_date,category,price_type,price_status,fx_type,instrument_id,"
        "product_code,contract_code,expiry_date,maturity_date,currency_code,"
        "base_currency_code,target_currency_code,bid_1e6,price_1e6,ask_1e6,"
        "conversion_rate_1e6,prompt_date_1,prompt_date_label_1,prompt_date_2,"
        "prompt_date_label_2,surface_domain,delta_1e6,strike_price_1e6,atm,"
        "call_volatility_1e6,put_volatility_1e6,call_premium_1e6,put_premium_1e6,"
        "commodity,session,bid_volume,ask_volume,auction_price_type";

    static const std::string kPrmDailySummaryPositionsHeader =
        "ch_id,channel_name,pkt_send_time,msg_type,msg_source,business_date,"
        "trade_date,oi_type,warrant_band_type,calculation_type,instrument_id,"
        "product_code,contract_code,contract_type,currency_code,volume,"
        "unreported_warrants_1e6,date_band_count,date_bands,"
        "long_position_band_count,long_bands,short_position_band_count,short_bands,"
        "warrant_band_count,warrant_bands";

    static const std::string kPrmDailySummaryWarrantsHeader =
        "ch_id,channel_name,pkt_send_time,msg_type,msg_source,report_date,"
        "report_level,product_code,location,grade_code,stock_status,stock_quantity";

    switch (stream) {
        case PersistStream::TopOfBook:                return kTopOfBookHeader;
        case PersistStream::AggBook:                  return kAggBookHeader;
        case PersistStream::MarketDataTrade:          return kTradeHeader;
        case PersistStream::InstrumentState:          return kInstrumentStateHeader;
        case PersistStream::IndicativeOpen:           return kIndicativeOpenHeader;
        case PersistStream::EodStats:                 return kEodStatsHeader;
        case PersistStream::ContractDef:              return kContractDefHeader;
        case PersistStream::OutrightDef:              return kOutrightDefHeader;
        case PersistStream::StrategyDef:              return kStrategyDefHeader;
        case PersistStream::PriceLimits:              return kPriceLimitsHeader;
        case PersistStream::InstrumentDef:            return kInstrumentDefHeader;
        case PersistStream::TradableInstrumentDef:    return kTradableInstrumentDefHeader;
        case PersistStream::FuturesL3OrderByOrder:    return kFuturesL3OrderByOrderHeader;
        case PersistStream::FuturesIntradayStats:     return kFuturesIntradayStatsHeader;
        case PersistStream::IorStatusOrdersTrade:     return kIorStatusOrdersTradeHeader;
        case PersistStream::PrmRefPrices:             return kPrmRefPricesHeader;
        case PersistStream::PrmDailySummaryPositions: return kPrmDailySummaryPositionsHeader;
        case PersistStream::PrmDailySummaryWarrants:  return kPrmDailySummaryWarrantsHeader;
    }
    return kTopOfBookHeader;
}

void FileMarketDataSink::putChannelPrefix(void* rb_ptr, LogicalChannelIndex ch_idx) const noexcept {
    RowBuilder& rb = *static_cast<RowBuilder*>(rb_ptr);
    if (ch_idx < channel_labels_.size()) {
        rb.putUint64Raw(channel_labels_[ch_idx].ch_id);
        rb.comma();
        rb.putCleanString(channel_labels_[ch_idx].name);
    } else {
        rb.putUint64Raw(0);
        rb.comma();
    }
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

namespace {

struct PrmRefPriceRowView {
    uint64_t      pkt_send_time_ns = kNullUint64;
    uint64_t      time_of_event = kNullUint64;
    uint16_t      msg_type = 0;
    MessageSource msg_source = MessageSource::Realtime;
    uint32_t      business_date = kNullUint32;
    char          category = ' ';
    const char*   price_type = nullptr;
    size_t        price_type_cap = 0;
    const char*   price_status = nullptr;
    size_t        price_status_cap = 0;
    const char*   fx_type = nullptr;
    size_t        fx_type_cap = 0;
    uint64_t      instrument_id = kNullUint64;
    const char*   product_code = nullptr;
    size_t        product_code_cap = 0;
    const char*   contract_code = nullptr;
    size_t        contract_code_cap = 0;
    uint32_t      expiry_date = kNullUint32;
    uint32_t      maturity_date = kNullUint32;
    const char*   currency_code = nullptr;
    size_t        currency_code_cap = 0;
    const char*   base_currency_code = nullptr;
    size_t        base_currency_code_cap = 0;
    const char*   target_currency_code = nullptr;
    size_t        target_currency_code_cap = 0;
    int64_t       bid_1e6 = kNullInt64;
    int64_t       price_i64_1e6 = kNullInt64;
    bool          use_u64_price = false;
    uint64_t      price_u64_1e6 = kNullUint64;
    int64_t       ask_1e6 = kNullInt64;
    int64_t       conversion_rate_1e6 = kNullInt64;
    uint32_t      prompt_date_1 = kNullUint32;
    const char*   prompt_date_label_1 = nullptr;
    size_t        prompt_date_label_1_cap = 0;
    uint32_t      prompt_date_2 = kNullUint32;
    const char*   prompt_date_label_2 = nullptr;
    size_t        prompt_date_label_2_cap = 0;
    char          surface_domain = ' ';
    int64_t       delta_1e6 = kNullInt64;
    int64_t       strike_price_1e6 = kNullInt64;
    uint8_t       atm = kNullUint8;
    int64_t       call_volatility_1e6 = kNullInt64;
    int64_t       put_volatility_1e6 = kNullInt64;
    int64_t       call_premium_1e6 = kNullInt64;
    int64_t       put_premium_1e6 = kNullInt64;
    const char*   commodity = nullptr;
    size_t        commodity_cap = 0;
    const char*   session = nullptr;
    size_t        session_cap = 0;
    uint16_t      bid_volume = kNullUint16;
    uint16_t      ask_volume = kNullUint16;
    char          auction_price_type = ' ';
};

void appendPrmRefPriceCols(RowBuilder& rb, const PrmRefPriceRowView& v) noexcept {
    rb.comma(); rb.putOptU64(v.pkt_send_time_ns);
    rb.comma(); rb.putOptU64(v.time_of_event);
    rb.comma(); rb.putUint64Raw(v.msg_type);
    rb.comma(); rb.putMsgSource(v.msg_source);
    rb.comma(); rb.putOptU32(v.business_date);
    rb.comma(); rb.putOptChar(v.category);
    rb.comma(); if (v.price_type) rb.putStrSpacesToUnderscore(v.price_type, v.price_type_cap);
    rb.comma(); if (v.price_status) rb.putStrSpacesToUnderscore(v.price_status, v.price_status_cap);
    rb.comma(); if (v.fx_type) rb.putCleanStr(v.fx_type, v.fx_type_cap);
    rb.comma(); rb.putOptU64(v.instrument_id);
    rb.comma(); if (v.product_code) rb.putCleanStr(v.product_code, v.product_code_cap);
    rb.comma(); if (v.contract_code) rb.putCleanStr(v.contract_code, v.contract_code_cap);
    rb.comma(); rb.putOptU32(v.expiry_date);
    rb.comma(); rb.putOptU32(v.maturity_date);
    rb.comma(); if (v.currency_code) rb.putCleanStr(v.currency_code, v.currency_code_cap);
    rb.comma(); if (v.base_currency_code) rb.putCleanStr(v.base_currency_code, v.base_currency_code_cap);
    rb.comma(); if (v.target_currency_code) rb.putCleanStr(v.target_currency_code, v.target_currency_code_cap);
    rb.comma(); rb.putPrice1e6(v.bid_1e6);
    rb.comma();
    if (v.use_u64_price) {
        rb.putPriceU64_1e6(v.price_u64_1e6);
    } else {
        rb.putPrice1e6(v.price_i64_1e6);
    }
    rb.comma(); rb.putPrice1e6(v.ask_1e6);
    rb.comma(); rb.putPrice1e6(v.conversion_rate_1e6);
    rb.comma(); rb.putOptU32(v.prompt_date_1);
    rb.comma(); if (v.prompt_date_label_1) rb.putCleanStr(v.prompt_date_label_1, v.prompt_date_label_1_cap);
    rb.comma(); rb.putOptU32(v.prompt_date_2);
    rb.comma(); if (v.prompt_date_label_2) rb.putCleanStr(v.prompt_date_label_2, v.prompt_date_label_2_cap);
    rb.comma(); rb.putOptChar(v.surface_domain);
    rb.comma(); rb.putPrice1e6(v.delta_1e6);
    rb.comma(); rb.putPrice1e6(v.strike_price_1e6);
    rb.comma(); rb.putOptU8(v.atm);
    rb.comma(); rb.putPrice1e6(v.call_volatility_1e6);
    rb.comma(); rb.putPrice1e6(v.put_volatility_1e6);
    rb.comma(); rb.putPrice1e6(v.call_premium_1e6);
    rb.comma(); rb.putPrice1e6(v.put_premium_1e6);
    rb.comma(); if (v.commodity) rb.putCleanStr(v.commodity, v.commodity_cap);
    rb.comma(); if (v.session) rb.putCleanStr(v.session, v.session_cap);
    rb.comma(); rb.putOptU16(v.bid_volume);
    rb.comma(); rb.putOptU16(v.ask_volume);
    rb.comma(); rb.putOptChar(v.auction_price_type);
}

void putPositionBandGroups(RowBuilder& rb, const std::vector<PositionBandGroup>& groups) noexcept {
    for (size_t i = 0; i < groups.size(); ++i) {
        if (i > 0) {
            rb.putChar(';');
        }
        const PositionBandGroup& grp = groups[i];
        rb.putPrice1e6(grp.lower_value);
        rb.putChar(':');
        rb.putPrice1e6(grp.upper_value);
        rb.putChar(':');
        rb.putOptU32(grp.prompt_date_count);
        rb.putChar(':');
        for (size_t k = 0; k < grp.prompts.size(); ++k) {
            if (k > 0) {
                rb.putChar('|');
            }
            const PositionPromptEntry& pe = grp.prompts[k];
            rb.putCleanStr(pe.prompt_date_label, sizeof(pe.prompt_date_label));
            rb.putChar('~');
            rb.putOptU32(pe.expiry_date);
            rb.putChar('~');
            rb.putOptU32(pe.participant_count);
        }
    }
}

} // namespace

void FileMarketDataSink::onOrderAdd(LogicalChannelIndex ch_idx,
                                    MessageSource src,
                                    const OrderAddAmendMsg& m) noexcept {
    if (!persistence_cfg_.enabled || !persistence_cfg_.futures_l3_order_by_order) {
        return;
    }
    PersistedRecord rec{};
    rec.event_time_ns = m.time_of_event;
    rec.stream = PersistStream::FuturesL3OrderByOrder;

    RowBuilder rb(rec.line, sizeof(rec.line));
    putChannelPrefix(&rb, ch_idx);
    rb.comma(); rb.putOptU64(m.time_of_event);
    rb.comma(); rb.putUint64Raw(kMsgTypeOrderAdd);
    rb.comma(); rb.putMsgSource(src);
    rb.comma(); rb.putCleanStr(m.trading_venue, sizeof(m.trading_venue));
    rb.comma(); rb.putOptU64(m.tradable_instrument_id);
    rb.comma(); rb.putOptU64(m.t1);
    rb.comma(); rb.putOptU64(m.t2);
    rb.comma(); rb.putOptU64(m.t3);
    rb.comma(); rb.putOptU64(m.order_id);
    rb.comma(); rb.putOptChar(m.buy_sell);
    rb.comma(); rb.putPrice1e6(m.price);
    rb.comma(); rb.putOptU32(m.volume);
    rb.comma(); rb.putOptU32(m.order_book_position);
    rb.putRaw(",,,,,", 5);
    rec.len = rb.finishWithNewline();
    enqueueRecord(rec);
}

void FileMarketDataSink::onOrderAmend(LogicalChannelIndex ch_idx,
                                      MessageSource src,
                                      const OrderAddAmendMsg& m) noexcept {
    if (!persistence_cfg_.enabled || !persistence_cfg_.futures_l3_order_by_order) {
        return;
    }
    PersistedRecord rec{};
    rec.event_time_ns = m.time_of_event;
    rec.stream = PersistStream::FuturesL3OrderByOrder;

    RowBuilder rb(rec.line, sizeof(rec.line));
    putChannelPrefix(&rb, ch_idx);
    rb.comma(); rb.putOptU64(m.time_of_event);
    rb.comma(); rb.putUint64Raw(kMsgTypeOrderAmend);
    rb.comma(); rb.putMsgSource(src);
    rb.comma(); rb.putCleanStr(m.trading_venue, sizeof(m.trading_venue));
    rb.comma(); rb.putOptU64(m.tradable_instrument_id);
    rb.comma(); rb.putOptU64(m.t1);
    rb.comma(); rb.putOptU64(m.t2);
    rb.comma(); rb.putOptU64(m.t3);
    rb.comma(); rb.putOptU64(m.order_id);
    rb.comma(); rb.putOptChar(m.buy_sell);
    rb.comma(); rb.putPrice1e6(m.price);
    rb.comma(); rb.putOptU32(m.volume);
    rb.comma(); rb.putOptU32(m.order_book_position);
    rb.putRaw(",,,,,", 5);
    rec.len = rb.finishWithNewline();
    enqueueRecord(rec);
}

void FileMarketDataSink::onOrderCancel(LogicalChannelIndex ch_idx,
                                       MessageSource src,
                                       const OrderCancelMsg& m) noexcept {
    if (!persistence_cfg_.enabled || !persistence_cfg_.futures_l3_order_by_order) {
        return;
    }
    PersistedRecord rec{};
    rec.event_time_ns = m.time_of_event;
    rec.stream = PersistStream::FuturesL3OrderByOrder;

    RowBuilder rb(rec.line, sizeof(rec.line));
    putChannelPrefix(&rb, ch_idx);
    rb.comma(); rb.putOptU64(m.time_of_event);
    rb.comma(); rb.putUint64Raw(kMsgTypeOrderCancel);
    rb.comma(); rb.putMsgSource(src);
    rb.comma(); rb.putCleanStr(m.trading_venue, sizeof(m.trading_venue));
    rb.comma(); rb.putOptU64(m.tradable_instrument_id);
    rb.comma(); rb.putOptU64(m.t1);
    rb.comma(); rb.putOptU64(m.t2);
    rb.comma(); rb.putOptU64(m.t3);
    rb.comma(); rb.putOptU64(m.order_id);
    rb.comma(); rb.putOptChar(m.buy_sell);
    rb.putRaw(",,,,,,,,", 8);
    rec.len = rb.finishWithNewline();
    enqueueRecord(rec);
}

void FileMarketDataSink::onOrderExecuted(LogicalChannelIndex ch_idx,
                                         MessageSource src,
                                         const OrderExecutedMsg& m) noexcept {
    if (!persistence_cfg_.enabled || !persistence_cfg_.futures_l3_order_by_order) {
        return;
    }
    PersistedRecord rec{};
    rec.event_time_ns = m.time_of_event;
    rec.stream = PersistStream::FuturesL3OrderByOrder;

    RowBuilder rb(rec.line, sizeof(rec.line));
    putChannelPrefix(&rb, ch_idx);
    rb.comma(); rb.putOptU64(m.time_of_event);
    rb.comma(); rb.putUint64Raw(kMsgTypeOrderExecuted);
    rb.comma(); rb.putMsgSource(src);
    rb.comma(); rb.putCleanStr(m.trading_venue, sizeof(m.trading_venue));
    rb.comma(); rb.putOptU64(m.tradable_instrument_id);
    rb.putRaw(",,,", 3);
    rb.comma(); rb.putOptU64(m.order_id);
    rb.comma(); rb.putOptChar(m.trade_buy_sell);
    rb.comma(); rb.putPrice1e6(m.price);
    rb.comma(); rb.putOptU32(m.volume);
    rb.comma();
    rb.comma(); rb.putOptU64(m.match_id);
    rb.comma(); rb.putOptU8(m.trade_cancel_flag);
    rb.comma(); rb.putOptU8(m.sub_type_of_trade);
    rb.comma(); rb.putOptU32(m.strategy_leg_count);
    rb.comma();
    for (uint32_t i = 0; i < m.strategy_leg_count; ++i) {
        if (i > 0) {
            rb.putChar(';');
        }
        const OrderExecutedLeg& leg = m.legs[i];
        rb.putOptU64(leg.leg_tradable_instrument_id);
        rb.putChar(':');
        rb.putOptChar(leg.leg_buy_sell);
        rb.putChar(':');
        rb.putPrice1e6(leg.leg_price);
        rb.putChar(':');
        rb.putOptU32(leg.leg_volume);
        rb.putChar(':');
        rb.putOptU64(leg.leg_match_id);
    }
    rec.len = rb.finishWithNewline();
    enqueueRecord(rec);
}

void FileMarketDataSink::onOrderBookClear(LogicalChannelIndex ch_idx,
                                          MessageSource src,
                                          const OrderBookClearMsg& m) noexcept {
    if (!persistence_cfg_.enabled || !persistence_cfg_.futures_l3_order_by_order) {
        return;
    }
    PersistedRecord rec{};
    rec.event_time_ns = m.time_of_event;
    rec.stream = PersistStream::FuturesL3OrderByOrder;

    RowBuilder rb(rec.line, sizeof(rec.line));
    putChannelPrefix(&rb, ch_idx);
    rb.comma(); rb.putOptU64(m.time_of_event);
    rb.comma(); rb.putUint64Raw(kMsgTypeOrderBookClear);
    rb.comma(); rb.putMsgSource(src);
    rb.comma(); rb.putCleanStr(m.trading_venue, sizeof(m.trading_venue));
    rb.comma(); rb.putOptU64(m.tradable_instrument_id);
    rb.putRaw(",,,,,,,,,,,,,", 13);
    rec.len = rb.finishWithNewline();
    enqueueRecord(rec);
}

void FileMarketDataSink::onIntradayStats(LogicalChannelIndex ch_idx,
                                         MessageSource src,
                                         const TradeStatsIntradayMsg& m) noexcept {
    if (!persistence_cfg_.enabled || !persistence_cfg_.futures_intraday_stats) {
        return;
    }
    PersistedRecord rec{};
    rec.event_time_ns = m.time_of_event;
    rec.stream = PersistStream::FuturesIntradayStats;

    RowBuilder rb(rec.line, sizeof(rec.line));
    putChannelPrefix(&rb, ch_idx);
    rb.comma(); rb.putOptU64(m.time_of_event);
    rb.comma(); rb.putUint64Raw(kMsgTypeTradeStatsIntraday);
    rb.comma(); rb.putMsgSource(src);
    rb.comma(); rb.putCleanStr(m.trading_venue, sizeof(m.trading_venue));
    rb.comma(); rb.putOptU64(m.tradable_instrument_id);
    rb.comma(); rb.putPrice1e6(m.open_price);
    rb.comma(); rb.putPrice1e6(m.trade_high);
    rb.comma(); rb.putPrice1e6(m.trade_low);
    rec.len = rb.finishWithNewline();
    enqueueRecord(rec);
}

void FileMarketDataSink::onProductState(LogicalChannelIndex ch_idx,
                                        MessageSource src,
                                        const MarketStateProductMsg& m) noexcept {
    if (!persistence_cfg_.enabled || !persistence_cfg_.ior_status_orders_trade) {
        return;
    }
    PersistedRecord rec{};
    rec.event_time_ns = m.time_of_event;
    rec.stream = PersistStream::IorStatusOrdersTrade;

    RowBuilder rb(rec.line, sizeof(rec.line));
    putChannelPrefix(&rb, ch_idx);
    rb.comma(); rb.putOptU64(m.time_of_event);
    rb.comma(); rb.putUint64Raw(kMsgTypeMarketStateProduct);
    rb.comma(); rb.putMsgSource(src);
    rb.comma(); rb.putCleanStr(m.trading_venue, sizeof(m.trading_venue));
    rb.comma(); rb.putCleanStr(m.product_code, sizeof(m.product_code));
    rb.comma(); rb.putCleanStr(m.ring_session, sizeof(m.ring_session));
    rb.comma();
    rb.comma(); rb.putOptU8(m.trading_state);
    rb.putRaw(",,,,,,,,", 8);
    rec.len = rb.finishWithNewline();
    enqueueRecord(rec);
}

void FileMarketDataSink::onMarketDataOrder(LogicalChannelIndex ch_idx,
                                           MessageSource src,
                                           const MarketDataOrderRecord& r) noexcept {
    if (!persistence_cfg_.enabled || !persistence_cfg_.ior_status_orders_trade) {
        return;
    }
    PersistedRecord rec{};
    rec.event_time_ns = r.time_of_event;
    rec.stream = PersistStream::IorStatusOrdersTrade;

    RowBuilder rb(rec.line, sizeof(rec.line));
    putChannelPrefix(&rb, ch_idx);
    rb.comma(); rb.putOptU64(r.time_of_event);
    rb.comma(); rb.putUint64Raw(kMsgTypeMarketDataOrder);
    rb.comma(); rb.putMsgSource(src);
    rb.comma(); rb.putCleanStr(r.trading_venue, sizeof(r.trading_venue));
    rb.comma(); rb.putCleanStr(r.product_code, sizeof(r.product_code));
    rb.comma(); rb.putCleanStr(r.ring_session, sizeof(r.ring_session));
    rb.comma(); rb.putOptU64(r.tradable_instrument_id);
    rb.comma();
    rb.comma(); rb.putCleanStr(r.cancellation_reason, sizeof(r.cancellation_reason));
    rb.comma(); rb.putOptChar(r.buy_sell);
    rb.comma(); rb.putPrice1e6(r.price);
    rb.comma(); rb.putOptU32(r.volume);
    rb.putRaw(",,", 2);
    rb.comma(); rb.putOptU32(r.strategy_leg_count);
    rb.comma();
    for (size_t i = 0; i < r.legs.size(); ++i) {
        if (i > 0) {
            rb.putChar(';');
        }
        const MarketDataOrderLeg& leg = r.legs[i];
        rb.putOptChar(leg.leg_buy_sell);
        rb.putChar(':');
        rb.putPrice1e6(leg.leg_price);
        rb.putChar(':');
        rb.putOptU32(leg.leg_volume);
    }
    rec.len = rb.finishWithNewline();
    enqueueRecord(rec);
}

void FileMarketDataSink::onIndicativeTradePrice(LogicalChannelIndex ch_idx,
                                                MessageSource src,
                                                const IndicativeTradePriceMsg& m) noexcept {
    if (!persistence_cfg_.enabled || !persistence_cfg_.ior_status_orders_trade) {
        return;
    }
    PersistedRecord rec{};
    rec.event_time_ns = m.time_of_event;
    rec.stream = PersistStream::IorStatusOrdersTrade;

    RowBuilder rb(rec.line, sizeof(rec.line));
    putChannelPrefix(&rb, ch_idx);
    rb.comma(); rb.putOptU64(m.time_of_event);
    rb.comma(); rb.putUint64Raw(kMsgTypeIndicativeTradePrice);
    rb.comma(); rb.putMsgSource(src);
    rb.comma(); rb.putCleanStr(m.trading_venue, sizeof(m.trading_venue));
    rb.comma();
    rb.comma(); rb.putCleanStr(m.ring_session, sizeof(m.ring_session));
    rb.comma(); rb.putOptU64(m.tradable_instrument_id);
    rb.putRaw(",,,,,", 5);
    rb.comma(); rb.putOptU8(m.indicative_price_type);
    rb.comma(); rb.putPrice1e6(m.indicative_trade_price);
    rb.putRaw(",,", 2);
    rec.len = rb.finishWithNewline();
    enqueueRecord(rec);
}

void FileMarketDataSink::onReferencePrice(LogicalChannelIndex ch_idx,
                                          MessageSource src,
                                          uint64_t pkt_send_time_ns,
                                          const ReferencePriceMsg& m) noexcept {
    if (!persistence_cfg_.enabled || !persistence_cfg_.prm_ref_prices) {
        return;
    }
    PersistedRecord rec{};
    rec.event_time_ns = (m.time_of_event != 0 && !isNullUint64(m.time_of_event)) ? m.time_of_event : pkt_send_time_ns;
    rec.stream = PersistStream::PrmRefPrices;

    PrmRefPriceRowView v{};
    v.pkt_send_time_ns = pkt_send_time_ns;
    v.time_of_event    = m.time_of_event;
    v.msg_type         = kMsgTypeReferencePrice;
    v.msg_source       = src;
    v.business_date    = m.business_date;
    v.category         = m.category;
    v.price_type       = m.price_type;
    v.price_type_cap   = sizeof(m.price_type);
    v.price_status     = m.price_status;
    v.price_status_cap = sizeof(m.price_status);
    v.instrument_id    = m.instrument_id;
    v.product_code     = m.product_code;
    v.product_code_cap = sizeof(m.product_code);
    v.currency_code    = m.currency_code;
    v.currency_code_cap = sizeof(m.currency_code);
    v.bid_1e6          = m.bid;
    v.price_i64_1e6    = m.price;
    v.ask_1e6          = m.ask;

    RowBuilder rb(rec.line, sizeof(rec.line));
    putChannelPrefix(&rb, ch_idx);
    appendPrmRefPriceCols(rb, v);
    rec.len = rb.finishWithNewline();
    enqueueRecord(rec);
}

void FileMarketDataSink::onReferenceForwardCurvePrice(LogicalChannelIndex ch_idx,
                                                      MessageSource src,
                                                      uint64_t pkt_send_time_ns,
                                                      const ReferenceForwardCurvePriceMsg& m) noexcept {
    if (!persistence_cfg_.enabled || !persistence_cfg_.prm_ref_prices) {
        return;
    }
    const uint64_t ev_ts = (m.time_of_event != 0 && !isNullUint64(m.time_of_event)) ? m.time_of_event : pkt_send_time_ns;

    PrmRefPriceRowView v{};
    v.pkt_send_time_ns  = pkt_send_time_ns;
    v.time_of_event     = m.time_of_event;
    v.msg_type          = kMsgTypeReferenceForwardCurvePrice;
    v.msg_source        = src;
    v.business_date     = m.business_date;
    v.product_code      = m.product_code;
    v.product_code_cap  = sizeof(m.product_code);
    v.price_status      = m.price_status;
    v.price_status_cap  = sizeof(m.price_status);
    v.currency_code     = m.currency_code;
    v.currency_code_cap = sizeof(m.currency_code);

    for (uint16_t i = 0; i < m.record_count; ++i) {
        const ForwardCurveRecord& r = m.records[i];
        v.price_i64_1e6           = r.price;
        v.prompt_date_1           = r.prompt_date_1;
        v.prompt_date_label_1     = r.prompt_date_label_1;
        v.prompt_date_label_1_cap = sizeof(r.prompt_date_label_1);
        v.prompt_date_2           = r.prompt_date_2;
        v.prompt_date_label_2     = r.prompt_date_label_2;
        v.prompt_date_label_2_cap = sizeof(r.prompt_date_label_2);

        PersistedRecord rec{};
        rec.event_time_ns = ev_ts;
        rec.stream = PersistStream::PrmRefPrices;

        RowBuilder rb(rec.line, sizeof(rec.line));
        putChannelPrefix(&rb, ch_idx);
        appendPrmRefPriceCols(rb, v);
        rec.len = rb.finishWithNewline();
        enqueueRecord(rec);
    }
}

void FileMarketDataSink::onReferenceFxRate(LogicalChannelIndex ch_idx,
                                           MessageSource src,
                                           uint64_t pkt_send_time_ns,
                                           const ReferenceFxRateMsg& m) noexcept {
    if (!persistence_cfg_.enabled || !persistence_cfg_.prm_ref_prices) {
        return;
    }
    PersistedRecord rec{};
    rec.event_time_ns = pkt_send_time_ns;
    rec.stream = PersistStream::PrmRefPrices;

    PrmRefPriceRowView v{};
    v.pkt_send_time_ns        = pkt_send_time_ns;
    v.time_of_event           = kNullUint64;
    v.msg_type                = kMsgTypeReferenceFxRate;
    v.msg_source              = src;
    v.business_date           = m.business_date;
    v.category                = m.category;
    v.fx_type                 = m.type;
    v.fx_type_cap             = sizeof(m.type);
    v.maturity_date           = m.maturity_date;
    v.base_currency_code      = m.base_currency_code;
    v.base_currency_code_cap  = sizeof(m.base_currency_code);
    v.target_currency_code    = m.target_currency_code;
    v.target_currency_code_cap = sizeof(m.target_currency_code);
    v.conversion_rate_1e6     = m.conversion_rate;

    RowBuilder rb(rec.line, sizeof(rec.line));
    putChannelPrefix(&rb, ch_idx);
    appendPrmRefPriceCols(rb, v);
    rec.len = rb.finishWithNewline();
    enqueueRecord(rec);
}

void FileMarketDataSink::onReferenceVolatilityPrice(LogicalChannelIndex ch_idx,
                                                    MessageSource src,
                                                    uint64_t pkt_send_time_ns,
                                                    const ReferenceVolatilityPriceMsg& m) noexcept {
    if (!persistence_cfg_.enabled || !persistence_cfg_.prm_ref_prices) {
        return;
    }
    const uint64_t ev_ts = (m.time_of_event != 0 && !isNullUint64(m.time_of_event)) ? m.time_of_event : pkt_send_time_ns;

    PrmRefPriceRowView v{};
    v.pkt_send_time_ns  = pkt_send_time_ns;
    v.time_of_event     = m.time_of_event;
    v.msg_type          = kMsgTypeReferenceVolatilityPrice;
    v.msg_source        = src;
    v.business_date     = m.business_date;
    v.contract_code     = m.contract_code;
    v.contract_code_cap = sizeof(m.contract_code);
    v.expiry_date       = m.expiry_date;

    for (uint16_t i = 0; i < m.record_count; ++i) {
        const VolatilityPointRecord& pt = m.records[i];
        v.surface_domain      = pt.surface_domain;
        v.delta_1e6           = pt.delta;
        v.strike_price_1e6    = pt.strike_price;
        v.atm                 = pt.atm;
        v.call_volatility_1e6 = pt.call_volatility;
        v.put_volatility_1e6  = pt.put_volatility;
        v.call_premium_1e6    = pt.call_premium;
        v.put_premium_1e6     = pt.put_premium;

        PersistedRecord rec{};
        rec.event_time_ns = ev_ts;
        rec.stream = PersistStream::PrmRefPrices;

        RowBuilder rb(rec.line, sizeof(rec.line));
        putChannelPrefix(&rb, ch_idx);
        appendPrmRefPriceCols(rb, v);
        rec.len = rb.finishWithNewline();
        enqueueRecord(rec);
    }
}

void FileMarketDataSink::onReferenceAuctionPrice(LogicalChannelIndex ch_idx,
                                                 MessageSource src,
                                                 uint64_t pkt_send_time_ns,
                                                 const ReferenceAuctionPriceMsg& m) noexcept {
    if (!persistence_cfg_.enabled || !persistence_cfg_.prm_ref_prices) {
        return;
    }
    const uint64_t ev_ts = (m.time_of_event != 0 && !isNullUint64(m.time_of_event)) ? m.time_of_event : pkt_send_time_ns;

    PrmRefPriceRowView v{};
    v.pkt_send_time_ns = pkt_send_time_ns;
    v.time_of_event    = m.time_of_event;
    v.msg_type         = kMsgTypeReferenceAuctionPrice;
    v.msg_source       = src;
    v.business_date    = m.business_date;
    v.category         = m.category;
    v.commodity        = m.commodity;
    v.commodity_cap    = sizeof(m.commodity);
    v.session          = m.session;
    v.session_cap      = sizeof(m.session);
    v.bid_volume       = m.bid_volume;
    v.ask_volume       = m.ask_volume;
    v.use_u64_price    = true;

    for (const auto& grp : m.price_types) {
        v.auction_price_type = grp.auction_price_type;
        for (const auto& cp : grp.currency_prices) {
            v.currency_code     = cp.currency_code;
            v.currency_code_cap = sizeof(cp.currency_code);
            v.price_u64_1e6     = cp.price;

            PersistedRecord rec{};
            rec.event_time_ns = ev_ts;
            rec.stream = PersistStream::PrmRefPrices;

            RowBuilder rb(rec.line, sizeof(rec.line));
            putChannelPrefix(&rb, ch_idx);
            appendPrmRefPriceCols(rb, v);
            rec.len = rb.finishWithNewline();
            enqueueRecord(rec);
        }
    }
}

void FileMarketDataSink::onOpenInterest(LogicalChannelIndex ch_idx,
                                        MessageSource src,
                                        uint64_t pkt_send_time_ns,
                                        const OpenInterestMsg& m) noexcept {
    if (!persistence_cfg_.enabled || !persistence_cfg_.prm_daily_summary_positions) {
        return;
    }
    PersistedRecord rec{};
    rec.event_time_ns = pkt_send_time_ns;
    rec.stream = PersistStream::PrmDailySummaryPositions;

    RowBuilder rb(rec.line, sizeof(rec.line));
    putChannelPrefix(&rb, ch_idx);
    rb.comma(); rb.putOptU64(pkt_send_time_ns);
    rb.comma(); rb.putUint64Raw(kMsgTypeOpenInterest);
    rb.comma(); rb.putMsgSource(src);
    rb.comma(); rb.putOptU32(m.business_date);
    rb.comma();
    rb.comma(); rb.putOptChar(m.type);
    rb.putRaw(",,", 2);
    rb.comma(); rb.putOptU64(m.instrument_id);
    rb.comma(); rb.putCleanStr(m.product_code, sizeof(m.product_code));
    rb.comma(); rb.putCleanStr(m.contract_code, sizeof(m.contract_code));
    rb.comma(); rb.putOptChar(m.contract_type);
    rb.comma();
    rb.comma(); rb.putOptU32(m.volume);
    rb.putRaw(",,,,,,,,,", 9);
    rec.len = rb.finishWithNewline();
    enqueueRecord(rec);
}

void FileMarketDataSink::onOpenInterestBand(LogicalChannelIndex ch_idx,
                                            MessageSource src,
                                            uint64_t pkt_send_time_ns,
                                            const OpenInterestBandMsg& m) noexcept {
    if (!persistence_cfg_.enabled || !persistence_cfg_.prm_daily_summary_positions) {
        return;
    }
    PersistedRecord rec{};
    rec.event_time_ns = pkt_send_time_ns;
    rec.stream = PersistStream::PrmDailySummaryPositions;

    RowBuilder rb(rec.line, sizeof(rec.line));
    putChannelPrefix(&rb, ch_idx);
    rb.comma(); rb.putOptU64(pkt_send_time_ns);
    rb.comma(); rb.putUint64Raw(kMsgTypeOpenInterestBand);
    rb.comma(); rb.putMsgSource(src);
    rb.comma(); rb.putOptU32(m.business_date);
    rb.putRaw(",,,,,", 5);
    rb.comma(); rb.putCleanStr(m.product_code, sizeof(m.product_code));
    rb.comma(); rb.putCleanStr(m.contract_code, sizeof(m.contract_code));
    rb.comma(); rb.putOptChar(m.contract_type);
    rb.comma(); rb.putCleanStr(m.currency_code, sizeof(m.currency_code));
    rb.putRaw(",,", 2);
    rb.comma(); rb.putOptU32(m.date_band_count);
    rb.comma();
    for (uint32_t i = 0; i < m.date_band_count; ++i) {
        if (i > 0) {
            rb.putChar(';');
        }
        const OpenInterestDateBand& b = m.bands[i];
        rb.putOptU32(b.from_date);
        rb.putChar(':');
        rb.putOptU32(b.to_date);
        rb.putChar(':');
        rb.putOptU32(b.volume);
    }
    rb.putRaw(",,,,,,", 6);
    rec.len = rb.finishWithNewline();
    enqueueRecord(rec);
}

void FileMarketDataSink::onPositionBand(LogicalChannelIndex ch_idx,
                                        MessageSource src,
                                        uint64_t pkt_send_time_ns,
                                        const PositionBandMsg& m) noexcept {
    if (!persistence_cfg_.enabled || !persistence_cfg_.prm_daily_summary_positions) {
        return;
    }
    PersistedRecord rec{};
    rec.event_time_ns = pkt_send_time_ns;
    rec.stream = PersistStream::PrmDailySummaryPositions;

    RowBuilder rb(rec.line, sizeof(rec.line));
    putChannelPrefix(&rb, ch_idx);
    rb.comma(); rb.putOptU64(pkt_send_time_ns);
    rb.comma(); rb.putUint64Raw(kMsgTypePositionBand);
    rb.comma(); rb.putMsgSource(src);
    rb.comma(); rb.putOptU32(m.business_date);
    rb.putRaw(",,,,,", 5);
    rb.comma(); rb.putCleanStr(m.product_code, sizeof(m.product_code));
    rb.putRaw(",,,,,,,", 7);
    rb.comma(); rb.putOptU32(m.long_position_band_count);
    rb.comma(); putPositionBandGroups(rb, m.long_bands);
    rb.comma(); rb.putOptU32(m.short_position_band_count);
    rb.comma(); putPositionBandGroups(rb, m.short_bands);
    rb.putRaw(",,", 2);
    rec.len = rb.finishWithNewline();
    enqueueRecord(rec);
}

void FileMarketDataSink::onWarrantBand(LogicalChannelIndex ch_idx,
                                       MessageSource src,
                                       uint64_t pkt_send_time_ns,
                                       const WarrantBandMsg& m) noexcept {
    if (!persistence_cfg_.enabled || !persistence_cfg_.prm_daily_summary_positions) {
        return;
    }
    PersistedRecord rec{};
    rec.event_time_ns = pkt_send_time_ns;
    rec.stream = PersistStream::PrmDailySummaryPositions;

    RowBuilder rb(rec.line, sizeof(rec.line));
    putChannelPrefix(&rb, ch_idx);
    rb.comma(); rb.putOptU64(pkt_send_time_ns);
    rb.comma(); rb.putUint64Raw(kMsgTypeWarrantBand);
    rb.comma(); rb.putMsgSource(src);
    rb.comma(); rb.putOptU32(m.business_date);
    rb.putRaw(",,", 2);
    rb.comma(); rb.putCleanStr(m.type, sizeof(m.type));
    rb.putRaw(",,", 2);
    rb.comma(); rb.putCleanStr(m.product_code, sizeof(m.product_code));
    rb.putRaw(",,,,", 4);
    rb.comma(); rb.putPrice1e6(m.unreported_warrants);
    rb.putRaw(",,,,,,", 6);
    rb.comma(); rb.putOptU32(m.band_count);
    rb.comma();
    for (uint32_t i = 0; i < m.band_count; ++i) {
        if (i > 0) {
            rb.putChar(';');
        }
        const WarrantBandEntry& b = m.bands[i];
        rb.putPrice1e6(b.lower_value);
        rb.putChar(':');
        rb.putPrice1e6(b.upper_value);
        rb.putChar(':');
        rb.putOptU32(b.participant_count);
    }
    rec.len = rb.finishWithNewline();
    enqueueRecord(rec);
}

void FileMarketDataSink::onTradingVolume(LogicalChannelIndex ch_idx,
                                         MessageSource src,
                                         uint64_t pkt_send_time_ns,
                                         const TradingVolumeMsg& m) noexcept {
    if (!persistence_cfg_.enabled || !persistence_cfg_.prm_daily_summary_positions) {
        return;
    }
    PersistedRecord rec{};
    rec.event_time_ns = pkt_send_time_ns;
    rec.stream = PersistStream::PrmDailySummaryPositions;

    RowBuilder rb(rec.line, sizeof(rec.line));
    putChannelPrefix(&rb, ch_idx);
    rb.comma(); rb.putOptU64(pkt_send_time_ns);
    rb.comma(); rb.putUint64Raw(kMsgTypeTradingVolume);
    rb.comma(); rb.putMsgSource(src);
    rb.comma(); rb.putOptU32(m.business_date);
    rb.comma(); rb.putOptU32(m.trade_date);
    rb.putRaw(",,", 2);
    rb.comma(); rb.putOptChar(m.calculation_type);
    rb.comma(); rb.putOptU64(m.instrument_id);
    rb.comma(); rb.putCleanStr(m.product_code, sizeof(m.product_code));
    rb.comma(); rb.putCleanStr(m.contract_code, sizeof(m.contract_code));
    rb.comma(); rb.putOptChar(m.contract_type);
    rb.comma();
    rb.comma(); rb.putOptU32(m.volume);
    rb.putRaw(",,,,,,,,,", 9);
    rec.len = rb.finishWithNewline();
    enqueueRecord(rec);
}

void FileMarketDataSink::onWarehouseStockMovement(LogicalChannelIndex ch_idx,
                                                  MessageSource src,
                                                  uint64_t pkt_send_time_ns,
                                                  const WarehouseStockMovementMsg& m) noexcept {
    if (!persistence_cfg_.enabled || !persistence_cfg_.prm_daily_summary_warrants) {
        return;
    }
    for (uint16_t i = 0; i < m.record_count; ++i) {
        const WarehouseStockRecord& r = m.records[i];

        PersistedRecord rec{};
        rec.event_time_ns = pkt_send_time_ns;
        rec.stream = PersistStream::PrmDailySummaryWarrants;

        RowBuilder rb(rec.line, sizeof(rec.line));
        putChannelPrefix(&rb, ch_idx);
        rb.comma(); rb.putOptU64(pkt_send_time_ns);
        rb.comma(); rb.putUint64Raw(kMsgTypeWarehouseStockMovement);
        rb.comma(); rb.putMsgSource(src);
        rb.comma(); rb.putOptU32(m.report_date);
        rb.comma(); rb.putStrSpacesToUnderscore(m.report_level, sizeof(m.report_level));
        rb.comma(); rb.putCleanStr(r.product_code, sizeof(r.product_code));
        rb.comma(); rb.putCleanStr(r.location, sizeof(r.location));
        rb.comma(); rb.putCleanStr(r.grade_code, sizeof(r.grade_code));
        rb.comma(); rb.putCleanStr(r.stock_status, sizeof(r.stock_status));
        rb.comma(); rb.putOptI32(r.stock_quantity);
        rec.len = rb.finishWithNewline();
        enqueueRecord(rec);
    }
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
    if (isStateDedupStream(stream) && std::filesystem::exists(file_path, ec)) {
        seedStateDedupFromExistingFile(stream, file_path, st.ref_dedup);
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
        if (isStateDedupStream(rec.stream)) {
            StreamFileState& st = files_[static_cast<size_t>(rec.stream)];
            std::string pk_key;
            std::string_view payload_sv;
            if (extractStateKeyAndPayload(rec.stream, std::string_view(rec.line, rec.len), pk_key, payload_sv)) {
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
