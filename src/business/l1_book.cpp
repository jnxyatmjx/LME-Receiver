#include "lme/business/l1_book.h"

#include <cstring>

namespace lme::md {

void L1TopBookBuilder::onChannelReset() noexcept {
    quotes_.clear();
    channel_stale_ = false;
}

void L1TopBookBuilder::onChannelStale() noexcept {
    channel_stale_ = true;
    for (auto& kv : quotes_) {
        kv.second.is_stale = true;
    }
}

void L1TopBookBuilder::onChannelRecovered() noexcept {
    channel_stale_ = false;
    for (auto& kv : quotes_) {
        kv.second.is_stale = false;
    }
}

void L1TopBookBuilder::onOrderBookClear(uint64_t tradable_instrument_id, uint64_t time_of_event) noexcept {
    L1Quote& q = quotes_[tradable_instrument_id];
    q.tradable_instrument_id = tradable_instrument_id;
    q.time_of_event = time_of_event;
    q.bid_price = kNullInt64;
    q.ask_price = kNullInt64;
    q.aggregate_bid_volume = 0;
    q.aggregate_ask_volume = 0;
    q.number_bid_explicit_orders = 0;
    q.bid_qty_explicit_orders = 0;
    q.number_ask_explicit_orders = 0;
    q.ask_qty_explicit_orders = 0;
    q.number_bid_implied_orders = 0;
    q.bid_qty_implied_orders = 0;
    q.number_ask_implied_orders = 0;
    q.ask_qty_implied_orders = 0;
    q.is_stale = channel_stale_;
}

bool L1TopBookBuilder::applyTopOfBook(const TopOfBookMsg& msg) noexcept {
    L1Quote& q = quotes_[msg.tradable_instrument_id];
    q.tradable_instrument_id = msg.tradable_instrument_id;
    q.time_of_event = msg.time_of_event;
    std::memcpy(q.trading_venue, msg.trading_venue, sizeof(q.trading_venue));
    q.bid_price = msg.bid_price;
    q.ask_price = msg.ask_price;
    q.aggregate_bid_volume = msg.aggregate_bid_volume;
    q.aggregate_ask_volume = msg.aggregate_ask_volume;
    q.number_bid_explicit_orders = msg.number_bid_explicit_orders;
    q.bid_qty_explicit_orders = msg.bid_qty_explicit_orders;
    q.number_ask_explicit_orders = msg.number_ask_explicit_orders;
    q.ask_qty_explicit_orders = msg.ask_qty_explicit_orders;
    q.number_bid_implied_orders = msg.number_bid_implied_orders;
    q.bid_qty_implied_orders = msg.bid_qty_implied_orders;
    q.number_ask_implied_orders = msg.number_ask_implied_orders;
    q.ask_qty_implied_orders = msg.ask_qty_implied_orders;
    // Full overwrite heals per-instrument top-of-book even after degraded L1 gap skip (DESIGN 10)
    q.is_stale = false;
    return true;
}

bool L1TopBookBuilder::onBookMessage(uint16_t msg_type,
                                     MessageSource /*src*/,
                                     const uint8_t* msg_bytes,
                                     uint16_t msg_size) noexcept {
    if (msg_type == kMsgTypeTopOfBook) {
        TopOfBookMsg decoded{};
        if (!decodeTopOfBook(msg_bytes, msg_size, decoded)) {
            return false;
        }
        return applyTopOfBook(decoded);
    }
    if (msg_type == kMsgTypeOrderBookClear) {
        OrderBookClearMsg clr{};
        if (!decodeOrderBookClear(msg_bytes, msg_size, clr)) {
            return false;
        }
        onOrderBookClear(clr.tradable_instrument_id, clr.time_of_event);
        return true;
    }
    return false;
}

const L1Quote* L1TopBookBuilder::findQuote(uint64_t tradable_instrument_id) const noexcept {
    auto it = quotes_.find(tradable_instrument_id);
    return (it != quotes_.end()) ? &it->second : nullptr;
}

} // namespace lme::md
