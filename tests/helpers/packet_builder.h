#pragma once

#include "lme/business/decode.h"
#include "lme/common.h"
#include "lme/config.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

// Release-safe test assertion macro (never compiled out under -DCMAKE_BUILD_TYPE=Release / -DNDEBUG).
#define LME_ASSERT(expr)                                                                     \
    do {                                                                                     \
        if (!(expr)) {                                                                       \
            std::fprintf(stderr, "ASSERTION FAILED at %s:%d: %s\n", __FILE__, __LINE__, #expr); \
            std::abort();                                                                    \
        }                                                                                    \
    } while (false)

namespace lme::md::test {

// Little-endian binary serialization helpers for constructing spec-compliant LMEsource v4 packets.
// NOTE: Strictly ZERO multicast IP literals or fixed LME multicast port literals in test helpers!
void appendLeU8(std::vector<uint8_t>& buf, uint8_t v);
void appendLeI8(std::vector<uint8_t>& buf, int8_t v);
void appendLeU16(std::vector<uint8_t>& buf, uint16_t v);
void appendLeI16(std::vector<uint8_t>& buf, int16_t v);
void appendLeU32(std::vector<uint8_t>& buf, uint32_t v);
void appendLeI32(std::vector<uint8_t>& buf, int32_t v);
void appendLeU64(std::vector<uint8_t>& buf, uint64_t v);
void appendLeI64(std::vector<uint8_t>& buf, int64_t v);
void appendAsciiPadded(std::vector<uint8_t>& buf, const std::string& s, size_t fixed_len, char pad = ' ');

// Control messages (Layer 2)
std::vector<uint8_t> buildSequenceResetMsg(uint32_t new_seq_no = 1);
std::vector<uint8_t> buildDrSignalMsg(uint32_t dr_status);
std::vector<uint8_t> buildRefreshCompleteMsg(uint32_t last_seq_num);

// Electronic & Common Business messages (Layer 3 — exact Interface Spec v4.13 byte layouts)
std::vector<uint8_t> buildContractDefMsg(const std::string& contract_code,
                                         const std::string& product_code = "CA",
                                         const std::string& currency = "USD",
                                         uint64_t lot_size = 25,
                                         uint32_t first_trading_date = 20260102);

std::vector<uint8_t> buildOutrightDefMsg(uint64_t tradable_instrument_id,
                                         const std::string& contract_code = "CADF",
                                         const std::string& product_code = "CA",
                                         const std::string& prompt_label = "3M",
                                         char prompt_type = 'R',
                                         uint32_t expiry_date = 20261216,
                                         uint64_t merged_id = kNullUint64,
                                         uint64_t linked_id = kNullUint64);

std::vector<uint8_t> buildStrategyDefMsg(uint64_t tradable_instrument_id,
                                         const std::string& contract_code,
                                         uint32_t strategy_type_code,
                                         const std::vector<StrategyLegDef>& legs,
                                         uint64_t merged_id = kNullUint64);

std::vector<uint8_t> buildPriceLimitsMsg(uint64_t tradable_instrument_id,
                                         int64_t upper_limit,
                                         int64_t lower_limit,
                                         uint64_t tx_time = 1000000ULL);

std::vector<uint8_t> buildInstrumentDefMsg(uint64_t instrument_id,
                                           const std::string& name = "PB Futures 20261216",
                                           const std::string& contract_code = "PBDF",
                                           uint64_t underlying_instrument_id = kNullUint64,
                                           uint32_t expiry_date = 20261216,
                                           int64_t strike_price = kNullInt64,
                                           char option_type = ' ',
                                           const std::string& cfi_code = "FCEPSX",
                                           const std::string& isin = "GB00LME00303");

std::vector<uint8_t> buildTradableInstrumentDefMsg(
    uint64_t tradable_instrument_id,
    uint64_t instrument_id = 11111,
    const std::string& venue = "IO",
    uint32_t business_days_to_expiry = 65,
    uint32_t last_trading_date = 20261214,
    uint32_t tick_size_id = 3,
    const std::string& contract_code = "PBDF",
    char contract_type = 'F',
    char instrument_type = 'O',
    const std::string& currency = "USD",
    const std::string& market_code = "LME",
    const std::string& market_segment = "Base",
    const std::string& product_code = "PB",
    uint64_t underlying_tradable_id = kNullUint64,
    uint32_t settlement_date = 20261216,
    uint32_t expiry_date = 20261216,
    char option_type = ' ',
    int64_t strike_price = kNullInt64,
    const std::string& cfi_code = "FCEPSX",
    const std::string& isin = "GB00LME00304",
    uint8_t trade_at_reference = 0,
    const std::string& price_code = "",
    const std::string& prompt_label = "3M",
    char prompt_type = 'R',
    uint32_t option_strike_rel_pos = kNullUint32,
    uint32_t strategy_type_code = kNullUint32,
    uint16_t remaining_records = 0,
    const std::vector<StrategyLegDef>& legs = {},
    uint32_t strategy_leg_count = 0);

std::vector<uint8_t> buildOrderStatsIntradayStubMsg(uint16_t total_size = 32);

std::vector<uint8_t> buildMarketStateContractMsg(const std::string& contract_code,
                                                 uint8_t trading_state,
                                                 char condition = ' ',
                                                 uint64_t time_of_event = 1000000ULL);

std::vector<uint8_t> buildMarketStateInstrumentMsg(uint64_t tradable_instrument_id,
                                                   uint8_t trading_state,
                                                   char condition = ' ',
                                                   uint64_t time_of_event = 1000000ULL,
                                                   char timetable_ctrl = 'A');

std::vector<uint8_t> buildIndicativeOpeningPriceMsg(uint64_t tradable_instrument_id,
                                                    int64_t iop,
                                                    uint32_t volume,
                                                    int64_t iomp,
                                                    uint64_t time_of_event = 1000000ULL);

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
                                       uint64_t time_of_event = 1000000ULL);

std::vector<uint8_t> buildAggregateOrderBookMsg(uint64_t tradable_instrument_id,
                                                const std::vector<AggBookEntry>& entries,
                                                uint64_t time_of_event = 123456789ULL);

std::vector<uint8_t> buildOrderBookClearMsg(uint64_t tradable_instrument_id,
                                            uint64_t time_of_event = 1000000ULL);

std::vector<uint8_t> buildQuoteRequestMsg(uint64_t tradable_instrument_id,
                                          uint8_t quote_req_type = 1,
                                          char buy_sell = 'B',
                                          uint32_t volume = 10,
                                          uint64_t time_of_event = 1000000ULL);

std::vector<uint8_t> buildMarketDataTradeMsg(uint64_t tradable_instrument_id,
                                             uint64_t match_id,
                                             int64_t price,
                                             uint32_t volume,
                                             const std::string& venue = "EL",
                                             uint8_t cancel_flag = 0,
                                             char tar_type = ' ',
                                             uint8_t sub_type = 1,
                                             uint16_t remaining_records = 0,
                                             const std::vector<TradeLegRecord>& legs = {},
                                             uint32_t strategy_leg_count = 0,
                                             uint64_t time_of_event = 123455789ULL,
                                             uint64_t matched_time = kNullUint64);

std::vector<uint8_t> buildTradeStatsEodMsg(uint64_t tradable_instrument_id,
                                           int64_t open_px,
                                           int64_t high_px,
                                           int64_t low_px,
                                           int64_t close_px,
                                           uint64_t time_of_event = 1000000ULL);

// L3 Order-by-Order (323 / 324 / 325 / 326), Intraday Stats (352), IOR (310 / 328 / 340),
// PRM RefPrices (401–405), PRM Positions (420–424), PRM Warrants (426)
std::vector<uint8_t> buildOrderAddMsg(uint64_t tradable_instrument_id,
                                      uint64_t order_id,
                                      char buy_sell,
                                      uint32_t volume,
                                      int64_t price,
                                      uint32_t order_book_position = 1,
                                      uint64_t time_of_event = 1000000ULL,
                                      uint64_t t1 = 999000ULL,
                                      uint64_t t2 = 999500ULL,
                                      uint64_t t3 = 999900ULL,
                                      const std::string& venue = "EL");

std::vector<uint8_t> buildOrderAmendMsg(uint64_t tradable_instrument_id,
                                        uint64_t order_id,
                                        char buy_sell,
                                        uint32_t volume,
                                        int64_t price,
                                        uint32_t order_book_position = 1,
                                        uint64_t time_of_event = 1000000ULL,
                                        uint64_t t1 = 999000ULL,
                                        uint64_t t2 = 999500ULL,
                                        uint64_t t3 = 999900ULL,
                                        const std::string& venue = "EL");

std::vector<uint8_t> buildOrderCancelMsg(uint64_t tradable_instrument_id,
                                         uint64_t order_id,
                                         char buy_sell,
                                         uint64_t time_of_event = 1000000ULL,
                                         uint64_t t1 = 999000ULL,
                                         uint64_t t2 = 999500ULL,
                                         uint64_t t3 = 999900ULL,
                                         const std::string& venue = "EL");

std::vector<uint8_t> buildOrderExecutedMsg(uint64_t tradable_instrument_id,
                                           int64_t price,
                                           uint32_t volume,
                                           uint64_t order_id,
                                           uint64_t match_id,
                                           char trade_buy_sell,
                                           uint8_t cancel_flag = 0,
                                           uint8_t sub_type = 1,
                                           const std::vector<OrderExecutedLeg>& legs = {},
                                           uint64_t time_of_event = 1000000ULL,
                                           const std::string& venue = "EL");

std::vector<uint8_t> buildTradeStatsIntradayMsg(uint64_t tradable_instrument_id,
                                                int64_t open_px,
                                                int64_t high_px,
                                                int64_t low_px,
                                                uint64_t time_of_event = 1000000ULL,
                                                const std::string& venue = "EL");

std::vector<uint8_t> buildMarketStateProductMsg(const std::string& product_code,
                                                uint8_t trading_state,
                                                const std::string& ring_session,
                                                uint64_t time_of_event = 1000000ULL,
                                                const std::string& venue = "RK");

std::vector<uint8_t> buildMarketDataOrderMsg(uint64_t tradable_instrument_id,
                                             const std::string& venue,
                                             const std::string& ring_session,
                                             const std::string& cancellation_reason,
                                             const std::string& product_code,
                                             char buy_sell,
                                             int64_t price,
                                             uint32_t volume,
                                             uint16_t remaining_records = 0,
                                             const std::vector<MarketDataOrderLeg>& legs = {},
                                             uint32_t strategy_leg_count = 0,
                                             uint64_t time_of_event = 1000000ULL);

std::vector<uint8_t> buildIndicativeTradePriceMsg(uint64_t tradable_instrument_id,
                                                  const std::string& venue,
                                                  const std::string& ring_session,
                                                  uint8_t indicative_price_type,
                                                  int64_t indicative_trade_price,
                                                  uint64_t time_of_event = 1000000ULL);

std::vector<uint8_t> buildReferencePriceMsg(char category,
                                            const std::string& price_type,
                                            const std::string& price_status,
                                            uint32_t business_date,
                                            uint64_t instrument_id,
                                            const std::string& product_code,
                                            const std::string& currency_code,
                                            int64_t bid,
                                            int64_t price,
                                            int64_t ask,
                                            uint64_t time_of_event = 1000000ULL,
                                            bool use_alt_102_size = false);

std::vector<uint8_t> buildReferenceForwardCurvePriceMsg(uint32_t business_date,
                                                        const std::string& product_code,
                                                        const std::string& price_status,
                                                        const std::string& currency_code,
                                                        uint16_t remaining_records,
                                                        const std::vector<ForwardCurveRecord>& records,
                                                        uint64_t time_of_event = 1000000ULL);

std::vector<uint8_t> buildReferenceFxRateMsg(char category,
                                             const std::string& fx_type,
                                             uint32_t business_date,
                                             uint32_t maturity_date,
                                             const std::string& base_ccy,
                                             const std::string& target_ccy,
                                             int64_t conversion_rate);

std::vector<uint8_t> buildReferenceVolatilityPriceMsg(uint32_t business_date,
                                                      const std::string& contract_code,
                                                      uint32_t expiry_date,
                                                      uint16_t remaining_records,
                                                      const std::vector<VolatilityPointRecord>& records,
                                                      uint64_t time_of_event = 1000000ULL);

std::vector<uint8_t> buildReferenceAuctionPriceMsg(char category,
                                                   uint32_t business_date,
                                                   const std::string& commodity,
                                                   const std::string& session,
                                                   uint16_t bid_volume,
                                                   uint16_t ask_volume,
                                                   const std::vector<AuctionPriceTypeGroup>& price_types,
                                                   uint64_t time_of_event = 1000000ULL);

std::vector<uint8_t> buildOpenInterestMsg(uint32_t business_date,
                                          char type,
                                          uint64_t instrument_id,
                                          const std::string& product_code,
                                          const std::string& contract_code,
                                          char contract_type,
                                          uint32_t volume);

std::vector<uint8_t> buildOpenInterestBandMsg(uint32_t business_date,
                                              const std::string& product_code,
                                              const std::string& contract_code,
                                              char contract_type,
                                              const std::string& currency_code,
                                              const std::vector<OpenInterestDateBand>& bands);

std::vector<uint8_t> buildPositionBandMsg(uint32_t business_date,
                                          const std::string& product_code,
                                          const std::vector<PositionBandGroup>& long_bands,
                                          const std::vector<PositionBandGroup>& short_bands);

std::vector<uint8_t> buildWarrantBandMsg(uint32_t business_date,
                                         const std::string& type,
                                         const std::string& product_code,
                                         int64_t unreported_warrants,
                                         const std::vector<WarrantBandEntry>& bands);

std::vector<uint8_t> buildTradingVolumeMsg(uint32_t business_date,
                                           uint32_t trade_date,
                                           char calculation_type,
                                           uint64_t instrument_id,
                                           const std::string& product_code,
                                           const std::string& contract_code,
                                           char contract_type,
                                           uint32_t volume);

std::vector<uint8_t> buildWarehouseStockMovementMsg(uint32_t report_date,
                                                    const std::string& report_level,
                                                    uint16_t remaining_records,
                                                    const std::vector<WarehouseStockRecord>& records);

// XDP packet & event builders
std::vector<uint8_t> buildHeartbeatPayload(uint32_t seq_num, uint64_t send_time_ns = 1000000000ULL);
std::vector<uint8_t> buildXdpPacketPayload(uint32_t seq_num,
                                           uint64_t send_time_ns,
                                           const std::vector<std::vector<uint8_t>>& messages);

RawPacketEvent makeRawPacket(LogicalChannelIndex ch_idx,
                             uint16_t ch_id,
                             StreamRole role,
                             FeedLine line,
                             const std::vector<uint8_t>& xdp_payload,
                             uint64_t rx_hw_ns = 1000000000ULL,
                             uint32_t src_ip_be = 0x0100007Fu);

SequencedEvent makeSequencedMsgEvent(LogicalChannelIndex ch_idx,
                                     uint16_t ch_id,
                                     MessageSource src,
                                     uint32_t seq_num,
                                     const std::vector<uint8_t>& msg_bytes,
                                     uint64_t send_time_ns = 1000000000ULL);

// Ethernet (with optional 802.1Q / 802.1ad VLAN tags) + IPv4 (configurable IHL) + UDP frame builder
std::vector<uint8_t> buildEthernetIpv4UdpFrame(const std::string& src_ip,
                                               uint16_t src_port_host,
                                               const std::string& dst_ip,
                                               uint16_t dst_port_host,
                                               const std::vector<uint8_t>& udp_payload,
                                               const std::vector<uint16_t>& vlan_ethertypes = {},
                                               uint8_t ipv4_ihl_words = 5,
                                               size_t trailing_pad_or_fcs_bytes = 0);

// Builds a standard 6-channel loopback ReceiverConfig (RefData, GrowthRef, L1, L2, TradeReplay, DR)
// using 127.0.0.x unicast loopback addresses and ephemeral test ports.
ReceiverConfig makeStandardTestConfig(uint16_t base_port = 19200);

// Event capture sink for Layer 2 unit tests
struct CapturedEventSink final : public ISequencedEventSink {
    std::vector<SequencedEvent> events;

    bool tryPushSequencedEvent(const SequencedEvent& ev) noexcept override {
        events.push_back(ev);
        return true;
    }

    void clear() { events.clear(); }

    size_t countLifecycle(LifecycleAction act) const {
        size_t n = 0;
        for (const auto& e : events) {
            if (e.is_lifecycle_event && e.lifecycle_action == act) ++n;
        }
        return n;
    }

    size_t countMessages(uint16_t msg_type = 0) const {
        size_t n = 0;
        for (const auto& e : events) {
            if (!e.is_lifecycle_event && (msg_type == 0 || e.msg_type == msg_type)) ++n;
        }
        return n;
    }
};

} // namespace lme::md::test
