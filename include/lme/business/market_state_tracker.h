#pragma once

#include "lme/business/decode.h"
#include "lme/business/ref_data_store.h"
#include "lme/common.h"

#include <cstdint>
#include <string>
#include <unordered_map>

namespace lme::md {

struct InstrumentMarketState {
    uint64_t            tradable_instrument_id = 0;
    std::string         contract_code;
    LogicalChannelIndex source_channel_idx = kInvalidChannelIndex;
    uint8_t             trading_state = 0;             // 1=Pre-Open, 2=Open, 3=Post Trade, 4=Close, 6=Technical Halt
    char                trading_state_condition = ' '; // 'P'=Pause, 'H'=Halt, ' '=Active
    char                timetable_control_type = ' ';
    uint64_t            time_of_event = 0;
    uint64_t            start_time = 0;
    uint64_t            end_time = 0;
    bool                has_instrument_override_312 = false;
};

struct ContractMarketState {
    std::string         contract_code;
    LogicalChannelIndex source_channel_idx = kInvalidChannelIndex;
    uint8_t             trading_state = 0;
    char                trading_state_condition = ' ';
    uint64_t            time_of_event = 0;
    uint64_t            start_time = 0;
    uint64_t            end_time = 0;
};

// Tracks Market State - Contract (311) and Market State - Instrument (312) (DESIGN 7.2 item 2).
// Enforces LME's strict 312-overrides-311 rule (Interface Spec 4.2.3 & 6.4.3.1): once an instrument
// receives a 312 (realtime or snapshot, including identical TimeOfEvent), subsequent 311 messages
// for its parent ContractCode are permanently ignored for that instrument until reset.
class MarketStateTracker {
public:
    MarketStateTracker() = default;

    void onContractState(LogicalChannelIndex ch_idx,
                         const MarketStateContractMsg& msg,
                         const RefDataStore& ref_store);

    void onInstrumentState(LogicalChannelIndex ch_idx,
                           const MarketStateInstrumentMsg& msg,
                           const RefDataStore& ref_store);

    // Ensures newly registered RefData instruments inherit any already-received 311 contract state
    // if they do not have a 312 override.
    void onInstrumentRegistered(uint64_t tradable_instrument_id, const std::string& contract_code);

    // Full-market reset (Sequence Reset 100 on realtime stream, DRStatus=1, or UPSTREAM_BLACKOUT):
    // clears ALL contract states, instrument states, and 312-override flags across all instruments.
    void resetAll();

    // Single-channel RFS reset: clears ONLY states and 312-override flags owned by ch_idx.
    void resetChannel(LogicalChannelIndex ch_idx);

    const InstrumentMarketState* findInstrumentState(uint64_t tradable_instrument_id) const;
    const ContractMarketState* findContractState(const std::string& contract_code) const;

    static constexpr bool isTechnicalHalt(uint8_t trading_state, char condition) noexcept {
        return trading_state == 6u || condition == 'H';
    }
    static constexpr bool isTradePause(char condition) noexcept {
        return condition == 'P';
    }

private:
    std::unordered_map<std::string, ContractMarketState> contract_states_;
    std::unordered_map<uint64_t, InstrumentMarketState>  instrument_states_;
};

} // namespace lme::md
