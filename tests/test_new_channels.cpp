#include "helpers/packet_builder.h"

#include "lme/business/business_engine.h"
#include "lme/config.h"
#include "lme/metrics.h"
#include "lme/persistence/file_market_data_sink.h"

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>
#include <vector>

using namespace lme::md;
using namespace lme::md::test;

namespace {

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
        const std::string dir_name = "lme_new_ch_test_" + tag + "_" + std::to_string(::getpid());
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

void assertCleanCsvLine(const std::string& line) {
    LME_ASSERT(line.find(' ') == std::string::npos);
    LME_ASSERT(line.find("-9223372036854775808") == std::string::npos); // kNullInt64
    LME_ASSERT(line.find("18446744073709551615") == std::string::npos); // kNullUint64
    LME_ASSERT(line.find("4294967295") == std::string::npos);           // kNullUint32
    LME_ASSERT(line.find("-2147483648") == std::string::npos);          // kNullInt32
}

void assertFixedPointColsHaveNoDecimal(const std::vector<std::string>& hdr,
                                       const std::vector<std::string>& row) {
    LME_ASSERT(hdr.size() == row.size());
    for (size_t i = 0; i < hdr.size(); ++i) {
        if (hdr[i].size() >= 4 && hdr[i].substr(hdr[i].size() - 4) == "_1e6") {
            LME_ASSERT(row[i].find('.') == std::string::npos);
        }
    }
}

struct ThirteenChannelTestFixture {
    ReceiverConfig cfg;
    LogicalChannelIndex ch_core_ref      = 0; // 115/615
    LogicalChannelIndex ch_growth_ref    = 1; // 135/635
    LogicalChannelIndex ch_l1            = 2; // 111/611
    LogicalChannelIndex ch_l2            = 3; // 112/612
    LogicalChannelIndex ch_trade_replay  = 4; // 614
    LogicalChannelIndex ch_dr            = 5; // 81
    LogicalChannelIndex ch_ior_ref       = 6; // 200/700
    LogicalChannelIndex ch_l3            = 7; // 113/613
    LogicalChannelIndex ch_intraday      = 8; // 116/616
    LogicalChannelIndex ch_ior_orders    = 9; // 205/705
    LogicalChannelIndex ch_prm_prices    = 10; // 207/707
    LogicalChannelIndex ch_prm_positions = 11; // 208/708
    LogicalChannelIndex ch_prm_warrants  = 12; // 209/709

    explicit ThirteenChannelTestFixture(uint16_t base_port = 31100) {
        cfg = makeStandardTestConfig(base_port);
        cfg.logical_channels.push_back(
            {"IOR_RefData", ChannelCategory::RefData, BookLevel::None, "C1,C2,C3,G1,G2,G3", ""});
        cfg.logical_channels.push_back(
            {"Core_FuturesL3_OrderbyOrder", ChannelCategory::MarketData, BookLevel::L3, "C3", "Core_Futures_RefData"});
        cfg.logical_channels.push_back(
            {"Core_Futures_IntradayStats", ChannelCategory::MarketData, BookLevel::None, "C2,C3", "Core_Futures_RefData"});
        cfg.logical_channels.push_back(
            {"Core_IOR_StatusOrdersTrade", ChannelCategory::MarketData, BookLevel::None, "C2,C3", "IOR_RefData"});
        cfg.logical_channels.push_back(
            {"Core_PRM_RefPrices", ChannelCategory::MarketData, BookLevel::None, "C2,C3", "IOR_RefData"});
        cfg.logical_channels.push_back(
            {"Core_PRM_DailySummaryPositions", ChannelCategory::MarketData, BookLevel::None, "C2,C3", "IOR_RefData"});
        cfg.logical_channels.push_back(
            {"Core_PRM_DailySummaryWarrants", ChannelCategory::MarketData, BookLevel::None, "C2,C3", "IOR_RefData"});

        uint16_t port_seq = static_cast<uint16_t>(base_port + 100);
        auto addPair = [&](const std::string& name, uint16_t rt_id, uint16_t rf_id) {
            for (FeedLine ln : {FeedLine::LineA, FeedLine::LineB}) {
                EndpointConfig rt{};
                rt.channel_name = name;
                rt.ch_id = rt_id;
                rt.multicast_ip = "127.0.0.1";
                rt.port = port_seq++;
                rt.stream_role = StreamRole::Realtime;
                rt.line = ln;
                rt.enabled = true;
                cfg.endpoints.push_back(rt);

                EndpointConfig rf = rt;
                rf.ch_id = rf_id;
                rf.port = port_seq++;
                rf.stream_role = StreamRole::Refresh;
                cfg.endpoints.push_back(rf);
            }
        };

        addPair("IOR_RefData",                    200, 700);
        addPair("Core_FuturesL3_OrderbyOrder",    113, 613);
        addPair("Core_Futures_IntradayStats",     116, 616);
        addPair("Core_IOR_StatusOrdersTrade",     205, 705);
        addPair("Core_PRM_RefPrices",             207, 707);
        addPair("Core_PRM_DailySummaryPositions", 208, 708);
        addPair("Core_PRM_DailySummaryWarrants",  209, 709);

        resolveAndValidateConfig(cfg);
    }
};

class MockL3BookBuilder final : public IOrderBookBuilder {
public:
    size_t book_msg_count = 0;
    size_t clear_count = 0;
    size_t reset_count = 0;
    uint16_t last_msg_type = 0;

    void onChannelReset() noexcept override { ++reset_count; }
    void onChannelStale() noexcept override {}
    void onOrderBookClear(uint64_t, uint64_t) noexcept override { ++clear_count; }
    bool onBookMessage(uint16_t msg_type, MessageSource, const uint8_t*, uint16_t) noexcept override {
        ++book_msg_count;
        last_msg_type = msg_type;
        return true;
    }
};

void testSixNewCsvHeadersLazyCreationAndPerStreamSwitches() {
    // 1. Exact CSV headers (including msg_source column) & column counts
    const std::string& h_l3 = FileMarketDataSink::headerForStream(PersistStream::FuturesL3OrderByOrder);
    const std::string& h_is = FileMarketDataSink::headerForStream(PersistStream::FuturesIntradayStats);
    const std::string& h_io = FileMarketDataSink::headerForStream(PersistStream::IorStatusOrdersTrade);
    const std::string& h_rp = FileMarketDataSink::headerForStream(PersistStream::PrmRefPrices);
    const std::string& h_dp = FileMarketDataSink::headerForStream(PersistStream::PrmDailySummaryPositions);
    const std::string& h_dw = FileMarketDataSink::headerForStream(PersistStream::PrmDailySummaryWarrants);

    LME_ASSERT(h_l3 ==
        "ch_id,channel_name,time_of_event,msg_type,msg_source,trading_venue,"
        "tradable_instrument_id,t1,t2,t3,order_id,buy_sell,price_1e6,volume,"
        "order_book_position,match_id,trade_cancel_flag,sub_type_of_trade,strategy_leg_count,legs");
    LME_ASSERT(h_is ==
        "ch_id,channel_name,time_of_event,msg_type,msg_source,trading_venue,"
        "tradable_instrument_id,open_price_1e6,trade_high_1e6,trade_low_1e6");
    LME_ASSERT(h_io ==
        "ch_id,channel_name,time_of_event,msg_type,msg_source,trading_venue,"
        "product_code,ring_session,tradable_instrument_id,trading_state,cancellation_reason,"
        "buy_sell,price_1e6,volume,indicative_price_type,indicative_trade_price_1e6,"
        "strategy_leg_count,legs");
    LME_ASSERT(h_rp ==
        "ch_id,channel_name,pkt_send_time,time_of_event,msg_type,msg_source,"
        "business_date,category,price_type,price_status,fx_type,instrument_id,"
        "product_code,contract_code,expiry_date,maturity_date,currency_code,"
        "base_currency_code,target_currency_code,bid_1e6,price_1e6,ask_1e6,"
        "conversion_rate_1e6,prompt_date_1,prompt_date_label_1,prompt_date_2,"
        "prompt_date_label_2,surface_domain,delta_1e6,strike_price_1e6,atm,"
        "call_volatility_1e6,put_volatility_1e6,call_premium_1e6,put_premium_1e6,"
        "commodity,session,bid_volume,ask_volume,auction_price_type");
    LME_ASSERT(h_dp ==
        "ch_id,channel_name,pkt_send_time,msg_type,msg_source,business_date,"
        "trade_date,oi_type,warrant_band_type,calculation_type,instrument_id,"
        "product_code,contract_code,contract_type,currency_code,volume,"
        "unreported_warrants_1e6,date_band_count,date_bands,"
        "long_position_band_count,long_bands,short_position_band_count,short_bands,"
        "warrant_band_count,warrant_bands");
    LME_ASSERT(h_dw ==
        "ch_id,channel_name,pkt_send_time,msg_type,msg_source,report_date,"
        "report_level,product_code,location,grade_code,stock_status,stock_quantity");

    LME_ASSERT(splitCsvRow(h_l3).size() == 20);
    LME_ASSERT(splitCsvRow(h_is).size() == 10);
    LME_ASSERT(splitCsvRow(h_io).size() == 18);
    LME_ASSERT(splitCsvRow(h_rp).size() == 40);
    LME_ASSERT(splitCsvRow(h_dp).size() == 25);
    LME_ASSERT(splitCsvRow(h_dw).size() == 12);

    // 2. Lazy creation + per-stream disable switches
    ScopedTempDir tmp("switches");
    ThirteenChannelTestFixture fx(31300);
    fx.cfg.persistence.enabled = true;
    fx.cfg.persistence.base_dir = tmp.path.string();
    fx.cfg.persistence.queue_capacity = 1024;
    fx.cfg.persistence.futures_l3_order_by_order = false;
    fx.cfg.persistence.futures_intraday_stats = false;
    fx.cfg.persistence.ior_status_orders_trade = false;
    fx.cfg.persistence.prm_ref_prices = false;
    fx.cfg.persistence.prm_daily_summary_positions = false;
    fx.cfg.persistence.prm_daily_summary_warrants = false;

    MetricsRegistry metrics;
    FileMarketDataSink sink(fx.cfg, &metrics);
    BusinessEngine biz(fx.cfg, metrics, nullptr, sink.makeCallbacks());
    LME_ASSERT(sink.start());

    const uint64_t ts = makeUtcNs(2026, 7, 14, 23, 30, 0); // 20260715 BST
    biz.processEvent(makeSequencedMsgEvent(fx.ch_l3, 113, MessageSource::Realtime, 1,
                     buildOrderAddMsg(4101, 1ULL, 'B', 10, 9500000000LL, 1, ts), ts));
    biz.processEvent(makeSequencedMsgEvent(fx.ch_intraday, 116, MessageSource::Realtime, 1,
                     buildTradeStatsIntradayMsg(4101, 9400000000LL, 9550000000LL, 9380000000LL, ts), ts));
    biz.processEvent(makeSequencedMsgEvent(fx.ch_ior_orders, 205, MessageSource::Realtime, 1,
                     buildMarketStateProductMsg("CA", 2, "R1", ts), ts));
    biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_prices, 207, MessageSource::Realtime, 1,
                     buildReferenceFxRateMsg('E', "DY", 20260715, 20260717, "GBP", "USD", 1280000LL), ts));
    biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_positions, 208, MessageSource::Realtime, 1,
                     buildOpenInterestMsg(20260714, 'E', 11111ULL, "CA", "CADF", 'F', 100), ts));
    WarehouseStockRecord wr{};
    std::memcpy(wr.product_code, "CA", 3);
    std::memcpy(wr.stock_status, "CLS", 4);
    wr.stock_quantity = 500;
    biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_warrants, 209, MessageSource::Realtime, 1,
                     buildWarehouseStockMovementMsg(20260715, "Summary", 1, {wr}), ts));

    sink.stop();

    LME_ASSERT(metrics.biz_unhandled_msg_type_total.load(std::memory_order_relaxed) == 0);
    LME_ASSERT(sink.enqueuedCount() == 0);
    LME_ASSERT(sink.writtenCount() == 0);
    LME_ASSERT(!std::filesystem::exists(tmp.path / "20260715"));
}

void testEventLikeChannelsL3AndIorNoDedupCustomBuilderAndSharedMsgs() {
    ScopedTempDir tmp("event_like");
    ThirteenChannelTestFixture fx(31500);
    fx.cfg.persistence.enabled = true;
    fx.cfg.persistence.base_dir = tmp.path.string();
    fx.cfg.persistence.flush_interval_ms = 20;
    fx.cfg.persistence.queue_capacity = 2048;

    MetricsRegistry metrics;
    FileMarketDataSink sink(fx.cfg, &metrics);
    BusinessEngine biz(fx.cfg, metrics, nullptr, sink.makeCallbacks());
    LME_ASSERT(sink.start());

    const uint64_t ts = makeUtcNs(2026, 7, 14, 23, 30, 0, 123456ULL); // London trading day 20260715 BST

    // Register Outright 4101 under CADF so 311/312 resolve contract_code
    biz.processEvent(makeSequencedMsgEvent(fx.ch_core_ref, 115, MessageSource::Realtime, 1,
                     buildOutrightDefMsg(4101, "CADF", "CA", "3M", 'R'), ts));

    // A) L3 (113/613) WITHOUT custom book builder:
    //    Send identical 323 twice (Realtime + RefreshSnapshot) -> event-like MUST NOT deduplicate!
    const auto m323_rfs = buildOrderAddMsg(4101, 50001ULL, 'B', 25, -1500000LL, kNullUint32,
                                           ts, kNullUint64, kNullUint64, kNullUint64);
    biz.processEvent(makeSequencedMsgEvent(fx.ch_l3, 613, MessageSource::RefreshSnapshot, 1, m323_rfs, ts));
    biz.processEvent(makeSequencedMsgEvent(fx.ch_l3, 613, MessageSource::RefreshSnapshot, 2, m323_rfs, ts));

    // Now register MockL3BookBuilder on ch_l3 and send 323, 324, 325, 326 (2-leg), 327 + duplicate 325
    auto mock_ptr = std::make_unique<MockL3BookBuilder>();
    MockL3BookBuilder* mock = mock_ptr.get();
    biz.registerCustomBookBuilder(fx.ch_l3, std::move(mock_ptr));

    const auto m323_rt = buildOrderAddMsg(4101, 50002ULL, 'S', 10, 0LL, 2, ts + 10ULL, ts + 1ULL, ts + 2ULL, ts + 3ULL);
    const auto m324_rt = buildOrderAmendMsg(4101, 50002ULL, 'S', 8, 9500250000LL, 1, ts + 20ULL, ts + 11ULL, ts + 12ULL, ts + 13ULL);
    const auto m325_rt = buildOrderCancelMsg(4101, 50002ULL, 'S', ts + 30ULL, kNullUint64, kNullUint64, kNullUint64);
    const std::vector<OrderExecutedLeg> exec_legs = {
        {4101ULL, 'B', 9500000000LL, 5, 8801ULL},
        {4102ULL, 'S', -500000LL,    5, 8802ULL}
    };
    const auto m326_rt = buildOrderExecutedMsg(5201, 0LL, 5, kNullUint64, 8800ULL, 'B', 0, 7, exec_legs, ts + 40ULL);
    const auto m327_l3 = buildOrderBookClearMsg(4101, ts + 50ULL);

    biz.processEvent(makeSequencedMsgEvent(fx.ch_l3, 113, MessageSource::Realtime, 3, m323_rt, ts + 10ULL));
    biz.processEvent(makeSequencedMsgEvent(fx.ch_l3, 113, MessageSource::Realtime, 4, m324_rt, ts + 20ULL));
    biz.processEvent(makeSequencedMsgEvent(fx.ch_l3, 113, MessageSource::Realtime, 5, m325_rt, ts + 30ULL));
    biz.processEvent(makeSequencedMsgEvent(fx.ch_l3, 113, MessageSource::Realtime, 6, m325_rt, ts + 30ULL)); // Duplicate 325 kept!
    biz.processEvent(makeSequencedMsgEvent(fx.ch_l3, 113, MessageSource::Realtime, 7, m326_rt, ts + 40ULL));
    biz.processEvent(makeSequencedMsgEvent(fx.ch_l3, 113, MessageSource::Realtime, 8, m327_l3, ts + 50ULL));

    LME_ASSERT(mock->book_msg_count == 5); // 323 + 324 + 325 + 325 + 326
    LME_ASSERT(mock->clear_count == 1);    // 327

    // Shared / ignored messages on L3 & L2:
    // - 329 Quote Request on 613 -> ignored (unhandled == 0)
    // - 311 on 113 -> memory-only (0 rows written to InstrumentState.csv!)
    // - 312 on 113 -> writes to InstrumentState.csv with ch_id=113
    // - 320 on 113 -> writes to IndicativeOpen.csv with ch_id=113
    // - 327 on L2 (112) -> clears L2 book, MUST NOT write to FuturesL3OrderByOrder.csv!
    biz.processEvent(makeSequencedMsgEvent(fx.ch_l3, 613, MessageSource::RefreshSnapshot, 9,
                     buildQuoteRequestMsg(4101, 1, 'B', 10, ts + 51ULL), ts + 51ULL));
    biz.processEvent(makeSequencedMsgEvent(fx.ch_l3, 113, MessageSource::Realtime, 10,
                     buildMarketStateContractMsg("CADF", 2, ' ', ts + 52ULL), ts + 52ULL));
    biz.processEvent(makeSequencedMsgEvent(fx.ch_l3, 113, MessageSource::Realtime, 11,
                     buildMarketStateInstrumentMsg(4101, 2, 'P', ts + 53ULL, 'M'), ts + 53ULL));
    biz.processEvent(makeSequencedMsgEvent(fx.ch_l3, 113, MessageSource::Realtime, 12,
                     buildIndicativeOpeningPriceMsg(4101, 9490000000LL, 20, kNullInt64, ts + 54ULL), ts + 54ULL));
    biz.processEvent(makeSequencedMsgEvent(fx.ch_l2, 112, MessageSource::Realtime, 1,
                     buildOrderBookClearMsg(4101, ts + 55ULL), ts + 55ULL));

    // B) IOR Status/Orders/Trade (205/705):
    //    - 310 twice (Realtime + Refresh) -> both kept
    //    - Interrupted 328 fragment followed by single-channel ResetChannelState -> cleanly discarded
    //    - Complete 2-fragment 3-leg 328 strategy order -> 1 assembled row
    //    - Outright 328 twice -> both kept
    //    - 340 twice -> both kept
    //    - 2-fragment 341 IO strategy trade on 205, then replayed on 705 -> 5-tuple deduplicated into 1 row in MarketDataTrade.csv!
    const auto m310 = buildMarketStateProductMsg("CA", 2, "R1", ts + 100ULL, "RK");
    biz.processEvent(makeSequencedMsgEvent(fx.ch_ior_orders, 205, MessageSource::Realtime, 1, m310, ts + 100ULL));
    biz.processEvent(makeSequencedMsgEvent(fx.ch_ior_orders, 705, MessageSource::RefreshSnapshot, 2, m310, ts + 100ULL));

    // Interrupted 328 fragment 1 (Remaining=2, Count=1) then single-channel reset on ch_ior_orders
    const std::vector<MarketDataOrderLeg> partial_leg = {{'B', 9400000000LL, 5}};
    biz.processEvent(makeSequencedMsgEvent(fx.ch_ior_orders, 205, MessageSource::Realtime, 3,
                     buildMarketDataOrderMsg(98001, "IO", "", "", "CA", 'B', kNullInt64, kNullUint32,
                                             2, partial_leg, 2, ts + 105ULL), ts + 105ULL));
    SequencedEvent ior_reset{};
    ior_reset.is_lifecycle_event = true;
    ior_reset.lifecycle_action = LifecycleAction::ResetChannelState;
    ior_reset.msg_source = MessageSource::RefreshSnapshot;
    ior_reset.logical_channel_idx = fx.ch_ior_orders;
    ior_reset.msg_type = kMsgTypeRefreshComplete;
    biz.processEvent(ior_reset);

    // Complete 2-fragment 3-leg 328 strategy order (Remaining=3/Count=2, then Remaining=1/Count=1)
    const std::vector<MarketDataOrderLeg> o_f1 = {{'B', 9400000000LL, 10}, {'S', 0LL, 10}};
    const std::vector<MarketDataOrderLeg> o_f2 = {{'B', -750000LL, 5}};
    biz.processEvent(makeSequencedMsgEvent(fx.ch_ior_orders, 205, MessageSource::Realtime, 4,
                     buildMarketDataOrderMsg(98002, "IO", "", "", "CA", 'B', kNullInt64, kNullUint32,
                                             3, o_f1, 3, ts + 110ULL), ts + 110ULL));
    biz.processEvent(makeSequencedMsgEvent(fx.ch_ior_orders, 205, MessageSource::Realtime, 5,
                     buildMarketDataOrderMsg(98002, "IO", "", "", "CA", 'B', kNullInt64, kNullUint32,
                                             1, o_f2, 3, ts + 110ULL), ts + 110ULL));

    // Outright 328 with cancellation_reason="WD" sent twice -> both written!
    const auto m328_out = buildMarketDataOrderMsg(97300, "RK", "R2", "WD", "CA", 'S', 9510000000LL, 15,
                                                  0, {}, 0, ts + 120ULL);
    biz.processEvent(makeSequencedMsgEvent(fx.ch_ior_orders, 205, MessageSource::Realtime, 6, m328_out, ts + 120ULL));
    biz.processEvent(makeSequencedMsgEvent(fx.ch_ior_orders, 205, MessageSource::Realtime, 7, m328_out, ts + 120ULL));

    // 340 Indicative Trade Price sent twice -> both written!
    const auto m340 = buildIndicativeTradePriceMsg(97300, "RK", "R2", 0, 9505000000LL, ts + 130ULL);
    biz.processEvent(makeSequencedMsgEvent(fx.ch_ior_orders, 205, MessageSource::Realtime, 8, m340, ts + 130ULL));
    biz.processEvent(makeSequencedMsgEvent(fx.ch_ior_orders, 705, MessageSource::RefreshSnapshot, 9, m340, ts + 130ULL));

    // 2-fragment 341 on 205, then replayed on 705 -> 1 row in MarketDataTrade.csv (ch_id=205)
    const std::vector<TradeLegRecord> t_f1 = {{9450000000LL, 10, 9901ULL, ' '}};
    const std::vector<TradeLegRecord> t_f2 = {{-250000LL,    10, 9902ULL, 'D'}};
    const auto m341_1 = buildMarketDataTradeMsg(98002, 9900ULL, kNullInt64, kNullUint32, "IO", 0, 'S', 2,
                                                2, t_f1, 2, ts + 140ULL, ts + 139ULL);
    const auto m341_2 = buildMarketDataTradeMsg(98002, 9900ULL, kNullInt64, kNullUint32, "IO", 0, 'S', 2,
                                                1, t_f2, 2, ts + 140ULL, ts + 139ULL);
    biz.processEvent(makeSequencedMsgEvent(fx.ch_ior_orders, 205, MessageSource::Realtime, 10, m341_1, ts + 140ULL));
    biz.processEvent(makeSequencedMsgEvent(fx.ch_ior_orders, 205, MessageSource::Realtime, 11, m341_2, ts + 140ULL));
    // Replay on 705 -> dropped by 5-tuple TradeDeduplicator
    biz.processEvent(makeSequencedMsgEvent(fx.ch_ior_orders, 705, MessageSource::RefreshSnapshot, 12, m341_1, ts + 180ULL));
    biz.processEvent(makeSequencedMsgEvent(fx.ch_ior_orders, 705, MessageSource::RefreshSnapshot, 13, m341_2, ts + 180ULL));

    sink.stop();

    LME_ASSERT(metrics.biz_unhandled_msg_type_total.load(std::memory_order_relaxed) == 0);
    LME_ASSERT(metrics.biz_trade_dedup_dropped_total.load(std::memory_order_relaxed) == 1);
    LME_ASSERT(sink.droppedCount() == 0);
    LME_ASSERT(sink.dedupSkippedCount() == 0); // No state-like duplicates sent

    const std::filesystem::path day_dir = tmp.path / "20260715";

    // Verify FuturesL3OrderByOrder.csv: 1 header + 8 data rows (2x323_rfs + 323_rt + 324 + 2x325 + 326 + 327_l3)
    {
        const auto lines = readLines(day_dir / "FuturesL3OrderByOrder.csv");
        LME_ASSERT(lines.size() == 9);
        const auto hdr = splitCsvRow(lines[0]);
        LME_ASSERT(hdr.size() == 20);
        for (const auto& l : lines) assertCleanCsvLine(l);

        // Row 1 & Row 2: identical 613 RFS 323 (msg_source == "1", Null T1/T2/T3/OrderBookPosition -> "")
        const auto r1 = splitCsvRow(lines[1]);
        const auto r2 = splitCsvRow(lines[2]);
        assertFixedPointColsHaveNoDecimal(hdr, r1);
        LME_ASSERT(r1 == r2);
        LME_ASSERT(r1[0] == "113" && r1[1] == "Core_FuturesL3_OrderbyOrder");
        LME_ASSERT(r1[3] == "323" && r1[4] == "1" && r1[5] == "EL" && r1[6] == "4101");
        LME_ASSERT(r1[7].empty() && r1[8].empty() && r1[9].empty()); // T1/T2/T3 Null -> ""
        LME_ASSERT(r1[10] == "50001" && r1[11] == "B" && r1[12] == "-1500000" && r1[13] == "25");
        LME_ASSERT(r1[14].empty()); // OrderBookPosition Null -> ""

        // Row 3: Realtime 323 (msg_source == "0", price == "0" preserved!)
        const auto r3 = splitCsvRow(lines[3]);
        LME_ASSERT(r3[3] == "323" && r3[4] == "0" && r3[12] == "0" && r3[14] == "2");

        // Row 4: Realtime 324
        const auto r4 = splitCsvRow(lines[4]);
        LME_ASSERT(r4[3] == "324" && r4[4] == "0" && r4[12] == "9500250000" && r4[13] == "8");

        // Row 5 & Row 6: duplicate 325 Cancel both persisted
        const auto r5 = splitCsvRow(lines[5]);
        const auto r6 = splitCsvRow(lines[6]);
        LME_ASSERT(r5 == r6 && r5[3] == "325" && r5[10] == "50002" && r5[11] == "S");

        // Row 7: 326 Order Executed (Null order_id -> "", 0 price -> "0", 2 legs)
        const auto r7 = splitCsvRow(lines[7]);
        assertFixedPointColsHaveNoDecimal(hdr, r7);
        LME_ASSERT(r7[3] == "326" && r7[4] == "0" && r7[10].empty() && r7[11] == "B");
        LME_ASSERT(r7[12] == "0" && r7[13] == "5" && r7[15] == "8800" && r7[16] == "0" && r7[17] == "7");
        LME_ASSERT(r7[18] == "2" && r7[19] == "4101:B:9500000000:5:8801;4102:S:-500000:5:8802");

        // Row 8: 327 Order Book Clear from L3 (L2's 327 excluded!)
        const auto r8 = splitCsvRow(lines[8]);
        LME_ASSERT(r8[3] == "327" && r8[4] == "0" && r8[5] == "EL" && r8[6] == "4101");
    }

    // Verify InstrumentState.csv has ONLY the single 312 from L3 (311 did NOT persist!)
    {
        const auto lines = readLines(day_dir / "InstrumentState.csv");
        LME_ASSERT(lines.size() == 2); // 1 header + 1 row (312 only!)
        const auto r1 = splitCsvRow(lines[1]);
        LME_ASSERT(r1[0] == "113" && r1[1] == "Core_FuturesL3_OrderbyOrder" && r1[3] == "4101" && r1[4] == "CADF");
    }

    // Verify IndicativeOpen.csv from L3
    {
        const auto lines = readLines(day_dir / "IndicativeOpen.csv");
        LME_ASSERT(lines.size() == 2);
        const auto r1 = splitCsvRow(lines[1]);
        LME_ASSERT(r1[0] == "113" && r1[1] == "Core_FuturesL3_OrderbyOrder" && r1[4] == "9490000000");
    }

    // Verify IorStatusOrdersTrade.csv: 1 header + 7 rows (2x310 + 1x328_strat + 2x328_out + 2x340)
    {
        const auto lines = readLines(day_dir / "IorStatusOrdersTrade.csv");
        LME_ASSERT(lines.size() == 8);
        const auto hdr = splitCsvRow(lines[0]);
        LME_ASSERT(hdr.size() == 18);
        for (const auto& l : lines) assertCleanCsvLine(l);

        const auto r1 = splitCsvRow(lines[1]);
        const auto r2 = splitCsvRow(lines[2]);
        LME_ASSERT(r1[0] == "205" && r1[1] == "Core_IOR_StatusOrdersTrade");
        LME_ASSERT(r1[3] == "310" && r1[4] == "0" && r1[5] == "RK" && r1[6] == "CA" && r1[7] == "R1" && r1[9] == "2");
        LME_ASSERT(r2[3] == "310" && r2[4] == "1");

        // Reassembled 2-fragment 3-leg 328
        const auto r3 = splitCsvRow(lines[3]);
        assertFixedPointColsHaveNoDecimal(hdr, r3);
        LME_ASSERT(r3[3] == "328" && r3[4] == "0" && r3[5] == "IO" && r3[8] == "98002");
        LME_ASSERT(r3[12].empty() && r3[13].empty()); // Null strategy header price/volume -> ""
        LME_ASSERT(r3[16] == "3" && r3[17] == "B:9400000000:10;S:0:10;B:-750000:5");

        // Outright 328 (x2)
        const auto r4 = splitCsvRow(lines[4]);
        const auto r5 = splitCsvRow(lines[5]);
        LME_ASSERT(r4 == r5 && r4[3] == "328" && r4[10] == "WD" && r4[12] == "9510000000" && r4[13] == "15");

        // 340 Indicative Trade Price (Realtime msg_source=0 & Refresh msg_source=1)
        const auto r6 = splitCsvRow(lines[6]);
        const auto r7 = splitCsvRow(lines[7]);
        LME_ASSERT(r6[3] == "340" && r6[4] == "0" && r6[14] == "0" && r6[15] == "9505000000");
        LME_ASSERT(r7[3] == "340" && r7[4] == "1" && r7[14] == "0" && r7[15] == "9505000000");
    }

    // Verify MarketDataTrade.csv from IOR 205/705 (5-tuple deduplicated to 1 row!)
    {
        const auto lines = readLines(day_dir / "MarketDataTrade.csv");
        LME_ASSERT(lines.size() == 2);
        const auto r1 = splitCsvRow(lines[1]);
        LME_ASSERT(r1[0] == "205" && r1[1] == "Core_IOR_StatusOrdersTrade");
        LME_ASSERT(r1[4] == "IO" && r1[10] == "9900" && r1[14] == "9450000000:10:9901:;-250000:10:9902:D");
    }
}

void testStateLikeChannelsIntradayStatsAndPrmFullDedupLifecycle() {
    ScopedTempDir tmp("state_dedup");
    ThirteenChannelTestFixture fx(31800);
    fx.cfg.persistence.enabled = true;
    fx.cfg.persistence.base_dir = tmp.path.string();
    fx.cfg.persistence.flush_interval_ms = 20;
    fx.cfg.persistence.queue_capacity = 4096;

    // London trading day 1: 2026-07-14 23:30:00 UTC == 2026-07-15 00:30:00 BST -> 20260715
    const uint64_t d1_t1 = makeUtcNs(2026, 7, 14, 23, 30, 0, 100ULL);
    const uint64_t d1_t2 = d1_t1 + 45000000000ULL; // +45s RFS replay on same trading day 20260715
    const uint64_t d1_t3 = d1_t1 + 90000000000ULL; // +90s content updates on same trading day 20260715
    // London trading day 2: 2026-07-15 23:30:00 UTC == 2026-07-16 00:30:00 BST -> 20260716
    const uint64_t d2_t1 = makeUtcNs(2026, 7, 15, 23, 30, 0, 200ULL);

    // Prepare comprehensive messages across 352, 401..405, 420..424, 426:
    // 1) 352 Intraday Stats
    const auto m352_init = buildTradeStatsIntradayMsg(4101, 9400000000LL, 9550000000LL, kNullInt64, d1_t1);
    const auto m352_rfs  = buildTradeStatsIntradayMsg(4101, 9400000000LL, 9550000000LL, kNullInt64, d1_t2);
    const auto m352_upd  = buildTradeStatsIntradayMsg(4101, 9400000000LL, 9600000000LL, 9390000000LL, d1_t3);

    // 2) 401 Reference Price:
    //    - Closing status progression Indicative (98B) -> Provisional (102B) -> Final (98B) -> all 3 distinct PKs!
    //    - Index (Category='P', InstrumentID=Null, 102B) -> 1 PK
    const auto m401_ind   = buildReferencePriceMsg('I', "Closing", "Indicative",  20260715, 11111ULL, "CA", "USD", kNullInt64, 9480000000LL, kNullInt64, d1_t1, false);
    const auto m401_prov  = buildReferencePriceMsg('I', "Closing", "Provisional", 20260715, 11111ULL, "CA", "USD", kNullInt64, 9485000000LL, kNullInt64, d1_t1 + 1ULL, true);
    const auto m401_fin98 = buildReferencePriceMsg('I', "Closing", "Final",       20260715, 11111ULL, "CA", "USD", kNullInt64, 9490000000LL, kNullInt64, d1_t1 + 2ULL, false);
    // Replay Final as 102B with newer timestamp -> same business payload, MUST deduplicate!
    const auto m401_fin102_rfs = buildReferencePriceMsg('I', "Closing", "Final",  20260715, 11111ULL, "CA", "USD", kNullInt64, 9490000000LL, kNullInt64, d1_t2, true);
    const auto m401_idx   = buildReferencePriceMsg('P', "Index",   "Final",       20260715, kNullUint64, "LM", "USD", kNullInt64, 4125500000LL, kNullInt64, d1_t1, true);
    const auto m401_fin_upd = buildReferencePriceMsg('I', "Closing", "Final",     20260715, 11111ULL, "CA", "USD", kNullInt64, 9492000000LL, kNullInt64, d1_t3, false);

    // 3) 402 Reference Forward Curve Price — 2 multi-fragment messages (2 points + 1 point = 3 rows)
    ForwardCurveRecord fc1{}, fc2{}, fc3{};
    fc1.price = 9500000000LL; fc1.prompt_date_1 = 20261015; std::memcpy(fc1.prompt_date_label_1, "3M", 3); fc1.prompt_date_2 = kNullUint32;
    fc2.price = -12500000LL;  fc2.prompt_date_1 = 20260717; std::memcpy(fc2.prompt_date_label_1, "CASH", 5); fc2.prompt_date_2 = 20261015; std::memcpy(fc2.prompt_date_label_2, "3M", 3);
    fc3.price = 0LL;          fc3.prompt_date_1 = 20260716; std::memcpy(fc3.prompt_date_label_1, "TOM", 4); fc3.prompt_date_2 = 20260717; std::memcpy(fc3.prompt_date_label_2, "CASH", 5);
    const auto m402_f1 = buildReferenceForwardCurvePriceMsg(20260715, "CA", "Final", "USD", 3, {fc1, fc2}, d1_t1);
    const auto m402_f2 = buildReferenceForwardCurvePriceMsg(20260715, "CA", "Final", "USD", 1, {fc3}, d1_t1);
    ForwardCurveRecord fc3_upd = fc3;
    fc3_upd.price = -500000LL;
    const auto m402_f2_upd = buildReferenceForwardCurvePriceMsg(20260715, "CA", "Final", "USD", 1, {fc3_upd}, d1_t3);

    // 4) 403 Reference FX Rate (no TimeOfEvent)
    const auto m403_init = buildReferenceFxRateMsg('E', "DY", 20260715, 20260717, "GBP", "USD", 1284500LL);
    const auto m403_upd  = buildReferenceFxRateMsg('E', "DY", 20260715, 20260717, "GBP", "USD", 1285000LL);

    // 5) 404 Reference Volatility Price — 2 multi-fragment messages (1 point + 1 point = 2 rows)
    VolatilityPointRecord vp1{}, vp2{};
    vp1.surface_domain = 'D'; vp1.delta = -250000LL; vp1.strike_price = 9200000000LL; vp1.atm = 0;
    vp1.call_volatility = -12000LL; vp1.put_volatility = 215000LL; vp1.call_premium = 340000000LL; vp1.put_premium = 120000000LL;
    vp2.surface_domain = 'S'; vp2.delta = kNullInt64; vp2.strike_price = 9500000000LL; vp2.atm = 1;
    vp2.call_volatility = 200000LL; vp2.put_volatility = 200000LL; vp2.call_premium = 185000000LL; vp2.put_premium = 185000000LL;
    const auto m404_f1 = buildReferenceVolatilityPriceMsg(20260715, "CADO", 20261202, 2, {vp1}, d1_t1);
    const auto m404_f2 = buildReferenceVolatilityPriceMsg(20260715, "CADO", 20261202, 1, {vp2}, d1_t1);
    VolatilityPointRecord vp2_upd = vp2;
    vp2_upd.call_volatility = 205000LL;
    const auto m404_f2_upd = buildReferenceVolatilityPriceMsg(20260715, "CADO", 20261202, 1, {vp2_upd}, d1_t3);

    // 6) 405 Reference Auction Price — 2 groups -> 3 currency rows (including unsigned Uint64 price & Null Uint64)
    AuctionPriceTypeGroup ag1{}, ag2{};
    ag1.auction_price_type = 'D';
    AuctionCurrencyPrice ac1{}, ac2{}, ac3{};
    std::memcpy(ac1.currency_code, "USD", 4); ac1.price = 985500000ULL;
    std::memcpy(ac2.currency_code, "EUR", 4); ac2.price = kNullUint64;
    ag1.currency_prices = {ac1, ac2};
    ag2.auction_price_type = 'M';
    std::memcpy(ac3.currency_code, "GBP", 4); ac3.price = 770250000ULL;
    ag2.currency_prices = {ac3};
    const auto m405_init = buildReferenceAuctionPriceMsg('B', 20260715, "PT", "AM", 120, 95, {ag1, ag2}, d1_t1);
    AuctionPriceTypeGroup ag2_upd = ag2;
    ag2_upd.currency_prices[0].price = 771000000ULL;
    const auto m405_upd  = buildReferenceAuctionPriceMsg('B', 20260715, "PT", "AM", 120, 95, {ag2_upd}, d1_t3);

    // 7) 420..424 Positions (5 rows)
    const auto m420_init = buildOpenInterestMsg(20260714, 'E', 11111ULL, "CA", "CADF", 'F', 45200);
    const auto m420_upd  = buildOpenInterestMsg(20260714, 'E', 11111ULL, "CA", "CADF", 'F', 45300);
    const auto m421_init = buildOpenInterestBandMsg(20260714, "CA", "CADF", 'F', "USD",
                                                    {{20260715, 20260815, 12000}, {20260816, 20261015, 33200}});
    PositionBandGroup pbg_l{}, pbg_s{};
    pbg_l.lower_value = 5000000LL; pbg_l.upper_value = 9999999LL;
    PositionPromptEntry ppe1{}, ppe2{};
    std::memcpy(ppe1.prompt_date_label, "CASH", 5); ppe1.expiry_date = 20260717; ppe1.participant_count = 3;
    std::memcpy(ppe2.prompt_date_label, "3M", 3);   ppe2.expiry_date = 20261015; ppe2.participant_count = 2;
    pbg_l.prompts = {ppe1, ppe2};
    pbg_s.lower_value = 10000000LL; pbg_s.upper_value = 19999999LL; // 0 prompts
    const auto m422_init = buildPositionBandMsg(20260714, "CA", {pbg_l}, {pbg_s});
    const auto m423_init = buildWarrantBandMsg(20260714, "WC", "AH", kNullInt64,
                                               {{30000000LL, 39999999LL, 2}, {90000000LL, kNullInt64, 1}});
    const auto m424_init = buildTradingVolumeMsg(20260715, 20260715, 'I', 11111ULL, "CA", "CADF", 'F', 8800);
    const auto m424_upd  = buildTradingVolumeMsg(20260715, 20260715, 'I', 11111ULL, "CA", "CADF", 'F', 9500);

    // 8) 426 Warehouse Stock Movement — 2 multi-fragment packets (2 records + 1 record = 3 rows)
    WarehouseStockRecord wr1{}, wr2{}, wr3{};
    std::memcpy(wr1.product_code, "CA", 3); std::memcpy(wr1.location, "RTM", 4);
    std::memcpy(wr1.grade_code, "CATH", 5); std::memcpy(wr1.stock_status, "MOV", 4);
    wr1.stock_quantity = -1250; // Negative signed Int32!
    std::memcpy(wr2.product_code, "CA", 3); std::memcpy(wr2.stock_status, "DIN", 4);
    wr2.stock_quantity = 0; // Zero signed Int32!
    std::memcpy(wr3.product_code, "CA", 3); std::memcpy(wr3.stock_status, "CLS", 4);
    wr3.stock_quantity = kNullInt32; // Null Int32 -> ""
    const auto m426_f1 = buildWarehouseStockMovementMsg(20260715, "Detailed", 3, {wr1, wr2});
    const auto m426_f2 = buildWarehouseStockMovementMsg(20260715, "Summary",  1, {wr3});
    WarehouseStockRecord wr1_upd = wr1;
    wr1_upd.stock_quantity = -1500;
    const auto m426_f1_upd = buildWarehouseStockMovementMsg(20260715, "Detailed", 1, {wr1_upd});

    // Total unique initial rows on Day 1:
    //   352: 1
    //   PrmRefPrices: 4 (401) + 3 (402) + 1 (403) + 2 (404) + 3 (405) = 13
    //   PrmPositions: 5 (420..424)
    //   PrmWarrants:  3 (426)
    //   Total initial unique rows = 22!
    {
        MetricsRegistry metrics;
        FileMarketDataSink sink(fx.cfg, &metrics);
        BusinessEngine biz(fx.cfg, metrics, nullptr, sink.makeCallbacks());
        LME_ASSERT(sink.start());

        // Phase A: Initial Realtime arrival (msg_source = 0) -> 22 rows written
        biz.processEvent(makeSequencedMsgEvent(fx.ch_intraday, 116, MessageSource::Realtime, 1, m352_init, d1_t1));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_prices, 207, MessageSource::Realtime, 1, m401_ind, d1_t1));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_prices, 207, MessageSource::Realtime, 2, m401_prov, d1_t1));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_prices, 207, MessageSource::Realtime, 3, m401_fin98, d1_t1));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_prices, 207, MessageSource::Realtime, 4, m401_idx, d1_t1));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_prices, 207, MessageSource::Realtime, 5, m402_f1, d1_t1));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_prices, 207, MessageSource::Realtime, 6, m402_f2, d1_t1));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_prices, 207, MessageSource::Realtime, 7, m403_init, d1_t1));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_prices, 207, MessageSource::Realtime, 8, m404_f1, d1_t1));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_prices, 207, MessageSource::Realtime, 9, m404_f2, d1_t1));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_prices, 207, MessageSource::Realtime, 10, m405_init, d1_t1));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_positions, 208, MessageSource::Realtime, 1, m420_init, d1_t1));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_positions, 208, MessageSource::Realtime, 2, m421_init, d1_t1));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_positions, 208, MessageSource::Realtime, 3, m422_init, d1_t1));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_positions, 208, MessageSource::Realtime, 4, m423_init, d1_t1));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_positions, 208, MessageSource::Realtime, 5, m424_init, d1_t1));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_warrants, 209, MessageSource::Realtime, 1, m426_f1, d1_t1));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_warrants, 209, MessageSource::Realtime, 2, m426_f2, d1_t1));

        // Phase B: +45s RFS RefreshSnapshot replay (msg_source = 1, newer timestamps, 102B for 401 Final,
        //          multi-fragment 402/404/426 replay) -> ALL 22 rows MUST be deduplicated (0 oscillation)!
        biz.processEvent(makeSequencedMsgEvent(fx.ch_intraday, 616, MessageSource::RefreshSnapshot, 20, m352_rfs, d1_t2));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_prices, 707, MessageSource::RefreshSnapshot, 20, m401_ind, d1_t2));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_prices, 707, MessageSource::RefreshSnapshot, 21, m401_prov, d1_t2));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_prices, 707, MessageSource::RefreshSnapshot, 22, m401_fin102_rfs, d1_t2));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_prices, 707, MessageSource::RefreshSnapshot, 23, m401_idx, d1_t2));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_prices, 707, MessageSource::RefreshSnapshot, 24, m402_f1, d1_t2));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_prices, 707, MessageSource::RefreshSnapshot, 25, m402_f2, d1_t2));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_prices, 707, MessageSource::RefreshSnapshot, 26, m403_init, d1_t2));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_prices, 707, MessageSource::RefreshSnapshot, 27, m404_f1, d1_t2));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_prices, 707, MessageSource::RefreshSnapshot, 28, m404_f2, d1_t2));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_prices, 707, MessageSource::RefreshSnapshot, 29, m405_init, d1_t2));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_positions, 708, MessageSource::RefreshSnapshot, 20, m420_init, d1_t2));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_positions, 708, MessageSource::RefreshSnapshot, 21, m421_init, d1_t2));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_positions, 708, MessageSource::RefreshSnapshot, 22, m422_init, d1_t2));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_positions, 708, MessageSource::RefreshSnapshot, 23, m423_init, d1_t2));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_positions, 708, MessageSource::RefreshSnapshot, 24, m424_init, d1_t2));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_warrants, 709, MessageSource::RefreshSnapshot, 20, m426_f1, d1_t2));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_warrants, 709, MessageSource::RefreshSnapshot, 21, m426_f2, d1_t2));

        // Phase C: Same-day business value updates (9 changed rows across all 4 state-like files) -> ALL 9 appended!
        biz.processEvent(makeSequencedMsgEvent(fx.ch_intraday, 116, MessageSource::Realtime, 40, m352_upd, d1_t3));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_prices, 207, MessageSource::Realtime, 40, m401_fin_upd, d1_t3));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_prices, 207, MessageSource::Realtime, 41, m402_f2_upd, d1_t3));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_prices, 207, MessageSource::Realtime, 42, m403_upd, d1_t3));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_prices, 207, MessageSource::Realtime, 43, m404_f2_upd, d1_t3));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_prices, 207, MessageSource::Realtime, 44, m405_upd, d1_t3));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_positions, 208, MessageSource::Realtime, 40, m420_upd, d1_t3));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_positions, 208, MessageSource::Realtime, 41, m424_upd, d1_t3));
        biz.processEvent(makeSequencedMsgEvent(fx.ch_prm_warrants, 209, MessageSource::Realtime, 40, m426_f1_upd, d1_t3));

        sink.stop();

        LME_ASSERT(metrics.biz_unhandled_msg_type_total.load(std::memory_order_relaxed) == 0);
        LME_ASSERT(sink.droppedCount() == 0);
        LME_ASSERT(sink.enqueuedCount() == 22 + 22 + 9);
        LME_ASSERT(sink.dedupSkippedCount() == 22);
        LME_ASSERT(sink.writtenCount() == 22 + 9);
    }

    const std::filesystem::path d1 = tmp.path / "20260715";
    LME_ASSERT(std::filesystem::is_directory(d1));

    // Verify FuturesIntradayStats.csv: 1 header + 2 rows (init + updated high/low)
    {
        const auto lines = readLines(d1 / "FuturesIntradayStats.csv");
        LME_ASSERT(lines.size() == 3);
        const auto hdr = splitCsvRow(lines[0]);
        for (const auto& l : lines) assertCleanCsvLine(l);
        const auto r1 = splitCsvRow(lines[1]);
        const auto r2 = splitCsvRow(lines[2]);
        assertFixedPointColsHaveNoDecimal(hdr, r1);
        LME_ASSERT(r1[0] == "116" && r1[1] == "Core_Futures_IntradayStats");
        LME_ASSERT(r1[3] == "352" && r1[4] == "0" && r1[6] == "4101");
        LME_ASSERT(r1[7] == "9400000000" && r1[8] == "9550000000" && r1[9].empty());
        LME_ASSERT(r2[8] == "9600000000" && r2[9] == "9390000000");
    }

    // Verify PrmRefPrices.csv: 1 header + 13 initial + 5 updated = 19 lines
    {
        const auto lines = readLines(d1 / "PrmRefPrices.csv");
        LME_ASSERT(lines.size() == 19);
        const auto hdr = splitCsvRow(lines[0]);
        LME_ASSERT(hdr.size() == 40);
        for (const auto& l : lines) assertCleanCsvLine(l);
        for (size_t i = 1; i < lines.size(); ++i) {
            assertFixedPointColsHaveNoDecimal(hdr, splitCsvRow(lines[i]));
        }

        // Rows 1..3: 401 Closing Indicative -> Provisional -> Final all preserved!
        LME_ASSERT(splitCsvRow(lines[1])[9] == "Indicative"  && splitCsvRow(lines[1])[20] == "9480000000");
        LME_ASSERT(splitCsvRow(lines[2])[9] == "Provisional" && splitCsvRow(lines[2])[20] == "9485000000");
        LME_ASSERT(splitCsvRow(lines[3])[9] == "Final"       && splitCsvRow(lines[3])[20] == "9490000000");
        // Row 4: 401 Index (instrument_id empty "")
        LME_ASSERT(splitCsvRow(lines[4])[8] == "Index" && splitCsvRow(lines[4])[11].empty());
        // Rows 5..7: 402 Forward Curve (outright prompt_date_2="", negative carry "-12500000", zero carry "0")
        LME_ASSERT(splitCsvRow(lines[5])[4] == "402" && splitCsvRow(lines[5])[20] == "9500000000" && splitCsvRow(lines[5])[25].empty());
        LME_ASSERT(splitCsvRow(lines[6])[4] == "402" && splitCsvRow(lines[6])[20] == "-12500000" && splitCsvRow(lines[6])[25] == "20261015");
        LME_ASSERT(splitCsvRow(lines[7])[4] == "402" && splitCsvRow(lines[7])[20] == "0");
        // Row 8: 403 FX Rate (time_of_event col[3] empty "", conversion_rate_1e6 col[22] == "1284500")
        LME_ASSERT(splitCsvRow(lines[8])[4] == "403" && splitCsvRow(lines[8])[3].empty() && splitCsvRow(lines[8])[22] == "1284500");
        // Rows 9..10: 404 Volatility (negative delta "-250000", negative call vol "-12000", atm "0" & "1")
        LME_ASSERT(splitCsvRow(lines[9])[4] == "404" && splitCsvRow(lines[9])[28] == "-250000" &&
                   splitCsvRow(lines[9])[30] == "0" && splitCsvRow(lines[9])[31] == "-12000");
        LME_ASSERT(splitCsvRow(lines[10])[4] == "404" && splitCsvRow(lines[10])[28].empty() && splitCsvRow(lines[10])[30] == "1");
        // Rows 11..13: 405 Auction Price (Uint64 price "985500000", Null Uint64 -> "", "770250000")
        LME_ASSERT(splitCsvRow(lines[11])[4] == "405" && splitCsvRow(lines[11])[16] == "USD" && splitCsvRow(lines[11])[20] == "985500000");
        LME_ASSERT(splitCsvRow(lines[12])[4] == "405" && splitCsvRow(lines[12])[16] == "EUR" && splitCsvRow(lines[12])[20].empty());
        LME_ASSERT(splitCsvRow(lines[13])[4] == "405" && splitCsvRow(lines[13])[16] == "GBP" && splitCsvRow(lines[13])[39] == "M");
    }

    // Verify PrmDailySummaryPositions.csv: 1 header + 5 initial + 2 updated = 8 lines
    {
        const auto lines = readLines(d1 / "PrmDailySummaryPositions.csv");
        LME_ASSERT(lines.size() == 8);
        const auto hdr = splitCsvRow(lines[0]);
        LME_ASSERT(hdr.size() == 25);
        for (const auto& l : lines) assertCleanCsvLine(l);

        LME_ASSERT(splitCsvRow(lines[1])[3] == "420" && splitCsvRow(lines[1])[15] == "45200");
        LME_ASSERT(splitCsvRow(lines[2])[3] == "421" &&
                   splitCsvRow(lines[2])[18] == "20260715:20260815:12000;20260816:20261015:33200");
        LME_ASSERT(splitCsvRow(lines[3])[3] == "422" &&
                   splitCsvRow(lines[3])[20] == "5000000:9999999:2:CASH~20260717~3|3M~20261015~2" &&
                   splitCsvRow(lines[3])[22] == "10000000:19999999:0:");
        LME_ASSERT(splitCsvRow(lines[4])[3] == "423" && splitCsvRow(lines[4])[16].empty() &&
                   splitCsvRow(lines[4])[24] == "30000000:39999999:2;90000000::1");
        LME_ASSERT(splitCsvRow(lines[5])[3] == "424" && splitCsvRow(lines[5])[15] == "8800");
        LME_ASSERT(splitCsvRow(lines[6])[3] == "420" && splitCsvRow(lines[6])[15] == "45300");
        LME_ASSERT(splitCsvRow(lines[7])[3] == "424" && splitCsvRow(lines[7])[15] == "9500");
    }

    // Verify PrmDailySummaryWarrants.csv: 1 header + 3 initial + 1 updated = 5 lines
    {
        const auto lines = readLines(d1 / "PrmDailySummaryWarrants.csv");
        LME_ASSERT(lines.size() == 5);
        for (const auto& l : lines) assertCleanCsvLine(l);
        LME_ASSERT(splitCsvRow(lines[1])[10] == "MOV" && splitCsvRow(lines[1])[11] == "-1250");
        LME_ASSERT(splitCsvRow(lines[2])[10] == "DIN" && splitCsvRow(lines[2])[11] == "0");
        LME_ASSERT(splitCsvRow(lines[3])[10] == "CLS" && splitCsvRow(lines[3])[11].empty());
        LME_ASSERT(splitCsvRow(lines[4])[10] == "MOV" && splitCsvRow(lines[4])[11] == "-1500");
    }

    // Phase D & E: Intraday process restart seeding on 20260715 + cross-London-trading-day rotation to 20260716!
    {
        MetricsRegistry metrics2;
        FileMarketDataSink sink2(fx.cfg, &metrics2);
        BusinessEngine biz2(fx.cfg, metrics2, nullptr, sink2.makeCallbacks());
        LME_ASSERT(sink2.start());

        // Phase D: Replay latest updated rows on same day 20260715 via RefreshSnapshot -> 0 written, all 9 skipped!
        const uint64_t restart_ts = d1_t3 + 5000000000ULL;
        const auto m352_upd_rfs = buildTradeStatsIntradayMsg(4101, 9400000000LL, 9600000000LL, 9390000000LL, restart_ts);
        biz2.processEvent(makeSequencedMsgEvent(fx.ch_intraday, 616, MessageSource::RefreshSnapshot, 1, m352_upd_rfs, restart_ts));
        biz2.processEvent(makeSequencedMsgEvent(fx.ch_prm_prices, 707, MessageSource::RefreshSnapshot, 1, m401_fin_upd, restart_ts));
        biz2.processEvent(makeSequencedMsgEvent(fx.ch_prm_prices, 707, MessageSource::RefreshSnapshot, 2, m402_f2_upd, restart_ts));
        biz2.processEvent(makeSequencedMsgEvent(fx.ch_prm_prices, 707, MessageSource::RefreshSnapshot, 3, m403_upd, restart_ts));
        biz2.processEvent(makeSequencedMsgEvent(fx.ch_prm_prices, 707, MessageSource::RefreshSnapshot, 4, m404_f2_upd, restart_ts));
        biz2.processEvent(makeSequencedMsgEvent(fx.ch_prm_prices, 707, MessageSource::RefreshSnapshot, 5, m405_upd, restart_ts));
        biz2.processEvent(makeSequencedMsgEvent(fx.ch_prm_positions, 708, MessageSource::RefreshSnapshot, 1, m420_upd, restart_ts));
        biz2.processEvent(makeSequencedMsgEvent(fx.ch_prm_positions, 708, MessageSource::RefreshSnapshot, 2, m424_upd, restart_ts));
        biz2.processEvent(makeSequencedMsgEvent(fx.ch_prm_warrants, 709, MessageSource::RefreshSnapshot, 1, m426_f1_upd, restart_ts));

        // Phase E: Next London trading day 20260716 -> ref_dedup cleared, same keys ARE written to 20260716!
        const auto m352_d2 = buildTradeStatsIntradayMsg(4101, 9400000000LL, 9600000000LL, 9390000000LL, d2_t1);
        biz2.processEvent(makeSequencedMsgEvent(fx.ch_intraday, 616, MessageSource::RefreshSnapshot, 10, m352_d2, d2_t1));
        biz2.processEvent(makeSequencedMsgEvent(fx.ch_prm_prices, 707, MessageSource::RefreshSnapshot, 10, m403_upd, d2_t1));
        biz2.processEvent(makeSequencedMsgEvent(fx.ch_prm_positions, 708, MessageSource::RefreshSnapshot, 10, m420_upd, d2_t1));
        biz2.processEvent(makeSequencedMsgEvent(fx.ch_prm_warrants, 709, MessageSource::RefreshSnapshot, 10, m426_f1_upd, d2_t1));

        sink2.stop();

        LME_ASSERT(sink2.enqueuedCount() == 9 + 4);
        LME_ASSERT(sink2.dedupSkippedCount() == 9);
        LME_ASSERT(sink2.writtenCount() == 4);
    }

    // 20260715 line counts completely unchanged after restart replay
    LME_ASSERT(readLines(d1 / "FuturesIntradayStats.csv").size() == 3);
    LME_ASSERT(readLines(d1 / "PrmRefPrices.csv").size() == 19);
    LME_ASSERT(readLines(d1 / "PrmDailySummaryPositions.csv").size() == 8);
    LME_ASSERT(readLines(d1 / "PrmDailySummaryWarrants.csv").size() == 5);

    // 20260716 freshly created with 1 header + 1 data row per stream
    const std::filesystem::path d2 = tmp.path / "20260716";
    LME_ASSERT(readLines(d2 / "FuturesIntradayStats.csv").size() == 2);
    LME_ASSERT(readLines(d2 / "PrmRefPrices.csv").size() == 2);
    LME_ASSERT(readLines(d2 / "PrmDailySummaryPositions.csv").size() == 2);
    LME_ASSERT(readLines(d2 / "PrmDailySummaryWarrants.csv").size() == 2);
}

} // namespace

int main() {
    testSixNewCsvHeadersLazyCreationAndPerStreamSwitches();
    testEventLikeChannelsL3AndIorNoDedupCustomBuilderAndSharedMsgs();
    testStateLikeChannelsIntradayStatsAndPrmFullDedupLifecycle();
    return 0;
}
