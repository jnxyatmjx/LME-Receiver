#include "lme/business/business_engine.h"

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

        case kMsgTypeMarketStateContract: {
            MarketStateContractMsg m{};
            if (decodeMarketStateContract(ev.msg_bytes, ev.msg_size, m)) {
                state_tracker_.onContractState(ch, m, ref_store_);
                // Technical Halt ('6' or 'H') clears books for non-312-overridden instruments;
                // Pause ('P') NEVER clears order books (Interface Spec 4.2 & 4.3.7).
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
                state_tracker_.onInstrumentState(ch, m, ref_store_);
                if (MarketStateTracker::isTechnicalHalt(m.trading_state, m.trading_state_condition)) {
                    clearInstrumentBooksForHalt(ch, m.tradable_instrument_id, m.time_of_event);
                }
                if (callbacks_.on_instrument_state) {
                    if (const auto* is = state_tracker_.findInstrumentState(m.tradable_instrument_id)) {
                        callbacks_.on_instrument_state(ch, *is);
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
            IndicativeOpeningState& st = iop_states_[m.tradable_instrument_id];
            st.tradable_instrument_id = m.tradable_instrument_id;
            st.time_of_event = m.time_of_event;
            iop_channel_[m.tradable_instrument_id] = ch;

            // Interface Spec 4.3.9: when Pre-Open transitions to Open, both IOP and IOMP are Null
            // and IndicativeOpeningVolume is 0 -> clear indicative prices!
            if (iop_null && iomp_null && m.indicative_opening_volume == 0u) {
                st.iop = kNullInt64;
                st.iomp = kNullInt64;
                st.volume = 0;
                st.active = false;
            } else {
                // Enforce mutual exclusion between IOP and IOMP (Interface Spec 4.3.9)
                if (!iop_null) {
                    st.iop = m.indicative_opening_price;
                    st.iomp = kNullInt64;
                } else {
                    st.iop = kNullInt64;
                    st.iomp = m.indicative_opening_mid_price;
                }
                st.volume = m.indicative_opening_volume;
                st.active = (!iop_null || !iomp_null);
            }
            if (callbacks_.on_indicative_open) {
                callbacks_.on_indicative_open(ch, st);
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
            }
            return;
        }

        case kMsgTypeQuoteRequest: {
            QuoteRequestMsg m{};
            (void)decodeQuoteRequest(ev.msg_bytes, ev.msg_size, m);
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

        case kMsgTypeOrderAdd:
        case kMsgTypeOrderAmend:
        case kMsgTypeOrderCancel:
        case kMsgTypeOrderExecuted: {
            // Reserved L3 Full Order Book plugin dispatch (DESIGN 2.3.4 & 7.3.3 item 4)
            if (ch < custom_book_builders_.size() && custom_book_builders_[ch]) {
                (void)custom_book_builders_[ch]->onBookMessage(ev.msg_type, ev.msg_source,
                                                               ev.msg_bytes, ev.msg_size);
                return;
            }
            break;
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
