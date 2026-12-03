#include "helpers/packet_builder.h"

#include <arpa/inet.h>
#include <cassert>
#include <cstring>
#include <stdexcept>

namespace lme::md::test {

void appendLeU8(std::vector<uint8_t>& buf, uint8_t v) {
    buf.push_back(v);
}

void appendLeI8(std::vector<uint8_t>& buf, int8_t v) {
    buf.push_back(static_cast<uint8_t>(v));
}

void appendLeU16(std::vector<uint8_t>& buf, uint16_t v) {
    buf.push_back(static_cast<uint8_t>(v & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
}

void appendLeI16(std::vector<uint8_t>& buf, int16_t v) {
    appendLeU16(buf, static_cast<uint16_t>(v));
}

void appendLeU32(std::vector<uint8_t>& buf, uint32_t v) {
    buf.push_back(static_cast<uint8_t>(v & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
}

void appendLeI32(std::vector<uint8_t>& buf, int32_t v) {
    appendLeU32(buf, static_cast<uint32_t>(v));
}

void appendLeU64(std::vector<uint8_t>& buf, uint64_t v) {
    appendLeU32(buf, static_cast<uint32_t>(v & 0xFFFFFFFFULL));
    appendLeU32(buf, static_cast<uint32_t>((v >> 32) & 0xFFFFFFFFULL));
}

void appendLeI64(std::vector<uint8_t>& buf, int64_t v) {
    appendLeU64(buf, static_cast<uint64_t>(v));
}

void appendAsciiPadded(std::vector<uint8_t>& buf, const std::string& s, size_t fixed_len, char pad) {
    for (size_t i = 0; i < fixed_len; ++i) {
        buf.push_back(i < s.size() ? static_cast<uint8_t>(s[i]) : static_cast<uint8_t>(pad));
    }
}

std::vector<uint8_t> buildSequenceResetMsg(uint32_t new_seq_no) {
    std::vector<uint8_t> m;
    m.reserve(8);
    appendLeU16(m, 8);
    appendLeU16(m, kMsgTypeSequenceReset);
    appendLeU32(m, new_seq_no);
    return m;
}

std::vector<uint8_t> buildDrSignalMsg(uint32_t dr_status) {
    std::vector<uint8_t> m;
    m.reserve(8);
    appendLeU16(m, 8);
    appendLeU16(m, kMsgTypeDrSignal);
    appendLeU32(m, dr_status);
    return m;
}

std::vector<uint8_t> buildRefreshCompleteMsg(uint32_t last_seq_num) {
    std::vector<uint8_t> m;
    m.reserve(8);
    appendLeU16(m, 8);
    appendLeU16(m, kMsgTypeRefreshComplete);
    appendLeU32(m, last_seq_num);
    return m;
}

std::vector<uint8_t> buildContractDefMsg(const std::string& contract_code,
                                         const std::string& product_code,
                                         const std::string& currency,
                                         uint64_t lot_size,
                                         uint32_t first_trading_date) {
    std::vector<uint8_t> m;
    m.reserve(ContractDefMsg::kFixedSize);
    appendLeU16(m, ContractDefMsg::kFixedSize);
    appendLeU16(m, kMsgTypeContractDef);
    appendAsciiPadded(m, "EL", 2);
    appendAsciiPadded(m, contract_code, 12);
    appendAsciiPadded(m, contract_code + " Futures", 64);
    appendLeU8(m, static_cast<uint8_t>('F'));
    appendAsciiPadded(m, product_code, 2);
    appendLeU8(m, static_cast<uint8_t>('C'));
    appendAsciiPadded(m, "", 12);
    appendAsciiPadded(m, currency, 3);
    appendLeU8(m, static_cast<uint8_t>('P'));
    appendLeU8(m, static_cast<uint8_t>('D'));
    appendLeI8(m, kNullInt8);
    appendAsciiPadded(m, "tonne", 20);
    appendLeU64(m, lot_size);
    appendLeU8(m, static_cast<uint8_t>('S'));
    appendLeU8(m, static_cast<uint8_t>(' '));
    appendLeU32(m, first_trading_date);
    assert(m.size() == ContractDefMsg::kFixedSize);
    return m;
}

std::vector<uint8_t> buildOutrightDefMsg(uint64_t tradable_instrument_id,
                                         const std::string& contract_code,
                                         const std::string& product_code,
                                         const std::string& prompt_label,
                                         char prompt_type,
                                         uint32_t expiry_date,
                                         uint64_t merged_id,
                                         uint64_t linked_id) {
    std::vector<uint8_t> m;
    m.reserve(OutrightDefMsg::kFixedSize);
    appendLeU16(m, OutrightDefMsg::kFixedSize);
    appendLeU16(m, kMsgTypeOutrightDef);
    appendAsciiPadded(m, "EL", 2);
    appendLeU64(m, tradable_instrument_id);
    appendLeU64(m, merged_id);
    appendLeU64(m, linked_id);
    appendAsciiPadded(m, product_code, 2);
    appendLeU8(m, static_cast<uint8_t>('F'));
    appendAsciiPadded(m, "USD", 3);
    appendAsciiPadded(m, contract_code, 12);
    appendLeU32(m, expiry_date);
    appendLeU8(m, static_cast<uint8_t>(prompt_type));
    appendLeI64(m, kNullInt64); // StrikePrice = Null for futures
    appendLeU8(m, static_cast<uint8_t>(' '));
    appendLeI8(m, kNullInt8);   // ExerciseStyle = Null for futures
    appendAsciiPadded(m, prompt_label, 6);
    appendAsciiPadded(m, "", 2);
    appendAsciiPadded(m, "GB00LME00001", 12);
    appendAsciiPadded(m, "FCEPSX", 6);
    appendAsciiPadded(m, "LME", 4);
    appendAsciiPadded(m, "Base", 12);
    appendLeU32(m, 3);          // TickSizeID 3 = 0.50
    appendLeU64(m, 25);
    appendLeU8(m, static_cast<uint8_t>('S'));
    appendLeU32(m, expiry_date);
    appendLeU8(m, static_cast<uint8_t>('P'));
    appendLeU8(m, static_cast<uint8_t>('D'));
    appendLeU8(m, static_cast<uint8_t>('C'));
    assert(m.size() == OutrightDefMsg::kFixedSize);
    return m;
}

std::vector<uint8_t> buildStrategyDefMsg(uint64_t tradable_instrument_id,
                                         const std::string& contract_code,
                                         uint32_t strategy_type_code,
                                         const std::vector<StrategyLegDef>& legs,
                                         uint64_t merged_id) {
    const uint16_t total_size = static_cast<uint16_t>(
        StrategyDefMsg::kHeaderSize + legs.size() * StrategyLegDef::kByteSize);
    std::vector<uint8_t> m;
    m.reserve(total_size);
    appendLeU16(m, total_size);
    appendLeU16(m, kMsgTypeStrategyDef);
    appendAsciiPadded(m, "EL", 2);
    appendLeU64(m, tradable_instrument_id);
    appendLeU64(m, merged_id);
    appendAsciiPadded(m, "CA", 2);
    appendLeU8(m, static_cast<uint8_t>('F'));
    appendAsciiPadded(m, "USD", 3);
    appendLeU32(m, strategy_type_code);
    appendAsciiPadded(m, contract_code, 12);
    appendLeI8(m, kNullInt8);
    appendAsciiPadded(m, "", 2);
    appendAsciiPadded(m, "LME", 4);
    appendAsciiPadded(m, "Base", 12);
    appendLeU32(m, 1);
    appendLeU64(m, 25);
    appendLeU8(m, static_cast<uint8_t>('S'));
    appendLeU32(m, 20261216);
    appendLeU8(m, static_cast<uint8_t>('P'));
    appendLeU8(m, static_cast<uint8_t>('D'));
    appendLeU8(m, static_cast<uint8_t>('C'));
    appendLeU32(m, static_cast<uint32_t>(legs.size()));
    for (const auto& leg : legs) {
        appendLeU32(m, leg.leg_number);
        appendLeU8(m, static_cast<uint8_t>(leg.leg_buy_sell));
        appendLeU64(m, leg.leg_ratio);
        appendLeI64(m, leg.leg_delta_hedge_price);
        appendLeU64(m, leg.leg_tradable_instrument_id);
    }
    assert(m.size() == total_size);
    return m;
}

std::vector<uint8_t> buildPriceLimitsMsg(uint64_t tradable_instrument_id,
                                         int64_t upper_limit,
                                         int64_t lower_limit,
                                         uint64_t tx_time) {
    std::vector<uint8_t> m;
    m.reserve(PriceLimitsMsg::kFixedSize);
    appendLeU16(m, PriceLimitsMsg::kFixedSize);
    appendLeU16(m, kMsgTypePriceLimits);
    appendLeU64(m, tradable_instrument_id);
    appendLeI64(m, upper_limit);
    appendLeI64(m, lower_limit);
    appendLeU64(m, tx_time);
    assert(m.size() == PriceLimitsMsg::kFixedSize);
    return m;
}

std::vector<uint8_t> buildInstrumentDefMsg(uint64_t instrument_id,
                                           const std::string& name,
                                           const std::string& contract_code,
                                           uint64_t underlying_instrument_id,
                                           uint32_t expiry_date,
                                           int64_t strike_price,
                                           char option_type,
                                           const std::string& cfi_code,
                                           const std::string& isin) {
    std::vector<uint8_t> m;
    m.reserve(InstrumentDefMsg::kFixedSize);
    appendLeU16(m, InstrumentDefMsg::kFixedSize);
    appendLeU16(m, kMsgTypeInstrumentDef);
    appendLeU64(m, instrument_id);
    appendAsciiPadded(m, name, 40);
    appendAsciiPadded(m, contract_code, 12);
    appendLeU64(m, underlying_instrument_id);
    appendLeU32(m, expiry_date);
    appendLeI64(m, strike_price);
    appendLeU8(m, static_cast<uint8_t>(option_type));
    appendAsciiPadded(m, cfi_code, 6);
    appendAsciiPadded(m, isin, 12);
    assert(m.size() == InstrumentDefMsg::kFixedSize);
    return m;
}

std::vector<uint8_t> buildTradableInstrumentDefMsg(
    uint64_t tradable_instrument_id,
    uint64_t instrument_id,
    const std::string& venue,
    uint32_t business_days_to_expiry,
    uint32_t last_trading_date,
    uint32_t tick_size_id,
    const std::string& contract_code,
    char contract_type,
    char instrument_type,
    const std::string& currency,
    const std::string& market_code,
    const std::string& market_segment,
    const std::string& product_code,
    uint64_t underlying_tradable_id,
    uint32_t settlement_date,
    uint32_t expiry_date,
    char option_type,
    int64_t strike_price,
    const std::string& cfi_code,
    const std::string& isin,
    uint8_t trade_at_reference,
    const std::string& price_code,
    const std::string& prompt_label,
    char prompt_type,
    uint32_t option_strike_rel_pos,
    uint32_t strategy_type_code,
    uint16_t remaining_records,
    const std::vector<StrategyLegDef>& legs,
    uint32_t strategy_leg_count) {
    const uint16_t record_count = static_cast<uint16_t>(legs.size());
    const uint16_t total_size = static_cast<uint16_t>(
        TradableInstrumentDefMsg::kHeaderSize + record_count * StrategyLegDef::kByteSize);
    std::vector<uint8_t> m;
    m.reserve(total_size);
    appendLeU16(m, total_size);
    appendLeU16(m, kMsgTypeTradableInstrumentDef);
    appendLeU64(m, tradable_instrument_id);
    appendLeU64(m, instrument_id);
    appendAsciiPadded(m, venue, 2);
    appendLeU32(m, business_days_to_expiry);
    appendLeU32(m, last_trading_date);
    appendLeU32(m, tick_size_id);
    appendAsciiPadded(m, contract_code, 12);
    appendLeU8(m, static_cast<uint8_t>(contract_type));
    appendLeU8(m, static_cast<uint8_t>(instrument_type));
    appendAsciiPadded(m, currency, 3);
    appendAsciiPadded(m, market_code, 4);
    appendAsciiPadded(m, market_segment, 12);
    appendAsciiPadded(m, product_code, 2);
    appendLeU64(m, underlying_tradable_id);
    appendLeU32(m, settlement_date);
    appendLeU32(m, expiry_date);
    appendLeU8(m, static_cast<uint8_t>(option_type));
    appendLeI64(m, strike_price);
    appendAsciiPadded(m, cfi_code, 6);
    appendAsciiPadded(m, isin, 12);
    appendLeU8(m, trade_at_reference);
    appendAsciiPadded(m, price_code, 2);
    appendAsciiPadded(m, prompt_label, 6);
    appendLeU8(m, static_cast<uint8_t>(prompt_type));
    appendLeU32(m, option_strike_rel_pos);
    appendLeU32(m, strategy_type_code);
    appendLeU16(m, remaining_records);
    appendLeU16(m, record_count);
    appendLeU32(m, strategy_leg_count);
    for (const auto& leg : legs) {
        appendLeU32(m, leg.leg_number);
        appendLeU8(m, static_cast<uint8_t>(leg.leg_buy_sell));
        appendLeU64(m, leg.leg_ratio);
        appendLeI64(m, leg.leg_delta_hedge_price);
        appendLeU64(m, leg.leg_tradable_instrument_id);
    }
    assert(m.size() == total_size);
    return m;
}

std::vector<uint8_t> buildOrderStatsIntradayStubMsg(uint16_t total_size) {
    if (total_size < 4) {
        total_size = 4;
    }
    std::vector<uint8_t> m;
    m.reserve(total_size);
    appendLeU16(m, total_size);
    appendLeU16(m, kMsgTypeOrderStatsIntraday);
    while (m.size() < total_size) {
        m.push_back(0u);
    }
    return m;
}

std::vector<uint8_t> buildMarketStateContractMsg(const std::string& contract_code,
                                                 uint8_t trading_state,
                                                 char condition,
                                                 uint64_t time_of_event) {
    std::vector<uint8_t> m;
    m.reserve(MarketStateContractMsg::kFixedSize);
    appendLeU16(m, MarketStateContractMsg::kFixedSize);
    appendLeU16(m, kMsgTypeMarketStateContract);
    appendAsciiPadded(m, "EL", 2);
    appendLeU64(m, time_of_event);
    appendAsciiPadded(m, contract_code, 12);
    appendLeU8(m, trading_state);
    appendLeU64(m, trading_state == 6 ? 0ULL : time_of_event);
    appendLeU64(m, trading_state == 6 ? 0ULL : (time_of_event + 3600000000000ULL));
    appendLeU8(m, static_cast<uint8_t>(condition));
    appendAsciiPadded(m, "", 2);
    assert(m.size() == MarketStateContractMsg::kFixedSize);
    return m;
}

std::vector<uint8_t> buildMarketStateInstrumentMsg(uint64_t tradable_instrument_id,
                                                   uint8_t trading_state,
                                                   char condition,
                                                   uint64_t time_of_event,
                                                   char timetable_ctrl) {
    std::vector<uint8_t> m;
    m.reserve(MarketStateInstrumentMsg::kFixedSize);
    appendLeU16(m, MarketStateInstrumentMsg::kFixedSize);
    appendLeU16(m, kMsgTypeMarketStateInstrument);
    appendAsciiPadded(m, "EL", 2);
    appendLeU64(m, time_of_event);
    appendLeU64(m, tradable_instrument_id);
    appendLeU8(m, static_cast<uint8_t>(timetable_ctrl));
    appendLeU8(m, trading_state);
    appendLeU64(m, trading_state == 6 ? 0ULL : time_of_event);
    appendLeU64(m, trading_state == 6 ? 0ULL : (time_of_event + 3600000000000ULL));
    appendLeU8(m, static_cast<uint8_t>(condition));
    appendAsciiPadded(m, "", 3);
    assert(m.size() == MarketStateInstrumentMsg::kFixedSize);
    return m;
}

std::vector<uint8_t> buildIndicativeOpeningPriceMsg(uint64_t tradable_instrument_id,
                                                    int64_t iop,
                                                    uint32_t volume,
                                                    int64_t iomp,
                                                    uint64_t time_of_event) {
    std::vector<uint8_t> m;
    m.reserve(IndicativeOpeningPriceMsg::kFixedSize);
    appendLeU16(m, IndicativeOpeningPriceMsg::kFixedSize);
    appendLeU16(m, kMsgTypeIndicativeOpeningPrice);
    appendAsciiPadded(m, "EL", 2);
    appendLeU64(m, time_of_event);
    appendLeU64(m, tradable_instrument_id);
    appendLeI64(m, iop);
    appendLeU32(m, volume);
    appendLeI64(m, iomp);
    appendAsciiPadded(m, "", 2);
    assert(m.size() == IndicativeOpeningPriceMsg::kFixedSize);
    return m;
}

std::vector<uint8_t> buildTopOfBookMsg(uint64_t tradable_instrument_id,
                                       int64_t bid_price,
                                       uint64_t bid_agg_vol,
                                       uint32_t bid_exp_cnt,
                                       uint64_t bid_exp_qty,
                                       uint32_t bid_imp_cnt,
                                       uint64_t bid_imp_qty,
                                       int64_t ask_price,
                                       uint64_t ask_agg_vol,
                                       uint32_t ask_exp_cnt,
                                       uint64_t ask_exp_qty,
                                       uint32_t ask_imp_cnt,
                                       uint64_t ask_imp_qty,
                                       uint64_t time_of_event) {
    std::vector<uint8_t> m;
    m.reserve(TopOfBookMsg::kFixedSize);
    appendLeU16(m, TopOfBookMsg::kFixedSize);
    appendLeU16(m, kMsgTypeTopOfBook);
    appendAsciiPadded(m, "EL", 2);
    appendLeU64(m, time_of_event);
    appendLeU64(m, tradable_instrument_id);
    appendLeU64(m, bid_agg_vol);
    appendLeU64(m, ask_agg_vol);
    appendLeI64(m, bid_price);
    appendLeI64(m, ask_price);
    appendLeU32(m, bid_exp_cnt);
    appendLeU64(m, bid_exp_qty);
    appendLeU32(m, ask_exp_cnt);
    appendLeU64(m, ask_exp_qty);
    appendLeU32(m, bid_imp_cnt);
    appendLeU64(m, bid_imp_qty);
    appendLeU32(m, ask_imp_cnt);
    appendLeU64(m, ask_imp_qty);
    assert(m.size() == TopOfBookMsg::kFixedSize);
    return m;
}

std::vector<uint8_t> buildAggregateOrderBookMsg(uint64_t tradable_instrument_id,
                                                const std::vector<AggBookEntry>& entries,
                                                uint64_t time_of_event) {
    const uint16_t total_size = static_cast<uint16_t>(
        AggregateOrderBookMsg::kHeaderSize + entries.size() * AggBookEntry::kByteSize);
    std::vector<uint8_t> m;
    m.reserve(total_size);
    appendLeU16(m, total_size);
    appendLeU16(m, kMsgTypeAggregateOrderBook);
    appendAsciiPadded(m, "EL", 2);
    appendLeU64(m, time_of_event);
    appendLeU64(m, tradable_instrument_id);
    appendLeU8(m, static_cast<uint8_t>(entries.size()));
    for (const auto& e : entries) {
        appendLeU64(m, e.aggregate_volume);
        appendLeI64(m, e.price);
        appendLeU32(m, e.number_of_explicit_orders);
        appendLeU64(m, e.total_qty_of_explicit_orders);
        appendLeU32(m, e.number_of_implied_orders);
        appendLeU64(m, e.total_qty_of_implied_orders);
        appendLeU8(m, static_cast<uint8_t>(e.buy_sell));
        appendLeU8(m, e.price_level);
        appendLeU8(m, e.update_action);
    }
    assert(m.size() == total_size);
    return m;
}

std::vector<uint8_t> buildOrderBookClearMsg(uint64_t tradable_instrument_id,
                                            uint64_t time_of_event) {
    std::vector<uint8_t> m;
    m.reserve(OrderBookClearMsg::kFixedSize);
    appendLeU16(m, OrderBookClearMsg::kFixedSize);
    appendLeU16(m, kMsgTypeOrderBookClear);
    appendAsciiPadded(m, "EL", 2);
    appendLeU64(m, time_of_event);
    appendLeU64(m, tradable_instrument_id);
    assert(m.size() == OrderBookClearMsg::kFixedSize);
    return m;
}

std::vector<uint8_t> buildQuoteRequestMsg(uint64_t tradable_instrument_id,
                                          uint8_t quote_req_type,
                                          char buy_sell,
                                          uint32_t volume,
                                          uint64_t time_of_event) {
    std::vector<uint8_t> m;
    m.reserve(QuoteRequestMsg::kFixedSize);
    appendLeU16(m, QuoteRequestMsg::kFixedSize);
    appendLeU16(m, kMsgTypeQuoteRequest);
    appendAsciiPadded(m, "EL", 2);
    appendLeU64(m, time_of_event);
    appendLeU64(m, tradable_instrument_id);
    appendLeU8(m, quote_req_type);
    appendLeU8(m, static_cast<uint8_t>(buy_sell));
    appendLeU32(m, volume);
    appendAsciiPadded(m, "", 2);
    assert(m.size() == QuoteRequestMsg::kFixedSize);
    return m;
}

std::vector<uint8_t> buildMarketDataTradeMsg(uint64_t tradable_instrument_id,
                                             uint64_t match_id,
                                             int64_t price,
                                             uint32_t volume,
                                             const std::string& venue,
                                             uint8_t cancel_flag,
                                             char tar_type,
                                             uint8_t sub_type,
                                             uint16_t remaining_records,
                                             const std::vector<TradeLegRecord>& legs,
                                             uint32_t strategy_leg_count,
                                             uint64_t time_of_event,
                                             uint64_t matched_time) {
    const uint16_t record_count = static_cast<uint16_t>(legs.size());
    const uint16_t total_size = static_cast<uint16_t>(
        MarketDataTradeMsg::kHeaderSize + record_count * TradeLegRecord::kByteSize);
    std::vector<uint8_t> m;
    m.reserve(total_size);
    appendLeU16(m, total_size);
    appendLeU16(m, kMsgTypeMarketDataTrade);
    appendLeU64(m, time_of_event);
    appendLeU64(m, tradable_instrument_id);
    appendAsciiPadded(m, venue, 2);
    appendLeU64(m, matched_time);
    appendAsciiPadded(m, "", 2);
    appendLeU8(m, cancel_flag);
    appendLeI64(m, price);
    appendLeU32(m, volume);
    appendLeU64(m, match_id);
    appendLeU8(m, static_cast<uint8_t>(tar_type));
    appendLeU8(m, sub_type);
    appendLeU16(m, remaining_records);
    appendLeU16(m, record_count);
    appendLeU32(m, strategy_leg_count);
    for (const auto& l : legs) {
        appendLeI64(m, l.leg_price);
        appendLeU32(m, l.leg_volume);
        appendLeU64(m, l.leg_match_id);
        appendLeU8(m, static_cast<uint8_t>(l.leg_trade_at_ref_price_type));
    }
    assert(m.size() == total_size);
    return m;
}

std::vector<uint8_t> buildTradeStatsEodMsg(uint64_t tradable_instrument_id,
                                           int64_t open_px,
                                           int64_t high_px,
                                           int64_t low_px,
                                           int64_t close_px,
                                           uint64_t time_of_event) {
    std::vector<uint8_t> m;
    m.reserve(TradeStatsEodMsg::kFixedSize);
    appendLeU16(m, TradeStatsEodMsg::kFixedSize);
    appendLeU16(m, kMsgTypeTradeStatsEod);
    appendAsciiPadded(m, "EL", 2);
    appendLeU64(m, time_of_event);
    appendLeU64(m, tradable_instrument_id);
    appendLeI64(m, open_px);
    appendLeI64(m, high_px);
    appendLeI64(m, low_px);
    appendLeI64(m, close_px);
    assert(m.size() == TradeStatsEodMsg::kFixedSize);
    return m;
}

std::vector<uint8_t> buildHeartbeatPayload(uint32_t seq_num, uint64_t send_time_ns) {
    std::vector<uint8_t> p;
    p.reserve(16);
    appendLeU16(p, 16);
    appendLeU8(p, 0);
    appendLeU8(p, 0);
    appendLeU32(p, seq_num);
    appendLeU64(p, send_time_ns);
    return p;
}

std::vector<uint8_t> buildXdpPacketPayload(uint32_t seq_num,
                                           uint64_t send_time_ns,
                                           const std::vector<std::vector<uint8_t>>& messages) {
    size_t total = 16;
    for (const auto& m : messages) {
        total += m.size();
    }
    if (total > kMaxUdpPayloadBytes || messages.size() > 255u) {
        throw std::runtime_error("XDP test packet exceeds 1500B or 255 messages");
    }
    std::vector<uint8_t> p;
    p.reserve(total);
    appendLeU16(p, static_cast<uint16_t>(total));
    appendLeU8(p, static_cast<uint8_t>(messages.size()));
    appendLeU8(p, 0);
    appendLeU32(p, seq_num);
    appendLeU64(p, send_time_ns);
    for (const auto& m : messages) {
        p.insert(p.end(), m.begin(), m.end());
    }
    return p;
}

RawPacketEvent makeRawPacket(LogicalChannelIndex ch_idx,
                             uint16_t ch_id,
                             StreamRole role,
                             FeedLine line,
                             const std::vector<uint8_t>& xdp_payload,
                             uint64_t rx_hw_ns,
                             uint32_t src_ip_be) {
    RawPacketEvent ev{};
    ev.rx_hw_ns = rx_hw_ns;
    ev.logical_channel_idx = ch_idx;
    ev.ch_id = ch_id;
    ev.payload_len = static_cast<uint16_t>(xdp_payload.size());
    ev.stream_role = role;
    ev.line_id = line;
    ev.src_ip_be = src_ip_be;
    if (!xdp_payload.empty()) {
        std::memcpy(ev.payload, xdp_payload.data(), xdp_payload.size());
    }
    return ev;
}

SequencedEvent makeSequencedMsgEvent(LogicalChannelIndex ch_idx,
                                     uint16_t ch_id,
                                     MessageSource src,
                                     uint32_t seq_num,
                                     const std::vector<uint8_t>& msg_bytes,
                                     uint64_t send_time_ns) {
    SequencedEvent ev{};
    ev.is_lifecycle_event = false;
    ev.lifecycle_action = LifecycleAction::None;
    ev.msg_source = src;
    ev.logical_channel_idx = ch_idx;
    ev.ch_id = ch_id;
    ev.msg_seq_num = seq_num;
    ev.pkt_send_time_ns = send_time_ns;
    ev.rx_hw_ns = send_time_ns;
    ev.msg_size = readLeUint16(msg_bytes.data());
    ev.msg_type = readLeUint16(msg_bytes.data() + 2);
    std::memcpy(ev.msg_bytes, msg_bytes.data(), msg_bytes.size());
    return ev;
}

std::vector<uint8_t> buildEthernetIpv4UdpFrame(const std::string& src_ip,
                                               uint16_t src_port_host,
                                               const std::string& dst_ip,
                                               uint16_t dst_port_host,
                                               const std::vector<uint8_t>& udp_payload,
                                               const std::vector<uint16_t>& vlan_ethertypes,
                                               uint8_t ipv4_ihl_words,
                                               size_t trailing_pad_or_fcs_bytes) {
    if (ipv4_ihl_words < 5) {
        ipv4_ihl_words = 5;
    }
    const size_t ip_hdr_len = static_cast<size_t>(ipv4_ihl_words) * 4u;
    const size_t udp_len = 8u + udp_payload.size();
    const size_t ip_tot_len = ip_hdr_len + udp_len;

    std::vector<uint8_t> frame;
    frame.reserve(14 + vlan_ethertypes.size() * 4u + ip_tot_len + trailing_pad_or_fcs_bytes);

    // 12B dst/src MAC
    for (int i = 0; i < 12; ++i) {
        frame.push_back(static_cast<uint8_t>(i + 1));
    }
    // Optional 802.1Q (0x8100) / 802.1ad (0x88A8) VLAN tags
    for (uint16_t vlan_et : vlan_ethertypes) {
        frame.push_back(static_cast<uint8_t>((vlan_et >> 8) & 0xFFu));
        frame.push_back(static_cast<uint8_t>(vlan_et & 0xFFu));
        frame.push_back(0x00u);
        frame.push_back(0x64u); // VLAN ID 100
    }
    // EtherType IPv4 (0x0800)
    frame.push_back(0x08u);
    frame.push_back(0x00u);

    // IPv4 header
    frame.push_back(static_cast<uint8_t>((4u << 4) | (ipv4_ihl_words & 0x0Fu)));
    frame.push_back(0x00u); // DSCP/ECN
    frame.push_back(static_cast<uint8_t>((ip_tot_len >> 8) & 0xFFu));
    frame.push_back(static_cast<uint8_t>(ip_tot_len & 0xFFu));
    frame.push_back(0x12u);
    frame.push_back(0x34u); // Identification
    frame.push_back(0x40u); // DF flag, frag offset 0
    frame.push_back(0x00u);
    frame.push_back(64u);   // TTL
    frame.push_back(static_cast<uint8_t>(IPPROTO_UDP));
    frame.push_back(0x00u); // Header checksum (not required by Layer 1 stripper)
    frame.push_back(0x00u);

    in_addr saddr{}, daddr{};
    if (::inet_pton(AF_INET, src_ip.c_str(), &saddr) != 1 ||
        ::inet_pton(AF_INET, dst_ip.c_str(), &daddr) != 1) {
        throw std::runtime_error("Invalid IPv4 string in buildEthernetIpv4UdpFrame");
    }
    const uint8_t* sp = reinterpret_cast<const uint8_t*>(&saddr.s_addr);
    const uint8_t* dp = reinterpret_cast<const uint8_t*>(&daddr.s_addr);
    frame.insert(frame.end(), sp, sp + 4);
    frame.insert(frame.end(), dp, dp + 4);

    // Optional IPv4 header option padding words (when IHL > 5)
    for (size_t opt = 20; opt < ip_hdr_len; ++opt) {
        frame.push_back(0x00u);
    }

    // UDP header
    frame.push_back(static_cast<uint8_t>((src_port_host >> 8) & 0xFFu));
    frame.push_back(static_cast<uint8_t>(src_port_host & 0xFFu));
    frame.push_back(static_cast<uint8_t>((dst_port_host >> 8) & 0xFFu));
    frame.push_back(static_cast<uint8_t>(dst_port_host & 0xFFu));
    frame.push_back(static_cast<uint8_t>((udp_len >> 8) & 0xFFu));
    frame.push_back(static_cast<uint8_t>(udp_len & 0xFFu));
    frame.push_back(0x00u);
    frame.push_back(0x00u);

    frame.insert(frame.end(), udp_payload.begin(), udp_payload.end());

    // Optional simulated Ethernet 64B pad or trailing 4B FCS bytes
    for (size_t p = 0; p < trailing_pad_or_fcs_bytes; ++p) {
        frame.push_back(0xAAu);
    }
    return frame;
}

ReceiverConfig makeStandardTestConfig(uint16_t base_port) {
    ReceiverConfig cfg{};
    cfg.receiver_mode = ReceiverMode::Socket;
    cfg.recovery_policy.startup_mode = "auto_intraday_safe";
    cfg.recovery_policy.gap_arbitration_wait_ms = 50;
    cfg.recovery_policy.rfs_reorder_wait_ms = 10;
    cfg.recovery_policy.max_small_gap_msgs = 128;
    cfg.recovery_policy.heartbeat_interval_ms = 2000;
    cfg.recovery_policy.line_silence_warn_ms = 6000;
    cfg.recovery_policy.channel_blackout_ms = 10000;
    cfg.recovery_policy.intraday_restart_blackout_ms = 30000;
    cfg.recovery_policy.rfs_cycle_timeout_ms = 300000;
    cfg.recovery_policy.seq_reset_dedup_window_ms = 5000;
    cfg.recovery_policy.realtime_spool_capacity_msgs = 4096;

    // 0: Core_Futures_RefData
    cfg.logical_channels.push_back({"Core_Futures_RefData", ChannelCategory::RefData, BookLevel::None, "C1,C2,C3", ""});
    // 1: Growth_Futures_RefData
    cfg.logical_channels.push_back({"Growth_Futures_RefData", ChannelCategory::RefData, BookLevel::None, "G1,G2,G3", ""});
    // 2: Core_FuturesL1_TopBook
    cfg.logical_channels.push_back({"Core_FuturesL1_TopBook", ChannelCategory::MarketData, BookLevel::L1, "C1", "Core_Futures_RefData"});
    // 3: Core_FuturesL2_AggBook
    cfg.logical_channels.push_back({"Core_FuturesL2_AggBook", ChannelCategory::MarketData, BookLevel::L2, "C2", "Core_Futures_RefData"});
    // 4: Core_Futures_TradeReplay
    cfg.logical_channels.push_back({"Core_Futures_TradeReplay", ChannelCategory::TradeReplay, BookLevel::None, "C1,C2,C3", "Core_Futures_RefData"});
    // 5: DR_Signal
    cfg.logical_channels.push_back({"DR_Signal", ChannelCategory::DrControl, BookLevel::None, "ALL", ""});

    uint16_t port_seq = base_port;
    auto addEp = [&](const std::string& ch_name, uint16_t ch_id, StreamRole role, FeedLine line) {
        EndpointConfig ep{};
        ep.channel_name = ch_name;
        ep.ch_id = ch_id;
        ep.multicast_ip = "127.0.0.1";
        ep.port = port_seq++;
        ep.stream_role = role;
        ep.line = line;
        ep.enabled = true;
        cfg.endpoints.push_back(ep);
    };

    addEp("Core_Futures_RefData", 115, StreamRole::Realtime, FeedLine::LineA);
    addEp("Core_Futures_RefData", 115, StreamRole::Realtime, FeedLine::LineB);
    addEp("Core_Futures_RefData", 615, StreamRole::Refresh,  FeedLine::LineA);
    addEp("Core_Futures_RefData", 615, StreamRole::Refresh,  FeedLine::LineB);

    addEp("Growth_Futures_RefData", 135, StreamRole::Realtime, FeedLine::LineA);
    addEp("Growth_Futures_RefData", 135, StreamRole::Realtime, FeedLine::LineB);
    addEp("Growth_Futures_RefData", 635, StreamRole::Refresh,  FeedLine::LineA);
    addEp("Growth_Futures_RefData", 635, StreamRole::Refresh,  FeedLine::LineB);

    addEp("Core_FuturesL1_TopBook", 111, StreamRole::Realtime, FeedLine::LineA);
    addEp("Core_FuturesL1_TopBook", 111, StreamRole::Realtime, FeedLine::LineB);
    addEp("Core_FuturesL1_TopBook", 611, StreamRole::Refresh,  FeedLine::LineA);
    addEp("Core_FuturesL1_TopBook", 611, StreamRole::Refresh,  FeedLine::LineB);

    addEp("Core_FuturesL2_AggBook", 112, StreamRole::Realtime, FeedLine::LineA);
    addEp("Core_FuturesL2_AggBook", 112, StreamRole::Realtime, FeedLine::LineB);
    addEp("Core_FuturesL2_AggBook", 612, StreamRole::Refresh,  FeedLine::LineA);
    addEp("Core_FuturesL2_AggBook", 612, StreamRole::Refresh,  FeedLine::LineB);

    addEp("Core_Futures_TradeReplay", 614, StreamRole::Refresh, FeedLine::LineA);
    addEp("Core_Futures_TradeReplay", 614, StreamRole::Refresh, FeedLine::LineB);

    addEp("DR_Signal", 81, StreamRole::DrSignal, FeedLine::LineA);
    addEp("DR_Signal", 81, StreamRole::DrSignal, FeedLine::LineB);

    resolveAndValidateConfig(cfg);
    return cfg;
}

} // namespace lme::md::test
