#pragma once

#include "lme/business/decode.h"
#include "lme/common.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <unordered_map>

namespace lme::md {

inline constexpr size_t kMaxL2Depth = 15;

struct L2PriceLevel {
    int64_t  price = kNullInt64;
    uint64_t aggregate_volume = 0;
    uint32_t number_of_explicit_orders = 0;
    uint64_t total_qty_of_explicit_orders = 0;
    uint32_t number_of_implied_orders = 0;
    uint64_t total_qty_of_implied_orders = 0;
};

struct L2Book {
    uint64_t tradable_instrument_id = 0;
    uint64_t last_time_of_event = 0;
    uint8_t  bid_depth = 0; // 0 .. max_depth (<= 15)
    uint8_t  ask_depth = 0; // 0 .. max_depth (<= 15)
    bool     is_stale = false;
    std::array<L2PriceLevel, kMaxL2Depth> bids{};
    std::array<L2PriceLevel, kMaxL2Depth> asks{};
};

// Level 2 15-Level Aggregate Order Book builder implementing IOrderBookBuilder (DESIGN 7.3.2 & Spec Ch. 7).
// Strictly applies multi-entry 322 messages in sequence with implicit downward shift/eviction on New (0),
// in-place bounds & price checked update on Change (1), implicit upward shift on Delete (2),
// RFS snapshot fill (1..N), 327 Order Book Clear, and O(1) post-message invariant self-checking.
class L2AggBookBuilder final : public IOrderBookBuilder {
public:
    explicit L2AggBookBuilder(uint8_t max_depth = static_cast<uint8_t>(kMaxL2Depth));
    ~L2AggBookBuilder() override = default;

    void onChannelReset() noexcept override;
    void onChannelStale() noexcept override;
    void onChannelRecovered() noexcept;
    void onOrderBookClear(uint64_t tradable_instrument_id, uint64_t time_of_event) noexcept override;
    bool onBookMessage(uint16_t msg_type,
                       MessageSource src,
                       const uint8_t* msg_bytes,
                       uint16_t msg_size) noexcept override;

    bool applyAggregateOrderBook(const AggregateOrderBookMsg& msg, MessageSource src) noexcept;
    static bool checkBookInvariants(const L2Book& book, uint8_t max_depth = static_cast<uint8_t>(kMaxL2Depth)) noexcept;

    const L2Book* findBook(uint64_t tradable_instrument_id) const noexcept;
    size_t instrumentCount() const noexcept { return books_.size(); }
    bool isChannelStale() const noexcept { return channel_stale_; }
    uint8_t maxDepth() const noexcept { return max_depth_; }

private:
    bool applySingleEntry(L2Book& book, const AggBookEntry& entry, MessageSource src) const noexcept;

    const uint8_t                        max_depth_;
    std::unordered_map<uint64_t, L2Book> books_;
    bool                                 channel_stale_ = false;
};

} // namespace lme::md
