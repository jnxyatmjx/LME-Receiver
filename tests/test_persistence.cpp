#include "helpers/packet_builder.h"

#include "lme/business/business_engine.h"
#include "lme/config.h"
#include "lme/metrics.h"
#include "lme/persistence/file_market_data_sink.h"
#include "lme/receiver.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unistd.h>
#include <vector>

using namespace lme::md;
using namespace lme::md::test;

namespace {

// Helper to compute exact Unix epoch nanoseconds from a UTC calendar timestamp without libc TZ reliance.
uint64_t makeUtcNs(int year, int month, int day, int hour, int minute, int second, uint64_t subsec_ns = 0) {
    const int y = year - (month <= 2 ? 1 : 0);
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153u * static_cast<unsigned>(month + (month > 2 ? -3 : 9)) + 2u) / 5u +
                         static_cast<unsigned>(day) - 1u;
    const unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    const int64_t days = static_cast<int64_t>(era) * 146097LL + static_cast<int64_t>(doe) - 719468LL;
    const uint64_t total_sec = static_cast<uint64_t>(days) * 86400ULL +
                               static_cast<uint64_t>(hour) * 3600ULL +
                               static_cast<uint64_t>(minute) * 60ULL +
                               static_cast<uint64_t>(second);
    return total_sec * 1000000000ULL + subsec_ns;
}

struct ScopedTempDir {
    std::filesystem::path path;

    explicit ScopedTempDir(const std::string& tag) {
        const std::string dir_name = "lme_persist_test_" + tag + "_" + std::to_string(::getpid());
        path = std::filesystem::temp_directory_path() / dir_name;
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
        std::filesystem::create_directories(path, ec);
    }

    ~ScopedTempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

std::vector<std::string> readLines(const std::filesystem::path& file_path) {
    std::ifstream ifs(file_path);
    LME_ASSERT(static_cast<bool>(ifs));
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(ifs, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        lines.push_back(line);
    }
    return lines;
}

std::vector<std::string> splitCsvRow(const std::string& line) {
    std::vector<std::string> cols;
    size_t start = 0;
    for (size_t i = 0; i <= line.size(); ++i) {
        if (i == line.size() || line[i] == ',') {
            cols.push_back(line.substr(start, i - start));
            start = i + 1;
        }
    }
    return cols;
}

void assertNoSpacesOrSentinels(const std::string& line) {
    LME_ASSERT(line.find(' ') == std::string::npos);
    LME_ASSERT(line.find("-9223372036854775808") == std::string::npos);
    LME_ASSERT(line.find("18446744073709551615") == std::string::npos);
    LME_ASSERT(line.find("4294967295") == std::string::npos);
}

void testPersistenceConfigParsing() {
    const std::string root_dir = LME_PROJECT_SOURCE_DIR;
    const ReceiverConfig prod = loadReceiverConfig(root_dir + "/config/lme_receiver.yaml");
    LME_ASSERT(prod.persistence.enabled);
    LME_ASSERT(prod.persistence.base_dir == "mdlog");
    LME_ASSERT(prod.persistence.flush_interval_ms == 1000);
    LME_ASSERT(prod.persistence.queue_capacity == 65536);
    LME_ASSERT(prod.persistence.l1);
    LME_ASSERT(prod.persistence.l2);
    LME_ASSERT(prod.persistence.trade);
    LME_ASSERT(prod.persistence.instrument_state);
    LME_ASSERT(prod.persistence.indicative_open);
    LME_ASSERT(prod.persistence.eod_stats);

    const std::string custom_yaml = R"(
receiver_mode: "socket"
persistence:
  enabled: true
  base_dir: "/var/tmp/lme_md"
  flush_interval_ms: 250
  queue_capacity: 1024
  l1: true
  l2: false
  trade: true
  instrument_state: false
  indicative_open: true
  eod_stats: false
logical_channels:
  - name: "Ref"
    category: "RefData"
endpoints:
)";
    const ReceiverConfig custom = parseReceiverConfigFromString(custom_yaml);
    LME_ASSERT(custom.persistence.enabled);
    LME_ASSERT(custom.persistence.base_dir == "/var/tmp/lme_md");
    LME_ASSERT(custom.persistence.flush_interval_ms == 250);
    LME_ASSERT(custom.persistence.queue_capacity == 1024);
    LME_ASSERT(custom.persistence.l1);
    LME_ASSERT(!custom.persistence.l2);
    LME_ASSERT(custom.persistence.trade);
    LME_ASSERT(!custom.persistence.instrument_state);
    LME_ASSERT(custom.persistence.indicative_open);
    LME_ASSERT(!custom.persistence.eod_stats);

    auto expectThrowsWith = [](const std::string& bad_yaml, const std::string& expected_substr) {
        bool matched = false;
        try {
            (void)parseReceiverConfigFromString(bad_yaml);
        } catch (const std::runtime_error& ex) {
            matched = (std::string(ex.what()).find(expected_substr) != std::string::npos);
        }
        LME_ASSERT(matched);
    };

    // Zero queue_capacity rejected
    expectThrowsWith(R"(
persistence:
  queue_capacity: 0
logical_channels:
  - name: "Ref"
    category: "RefData"
endpoints:
)", "queue_capacity");

    // Empty base_dir when enabled rejected
    expectThrowsWith(R"(
persistence:
  enabled: true
  base_dir: ""
logical_channels:
  - name: "Ref"
    category: "RefData"
endpoints:
)", "base_dir");

    // Unknown persistence key rejected
    expectThrowsWith(R"(
persistence:
  unknown_field: 123
logical_channels:
  - name: "Ref"
    category: "RefData"
endpoints:
)", "Unknown persistence key");
}

void testLondonTradingDateBoundaries() {
    // 1. Key Summer BST case: 2026-05-30 23:30:00 UTC == 2026-05-31 00:30:00 BST -> 20260531!
    const uint64_t summer_sod_utc = makeUtcNs(2026, 5, 30, 23, 30, 0, 123456789ULL);
    LME_ASSERT(londonTradingDateYyyymmdd(summer_sod_utc) == 20260531u);

    // 2. Summer BST midnight exact cutover (22:59:59 UTC vs 23:00:00 UTC)
    LME_ASSERT(londonTradingDateYyyymmdd(makeUtcNs(2026, 5, 30, 22, 59, 59, 999999999ULL)) == 20260530u);
    LME_ASSERT(londonTradingDateYyyymmdd(makeUtcNs(2026, 5, 30, 23, 0, 0, 0ULL)) == 20260531u);
    LME_ASSERT(londonTradingDateYyyymmdd(makeUtcNs(2026, 5, 30, 23, 15, 0, 0ULL)) == 20260531u);

    // 3. Summer BST month-end rollover: 2026-06-30 23:30:00 UTC == 2026-07-01 00:30:00 BST -> 20260701!
    LME_ASSERT(londonTradingDateYyyymmdd(makeUtcNs(2026, 6, 30, 23, 30, 0)) == 20260701u);

    // 4. Spring-forward DST start (last Sunday of March 2026 is 2026-03-29 at 01:00:00 UTC)
    LME_ASSERT(londonTradingDateYyyymmdd(makeUtcNs(2026, 3, 28, 23, 30, 0)) == 20260328u); // Still GMT!
    LME_ASSERT(londonTradingDateYyyymmdd(makeUtcNs(2026, 3, 29, 0, 59, 59)) == 20260329u); // 00:59:59 GMT
    LME_ASSERT(londonTradingDateYyyymmdd(makeUtcNs(2026, 3, 29, 1, 0, 0)) == 20260329u);   // 02:00:00 BST
    LME_ASSERT(londonTradingDateYyyymmdd(makeUtcNs(2026, 3, 29, 23, 30, 0)) == 20260330u); // 00:30:00 BST next day!

    // 5. Fall-back DST end (last Sunday of October 2026 is 2026-10-25 at 01:00:00 UTC)
    LME_ASSERT(londonTradingDateYyyymmdd(makeUtcNs(2026, 10, 24, 23, 30, 0)) == 20261025u); // Still BST -> 00:30 Oct 25!
    LME_ASSERT(londonTradingDateYyyymmdd(makeUtcNs(2026, 10, 25, 0, 59, 59)) == 20261025u); // 01:59:59 BST
    LME_ASSERT(londonTradingDateYyyymmdd(makeUtcNs(2026, 10, 25, 1, 0, 0)) == 20261025u);   // 01:00:00 GMT
    LME_ASSERT(londonTradingDateYyyymmdd(makeUtcNs(2026, 10, 25, 23, 30, 0)) == 20261025u); // Now GMT -> 23:30 Oct 25!

    // 6. Winter GMT (UTC == London)
    LME_ASSERT(londonTradingDateYyyymmdd(makeUtcNs(2026, 12, 15, 23, 30, 0)) == 20261215u);
    LME_ASSERT(londonTradingDateYyyymmdd(makeUtcNs(2026, 12, 16, 0, 15, 0)) == 20261216u);

    // 7. Fallback when time_of_event is 0 or kNullUint64
    LME_ASSERT(londonTradingDateYyyymmdd(0ULL, summer_sod_utc) == 20260531u);
    LME_ASSERT(londonTradingDateYyyymmdd(kNullUint64, summer_sod_utc) == 20260531u);
    const uint32_t wall_day = londonTradingDateYyyymmdd(realtimeNowNs());
    LME_ASSERT(londonTradingDateYyyymmdd(0ULL) == wall_day);
}

void testAllSixStreamsAndNullsAndFixedPointPrices() {
    ScopedTempDir tmp("all_streams");

    ReceiverConfig cfg = makeStandardTestConfig();
    cfg.persistence.enabled = true;
    cfg.persistence.base_dir = tmp.path.string();
    cfg.persistence.flush_interval_ms = 50;
    cfg.persistence.queue_capacity = 1024;

    MetricsRegistry metrics;
    FileMarketDataSink sink(cfg, &metrics);
    BusinessEngine biz(cfg, metrics, nullptr, sink.makeCallbacks());

    LME_ASSERT(sink.start());

    const LogicalChannelIndex ref_ch    = 0; // Core_Futures_RefData (115)
    const LogicalChannelIndex growth_ch = 1; // Growth_Futures_RefData (135)
    const LogicalChannelIndex l1_ch     = 2; // Core_FuturesL1_TopBook (111)
    const LogicalChannelIndex l2_ch     = 3; // Core_FuturesL2_AggBook (112)
    const LogicalChannelIndex replay_ch = 4; // Core_Futures_TradeReplay (614)

    // Use Summer BST timestamp 2026-07-14 23:30:00.500000123 UTC -> London trading day 20260715!
    const uint64_t ts_ns = makeUtcNs(2026, 7, 14, 23, 30, 0, 500000123ULL);
    const std::string expected_ts_str = std::to_string(ts_ns);

    // Register Outright instruments so MarketStateTracker resolves contract_code
    biz.processEvent(makeSequencedMsgEvent(ref_ch, 115, MessageSource::Realtime, 1,
                     buildOutrightDefMsg(1001, "CADF", "CA", "3M", 'R')));
    biz.processEvent(makeSequencedMsgEvent(growth_ch, 135, MessageSource::Realtime, 1,
                     buildOutrightDefMsg(2001, "FECF", "FE", "M1", 'S')));

    // 1. Stream 1 — TopOfBook (321):
    //    Row 1: exact fixed-point int64 prices (12345678 -> "12345678", 9505123456 -> "9505123456")
    //    Row 2: negative Carry price (-2500000), zero ask? Let's test 0 bid & Null ask (kNullInt64 -> "") + negative bid
    biz.processEvent(makeSequencedMsgEvent(l1_ch, 111, MessageSource::Realtime, 1,
                     buildTopOfBookMsg(1001, 12345678LL, 120, 2, 100, 1, 20,
                                       9505123456LL, 80, 1, 80, 0, 0, ts_ns)));
    biz.processEvent(makeSequencedMsgEvent(l1_ch, 111, MessageSource::Realtime, 2,
                     buildTopOfBookMsg(1001, -2500000LL, 50, 1, 50, 0, 0,
                                       kNullInt64, 0, 0, 0, 0, 0, ts_ns + 1ULL)));

    // 2. Stream 2 — AggBook (322): 2 bid levels (including 0 Carry price at level 2) and 1 ask level;
    //    levels 3..15 on bid and 2..15 on ask MUST be empty fields!
    std::vector<AggBookEntry> l2_entries = {
        {120, 9500123456LL, 2, 100, 1, 20, 'B', 1, 0},
        {40,  0LL,          1, 40,  0, 0,  'B', 2, 0},
        {75,  9505654321LL, 3, 75,  0, 0,  'S', 1, 0}
    };
    biz.processEvent(makeSequencedMsgEvent(l2_ch, 112, MessageSource::Realtime, 1,
                     buildAggregateOrderBookMsg(1001, l2_entries, ts_ns)));

    // 3. Stream 3 — MarketDataTrade (341):
    //    Row 1: Electronic trade on L1 (111) with Null matched_time & space TaR type -> empty fields
    //    Row 2: Strategy trade on TradeReplay (614) with Null price, Null volume, 2 legs
    biz.processEvent(makeSequencedMsgEvent(l1_ch, 111, MessageSource::Realtime, 3,
                     buildMarketDataTradeMsg(1001, 7766ULL, 9489500000LL, 15, "EL", 0, ' ', 1,
                                             0, {}, 0, ts_ns, kNullUint64)));
    std::vector<TradeLegRecord> legs = {
        {9400000000LL, 15, 8801ULL, ' '},
        {kNullInt64,   15, 8802ULL, 'D'}
    };
    biz.processEvent(makeSequencedMsgEvent(replay_ch, 614, MessageSource::RefreshSnapshot, 1,
                     buildMarketDataTradeMsg(1001, 7799ULL, kNullInt64, kNullUint32, "IO", 0, 'S', 2,
                                             2, legs, 2, ts_ns + 2ULL, ts_ns + 1ULL)));

    // 4. Stream 4 — InstrumentState (312):
    //    Row 1: Pause ('P') with Manual ('M')
    //    Row 2: Active (' ') -> trading_state_condition written as empty field ""
    biz.processEvent(makeSequencedMsgEvent(l2_ch, 112, MessageSource::Realtime, 2,
                     buildMarketStateInstrumentMsg(1001, 2, 'P', ts_ns, 'M')));
    biz.processEvent(makeSequencedMsgEvent(growth_ch, 135, MessageSource::Realtime, 2,
                     buildMarketStateInstrumentMsg(2001, 2, ' ', ts_ns + 3ULL, 'A')));

    // 5. Stream 5 — IndicativeOpen (320):
    //    Row 1: IOP present, IOMP Null -> iomp_1e6 is empty ""
    //    Row 2: Open clear (both Null + volume 0, active=0) -> both iop_1e6 and iomp_1e6 are empty ""
    biz.processEvent(makeSequencedMsgEvent(l2_ch, 112, MessageSource::Realtime, 3,
                     buildIndicativeOpeningPriceMsg(1001, 9450123456LL, 30, kNullInt64, ts_ns)));
    biz.processEvent(makeSequencedMsgEvent(l2_ch, 112, MessageSource::Realtime, 4,
                     buildIndicativeOpeningPriceMsg(1001, kNullInt64, 0, kNullInt64, ts_ns + 4ULL)));

    // 6. Stream 6 — EodStats (351):
    //    On Growth RefData (135), trade_low is Null -> trade_low_1e6 is empty ""
    biz.processEvent(makeSequencedMsgEvent(growth_ch, 135, MessageSource::Realtime, 3,
                     buildTradeStatsEodMsg(2001, 500123456LL, 520000000LL, kNullInt64, 515654321LL, ts_ns)));

    sink.stop();

    LME_ASSERT(sink.droppedCount() == 0);
    LME_ASSERT(sink.enqueuedCount() == 10);
    LME_ASSERT(sink.writtenCount() == 10);

    // Must land in 20260715 (London BST), NOT 20260714 (UTC)!
    LME_ASSERT(!std::filesystem::exists(tmp.path / "20260714"));
    const std::filesystem::path day_dir = tmp.path / "20260715";
    LME_ASSERT(std::filesystem::is_directory(day_dir));

    // Verify TopOfBook.csv
    {
        const auto lines = readLines(day_dir / "TopOfBook.csv");
        LME_ASSERT(lines.size() == 3);
        LME_ASSERT(lines[0] == FileMarketDataSink::headerForStream(PersistStream::TopOfBook));
        const auto hdr = splitCsvRow(lines[0]);
        LME_ASSERT(hdr.size() == 18);

        for (const auto& l : lines) assertNoSpacesOrSentinels(l);

        const auto r1 = splitCsvRow(lines[1]);
        LME_ASSERT(r1.size() == 18);
        LME_ASSERT(r1[0] == "111");
        LME_ASSERT(r1[1] == "Core_FuturesL1_TopBook");
        LME_ASSERT(r1[2] == expected_ts_str);
        LME_ASSERT(r1[3] == "1001");
        LME_ASSERT(r1[4] == "EL");
        LME_ASSERT(r1[5] == "12345678");   // Exact raw int64, NOT "12.345678"!
        LME_ASSERT(r1[6] == "9505123456"); // Exact raw int64, NOT float!
        LME_ASSERT(r1[5].find('.') == std::string::npos);
        LME_ASSERT(r1[6].find('.') == std::string::npos);
        LME_ASSERT(r1[7] == "120");
        LME_ASSERT(r1[8] == "80");
        LME_ASSERT(r1[17] == "0");

        const auto r2 = splitCsvRow(lines[2]);
        LME_ASSERT(r2.size() == 18);
        LME_ASSERT(r2[5] == "-2500000"); // Negative Carry price preserved as raw int64
        LME_ASSERT(r2[6].empty());       // Null ask_price -> empty field!
    }

    // Verify AggBook.csv
    {
        const auto lines = readLines(day_dir / "AggBook.csv");
        LME_ASSERT(lines.size() == 2);
        LME_ASSERT(lines[0] == FileMarketDataSink::headerForStream(PersistStream::AggBook));
        const auto hdr = splitCsvRow(lines[0]);
        LME_ASSERT(hdr.size() == 7 + 15 * 6 + 15 * 6); // 187 columns

        for (const auto& l : lines) assertNoSpacesOrSentinels(l);

        const auto r1 = splitCsvRow(lines[1]);
        LME_ASSERT(r1.size() == 187);
        LME_ASSERT(r1[0] == "112");
        LME_ASSERT(r1[1] == "Core_FuturesL2_AggBook");
        LME_ASSERT(r1[2] == expected_ts_str);
        LME_ASSERT(r1[3] == "1001");
        LME_ASSERT(r1[4] == "2"); // bid_depth
        LME_ASSERT(r1[5] == "1"); // ask_depth
        LME_ASSERT(r1[6] == "0"); // is_stale

        // Bid level 1 (cols 7..12)
        LME_ASSERT(r1[7] == "9500123456" && r1[8] == "120" && r1[9] == "2" &&
                   r1[10] == "100" && r1[11] == "1" && r1[12] == "20");
        // Bid level 2 (cols 13..18): zero Carry price "0" is valid, NOT empty!
        LME_ASSERT(r1[13] == "0" && r1[14] == "40" && r1[15] == "1" &&
                   r1[16] == "40" && r1[17] == "0" && r1[18] == "0");
        // Bid levels 3..15 (cols 19..96) MUST all be empty!
        for (size_t col = 19; col < 7 + 15 * 6; ++col) {
            LME_ASSERT(r1[col].empty());
        }
        // Ask level 1 (cols 97..102)
        const size_t ask1 = 7 + 15 * 6;
        LME_ASSERT(r1[ask1 + 0] == "9505654321" && r1[ask1 + 1] == "75" && r1[ask1 + 2] == "3" &&
                   r1[ask1 + 3] == "75" && r1[ask1 + 4] == "0" && r1[ask1 + 5] == "0");
        // Ask levels 2..15 (cols 103..186) MUST all be empty!
        for (size_t col = ask1 + 6; col < 187; ++col) {
            LME_ASSERT(r1[col].empty());
        }
    }

    // Verify MarketDataTrade.csv
    {
        const auto lines = readLines(day_dir / "MarketDataTrade.csv");
        LME_ASSERT(lines.size() == 3);
        const auto hdr = splitCsvRow(lines[0]);
        LME_ASSERT(hdr.size() == 15);
        for (const auto& l : lines) assertNoSpacesOrSentinels(l);

        const auto r1 = splitCsvRow(lines[1]);
        LME_ASSERT(r1.size() == 15);
        LME_ASSERT(r1[0] == "111" && r1[1] == "Core_FuturesL1_TopBook");
        LME_ASSERT(r1[4] == "EL");
        LME_ASSERT(r1[5].empty()); // Null matched_time -> empty
        LME_ASSERT(r1[6].empty()); // Empty ring_session
        LME_ASSERT(r1[8] == "9489500000" && r1[8].find('.') == std::string::npos);
        LME_ASSERT(r1[9] == "15" && r1[10] == "7766");
        LME_ASSERT(r1[11].empty()); // Space TaR -> empty
        LME_ASSERT(r1[14].empty()); // No legs

        const auto r2 = splitCsvRow(lines[2]);
        LME_ASSERT(r2.size() == 15);
        LME_ASSERT(r2[0] == "614" && r2[1] == "Core_Futures_TradeReplay");
        LME_ASSERT(r2[4] == "IO");
        LME_ASSERT(r2[8].empty()); // Null price -> empty
        LME_ASSERT(r2[9].empty()); // Null volume -> empty
        LME_ASSERT(r2[11] == "S");
        LME_ASSERT(r2[13] == "2");
        LME_ASSERT(r2[14] == "9400000000:15:8801:;:15:8802:D");
    }

    // Verify InstrumentState.csv
    {
        const auto lines = readLines(day_dir / "InstrumentState.csv");
        LME_ASSERT(lines.size() == 3);
        const auto hdr = splitCsvRow(lines[0]);
        LME_ASSERT(hdr.size() == 12);
        for (const auto& l : lines) assertNoSpacesOrSentinels(l);

        const auto r1 = splitCsvRow(lines[1]);
        LME_ASSERT(r1.size() == 12);
        LME_ASSERT(r1[0] == "112" && r1[1] == "Core_FuturesL2_AggBook");
        LME_ASSERT(r1[4] == "CADF");
        LME_ASSERT(r1[6] == "2" && r1[7] == "P" && r1[8] == "M" && r1[11] == "1");

        const auto r2 = splitCsvRow(lines[2]);
        LME_ASSERT(r2.size() == 12);
        LME_ASSERT(r2[0] == "135" && r2[1] == "Growth_Futures_RefData");
        LME_ASSERT(r2[4] == "FECF");
        LME_ASSERT(r2[7].empty()); // Active ' ' condition -> empty
        LME_ASSERT(r2[8] == "A" && r2[11] == "1");
    }

    // Verify IndicativeOpen.csv
    {
        const auto lines = readLines(day_dir / "IndicativeOpen.csv");
        LME_ASSERT(lines.size() == 3);
        const auto hdr = splitCsvRow(lines[0]);
        LME_ASSERT(hdr.size() == 8);
        for (const auto& l : lines) assertNoSpacesOrSentinels(l);

        const auto r1 = splitCsvRow(lines[1]);
        LME_ASSERT(r1.size() == 8);
        LME_ASSERT(r1[4] == "9450123456" && r1[5].empty() && r1[6] == "30" && r1[7] == "1");

        const auto r2 = splitCsvRow(lines[2]);
        LME_ASSERT(r2.size() == 8);
        LME_ASSERT(r2[4].empty() && r2[5].empty() && r2[6] == "0" && r2[7] == "0");
    }

    // Verify EodStats.csv
    {
        const auto lines = readLines(day_dir / "EodStats.csv");
        LME_ASSERT(lines.size() == 2);
        const auto hdr = splitCsvRow(lines[0]);
        LME_ASSERT(hdr.size() == 8);
        for (const auto& l : lines) assertNoSpacesOrSentinels(l);

        const auto r1 = splitCsvRow(lines[1]);
        LME_ASSERT(r1.size() == 8);
        LME_ASSERT(r1[0] == "135" && r1[1] == "Growth_Futures_RefData");
        LME_ASSERT(r1[4] == "500123456");
        LME_ASSERT(r1[5] == "520000000");
        LME_ASSERT(r1[6].empty()); // Null trade_low -> empty
        LME_ASSERT(r1[7] == "515654321");
    }
}

void testCrossTradingDayRotationAndAppend() {
    ScopedTempDir tmp("day_rotate");

    ReceiverConfig cfg = makeStandardTestConfig();
    cfg.persistence.enabled = true;
    cfg.persistence.base_dir = tmp.path.string();
    cfg.persistence.flush_interval_ms = 10;

    {
        FileMarketDataSink sink(cfg);
        LME_ASSERT(sink.start());

        L1Quote q{};
        q.tradable_instrument_id = 3001;
        std::memcpy(q.trading_venue, "EL", 3);
        q.bid_price = 9100000000LL;
        q.ask_price = 9105000000LL;

        // 1) 2026-05-30 22:50:00 UTC -> 2026-05-30 23:50:00 BST -> 20260530
        q.time_of_event = makeUtcNs(2026, 5, 30, 22, 50, 0);
        sink.onL1Quote(2, q);

        // 2) Key case: 2026-05-30 23:30:00 UTC -> 2026-05-31 00:30:00 BST -> rotates to 20260531!
        q.time_of_event = makeUtcNs(2026, 5, 30, 23, 30, 0);
        q.bid_price = 9200000000LL;
        sink.onL1Quote(2, q);

        // 3) Same trading day morning: 2026-05-31 08:15:00 UTC -> 2026-05-31 09:15:00 BST -> stays in 20260531!
        q.time_of_event = makeUtcNs(2026, 5, 31, 8, 15, 0);
        q.bid_price = 9250000000LL;
        sink.onL1Quote(2, q);

        // 4) Post-DST fallback night: 2026-10-25 23:30:00 UTC -> GMT -> 20261025 (NOT 20261026)!
        q.time_of_event = makeUtcNs(2026, 10, 25, 23, 30, 0);
        q.bid_price = 9300000000LL;
        sink.onL1Quote(2, q);

        sink.stop();
    }

    LME_ASSERT(readLines(tmp.path / "20260530" / "TopOfBook.csv").size() == 2); // header + 1 row
    LME_ASSERT(readLines(tmp.path / "20260531" / "TopOfBook.csv").size() == 3); // header + 2 rows
    LME_ASSERT(readLines(tmp.path / "20261025" / "TopOfBook.csv").size() == 2); // header + 1 row
    LME_ASSERT(!std::filesystem::exists(tmp.path / "20261026"));

    // Simulate intraday restart on 20260531: must append without duplicating CSV header row!
    {
        FileMarketDataSink sink2(cfg);
        LME_ASSERT(sink2.start());

        L1Quote q{};
        q.tradable_instrument_id = 3001;
        std::memcpy(q.trading_venue, "EL", 3);
        q.time_of_event = makeUtcNs(2026, 5, 31, 14, 0, 0);
        q.bid_price = 9280000000LL;
        sink2.onL1Quote(2, q);

        sink2.stop();
    }

    const auto lines_0531 = readLines(tmp.path / "20260531" / "TopOfBook.csv");
    LME_ASSERT(lines_0531.size() == 4); // 1 header + 3 data rows!
    LME_ASSERT(lines_0531[0] == FileMarketDataSink::headerForStream(PersistStream::TopOfBook));
    LME_ASSERT(splitCsvRow(lines_0531[3])[5] == "9280000000");
}

void testQueueFullDropMetricsAndPerStreamDisable() {
    ScopedTempDir tmp("queue_drop");

    ReceiverConfig cfg = makeStandardTestConfig();
    cfg.persistence.enabled = true;
    cfg.persistence.base_dir = tmp.path.string();
    cfg.persistence.queue_capacity = 4; // Exact power-of-2 ring capacity == 4
    cfg.persistence.l2 = false;         // Disable L2 stream

    MetricsRegistry metrics;
    FileMarketDataSink sink(cfg, &metrics);
    LME_ASSERT(sink.queueCapacity() == 4);

    // Disabled L2 callback must neither enqueue nor count drops
    L2Book dummy_book{};
    dummy_book.tradable_instrument_id = 4001;
    dummy_book.last_time_of_event = makeUtcNs(2026, 5, 30, 23, 30, 0);
    sink.onL2Book(3, dummy_book);
    LME_ASSERT(sink.enqueuedCount() == 0 && sink.droppedCount() == 0);

    // Before sink.start(), consumer thread is not popping -> deterministic saturation at 4 items!
    for (int i = 0; i < 10; ++i) {
        L1Quote q{};
        q.tradable_instrument_id = static_cast<uint64_t>(4000 + i);
        q.time_of_event = makeUtcNs(2026, 5, 30, 23, 30, 0) + static_cast<uint64_t>(i);
        std::memcpy(q.trading_venue, "EL", 3);
        q.bid_price = 9000000000LL + i;
        sink.onL1Quote(2, q);
    }

    LME_ASSERT(sink.enqueuedCount() == 4);
    LME_ASSERT(sink.droppedCount() == 6);
    LME_ASSERT(metrics.persistence_queue_drops_total.load(std::memory_order_relaxed) == 6);

    const MetricsSnapshot snap = metrics.snapshot(cfg.endpoints.size(), cfg.logical_channels.size());
    LME_ASSERT(snap.persistence_queue_drops_total == 6);
    const std::string summary = MetricsRegistry::formatSummaryLine(snap);
    LME_ASSERT(summary.find("persist_drops=6") != std::string::npos);

    // Start and stop writer thread -> drains the 4 buffered records to disk cleanly!
    LME_ASSERT(sink.start());
    sink.stop();

    LME_ASSERT(sink.writtenCount() == 4);
    const auto lines = readLines(tmp.path / "20260531" / "TopOfBook.csv");
    LME_ASSERT(lines.size() == 5); // header + 4 rows
    LME_ASSERT(!std::filesystem::exists(tmp.path / "20260531" / "AggBook.csv"));
}

void testLmeReceiverEndToEndWithSink() {
    ScopedTempDir tmp("e2e_receiver");

    ReceiverConfig cfg = makeStandardTestConfig(28600);
    cfg.recovery_policy.startup_mode = "start_of_day";
    cfg.persistence.enabled = true;
    cfg.persistence.base_dir = tmp.path.string();
    cfg.persistence.queue_capacity = 256;

    FileMarketDataSink sink(cfg);
    LmeReceiver receiver(cfg, sink.makeCallbacks(), 1024);
    sink.bindMetrics(&receiver.metrics());

    LME_ASSERT(sink.start());

    // Find L1 Realtime Line A endpoint (ch_id 111)
    const EndpointConfig* l1_ep = nullptr;
    for (const auto& ep : cfg.endpoints) {
        if (ep.ch_id == 111 && ep.stream_role == StreamRole::Realtime && ep.line == FeedLine::LineA) {
            l1_ep = &ep;
            break;
        }
    }
    LME_ASSERT(l1_ep != nullptr);

    // 2026-08-10 23:20:00 UTC == 2026-08-11 00:20:00 BST -> 20260811
    const uint64_t ev_ns = makeUtcNs(2026, 8, 10, 23, 20, 0);
    const auto xdp = buildXdpPacketPayload(1, ev_ns, {
        buildTopOfBookMsg(5501, 8888123456LL, 30, 1, 30, 0, 0, 8890000000LL, 20, 1, 20, 0, 0, ev_ns),
        buildMarketDataTradeMsg(5501, 9001ULL, 8889000000LL, 5, "EL", 0, ' ', 1, 0, {}, 0, ev_ns)
    });
    const auto frame = buildEthernetIpv4UdpFrame("10.0.0.1", 41000, l1_ep->multicast_ip, l1_ep->port, xdp);

    LME_ASSERT(receiver.injectEthernetFrameSync(frame.data(), frame.size(), ev_ns, 1000000ULL));

    receiver.stop();
    sink.stop();

    LME_ASSERT(sink.writtenCount() == 2);
    const auto tob_lines = readLines(tmp.path / "20260811" / "TopOfBook.csv");
    const auto trd_lines = readLines(tmp.path / "20260811" / "MarketDataTrade.csv");
    LME_ASSERT(tob_lines.size() == 2);
    LME_ASSERT(trd_lines.size() == 2);
    LME_ASSERT(splitCsvRow(tob_lines[1])[5] == "8888123456");
    LME_ASSERT(splitCsvRow(trd_lines[1])[8] == "8889000000");
}

} // namespace

int main() {
    testPersistenceConfigParsing();
    testLondonTradingDateBoundaries();
    testAllSixStreamsAndNullsAndFixedPointPrices();
    testCrossTradingDayRotationAndAppend();
    testQueueFullDropMetricsAndPerStreamDisable();
    testLmeReceiverEndToEndWithSink();
    return 0;
}
