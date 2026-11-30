#pragma once

#include "lme/business/decode.h"

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace lme::md {

// Composite 5-tuple deduplication key for Market Data Trade (341) across L1 (111), L2 (112),
// and TradeReplay (614) channels (DESIGN 7.3.3 item 1 / Interface Spec 3.7.1 & Appendix G 15.1):
//   (TradingVenue, TradableInstrumentID, MatchID, TradeCancelFlag, TradeAtReferencePriceType)
//
// KNOWN CAVEAT (SUMMARY section 8 item 3):
// If a single MatchID ever legitimately covered multiple distinct trades for the SAME
// TradableInstrumentID with identical Venue, TradeCancelFlag, and TradeAtReferencePriceType,
// this 5-tuple key (which omits Price/Volume/SubType) would over-deduplicate and drop later fills.
// However, per Interface Spec 3.7.1 ("when an incoming order matches against multiple resting orders
// one Market Data Trade message is generated for each matched trade") and Section 8.8 Example 6
// (where each matched pair carries its own distinct MatchID, e.g. 7766 / 7767 / 7768), each matched
// trade has a unique MatchID, while TradeCancelFlag=1 and TaS/TaR 'D' -> 'S' price substitution
// vary the 4th and 5th tuple fields respectively. Therefore, the 5-tuple is used as designed.
struct TradeDedupKey {
    char     trading_venue[2]{' ', ' '};
    uint64_t tradable_instrument_id = 0;
    uint64_t match_id = 0;
    uint8_t  trade_cancel_flag = 0;
    char     trade_at_reference_price_type = ' ';

    bool operator==(const TradeDedupKey& o) const noexcept {
        return trading_venue[0] == o.trading_venue[0] &&
               trading_venue[1] == o.trading_venue[1] &&
               tradable_instrument_id == o.tradable_instrument_id &&
               match_id == o.match_id &&
               trade_cancel_flag == o.trade_cancel_flag &&
               trade_at_reference_price_type == o.trade_at_reference_price_type;
    }
};

struct TradeDedupKeyHash {
    size_t operator()(const TradeDedupKey& k) const noexcept {
        uint64_t h = k.tradable_instrument_id ^ (k.match_id * 0x9e3779b97f4a7c15ULL);
        uint64_t meta = static_cast<uint8_t>(k.trading_venue[0]) |
                        (static_cast<uint64_t>(static_cast<uint8_t>(k.trading_venue[1])) << 8) |
                        (static_cast<uint64_t>(k.trade_cancel_flag) << 16) |
                        (static_cast<uint64_t>(static_cast<uint8_t>(k.trade_at_reference_price_type)) << 24);
        h ^= meta * 0xbf58476d1ce4e5b9ULL;
        h ^= h >> 30;
        h *= 0xbf58476d1ce4e5b9ULL;
        h ^= h >> 27;
        return static_cast<size_t>(h);
    }
};

struct TradeRecord {
    uint64_t                      time_of_event = 0;
    uint64_t                      tradable_instrument_id = 0;
    char                          trading_venue[3]{};
    uint64_t                      matched_time = kNullUint64;
    char                          ring_session[3]{};
    uint8_t                       trade_cancel_flag = 0;
    int64_t                       price = kNullInt64;
    uint32_t                      volume = kNullUint32;
    uint64_t                      match_id = 0;
    char                          trade_at_reference_price_type = ' ';
    uint8_t                       sub_type_of_trade = 0;
    uint32_t                      strategy_leg_count = 0;
    std::vector<TradeLegRecord>   legs;
};

// Idempotent intraday Market Data Trade (341) deduplicator & fragment assembler.
class TradeDeduplicator {
public:
    enum class ProcessStatus : uint8_t {
        AcceptedUnique     = 0,
        DroppedDuplicate   = 1,
        FragmentBuffered   = 2,
        InvalidFragment    = 3
    };

    TradeDeduplicator() = default;

    ProcessStatus processTradeMessage(LogicalChannelIndex ch_idx,
                                      const MarketDataTradeMsg& msg,
                                      TradeRecord& out_record);

    void clear();

    size_t uniqueTradeCount() const noexcept { return seen_.size(); }
    uint64_t duplicateDroppedCount() const noexcept { return duplicates_dropped_; }

private:
    static TradeDedupKey makeKey(const MarketDataTradeMsg& msg) noexcept;

    std::unordered_set<TradeDedupKey, TradeDedupKeyHash>                   seen_;
    std::unordered_map<uint32_t, FragmentReassembler<TradeLegRecord>>      frag_by_channel_;
    uint64_t                                                               duplicates_dropped_ = 0;
};

} // namespace lme::md
