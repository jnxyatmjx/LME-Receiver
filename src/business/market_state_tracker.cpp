#include "lme/business/market_state_tracker.h"

namespace lme::md {

void MarketStateTracker::onContractState(LogicalChannelIndex ch_idx,
                                         const MarketStateContractMsg& msg,
                                         const RefDataStore& ref_store) {
    std::string code(msg.contract_code);
    ContractMarketState& cs = contract_states_[code];
    cs.contract_code = code;
    cs.source_channel_idx = ch_idx;
    cs.trading_state = msg.trading_state;
    cs.trading_state_condition = msg.trading_state_condition;
    cs.time_of_event = msg.time_of_event;
    cs.start_time = msg.start_time;
    cs.end_time = msg.end_time;

    // Propagate 311 ONLY to instruments under ContractCode that have NOT received a 312 override today!
    const auto& inst_ids = ref_store.getInstrumentsForContract(code);
    for (uint64_t inst_id : inst_ids) {
        InstrumentMarketState& is = instrument_states_[inst_id];
        if (is.has_instrument_override_312) {
            continue;
        }
        is.tradable_instrument_id = inst_id;
        is.contract_code = code;
        is.source_channel_idx = ch_idx;
        is.trading_state = msg.trading_state;
        is.trading_state_condition = msg.trading_state_condition;
        is.timetable_control_type = ' ';
        is.time_of_event = msg.time_of_event;
        is.start_time = msg.start_time;
        is.end_time = msg.end_time;
    }

    // Also update any already-tracked instrument state entry carrying this contract_code without 312.
    for (auto& kv : instrument_states_) {
        InstrumentMarketState& is = kv.second;
        if (!is.has_instrument_override_312 && is.contract_code == code) {
            is.source_channel_idx = ch_idx;
            is.trading_state = msg.trading_state;
            is.trading_state_condition = msg.trading_state_condition;
            is.time_of_event = msg.time_of_event;
            is.start_time = msg.start_time;
            is.end_time = msg.end_time;
        }
    }
}

void MarketStateTracker::onInstrumentState(LogicalChannelIndex ch_idx,
                                           const MarketStateInstrumentMsg& msg,
                                           const RefDataStore& ref_store) {
    InstrumentMarketState& is = instrument_states_[msg.tradable_instrument_id];
    is.tradable_instrument_id = msg.tradable_instrument_id;
    if (is.contract_code.empty()) {
        if (const InstrumentMeta* meta = ref_store.findInstrument(msg.tradable_instrument_id)) {
            is.contract_code = meta->contract_code;
        }
    }
    is.source_channel_idx = ch_idx;
    is.trading_state = msg.trading_state;
    is.trading_state_condition = msg.trading_state_condition;
    is.timetable_control_type = msg.timetable_control_type;
    is.time_of_event = msg.time_of_event;
    is.start_time = msg.start_time;
    is.end_time = msg.end_time;
    // Interface Spec 4.2.3 & 6.4.3.1: once 312 is received for an instrument, ignore all parent 311s
    // for that instrument for the rest of the day!
    is.has_instrument_override_312 = true;
}

void MarketStateTracker::onInstrumentRegistered(uint64_t tradable_instrument_id,
                                                const std::string& contract_code) {
    auto it_inst = instrument_states_.find(tradable_instrument_id);
    if (it_inst != instrument_states_.end()) {
        if (it_inst->second.contract_code.empty()) {
            it_inst->second.contract_code = contract_code;
        }
        if (it_inst->second.has_instrument_override_312) {
            return;
        }
    }

    auto it_c = contract_states_.find(contract_code);
    if (it_c == contract_states_.end()) {
        return;
    }

    const ContractMarketState& cs = it_c->second;
    InstrumentMarketState& is = instrument_states_[tradable_instrument_id];
    is.tradable_instrument_id = tradable_instrument_id;
    is.contract_code = contract_code;
    is.source_channel_idx = cs.source_channel_idx;
    is.trading_state = cs.trading_state;
    is.trading_state_condition = cs.trading_state_condition;
    is.time_of_event = cs.time_of_event;
    is.start_time = cs.start_time;
    is.end_time = cs.end_time;
}

void MarketStateTracker::resetAll() {
    contract_states_.clear();
    instrument_states_.clear();
}

void MarketStateTracker::resetChannel(LogicalChannelIndex ch_idx) {
    for (auto it = contract_states_.begin(); it != contract_states_.end();) {
        if (it->second.source_channel_idx == ch_idx) {
            it = contract_states_.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = instrument_states_.begin(); it != instrument_states_.end();) {
        if (it->second.source_channel_idx == ch_idx) {
            it = instrument_states_.erase(it);
        } else {
            ++it;
        }
    }
}

const InstrumentMarketState* MarketStateTracker::findInstrumentState(uint64_t tradable_instrument_id) const {
    auto it = instrument_states_.find(tradable_instrument_id);
    return (it != instrument_states_.end()) ? &it->second : nullptr;
}

const ContractMarketState* MarketStateTracker::findContractState(const std::string& contract_code) const {
    auto it = contract_states_.find(contract_code);
    return (it != contract_states_.end()) ? &it->second : nullptr;
}

} // namespace lme::md
