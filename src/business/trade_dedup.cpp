#include "lme/business/trade_dedup.h"

#include <cstring>

namespace lme::md {

TradeDedupKey TradeDeduplicator::makeKey(const MarketDataTradeMsg& msg) noexcept {
    TradeDedupKey k{};
    k.trading_venue[0] = (msg.trading_venue[0] != '\0') ? msg.trading_venue[0] : ' ';
    k.trading_venue[1] = (msg.trading_venue[0] != '\0' && msg.trading_venue[1] != '\0') ? msg.trading_venue[1] : ' ';
    k.tradable_instrument_id = msg.tradable_instrument_id;
    k.match_id = msg.match_id;
    k.trade_cancel_flag = msg.trade_cancel_flag;
    k.trade_at_reference_price_type =
        (msg.trade_at_reference_price_type == '\0') ? ' ' : msg.trade_at_reference_price_type;
    return k;
}

TradeDeduplicator::ProcessStatus TradeDeduplicator::processTradeMessage(LogicalChannelIndex ch_idx,
                                                                        const MarketDataTradeMsg& msg,
                                                                        TradeRecord& out_record) {
    // Handle fragmented non-electronic strategy 341 messages (RemainingRecords / RecordCount).
    // For electronic venue ('EL'), RecordCount == 0 and RemainingRecords == 0 (single complete message).
    std::vector<TradeLegRecord> assembled_legs;
    if (msg.record_count > 0 || msg.remaining_records > 0) {
        auto& assembler = frag_by_channel_[static_cast<uint32_t>(ch_idx)];
        const auto st = assembler.pushFragment(msg.remaining_records, msg.record_count, msg.legs.data());
        if (st == FragmentReassembler<TradeLegRecord>::Status::Invalid) {
            return ProcessStatus::InvalidFragment;
        }
        if (st == FragmentReassembler<TradeLegRecord>::Status::Accumulating) {
            return ProcessStatus::FragmentBuffered;
        }
        assembled_legs = assembler.completedRecords();
    }

    // Apply 5-tuple deduplication key (see TradeDedupKey header comment for SUMMARY 8.3 caveat).
    const TradeDedupKey key = makeKey(msg);
    if (!seen_.insert(key).second) {
        ++duplicates_dropped_;
        return ProcessStatus::DroppedDuplicate;
    }

    out_record.time_of_event = msg.time_of_event;
    out_record.tradable_instrument_id = msg.tradable_instrument_id;
    std::memcpy(out_record.trading_venue, msg.trading_venue, sizeof(out_record.trading_venue));
    out_record.matched_time = msg.matched_time;
    std::memcpy(out_record.ring_session, msg.ring_session, sizeof(out_record.ring_session));
    out_record.trade_cancel_flag = msg.trade_cancel_flag;
    out_record.price = msg.price;
    out_record.volume = msg.volume;
    out_record.match_id = msg.match_id;
    out_record.trade_at_reference_price_type = msg.trade_at_reference_price_type;
    out_record.sub_type_of_trade = msg.sub_type_of_trade;
    out_record.strategy_leg_count = msg.strategy_leg_count;
    out_record.legs = std::move(assembled_legs);

    return ProcessStatus::AcceptedUnique;
}

void TradeDeduplicator::clear() {
    seen_.clear();
    frag_by_channel_.clear();
    duplicates_dropped_ = 0;
}

} // namespace lme::md
