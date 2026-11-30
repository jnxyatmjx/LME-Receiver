#include "lme/business/l2_book.h"

#include <cstring>

namespace lme::md {

L2AggBookBuilder::L2AggBookBuilder(uint8_t max_depth)
    : max_depth_((max_depth == 0 || max_depth > kMaxL2Depth)
                     ? static_cast<uint8_t>(kMaxL2Depth)
                     : max_depth) {}

void L2AggBookBuilder::onChannelReset() noexcept {
    books_.clear();
    channel_stale_ = false;
}

void L2AggBookBuilder::onChannelStale() noexcept {
    channel_stale_ = true;
    for (auto& kv : books_) {
        kv.second.is_stale = true;
    }
}

void L2AggBookBuilder::onChannelRecovered() noexcept {
    channel_stale_ = false;
    for (auto& kv : books_) {
        kv.second.is_stale = false;
    }
}

void L2AggBookBuilder::onOrderBookClear(uint64_t tradable_instrument_id, uint64_t time_of_event) noexcept {
    L2Book& b = books_[tradable_instrument_id];
    b.tradable_instrument_id = tradable_instrument_id;
    b.last_time_of_event = time_of_event;
    b.bid_depth = 0;
    b.ask_depth = 0;
    b.bids.fill(L2PriceLevel{});
    b.asks.fill(L2PriceLevel{});
    b.is_stale = channel_stale_;
}

bool L2AggBookBuilder::applySingleEntry(L2Book& book, const AggBookEntry& entry, MessageSource src) const noexcept {
    if (entry.price_level < 1u || entry.price_level > max_depth_) {
        return false;
    }
    if (entry.buy_sell != 'B' && entry.buy_sell != 'S') {
        return false;
    }

    auto& side = (entry.buy_sell == 'B') ? book.bids : book.asks;
    uint8_t& depth = (entry.buy_sell == 'B') ? book.bid_depth : book.ask_depth;
    const uint8_t idx = static_cast<uint8_t>(entry.price_level - 1u);

    auto writeLevel = [&](uint8_t target_idx) noexcept {
        L2PriceLevel& lvl = side[target_idx];
        lvl.price = entry.price;
        lvl.aggregate_volume = entry.aggregate_volume;
        lvl.number_of_explicit_orders = entry.number_of_explicit_orders;
        lvl.total_qty_of_explicit_orders = entry.total_qty_of_explicit_orders;
        lvl.number_of_implied_orders = entry.number_of_implied_orders;
        lvl.total_qty_of_implied_orders = entry.total_qty_of_implied_orders;
    };

    if (entry.update_action == 0u) {
        // 0 = New: insert at idx (must not leave a gap above depth), shift [idx .. min(depth, max_depth-1)-1]
        // downward by 1 slot, and implicitly evict bottom slot if depth == max_depth_ (Interface Spec 7.5 & 7.6).
        if (idx > depth || isNullPrice(entry.price)) {
            return false;
        }
        const uint8_t capped = (depth < max_depth_) ? depth : static_cast<uint8_t>(max_depth_ - 1u);
        if (idx < capped) {
            std::memmove(&side[idx + 1u], &side[idx],
                         static_cast<size_t>(capped - idx) * sizeof(L2PriceLevel));
        }
        if (depth < max_depth_) {
            ++depth;
        }
        writeLevel(idx);
        return true;
    }

    if (entry.update_action == 1u) {
        // 1 = Change: in-place update of existing price level (Interface Spec 7.8 & 7.9).
        // Also supports sequential 1..N overwrite fill during RefreshSnapshot (DESIGN 7.3.2 item 4).
        if (isNullPrice(entry.price)) {
            return false;
        }
        if (src == MessageSource::RefreshSnapshot && idx == depth && depth < max_depth_) {
            ++depth;
            writeLevel(idx);
            return true;
        }
        if (idx >= depth) {
            return false;
        }
        if (src != MessageSource::RefreshSnapshot && side[idx].price != entry.price) {
            return false;
        }
        writeLevel(idx);
        return true;
    }

    if (entry.update_action == 2u) {
        // 2 = Delete: remove level idx and shift [idx+1 .. depth-1] upward by 1 slot (Interface Spec 7.7).
        if (idx >= depth) {
            return false;
        }
        if (idx + 1u < depth) {
            std::memmove(&side[idx], &side[idx + 1u],
                         static_cast<size_t>(depth - idx - 1u) * sizeof(L2PriceLevel));
        }
        side[depth - 1u] = L2PriceLevel{};
        --depth;
        return true;
    }

    return false;
}

bool L2AggBookBuilder::checkBookInvariants(const L2Book& book, uint8_t max_depth) noexcept {
    if (book.bid_depth > max_depth || book.ask_depth > max_depth || max_depth > kMaxL2Depth) {
        return false;
    }

    for (uint8_t i = 0; i < book.bid_depth; ++i) {
        const L2PriceLevel& lvl = book.bids[i];
        if (isNullPrice(lvl.price)) {
            return false;
        }
        if (lvl.total_qty_of_explicit_orders + lvl.total_qty_of_implied_orders != lvl.aggregate_volume) {
            return false;
        }
        // Bids must be strictly decreasing using 64-bit fixed-point integer comparison (never double!).
        if (i > 0 && !(book.bids[i - 1u].price > lvl.price)) {
            return false;
        }
    }

    for (uint8_t i = 0; i < book.ask_depth; ++i) {
        const L2PriceLevel& lvl = book.asks[i];
        if (isNullPrice(lvl.price)) {
            return false;
        }
        if (lvl.total_qty_of_explicit_orders + lvl.total_qty_of_implied_orders != lvl.aggregate_volume) {
            return false;
        }
        // Asks must be strictly increasing using 64-bit fixed-point integer comparison (never double!).
        if (i > 0 && !(book.asks[i - 1u].price < lvl.price)) {
            return false;
        }
    }

    return true;
}

bool L2AggBookBuilder::applyAggregateOrderBook(const AggregateOrderBookMsg& msg, MessageSource src) noexcept {
    L2Book& book = books_[msg.tradable_instrument_id];
    book.tradable_instrument_id = msg.tradable_instrument_id;

    // Never apply incremental 322 deltas on top of an already-corrupted/stale L2 book!
    if (book.is_stale && src != MessageSource::RefreshSnapshot) {
        return false;
    }

    for (uint8_t i = 0; i < msg.no_entries; ++i) {
        if (!applySingleEntry(book, msg.entries[i], src)) {
            book.is_stale = true;
            channel_stale_ = true;
            return false;
        }
    }

    if (!checkBookInvariants(book, max_depth_)) {
        book.is_stale = true;
        channel_stale_ = true;
        return false;
    }

    book.last_time_of_event = msg.time_of_event;
    if (!channel_stale_) {
        book.is_stale = false;
    }
    return true;
}

bool L2AggBookBuilder::onBookMessage(uint16_t msg_type,
                                     MessageSource src,
                                     const uint8_t* msg_bytes,
                                     uint16_t msg_size) noexcept {
    if (msg_type == kMsgTypeAggregateOrderBook) {
        AggregateOrderBookMsg decoded{};
        if (!decodeAggregateOrderBook(msg_bytes, msg_size, decoded)) {
            channel_stale_ = true;
            return false;
        }
        return applyAggregateOrderBook(decoded, src);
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

const L2Book* L2AggBookBuilder::findBook(uint64_t tradable_instrument_id) const noexcept {
    auto it = books_.find(tradable_instrument_id);
    return (it != books_.end()) ? &it->second : nullptr;
}

} // namespace lme::md
