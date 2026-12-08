#pragma once

#include "lme/business/business_engine.h"
#include "lme/common.h"
#include "lme/config.h"
#include "lme/metrics.h"
#include "lme/spsc_queue.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <vector>

namespace lme::md {

enum class PersistStream : uint8_t {
    TopOfBook                = 0,
    AggBook                  = 1,
    MarketDataTrade          = 2,
    InstrumentState          = 3,
    IndicativeOpen           = 4,
    EodStats                 = 5,
    ContractDef              = 6,
    OutrightDef              = 7,
    StrategyDef              = 8,
    PriceLimits              = 9,
    InstrumentDef            = 10,
    TradableInstrumentDef    = 11,
    FuturesL3OrderByOrder    = 12,
    FuturesIntradayStats     = 13,
    IorStatusOrdersTrade     = 14,
    PrmRefPrices             = 15,
    PrmDailySummaryPositions = 16,
    PrmDailySummaryWarrants  = 17
};

inline constexpr size_t kPersistStreamCount = 18;

// Computes the Europe/London calendar trading day (YYYYMMDD) from an LME event timestamp (ns since Unix epoch).
// Timezone implementation choice: Option (b) — self-contained statutory GMT/BST calendar calculation:
//   - BST (UTC+1, +3600s) starts on the last Sunday of March at 01:00:00 UTC and ends on the
//     last Sunday of October at 01:00:00 UTC.
//   - GMT (UTC+0) applies outside that interval.
// This avoids mutating process-wide TZ environment state and avoids runtime zoneinfo file dependencies.
// When event_time_ns is 0 or kNullUint64, falls back to fallback_wall_now_ns (if non-zero) or realtimeNowNs().
uint32_t londonTradingDateYyyymmdd(uint64_t event_time_ns, uint64_t fallback_wall_now_ns = 0) noexcept;

struct alignas(64) PersistedRecord {
    uint64_t      event_time_ns;
    PersistStream stream;
    uint8_t       reserved[5];
    uint16_t      len;
    char          line[4080];
};
static_assert(sizeof(PersistedRecord) == 4096, "PersistedRecord must be 4096 bytes");
static_assert(std::is_trivially_copyable_v<PersistedRecord>, "PersistedRecord must be trivially copyable");

// Asynchronous downstream market data CSV persistence sink (hangs off BusinessCallbacks outside Layer 3).
// Producer callbacks format fixed-point integer CSV rows into a stack buffer and push to a bounded SPSC queue
// with zero disk I/O and zero locks; a dedicated writer thread performs Europe/London trading-day directory
// rotation, batch writes, periodic flushing, and shutdown queue draining.
class FileMarketDataSink {
public:
    explicit FileMarketDataSink(const ReceiverConfig& cfg,
                                MetricsRegistry* metrics = nullptr);
    ~FileMarketDataSink();

    FileMarketDataSink(const FileMarketDataSink&) = delete;
    FileMarketDataSink& operator=(const FileMarketDataSink&) = delete;

    void bindMetrics(MetricsRegistry* metrics) noexcept {
        metrics_.store(metrics, std::memory_order_release);
    }

    BusinessCallbacks makeCallbacks();

    bool start();
    void stop();
    bool isRunning() const noexcept { return running_.load(std::memory_order_acquire); }

    // Single-producer callbacks invoked on BizEngineThread (non-blocking, zero I/O).
    void onL1Quote(LogicalChannelIndex ch_idx, const L1Quote& quote) noexcept;
    void onL2Book(LogicalChannelIndex ch_idx, const L2Book& book) noexcept;
    void onTrade(LogicalChannelIndex ch_idx, const TradeRecord& trade) noexcept;
    void onInstrumentState(LogicalChannelIndex ch_idx, const InstrumentMarketState& state) noexcept;
    void onIndicativeOpen(LogicalChannelIndex ch_idx, const IndicativeOpeningState& state) noexcept;
    void onEodStats(LogicalChannelIndex ch_idx, const EodTradeStats& stats) noexcept;
    void onContractDef(LogicalChannelIndex ch_idx, uint64_t pkt_send_time_ns, const ContractDefMsg& msg) noexcept;
    void onOutrightDef(LogicalChannelIndex ch_idx, uint64_t pkt_send_time_ns, const OutrightDefMsg& msg) noexcept;
    void onStrategyDef(LogicalChannelIndex ch_idx, uint64_t pkt_send_time_ns, const StrategyDefMsg& msg) noexcept;
    void onPriceLimits(LogicalChannelIndex ch_idx, uint64_t pkt_send_time_ns, const PriceLimitsMsg& msg) noexcept;
    void onInstrumentDef(LogicalChannelIndex ch_idx, const InstrumentDefRecord& rec) noexcept;
    void onTradableInstrumentDef(LogicalChannelIndex ch_idx, const TradableInstrumentDefRecord& rec) noexcept;
    void onOrderAdd(LogicalChannelIndex ch_idx, MessageSource src, const OrderAddAmendMsg& msg) noexcept;
    void onOrderAmend(LogicalChannelIndex ch_idx, MessageSource src, const OrderAddAmendMsg& msg) noexcept;
    void onOrderCancel(LogicalChannelIndex ch_idx, MessageSource src, const OrderCancelMsg& msg) noexcept;
    void onOrderExecuted(LogicalChannelIndex ch_idx, MessageSource src, const OrderExecutedMsg& msg) noexcept;
    void onOrderBookClear(LogicalChannelIndex ch_idx, MessageSource src, const OrderBookClearMsg& msg) noexcept;
    void onIntradayStats(LogicalChannelIndex ch_idx, MessageSource src, const TradeStatsIntradayMsg& msg) noexcept;
    void onProductState(LogicalChannelIndex ch_idx, MessageSource src, const MarketStateProductMsg& msg) noexcept;
    void onMarketDataOrder(LogicalChannelIndex ch_idx, MessageSource src, const MarketDataOrderRecord& rec) noexcept;
    void onIndicativeTradePrice(LogicalChannelIndex ch_idx, MessageSource src, const IndicativeTradePriceMsg& msg) noexcept;
    void onReferencePrice(LogicalChannelIndex ch_idx, MessageSource src, uint64_t pkt_send_time_ns, const ReferencePriceMsg& msg) noexcept;
    void onReferenceForwardCurvePrice(LogicalChannelIndex ch_idx, MessageSource src, uint64_t pkt_send_time_ns, const ReferenceForwardCurvePriceMsg& msg) noexcept;
    void onReferenceFxRate(LogicalChannelIndex ch_idx, MessageSource src, uint64_t pkt_send_time_ns, const ReferenceFxRateMsg& msg) noexcept;
    void onReferenceVolatilityPrice(LogicalChannelIndex ch_idx, MessageSource src, uint64_t pkt_send_time_ns, const ReferenceVolatilityPriceMsg& msg) noexcept;
    void onReferenceAuctionPrice(LogicalChannelIndex ch_idx, MessageSource src, uint64_t pkt_send_time_ns, const ReferenceAuctionPriceMsg& msg) noexcept;
    void onOpenInterest(LogicalChannelIndex ch_idx, MessageSource src, uint64_t pkt_send_time_ns, const OpenInterestMsg& msg) noexcept;
    void onOpenInterestBand(LogicalChannelIndex ch_idx, MessageSource src, uint64_t pkt_send_time_ns, const OpenInterestBandMsg& msg) noexcept;
    void onPositionBand(LogicalChannelIndex ch_idx, MessageSource src, uint64_t pkt_send_time_ns, const PositionBandMsg& msg) noexcept;
    void onWarrantBand(LogicalChannelIndex ch_idx, MessageSource src, uint64_t pkt_send_time_ns, const WarrantBandMsg& msg) noexcept;
    void onTradingVolume(LogicalChannelIndex ch_idx, MessageSource src, uint64_t pkt_send_time_ns, const TradingVolumeMsg& msg) noexcept;
    void onWarehouseStockMovement(LogicalChannelIndex ch_idx, MessageSource src, uint64_t pkt_send_time_ns, const WarehouseStockMovementMsg& msg) noexcept;

    uint64_t enqueuedCount() const noexcept { return enqueued_count_.load(std::memory_order_relaxed); }
    uint64_t writtenCount() const noexcept { return written_count_.load(std::memory_order_relaxed); }
    uint64_t droppedCount() const noexcept { return dropped_count_.load(std::memory_order_relaxed); }
    uint64_t dedupSkippedCount() const noexcept { return dedup_skipped_count_.load(std::memory_order_relaxed); }
    size_t queueCapacity() const noexcept { return queue_.capacity(); }

    static const char* fileNameForStream(PersistStream stream) noexcept;
    static const std::string& headerForStream(PersistStream stream);

private:
    struct ChannelLabel {
        uint16_t    ch_id = 0;
        std::string name;
    };

    struct StreamFileState {
        std::FILE*                                   fp = nullptr;
        uint32_t                                     open_yyyymmdd = 0;
        std::unique_ptr<char[]>                      io_buf;
        std::unordered_map<std::string, std::string> ref_dedup;
    };

    void enqueueRecord(const PersistedRecord& rec) noexcept;
    void putChannelPrefix(void* rb_ptr, LogicalChannelIndex ch_idx) const noexcept;
    void writerThreadLoop() noexcept;
    void writeRecordOnWriterThread(const PersistedRecord& rec) noexcept;
    std::FILE* ensureStreamFileOpen(PersistStream stream, uint32_t yyyymmdd) noexcept;
    void flushAllOpenFiles() noexcept;
    void closeAllOpenFiles() noexcept;

    PersistenceConfig                     persistence_cfg_;
    std::vector<ChannelLabel>             channel_labels_;
    std::atomic<MetricsRegistry*>         metrics_{nullptr};
    SpscQueue<PersistedRecord>            queue_;

    std::array<StreamFileState, kPersistStreamCount> files_{};

    std::atomic<bool>                     running_{false};
    std::thread                           writer_thread_;

    std::atomic<uint64_t>                 enqueued_count_{0};
    std::atomic<uint64_t>                 written_count_{0};
    std::atomic<uint64_t>                 dropped_count_{0};
    std::atomic<uint64_t>                 dedup_skipped_count_{0};
};

} // namespace lme::md
