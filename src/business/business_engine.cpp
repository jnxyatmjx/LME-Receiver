#include "lme/business/business_engine.h"

#include <cstring>

namespace lme::md {

BusinessEngine::BusinessEngine(const ReceiverConfig& cfg,
                               MetricsRegistry& metrics,
                               AsyncLogger* logger,
                               BusinessCallbacks callbacks)
    : cfg_(cfg),
      metrics_(metrics),
      logger_(logger),
      callbacks_(std::move(callbacks)) {
    const size_t n = cfg_.logical_channels.size();
    l1_builders_.resize(n);
    l2_builders_.resize(n);
    custom_book_builders_.resize(n);

    for (size_t i = 0; i < n; ++i) {
        const auto& ch = cfg_.logical_channels[i];
        if (ch.book_level == BookLevel::L1) {
            l1_builders_[i] = std::make_unique<L1TopBookBuilder>();
        } else if (ch.book_level == BookLevel::L2) {
            l2_builders_[i] = std::make_unique<L2AggBookBuilder>();
        }
        // BookLevel::L3 reserved via registerCustomBookBuilder() (DESIGN 2.3.4 & 7.3.3 item 4)
    }
}

bool BusinessEngine::tryPushSequencedEvent(const SequencedEvent& ev) noexcept {
    processEvent(ev);
    return true;
}

void BusinessEngine::registerCustomBookBuilder(LogicalChannelIndex ch_idx,
                                               std::unique_ptr<IOrderBookBuilder> builder) {
    if (ch_idx < custom_book_builders_.size()) {
        custom_book_builders_[ch_idx] = std::move(builder);
    }
}

void BusinessEngine::registerMessageHandler(uint16_t msg_type, IMessageHandler* handler) {
    if (handler) {
        custom_msg_handlers_[msg_type] = handler;
    } else {
        custom_msg_handlers_.erase(msg_type);
    }
}

const L1TopBookBuilder* BusinessEngine::l1BuilderForChannel(LogicalChannelIndex ch_idx) const noexcept {
    return (ch_idx < l1_builders_.size()) ? l1_builders_[ch_idx].get() : nullptr;
}

const L2AggBookBuilder* BusinessEngine::l2BuilderForChannel(LogicalChannelIndex ch_idx) const noexcept {
    return (ch_idx < l2_builders_.size()) ? l2_builders_[ch_idx].get() : nullptr;
}

const L1Quote* BusinessEngine::findL1Quote(uint64_t tradable_instrument_id) const noexcept {
    for (const auto& b : l1_builders_) {
        if (b) {
            if (const L1Quote* q = b->findQuote(tradable_instrument_id)) {
                return q;
            }
        }
    }
    return nullptr;
}

const L2Book* BusinessEngine::findL2Book(uint64_t tradable_instrument_id) const noexcept {
    for (const auto& b : l2_builders_) {
        if (b) {
            if (const L2Book* bk = b->findBook(tradable_instrument_id)) {
                return bk;
            }
        }
    }
    return nullptr;
}

const IndicativeOpeningState* BusinessEngine::findIndicativeOpen(uint64_t tradable_instrument_id) const noexcept {
    auto it = iop_states_.find(tradable_instrument_id);
    return (it != iop_states_.end()) ? &it->second : nullptr;
}

const EodTradeStats* BusinessEngine::findEodStats(uint64_t tradable_instrument_id) const noexcept {
    auto it = eod_stats_.find(tradable_instrument_id);
    return (it != eod_stats_.end()) ? &it->second : nullptr;
}

void BusinessEngine::executeFullMarketClear() noexcept {
    ++full_market_resets_;
    ref_store_.clearAll();
    state_tracker_.resetAll();
    trade_dedup_.clear();
    iop_states_.clear();
    iop_channel_.clear();
    eod_stats_.clear();
    ior_order_frag_by_channel_.clear();

    for (auto& b : l1_builders_) {
        if (b) b->onChannelReset();
    }
    for (auto& b : l2_builders_) {
        if (b) b->onChannelReset();
    }
    for (auto& b : custom_book_builders_) {
        if (b) b->onChannelReset();
    }
    metrics_.biz_instruments_registered.store(0, std::memory_order_relaxed);
}

void BusinessEngine::executeSingleChannelClear(LogicalChannelIndex ch_idx) noexcept {
    ++single_channel_resets_;
    if (ch_idx >= cfg_.logical_channels.size()) {
        return;
    }

    const auto& ch_cfg = cfg_.logical_channels[ch_idx];
    if (ch_cfg.category == ChannelCategory::RefData) {
        ref_store_.clearChannel(ch_idx);
        metrics_.biz_instruments_registered.store(ref_store_.definedInstrumentCount(), std::memory_order_relaxed);
    }

    // Clear ONLY ch_idx's market state / 312 overrides and ch_idx's order books (DESIGN 2.3.3 & 7.2 item 2).
    state_tracker_.resetChannel(ch_idx);
    if (l1_builders_[ch_idx]) l1_builders_[ch_idx]->onChannelReset();
    if (l2_builders_[ch_idx]) l2_builders_[ch_idx]->onChannelReset();
    if (custom_book_builders_[ch_idx]) custom_book_builders_[ch_idx]->onChannelReset();

    auto it_ior = ior_order_frag_by_channel_.find(static_cast<uint32_t>(ch_idx));
    if (it_ior != ior_order_frag_by_channel_.end()) {
        it_ior->second.reset();
    }

    for (auto it = iop_channel_.begin(); it != iop_channel_.end();) {
        if (it->second == ch_idx) {
            iop_states_.erase(it->first);
            it = iop_channel_.erase(it);
        } else {
            ++it;
        }
    }
}

void BusinessEngine::clearInstrumentBooksForHalt(LogicalChannelIndex ch_idx,
                                                 uint64_t tradable_instrument_id,
                                                 uint64_t time_of_event) noexcept {
    if (ch_idx < l1_builders_.size() && l1_builders_[ch_idx]) {
        l1_builders_[ch_idx]->onOrderBookClear(tradable_instrument_id, time_of_event);
    }
    if (ch_idx < l2_builders_.size() && l2_builders_[ch_idx]) {
        l2_builders_[ch_idx]->onOrderBookClear(tradable_instrument_id, time_of_event);
    }
    if (ch_idx < custom_book_builders_.size() && custom_book_builders_[ch_idx]) {
        custom_book_builders_[ch_idx]->onOrderBookClear(tradable_instrument_id, time_of_event);
    }
}

void BusinessEngine::handleLifecycleEvent(const SequencedEvent& ev) noexcept {
    const LogicalChannelIndex ch = ev.logical_channel_idx;

    switch (ev.lifecycle_action) {
        case LifecycleAction::None:
            break;

        case LifecycleAction::MarkChannelStale:
            if (ch < l1_builders_.size() && l1_builders_[ch]) l1_builders_[ch]->onChannelStale();
            if (ch < l2_builders_.size() && l2_builders_[ch]) l2_builders_[ch]->onChannelStale();
            if (ch < custom_book_builders_.size() && custom_book_builders_[ch]) {
                custom_book_builders_[ch]->onChannelStale();
            }
            break;

        case LifecycleAction::ResetChannelState:
            // DESIGN 2.3.3 distinction:
            // (i) Realtime Sequence Reset (100) (msg_source == Realtime && msg_type == 100) -> FULL-MARKET reset!
            // (ii) Ordinary single-channel RFS commit (msg_source == RefreshSnapshot) -> single-channel reset!
            if (ev.msg_source == MessageSource::Realtime && ev.msg_type == kMsgTypeSequenceReset) {
                executeFullMarketClear();
            } else {
                executeSingleChannelClear(ch);
            }
            break;

        case LifecycleAction::ResetAllMarketData:
            executeFullMarketClear();
            break;

        case LifecycleAction::SnapshotBegin:
        case LifecycleAction::SnapshotCommit:
            break;

        case LifecycleAction::ChannelRecovered:
            if (ch < l1_builders_.size() && l1_builders_[ch]) l1_builders_[ch]->onChannelRecovered();
            if (ch < l2_builders_.size() && l2_builders_[ch]) l2_builders_[ch]->onChannelRecovered();
            break;
    }
}

void BusinessEngine::handleBusinessMessage(const SequencedEvent& ev) noexcept {
    const LogicalChannelIndex ch = ev.logical_channel_idx;
    if (ch < kMaxLogicalChannels) {
        metrics_.channels[ch].biz_msgs_processed.fetch_add(1, std::memory_order_relaxed);
    }
    const bool is_l3 = (ch < cfg_.logical_channels.size() &&
                        cfg_.logical_channels[ch].book_level == BookLevel::L3);

    switch (ev.msg_type) {
        case kMsgTypeContractDef: {
            ContractDefMsg m{};
            if (decodeContractDef(ev.msg_bytes, ev.msg_size, m)) {
                ref_store_.onContractDef(ch, m);
                if (callbacks_.on_contract_def) {
                    callbacks_.on_contract_def(ch, ev.pkt_send_time_ns, m);
                }
            }
            return;
        }

        case kMsgTypeOutrightDef: {
            OutrightDefMsg m{};
            if (decodeOutrightDef(ev.msg_bytes, ev.msg_size, m)) {
                ref_store_.onOutrightDef(ch, m);
                state_tracker_.onInstrumentRegistered(m.tradable_instrument_id, m.contract_code);
                metrics_.biz_instruments_registered.store(ref_store_.definedInstrumentCount(),
                                                          std::memory_order_relaxed);
                if (callbacks_.on_outright_def) {
                    callbacks_.on_outright_def(ch, ev.pkt_send_time_ns, m);
                }
            }
            return;
        }

        case kMsgTypeStrategyDef: {
            StrategyDefMsg m{};
            if (decodeStrategyDef(ev.msg_bytes, ev.msg_size, m)) {
                ref_store_.onStrategyDef(ch, m);
                state_tracker_.onInstrumentRegistered(m.tradable_instrument_id, m.contract_code);
                metrics_.biz_instruments_registered.store(ref_store_.definedInstrumentCount(),
                                                          std::memory_order_relaxed);
                if (callbacks_.on_strategy_def) {
                    callbacks_.on_strategy_def(ch, ev.pkt_send_time_ns, m);
                }
            }
            return;
        }

        case kMsgTypePriceLimits: {
            PriceLimitsMsg m{};
            if (decodePriceLimits(ev.msg_bytes, ev.msg_size, m)) {
                ref_store_.onPriceLimits(ch, m);
                if (callbacks_.on_price_limits) {
                    callbacks_.on_price_limits(ch, ev.pkt_send_time_ns, m);
                }
            }
            return;
        }

        case kMsgTypeInstrumentDef: {
            InstrumentDefMsg m{};
            if (decodeInstrumentDef(ev.msg_bytes, ev.msg_size, m)) {
                const InstrumentDefRecord& rec = ref_store_.onInstrumentDef(ch, ev.pkt_send_time_ns, m);
                if (callbacks_.on_instrument_def) {
                    callbacks_.on_instrument_def(ch, rec);
                }
            }
            return;
        }

        case kMsgTypeTradableInstrumentDef: {
            TradableInstrumentDefMsg m{};
            if (decodeTradableInstrumentDef(ev.msg_bytes, ev.msg_size, m)) {
                const TradableInstrumentDefRecord* rec =
                    ref_store_.onTradableInstrumentDef(ch, ev.pkt_send_time_ns, m);
                if (rec && callbacks_.on_tradable_instrument_def) {
                    callbacks_.on_tradable_instrument_def(ch, *rec);
                }
            }
            return;
        }

        case kMsgTypeOrderStatsIntraday:
            // Explicitly ignored per IOR_RefData specification (neither decoded nor persisted).
            return;

        case kMsgTypeMarketStateProduct: {
            MarketStateProductMsg m{};
            if (decodeMarketStateProduct(ev.msg_bytes, ev.msg_size, m)) {
                if (callbacks_.on_product_state) {
                    callbacks_.on_product_state(ch, ev.msg_source, m);
                }
            }
            return;
        }

        case kMsgTypeMarketStateContract: {
            MarketStateContractMsg m{};
            if (decodeMarketStateContract(ev.msg_bytes, ev.msg_size, m)) {
                if (!is_l3) {
                    state_tracker_.onContractState(ch, m, ref_store_);
                } else {
                    const auto* existing_cs = state_tracker_.findContractState(m.contract_code);
                    if (!existing_cs || existing_cs->source_channel_idx == ch) {
                        state_tracker_.onContractState(ch, m, ref_store_);
                    }
                }
                // Technical Halt ('6' or 'H') clears books for non-312-overridden instruments;
                // Pause ('P') NEVER clears order books (Interface Spec 4.2 & 4.3.7).
                // Note: 311 stays memory-only and is NOT persisted to CSV.
                if (MarketStateTracker::isTechnicalHalt(m.trading_state, m.trading_state_condition)) {
                    for (uint64_t inst_id : ref_store_.getInstrumentsForContract(m.contract_code)) {
                        const auto* is = state_tracker_.findInstrumentState(inst_id);
                        if (!is || !is->has_instrument_override_312) {
                            clearInstrumentBooksForHalt(ch, inst_id, m.time_of_event);
                        }
                    }
                }
            }
            return;
        }

        case kMsgTypeMarketStateInstrument: {
            MarketStateInstrumentMsg m{};
            if (decodeMarketStateInstrument(ev.msg_bytes, ev.msg_size, m)) {
                if (MarketStateTracker::isTechnicalHalt(m.trading_state, m.trading_state_condition)) {
                    clearInstrumentBooksForHalt(ch, m.tradable_instrument_id, m.time_of_event);
                }
                if (!is_l3) {
                    state_tracker_.onInstrumentState(ch, m, ref_store_);
                    if (callbacks_.on_instrument_state) {
                        if (const auto* is = state_tracker_.findInstrumentState(m.tradable_instrument_id)) {
                            callbacks_.on_instrument_state(ch, *is);
                        }
                    }
                } else {
                    // Prevent L3 (113/613) from overwriting L1/L2 source_channel_idx ownership in state_tracker_,
                    // so a single-channel RFS reset on L3 never wipes L1/L2's active 312 override flags.
                    const auto* existing_is = state_tracker_.findInstrumentState(m.tradable_instrument_id);
                    if (!existing_is || existing_is->source_channel_idx == ch) {
                        state_tracker_.onInstrumentState(ch, m, ref_store_);
                        if (callbacks_.on_instrument_state) {
                            if (const auto* is = state_tracker_.findInstrumentState(m.tradable_instrument_id)) {
                                callbacks_.on_instrument_state(ch, *is);
                            }
                        }
                    } else if (callbacks_.on_instrument_state) {
                        InstrumentMarketState local_is{};
                        local_is.tradable_instrument_id = m.tradable_instrument_id;
                        if (!existing_is->contract_code.empty()) {
                            local_is.contract_code = existing_is->contract_code;
                        } else if (const InstrumentMeta* meta = ref_store_.findInstrument(m.tradable_instrument_id)) {
                            local_is.contract_code = meta->contract_code;
                        }
                        local_is.source_channel_idx = ch;
                        local_is.trading_state = m.trading_state;
                        local_is.trading_state_condition = m.trading_state_condition;
                        local_is.timetable_control_type = m.timetable_control_type;
                        local_is.time_of_event = m.time_of_event;
                        local_is.start_time = m.start_time;
                        local_is.end_time = m.end_time;
                        local_is.has_instrument_override_312 = true;
                        callbacks_.on_instrument_state(ch, local_is);
                    }
                }
            }
            return;
        }

        case kMsgTypeIndicativeOpeningPrice: {
            IndicativeOpeningPriceMsg m{};
            if (!decodeIndicativeOpeningPrice(ev.msg_bytes, ev.msg_size, m)) {
                return;
            }
            const bool iop_null  = isNullPrice(m.indicative_opening_price);
            const bool iomp_null = isNullPrice(m.indicative_opening_mid_price);
            IndicativeOpeningState local_st{};
            local_st.tradable_instrument_id = m.tradable_instrument_id;
            local_st.time_of_event = m.time_of_event;

            // Interface Spec 4.3.9: when Pre-Open transitions to Open, both IOP and IOMP are Null
            // and IndicativeOpeningVolume is 0 -> clear indicative prices!
            if (iop_null && iomp_null && m.indicative_opening_volume == 0u) {
                local_st.iop = kNullInt64;
                local_st.iomp = kNullInt64;
                local_st.volume = 0;
                local_st.active = false;
            } else {
                // Enforce mutual exclusion between IOP and IOMP (Interface Spec 4.3.9)
                if (!iop_null) {
                    local_st.iop = m.indicative_opening_price;
                    local_st.iomp = kNullInt64;
                } else {
                    local_st.iop = kNullInt64;
                    local_st.iomp = m.indicative_opening_mid_price;
                }
                local_st.volume = m.indicative_opening_volume;
                local_st.active = (!iop_null || !iomp_null);
            }

            if (!is_l3) {
                iop_states_[m.tradable_instrument_id] = local_st;
                iop_channel_[m.tradable_instrument_id] = ch;
            } else {
                auto it_ch = iop_channel_.find(m.tradable_instrument_id);
                if (it_ch == iop_channel_.end() || it_ch->second == ch) {
                    iop_states_[m.tradable_instrument_id] = local_st;
                    iop_channel_[m.tradable_instrument_id] = ch;
                }
            }
            if (callbacks_.on_indicative_open) {
                callbacks_.on_indicative_open(ch, local_st);
            }
            return;
        }

        case kMsgTypeTopOfBook: {
            if (ch < l1_builders_.size() && l1_builders_[ch]) {
                TopOfBookMsg m{};
                if (decodeTopOfBook(ev.msg_bytes, ev.msg_size, m)) {
                    (void)l1_builders_[ch]->applyTopOfBook(m);
                    if (callbacks_.on_l1_quote) {
                        if (const L1Quote* q = l1_builders_[ch]->findQuote(m.tradable_instrument_id)) {
                            callbacks_.on_l1_quote(ch, *q);
                        }
                    }
                }
            }
            return;
        }

        case kMsgTypeAggregateOrderBook: {
            if (ch < l2_builders_.size() && l2_builders_[ch]) {
                AggregateOrderBookMsg m{};
                const bool decoded_ok = decodeAggregateOrderBook(ev.msg_bytes, ev.msg_size, m);
                const bool applied_ok = decoded_ok && l2_builders_[ch]->applyAggregateOrderBook(m, ev.msg_source);
                if (!applied_ok) {
                    if (ch < kMaxLogicalChannels) {
                        metrics_.channels[ch].l2_invariant_violations.fetch_add(1, std::memory_order_relaxed);
                    }
                    if (logger_) {
                        logger_->log(AsyncLogger::Producer::Business, LogSeverity::Error,
                                     "L2 order book invariant violation on channel_idx=%u inst_id=%llu; "
                                     "marked Stale and requesting single-channel RFS rebuild",
                                     static_cast<unsigned>(ch),
                                     static_cast<unsigned long long>(m.tradable_instrument_id));
                    }
                    if (callbacks_.request_channel_resync) {
                        callbacks_.request_channel_resync(ch);
                    }
                    return;
                }
                if (callbacks_.on_l2_book) {
                    if (const L2Book* bk = l2_builders_[ch]->findBook(m.tradable_instrument_id)) {
                        callbacks_.on_l2_book(ch, *bk);
                    }
                }
            }
            return;
        }

        case kMsgTypeOrderBookClear: {
            OrderBookClearMsg m{};
            if (decodeOrderBookClear(ev.msg_bytes, ev.msg_size, m)) {
                if (ch < l1_builders_.size() && l1_builders_[ch]) {
                    l1_builders_[ch]->onOrderBookClear(m.tradable_instrument_id, m.time_of_event);
                }
                if (ch < l2_builders_.size() && l2_builders_[ch]) {
                    l2_builders_[ch]->onOrderBookClear(m.tradable_instrument_id, m.time_of_event);
                }
                if (ch < custom_book_builders_.size() && custom_book_builders_[ch]) {
                    custom_book_builders_[ch]->onOrderBookClear(m.tradable_instrument_id, m.time_of_event);
                }
                if (is_l3 && callbacks_.on_order_book_clear) {
                    callbacks_.on_order_book_clear(ch, ev.msg_source, m);
                }
            }
            return;
        }

        case kMsgTypeMarketDataOrder: {
            MarketDataOrderMsg m{};
            if (!decodeMarketDataOrder(ev.msg_bytes, ev.msg_size, m)) {
                return;
            }
            std::vector<MarketDataOrderLeg> assembled_legs;
            const uint32_t ch_key = static_cast<uint32_t>(ch);
            if (m.record_count > 0 || m.remaining_records > 0) {
                auto& assembler = ior_order_frag_by_channel_[ch_key];
                const auto st = assembler.pushFragment(m.remaining_records, m.record_count, m.legs.data());
                if (st != FragmentReassembler<MarketDataOrderLeg>::Status::Complete) {
                    return;
                }
                assembled_legs = assembler.completedRecords();
            } else {
                auto it_f = ior_order_frag_by_channel_.find(ch_key);
                if (it_f != ior_order_frag_by_channel_.end() && it_f->second.isActive()) {
                    it_f->second.reset();
                }
            }
            if (callbacks_.on_market_data_order) {
                MarketDataOrderRecord rec{};
                rec.time_of_event          = m.time_of_event;
                rec.tradable_instrument_id = m.tradable_instrument_id;
                std::memcpy(rec.trading_venue, m.trading_venue, sizeof(rec.trading_venue));
                std::memcpy(rec.ring_session, m.ring_session, sizeof(rec.ring_session));
                std::memcpy(rec.cancellation_reason, m.cancellation_reason, sizeof(rec.cancellation_reason));
                std::memcpy(rec.product_code, m.product_code, sizeof(rec.product_code));
                rec.buy_sell           = m.buy_sell;
                rec.price              = m.price;
                rec.volume             = m.volume;
                rec.strategy_leg_count = m.strategy_leg_count;
                rec.legs               = std::move(assembled_legs);
                callbacks_.on_market_data_order(ch, ev.msg_source, rec);
            }
            return;
        }

        case kMsgTypeQuoteRequest: {
            QuoteRequestMsg m{};
            (void)decodeQuoteRequest(ev.msg_bytes, ev.msg_size, m);
            return;
        }

        case kMsgTypeIndicativeTradePrice: {
            IndicativeTradePriceMsg m{};
            if (decodeIndicativeTradePrice(ev.msg_bytes, ev.msg_size, m)) {
                if (callbacks_.on_indicative_trade_price) {
                    callbacks_.on_indicative_trade_price(ch, ev.msg_source, m);
                }
            }
            return;
        }

        case kMsgTypeMarketDataTrade: {
            MarketDataTradeMsg m{};
            if (!decodeMarketDataTrade(ev.msg_bytes, ev.msg_size, m)) {
                return;
            }
            TradeRecord rec{};
            const auto st = trade_dedup_.processTradeMessage(ch, m, rec);
            if (st == TradeDeduplicator::ProcessStatus::DroppedDuplicate) {
                metrics_.biz_trade_dedup_dropped_total.fetch_add(1, std::memory_order_relaxed);
            } else if (st == TradeDeduplicator::ProcessStatus::AcceptedUnique && callbacks_.on_trade) {
                callbacks_.on_trade(ch, rec);
            }
            return;
        }

        case kMsgTypeTradeStatsEod: {
            // Interface Spec 4.4.1 & DESIGN 7.3.3 item 3: 351 may arrive BEFORE the 312 message
            // confirming Post-Trade / Close; record directly without filtering on market state!
            TradeStatsEodMsg m{};
            if (decodeTradeStatsEod(ev.msg_bytes, ev.msg_size, m)) {
                EodTradeStats& st = eod_stats_[m.tradable_instrument_id];
                st.tradable_instrument_id = m.tradable_instrument_id;
                st.time_of_event = m.time_of_event;
                st.open_price = m.open_price;
                st.trade_high = m.trade_high;
                st.trade_low = m.trade_low;
                st.closing_price = m.closing_price;
                if (callbacks_.on_eod_stats) {
                    callbacks_.on_eod_stats(ch, st);
                }
            }
            return;
        }

        case kMsgTypeTradeStatsIntraday: {
            TradeStatsIntradayMsg m{};
            if (decodeTradeStatsIntraday(ev.msg_bytes, ev.msg_size, m)) {
                if (callbacks_.on_intraday_stats) {
                    callbacks_.on_intraday_stats(ch, ev.msg_source, m);
                }
            }
            return;
        }

        case kMsgTypeOrderAdd: {
            OrderAddAmendMsg m{};
            if (decodeOrderAdd(ev.msg_bytes, ev.msg_size, m)) {
                if (ch < custom_book_builders_.size() && custom_book_builders_[ch]) {
                    (void)custom_book_builders_[ch]->onBookMessage(ev.msg_type, ev.msg_source,
                                                                   ev.msg_bytes, ev.msg_size);
                }
                if (callbacks_.on_order_add) {
                    callbacks_.on_order_add(ch, ev.msg_source, m);
                }
            }
            return;
        }

        case kMsgTypeOrderAmend: {
            OrderAddAmendMsg m{};
            if (decodeOrderAmend(ev.msg_bytes, ev.msg_size, m)) {
                if (ch < custom_book_builders_.size() && custom_book_builders_[ch]) {
                    (void)custom_book_builders_[ch]->onBookMessage(ev.msg_type, ev.msg_source,
                                                                   ev.msg_bytes, ev.msg_size);
                }
                if (callbacks_.on_order_amend) {
                    callbacks_.on_order_amend(ch, ev.msg_source, m);
                }
            }
            return;
        }

        case kMsgTypeOrderCancel: {
            OrderCancelMsg m{};
            if (decodeOrderCancel(ev.msg_bytes, ev.msg_size, m)) {
                if (ch < custom_book_builders_.size() && custom_book_builders_[ch]) {
                    (void)custom_book_builders_[ch]->onBookMessage(ev.msg_type, ev.msg_source,
                                                                   ev.msg_bytes, ev.msg_size);
                }
                if (callbacks_.on_order_cancel) {
                    callbacks_.on_order_cancel(ch, ev.msg_source, m);
                }
            }
            return;
        }

        case kMsgTypeOrderExecuted: {
            OrderExecutedMsg m{};
            if (decodeOrderExecuted(ev.msg_bytes, ev.msg_size, m)) {
                if (ch < custom_book_builders_.size() && custom_book_builders_[ch]) {
                    (void)custom_book_builders_[ch]->onBookMessage(ev.msg_type, ev.msg_source,
                                                                   ev.msg_bytes, ev.msg_size);
                }
                if (callbacks_.on_order_executed) {
                    callbacks_.on_order_executed(ch, ev.msg_source, m);
                }
            }
            return;
        }

        case kMsgTypeReferencePrice: {
            ReferencePriceMsg m{};
            if (decodeReferencePrice(ev.msg_bytes, ev.msg_size, m)) {
                if (callbacks_.on_reference_price) {
                    callbacks_.on_reference_price(ch, ev.msg_source, ev.pkt_send_time_ns, m);
                }
            }
            return;
        }

        case kMsgTypeReferenceForwardCurvePrice: {
            ReferenceForwardCurvePriceMsg m{};
            if (decodeReferenceForwardCurvePrice(ev.msg_bytes, ev.msg_size, m)) {
                if (callbacks_.on_reference_forward_curve_price) {
                    callbacks_.on_reference_forward_curve_price(ch, ev.msg_source, ev.pkt_send_time_ns, m);
                }
            }
            return;
        }

        case kMsgTypeReferenceFxRate: {
            ReferenceFxRateMsg m{};
            if (decodeReferenceFxRate(ev.msg_bytes, ev.msg_size, m)) {
                if (callbacks_.on_reference_fx_rate) {
                    callbacks_.on_reference_fx_rate(ch, ev.msg_source, ev.pkt_send_time_ns, m);
                }
            }
            return;
        }

        case kMsgTypeReferenceVolatilityPrice: {
            ReferenceVolatilityPriceMsg m{};
            if (decodeReferenceVolatilityPrice(ev.msg_bytes, ev.msg_size, m)) {
                if (callbacks_.on_reference_volatility_price) {
                    callbacks_.on_reference_volatility_price(ch, ev.msg_source, ev.pkt_send_time_ns, m);
                }
            }
            return;
        }

        case kMsgTypeReferenceAuctionPrice: {
            ReferenceAuctionPriceMsg m{};
            if (decodeReferenceAuctionPrice(ev.msg_bytes, ev.msg_size, m)) {
                if (callbacks_.on_reference_auction_price) {
                    callbacks_.on_reference_auction_price(ch, ev.msg_source, ev.pkt_send_time_ns, m);
                }
            }
            return;
        }

        case kMsgTypeOpenInterest: {
            OpenInterestMsg m{};
            if (decodeOpenInterest(ev.msg_bytes, ev.msg_size, m)) {
                if (callbacks_.on_open_interest) {
                    callbacks_.on_open_interest(ch, ev.msg_source, ev.pkt_send_time_ns, m);
                }
            }
            return;
        }

        case kMsgTypeOpenInterestBand: {
            OpenInterestBandMsg m{};
            if (decodeOpenInterestBand(ev.msg_bytes, ev.msg_size, m)) {
                if (callbacks_.on_open_interest_band) {
                    callbacks_.on_open_interest_band(ch, ev.msg_source, ev.pkt_send_time_ns, m);
                }
            }
            return;
        }

        case kMsgTypePositionBand: {
            PositionBandMsg m{};
            if (decodePositionBand(ev.msg_bytes, ev.msg_size, m)) {
                if (callbacks_.on_position_band) {
                    callbacks_.on_position_band(ch, ev.msg_source, ev.pkt_send_time_ns, m);
                }
            }
            return;
        }

        case kMsgTypeWarrantBand: {
            WarrantBandMsg m{};
            if (decodeWarrantBand(ev.msg_bytes, ev.msg_size, m)) {
                if (callbacks_.on_warrant_band) {
                    callbacks_.on_warrant_band(ch, ev.msg_source, ev.pkt_send_time_ns, m);
                }
            }
            return;
        }

        case kMsgTypeTradingVolume: {
            TradingVolumeMsg m{};
            if (decodeTradingVolume(ev.msg_bytes, ev.msg_size, m)) {
                if (callbacks_.on_trading_volume) {
                    callbacks_.on_trading_volume(ch, ev.msg_source, ev.pkt_send_time_ns, m);
                }
            }
            return;
        }

        case kMsgTypeWarehouseStockMovement: {
            WarehouseStockMovementMsg m{};
            if (decodeWarehouseStockMovement(ev.msg_bytes, ev.msg_size, m)) {
                if (callbacks_.on_warehouse_stock_movement) {
                    callbacks_.on_warehouse_stock_movement(ch, ev.msg_source, ev.pkt_send_time_ns, m);
                }
            }
            return;
        }

        default:
            break;
    }

    auto it_custom = custom_msg_handlers_.find(ev.msg_type);
    if (it_custom != custom_msg_handlers_.end() && it_custom->second) {
        if (it_custom->second->onMessage(ev)) {
            return;
        }
    }

    // Safely skip unregistered MsgType using XdpMsgHeader.msg_size boundary (DESIGN 3.4 item 3).
    metrics_.biz_unhandled_msg_type_total.fetch_add(1, std::memory_order_relaxed);
}

void BusinessEngine::processEvent(const SequencedEvent& ev) noexcept {
    if (ev.is_lifecycle_event) {
        handleLifecycleEvent(ev);
    } else {
        handleBusinessMessage(ev);
    }
}

} // namespace lme::md
