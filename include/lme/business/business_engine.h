#pragma once

#include "lme/async_logger.h"
#include "lme/business/decode.h"
#include "lme/business/l1_book.h"
#include "lme/business/l2_book.h"
#include "lme/business/market_state_tracker.h"
#include "lme/business/ref_data_store.h"
#include "lme/business/trade_dedup.h"
#include "lme/common.h"
#include "lme/config.h"
#include "lme/metrics.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

namespace lme::md {

struct IndicativeOpeningState {
    uint64_t tradable_instrument_id = 0;
    uint64_t time_of_event = 0;
    int64_t  iop = kNullInt64;  // Mutually exclusive with iomp
    int64_t  iomp = kNullInt64; // Mutually exclusive with iop
    uint32_t volume = 0;
    bool     active = false;
};

struct EodTradeStats {
    uint64_t tradable_instrument_id = 0;
    uint64_t time_of_event = 0;
    int64_t  open_price = kNullInt64;
    int64_t  trade_high = kNullInt64;
    int64_t  trade_low = kNullInt64;
    int64_t  closing_price = kNullInt64;
};

// Extension point for future custom/non-electronic MsgType handlers (DESIGN 1.2 item 2).
class IMessageHandler {
public:
    virtual ~IMessageHandler() = default;
    virtual bool onMessage(const SequencedEvent& ev) noexcept = 0;
};

struct BusinessCallbacks {
    std::function<void(LogicalChannelIndex, const L1Quote&)>                        on_l1_quote;
    std::function<void(LogicalChannelIndex, const L2Book&)>                         on_l2_book;
    std::function<void(LogicalChannelIndex, const TradeRecord&)>                    on_trade;
    std::function<void(LogicalChannelIndex, const InstrumentMarketState&)>          on_instrument_state;
    std::function<void(LogicalChannelIndex, const IndicativeOpeningState&)>         on_indicative_open;
    std::function<void(LogicalChannelIndex, const EodTradeStats&)>                  on_eod_stats;
    std::function<void(LogicalChannelIndex, uint64_t, const ContractDefMsg&)>       on_contract_def;
    std::function<void(LogicalChannelIndex, uint64_t, const OutrightDefMsg&)>       on_outright_def;
    std::function<void(LogicalChannelIndex, uint64_t, const StrategyDefMsg&)>       on_strategy_def;
    std::function<void(LogicalChannelIndex, uint64_t, const PriceLimitsMsg&)>       on_price_limits;
    std::function<void(LogicalChannelIndex, const InstrumentDefRecord&)>            on_instrument_def;
    std::function<void(LogicalChannelIndex, const TradableInstrumentDefRecord&)>    on_tradable_instrument_def;
    // L3 Order-by-Order (113/613)
    std::function<void(LogicalChannelIndex, MessageSource, const OrderAddAmendMsg&)>  on_order_add;
    std::function<void(LogicalChannelIndex, MessageSource, const OrderAddAmendMsg&)>  on_order_amend;
    std::function<void(LogicalChannelIndex, MessageSource, const OrderCancelMsg&)>    on_order_cancel;
    std::function<void(LogicalChannelIndex, MessageSource, const OrderExecutedMsg&)>  on_order_executed;
    std::function<void(LogicalChannelIndex, MessageSource, const OrderBookClearMsg&)> on_order_book_clear;
    // Futures Intraday Stats (116/616)
    std::function<void(LogicalChannelIndex, MessageSource, const TradeStatsIntradayMsg&)> on_intraday_stats;
    // IOR Status / Orders / Indicative Trade Price (205/705)
    std::function<void(LogicalChannelIndex, MessageSource, const MarketStateProductMsg&)>   on_product_state;
    std::function<void(LogicalChannelIndex, MessageSource, const MarketDataOrderRecord&)>   on_market_data_order;
    std::function<void(LogicalChannelIndex, MessageSource, const IndicativeTradePriceMsg&)> on_indicative_trade_price;
    // PRM Reference Prices (207/707)
    std::function<void(LogicalChannelIndex, MessageSource, uint64_t, const ReferencePriceMsg&)>             on_reference_price;
    std::function<void(LogicalChannelIndex, MessageSource, uint64_t, const ReferenceForwardCurvePriceMsg&)> on_reference_forward_curve_price;
    std::function<void(LogicalChannelIndex, MessageSource, uint64_t, const ReferenceFxRateMsg&)>            on_reference_fx_rate;
    std::function<void(LogicalChannelIndex, MessageSource, uint64_t, const ReferenceVolatilityPriceMsg&)>   on_reference_volatility_price;
    std::function<void(LogicalChannelIndex, MessageSource, uint64_t, const ReferenceAuctionPriceMsg&)>      on_reference_auction_price;
    // PRM Daily Summary Positions (208/708)
    std::function<void(LogicalChannelIndex, MessageSource, uint64_t, const OpenInterestMsg&)>     on_open_interest;
    std::function<void(LogicalChannelIndex, MessageSource, uint64_t, const OpenInterestBandMsg&)> on_open_interest_band;
    std::function<void(LogicalChannelIndex, MessageSource, uint64_t, const PositionBandMsg&)>     on_position_band;
    std::function<void(LogicalChannelIndex, MessageSource, uint64_t, const WarrantBandMsg&)>      on_warrant_band;
    std::function<void(LogicalChannelIndex, MessageSource, uint64_t, const TradingVolumeMsg&)>    on_trading_volume;
    // PRM Daily Summary Warrants (209/709)
    std::function<void(LogicalChannelIndex, MessageSource, uint64_t, const WarehouseStockMovementMsg&)> on_warehouse_stock_movement;
    // Invoked when L2 invariant self-check fails so Layer 2 initiates single-channel RFS rebuild.
    std::function<void(LogicalChannelIndex)>                                        request_channel_resync;
};

// Layer 3 Market Data Business Engine (DESIGN 2.1, 2.2, 7.1–7.3).
// Consumes ONLY SequencedEvent; strictly zero knowledge of IPs, UDP ports, feed lines,
// or packet sequence numbers. Single-threaded ownership on BizEngineThread (zero locks).
class BusinessEngine final : public ISequencedEventSink {
public:
    BusinessEngine(const ReceiverConfig& cfg,
                   MetricsRegistry& metrics,
                   AsyncLogger* logger = nullptr,
                   BusinessCallbacks callbacks = {});
    ~BusinessEngine() override = default;

    BusinessEngine(const BusinessEngine&) = delete;
    BusinessEngine& operator=(const BusinessEngine&) = delete;

    bool tryPushSequencedEvent(const SequencedEvent& ev) noexcept override;
    void processEvent(const SequencedEvent& ev) noexcept;

    // Plugin registration for L3FullBookBuilder (323-326) or additional MsgType handlers.
    void registerCustomBookBuilder(LogicalChannelIndex ch_idx, std::unique_ptr<IOrderBookBuilder> builder);
    void registerMessageHandler(uint16_t msg_type, IMessageHandler* handler);

    void setCallbacks(BusinessCallbacks cb) { callbacks_ = std::move(cb); }

    const RefDataStore& refData() const noexcept { return ref_store_; }
    const MarketStateTracker& marketState() const noexcept { return state_tracker_; }
    const TradeDeduplicator& tradeDedup() const noexcept { return trade_dedup_; }

    const L1TopBookBuilder* l1BuilderForChannel(LogicalChannelIndex ch_idx) const noexcept;
    const L2AggBookBuilder* l2BuilderForChannel(LogicalChannelIndex ch_idx) const noexcept;
    const L1Quote* findL1Quote(uint64_t tradable_instrument_id) const noexcept;
    const L2Book* findL2Book(uint64_t tradable_instrument_id) const noexcept;
    const IndicativeOpeningState* findIndicativeOpen(uint64_t tradable_instrument_id) const noexcept;
    const EodTradeStats* findEodStats(uint64_t tradable_instrument_id) const noexcept;

    uint64_t fullMarketResetsCount() const noexcept { return full_market_resets_; }
    uint64_t singleChannelResetsCount() const noexcept { return single_channel_resets_; }

private:
    void handleLifecycleEvent(const SequencedEvent& ev) noexcept;
    void handleBusinessMessage(const SequencedEvent& ev) noexcept;
    void executeFullMarketClear() noexcept;
    void executeSingleChannelClear(LogicalChannelIndex ch_idx) noexcept;
    void clearInstrumentBooksForHalt(LogicalChannelIndex ch_idx,
                                     uint64_t tradable_instrument_id,
                                     uint64_t time_of_event) noexcept;

    const ReceiverConfig& cfg_;
    MetricsRegistry&      metrics_;
    AsyncLogger*          logger_;
    BusinessCallbacks     callbacks_;

    RefDataStore       ref_store_;
    MarketStateTracker state_tracker_;
    TradeDeduplicator  trade_dedup_;

    std::vector<std::unique_ptr<L1TopBookBuilder>>  l1_builders_;
    std::vector<std::unique_ptr<L2AggBookBuilder>>  l2_builders_;
    std::vector<std::unique_ptr<IOrderBookBuilder>> custom_book_builders_;
    std::unordered_map<uint16_t, IMessageHandler*>  custom_msg_handlers_;

    std::unordered_map<uint64_t, IndicativeOpeningState>                         iop_states_;
    std::unordered_map<uint64_t, EodTradeStats>                                  eod_stats_;
    std::unordered_map<uint64_t, LogicalChannelIndex>                            iop_channel_;
    std::unordered_map<uint32_t, FragmentReassembler<MarketDataOrderLeg>>        ior_order_frag_by_channel_;

    uint64_t full_market_resets_ = 0;
    uint64_t single_channel_resets_ = 0;
};

} // namespace lme::md
