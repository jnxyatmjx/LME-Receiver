#include "lme/business/ref_data_store.h"

#include <algorithm>
#include <cstring>

namespace lme::md {

const std::vector<uint64_t> RefDataStore::kEmptyVec_{};

void RefDataStore::linkContractInstrument(const std::string& contract_code, uint64_t inst_id) {
    if (contract_code.empty()) {
        return;
    }
    auto& vec = contract_to_instruments_[contract_code];
    if (std::find(vec.begin(), vec.end(), inst_id) == vec.end()) {
        vec.push_back(inst_id);
    }
}

void RefDataStore::updateMergedMapping(uint64_t inst_id, uint64_t old_merged_id, uint64_t new_merged_id) {
    if (!isNullUint64(old_merged_id) && old_merged_id != new_merged_id) {
        merged_forward_.erase(inst_id);
        auto it = merged_reverse_.find(old_merged_id);
        if (it != merged_reverse_.end()) {
            auto& v = it->second;
            v.erase(std::remove(v.begin(), v.end(), inst_id), v.end());
            if (v.empty()) {
                merged_reverse_.erase(it);
            }
        }
    }

    if (!isNullUint64(new_merged_id)) {
        merged_forward_[inst_id] = new_merged_id;
        auto& rev = merged_reverse_[new_merged_id];
        if (std::find(rev.begin(), rev.end(), inst_id) == rev.end()) {
            rev.push_back(inst_id);
        }
    }
}

void RefDataStore::onContractDef(LogicalChannelIndex ch_idx, const ContractDefMsg& msg) {
    std::string code(msg.contract_code);
    ContractMeta& meta = contracts_[code];
    meta.source_channel_idx = ch_idx;
    meta.def = msg;
}

void RefDataStore::onOutrightDef(LogicalChannelIndex ch_idx, const OutrightDefMsg& msg) {
    InstrumentMeta& m = instruments_[msg.tradable_instrument_id];
    const uint64_t old_merged = m.merged_tradable_instrument_id;
    if (!m.has_definition) {
        m.has_definition = true;
        ++defined_instrument_count_;
    }
    m.source_channel_idx = ch_idx;
    m.tradable_instrument_id = msg.tradable_instrument_id;
    m.merged_tradable_instrument_id = msg.merged_tradable_instrument_id;
    m.linked_tradable_instrument_id = msg.linked_tradable_instrument_id;
    m.is_strategy = false;
    m.contract_code = msg.contract_code;
    m.product_code = msg.product_code;
    m.trading_currency = msg.trading_currency;
    m.prompt_date_label = msg.prompt_date_label;
    m.price_code = msg.price_code;
    m.isin = msg.isin;
    m.cfi_code = msg.cfi_code;
    m.market_code = msg.market_code;
    m.market_segment_code = msg.market_segment_code;
    m.contract_type = msg.contract_type;
    m.prompt_type = msg.prompt_type;
    m.strike_price = msg.strike_price;
    m.option_type = msg.option_type;
    m.exercise_style = msg.exercise_style;
    m.expiry_date = msg.expiry_date;
    m.last_trading_date = msg.last_trading_date;
    m.tick_size_id = msg.tick_size_id;
    m.lot_size = msg.lot_size;
    m.strategy_type_code = 0;
    m.strategy_legs.clear();

    linkContractInstrument(m.contract_code, msg.tradable_instrument_id);
    updateMergedMapping(msg.tradable_instrument_id, old_merged, msg.merged_tradable_instrument_id);
}

void RefDataStore::onStrategyDef(LogicalChannelIndex ch_idx, const StrategyDefMsg& msg) {
    InstrumentMeta& m = instruments_[msg.tradable_instrument_id];
    const uint64_t old_merged = m.merged_tradable_instrument_id;
    if (!m.has_definition) {
        m.has_definition = true;
        ++defined_instrument_count_;
    }
    m.source_channel_idx = ch_idx;
    m.tradable_instrument_id = msg.tradable_instrument_id;
    m.merged_tradable_instrument_id = msg.merged_tradable_instrument_id;
    m.linked_tradable_instrument_id = kNullUint64;
    m.is_strategy = true;
    m.contract_code = msg.contract_code;
    m.product_code = msg.product_code;
    m.trading_currency = msg.trading_currency;
    m.prompt_date_label.clear();
    m.price_code = msg.price_code;
    m.isin.clear();
    m.cfi_code.clear();
    m.market_code = msg.market_code;
    m.market_segment_code = msg.market_segment_code;
    m.contract_type = msg.contract_type;
    m.prompt_type = ' ';
    m.strike_price = kNullInt64;
    m.option_type = ' ';
    m.exercise_style = msg.exercise_style;
    m.expiry_date = 0;
    m.last_trading_date = msg.last_trading_date;
    m.tick_size_id = msg.tick_size_id;
    m.lot_size = msg.lot_size;
    m.strategy_type_code = msg.strategy_type_code;
    m.strategy_legs.assign(msg.legs.begin(), msg.legs.begin() + msg.strategy_leg_count);

    linkContractInstrument(m.contract_code, msg.tradable_instrument_id);
    updateMergedMapping(msg.tradable_instrument_id, old_merged, msg.merged_tradable_instrument_id);
}

void RefDataStore::onPriceLimits(LogicalChannelIndex ch_idx, const PriceLimitsMsg& msg) {
    InstrumentMeta& m = instruments_[msg.tradable_instrument_id];
    if (m.source_channel_idx == kInvalidChannelIndex) {
        m.source_channel_idx = ch_idx;
    }
    m.tradable_instrument_id = msg.tradable_instrument_id;
    m.has_price_limits = true;
    m.upper_price_limit = msg.upper_price_limit;
    m.lower_price_limit = msg.lower_price_limit;
    m.price_limit_tx_time = msg.transaction_time;
}

const InstrumentDefRecord& RefDataStore::onInstrumentDef(LogicalChannelIndex ch_idx,
                                                         uint64_t pkt_send_time_ns,
                                                         const InstrumentDefMsg& msg) {
    InstrumentDefRecord& rec = instrument_defs_[msg.instrument_id];
    rec.source_channel_idx = ch_idx;
    rec.pkt_send_time_ns = pkt_send_time_ns;
    rec.def = msg;
    return rec;
}

const TradableInstrumentDefRecord* RefDataStore::onTradableInstrumentDef(LogicalChannelIndex ch_idx,
                                                                         uint64_t pkt_send_time_ns,
                                                                         const TradableInstrumentDefMsg& msg) {
    std::vector<StrategyLegDef> assembled_legs;
    const uint32_t ch_key = static_cast<uint32_t>(ch_idx);

    if (msg.record_count > 0 || msg.remaining_records > 0) {
        TradableDefFragState& fs = frag_304_by_channel_[ch_key];
        if (fs.reassembler.isActive() && fs.tradable_instrument_id != msg.tradable_instrument_id) {
            fs.reassembler.reset();
        }
        fs.tradable_instrument_id = msg.tradable_instrument_id;
        const auto st = fs.reassembler.pushFragment(msg.remaining_records, msg.record_count, msg.legs.data());
        if (st != FragmentReassembler<StrategyLegDef>::Status::Complete) {
            return nullptr;
        }
        assembled_legs = fs.reassembler.completedRecords();
        if (msg.strategy_leg_count != assembled_legs.size()) {
            return nullptr;
        }
    } else {
        auto it_fs = frag_304_by_channel_.find(ch_key);
        if (it_fs != frag_304_by_channel_.end() && it_fs->second.reassembler.isActive()) {
            it_fs->second.reassembler.reset();
        }
        if (msg.strategy_leg_count != 0) {
            return nullptr;
        }
    }

    TradableInstrumentDefRecord& rec = non_elec_tradable_defs_[msg.tradable_instrument_id];
    rec.source_channel_idx = ch_idx;
    rec.pkt_send_time_ns = pkt_send_time_ns;
    rec.tradable_instrument_id = msg.tradable_instrument_id;
    rec.instrument_id = msg.instrument_id;
    std::memcpy(rec.trading_venue, msg.trading_venue, sizeof(rec.trading_venue));
    rec.business_days_to_expiry = msg.business_days_to_expiry;
    rec.last_trading_date = msg.last_trading_date;
    rec.tick_size_id = msg.tick_size_id;
    std::memcpy(rec.contract_code, msg.contract_code, sizeof(rec.contract_code));
    rec.contract_type = msg.contract_type;
    rec.instrument_type = msg.instrument_type;
    std::memcpy(rec.trading_currency, msg.trading_currency, sizeof(rec.trading_currency));
    std::memcpy(rec.market_code, msg.market_code, sizeof(rec.market_code));
    std::memcpy(rec.market_segment_code, msg.market_segment_code, sizeof(rec.market_segment_code));
    std::memcpy(rec.product_code, msg.product_code, sizeof(rec.product_code));
    rec.underlying_tradable_instrument_id = msg.underlying_tradable_instrument_id;
    rec.settlement_date = msg.settlement_date;
    rec.expiry_date = msg.expiry_date;
    rec.option_type = msg.option_type;
    rec.strike_price = msg.strike_price;
    std::memcpy(rec.cfi_code, msg.cfi_code, sizeof(rec.cfi_code));
    std::memcpy(rec.isin, msg.isin, sizeof(rec.isin));
    rec.trade_at_reference = msg.trade_at_reference;
    std::memcpy(rec.price_code, msg.price_code, sizeof(rec.price_code));
    std::memcpy(rec.prompt_date_label, msg.prompt_date_label, sizeof(rec.prompt_date_label));
    rec.prompt_type = msg.prompt_type;
    rec.option_strike_relative_position = msg.option_strike_relative_position;
    rec.strategy_type_code = msg.strategy_type_code;
    rec.strategy_leg_count = msg.strategy_leg_count;
    rec.legs = std::move(assembled_legs);
    return &rec;
}

void RefDataStore::clearAll() {
    contracts_.clear();
    instruments_.clear();
    contract_to_instruments_.clear();
    merged_forward_.clear();
    merged_reverse_.clear();
    instrument_defs_.clear();
    non_elec_tradable_defs_.clear();
    frag_304_by_channel_.clear();
    defined_instrument_count_ = 0;
}

void RefDataStore::rebuildIndices() {
    contract_to_instruments_.clear();
    merged_forward_.clear();
    merged_reverse_.clear();
    defined_instrument_count_ = 0;

    for (const auto& kv : instruments_) {
        const InstrumentMeta& m = kv.second;
        if (m.has_definition) {
            ++defined_instrument_count_;
        }
        linkContractInstrument(m.contract_code, m.tradable_instrument_id);
        if (!isNullUint64(m.merged_tradable_instrument_id)) {
            merged_forward_[m.tradable_instrument_id] = m.merged_tradable_instrument_id;
            merged_reverse_[m.merged_tradable_instrument_id].push_back(m.tradable_instrument_id);
        }
    }
}

void RefDataStore::clearChannel(LogicalChannelIndex ch_idx) {
    for (auto it = contracts_.begin(); it != contracts_.end();) {
        if (it->second.source_channel_idx == ch_idx) {
            it = contracts_.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = instruments_.begin(); it != instruments_.end();) {
        if (it->second.source_channel_idx == ch_idx) {
            it = instruments_.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = instrument_defs_.begin(); it != instrument_defs_.end();) {
        if (it->second.source_channel_idx == ch_idx) {
            it = instrument_defs_.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = non_elec_tradable_defs_.begin(); it != non_elec_tradable_defs_.end();) {
        if (it->second.source_channel_idx == ch_idx) {
            it = non_elec_tradable_defs_.erase(it);
        } else {
            ++it;
        }
    }
    frag_304_by_channel_.erase(static_cast<uint32_t>(ch_idx));
    rebuildIndices();
}

const ContractMeta* RefDataStore::findContract(const std::string& contract_code) const {
    auto it = contracts_.find(contract_code);
    return (it != contracts_.end()) ? &it->second : nullptr;
}

const InstrumentMeta* RefDataStore::findInstrument(uint64_t tradable_instrument_id) const {
    auto it = instruments_.find(tradable_instrument_id);
    return (it != instruments_.end()) ? &it->second : nullptr;
}

const InstrumentDefRecord* RefDataStore::findInstrumentDef(uint64_t instrument_id) const {
    auto it = instrument_defs_.find(instrument_id);
    return (it != instrument_defs_.end()) ? &it->second : nullptr;
}

const TradableInstrumentDefRecord* RefDataStore::findNonElectronicTradableInstrument(
    uint64_t tradable_instrument_id) const {
    auto it = non_elec_tradable_defs_.find(tradable_instrument_id);
    return (it != non_elec_tradable_defs_.end()) ? &it->second : nullptr;
}

uint64_t RefDataStore::resolveActiveInstrumentId(uint64_t tradable_instrument_id) const {
    auto it = merged_forward_.find(tradable_instrument_id);
    return (it != merged_forward_.end()) ? it->second : tradable_instrument_id;
}

std::vector<uint64_t> RefDataStore::getMergedConstituents(uint64_t merged_id) const {
    auto it = merged_reverse_.find(merged_id);
    return (it != merged_reverse_.end()) ? it->second : std::vector<uint64_t>{};
}

const std::vector<uint64_t>& RefDataStore::getInstrumentsForContract(const std::string& contract_code) const {
    auto it = contract_to_instruments_.find(contract_code);
    return (it != contract_to_instruments_.end()) ? it->second : kEmptyVec_;
}

} // namespace lme::md
