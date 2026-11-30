#pragma once

#include "lme/business/decode.h"
#include "lme/common.h"

#include <cstdint>
#include <unordered_map>

namespace lme::md {

struct L1Quote {
    uint64_t tradable_instrument_id = 0;
    uint64_t time_of_event = 0;
    char     trading_venue[3]{};
    int64_t  bid_price = kNullInt64;
    int64_t  ask_price = kNullInt64;
    uint64_t aggregate_bid_volume = 0;
    uint64_t aggregate_ask_volume = 0;
    uint32_t number_bid_explicit_orders = 0;
    uint64_t bid_qty_explicit_orders = 0;
    uint32_t number_ask_explicit_orders = 0;
    uint64_t ask_qty_explicit_orders = 0;
    uint32_t number_bid_implied_orders = 0;
    uint64_t bid_qty_implied_orders = 0;
    uint32_t number_ask_implied_orders = 0;
    uint64_t ask_qty_implied_orders = 0;
    bool     is_stale = false;

    bool hasBid() const noexcept { return !isNullPrice(bid_price); }
    bool hasAsk() const noexcept { return !isNullPrice(ask_price); }
};

// Level 1 Top-of-Book builder implementing IOrderBookBuilder (DESIGN 2.3.4 & 7.3.1).
// Handles Top Of Book (321) full-overwrite updates and Order Book Clear (327).
class L1TopBookBuilder final : public IOrderBookBuilder {
public:
    L1TopBookBuilder() = default;
    ~L1TopBookBuilder() override = default;

    void onChannelReset() noexcept override;
    void onChannelStale() noexcept override;
    void onChannelRecovered() noexcept;
    void onOrderBookClear(uint64_t tradable_instrument_id, uint64_t time_of_event) noexcept override;
    bool onBookMessage(uint16_t msg_type,
                       MessageSource src,
                       const uint8_t* msg_bytes,
                       uint16_t msg_size) noexcept override;

    bool applyTopOfBook(const TopOfBookMsg& msg) noexcept;

    const L1Quote* findQuote(uint64_t tradable_instrument_id) const noexcept;
    size_t instrumentCount() const noexcept { return quotes_.size(); }
    bool isChannelStale() const noexcept { return channel_stale_; }

private:
    std::unordered_map<uint64_t, L1Quote> quotes_;
    bool                                  channel_stale_ = false;
};

} // namespace lme::md
