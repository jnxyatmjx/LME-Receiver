#pragma once

#include "lme/business/decode.h"
#include "lme/common.h"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace lme::md {

struct ContractMeta {
    LogicalChannelIndex source_channel_idx = kInvalidChannelIndex;
    ContractDefMsg      def{};
};

struct InstrumentMeta {
    LogicalChannelIndex           source_channel_idx = kInvalidChannelIndex;
    uint64_t                      tradable_instrument_id = 0;
    uint64_t                      merged_tradable_instrument_id = kNullUint64;
    uint64_t                      linked_tradable_instrument_id = kNullUint64;
    bool                          is_strategy = false;
    bool                          has_definition = false; // false if 305 arrived before 301/302
    bool                          has_price_limits = false;
    std::string                   contract_code;
    std::string                   product_code;
    std::string                   trading_currency;
    std::string                   prompt_date_label;
    std::string                   price_code;
    std::string                   isin;
    std::string                   cfi_code;
    std::string                   market_code;
    std::string                   market_segment_code;
    char                          contract_type = ' ';
    char                          prompt_type = ' ';
    int64_t                       strike_price = kNullInt64;
    char                          option_type = ' ';
    int8_t                        exercise_style = kNullInt8;
    uint32_t                      expiry_date = 0;
    uint32_t                      last_trading_date = 0;
    uint32_t                      tick_size_id = 0;
    uint64_t                      lot_size = 0;
    uint32_t                      strategy_type_code = 0;
    std::vector<StrategyLegDef>   strategy_legs;
    int64_t                       upper_price_limit = kNullInt64;
    int64_t                       lower_price_limit = kNullInt64;
    uint64_t                      price_limit_tx_time = 0;
};

// Electronic Reference Data Registry keyed by TradableInstrumentID (DESIGN 7.2 item 1).
// Maintains Contract (300), Outright (301), Strategy (302), Price Limits (305),
// ContractCode -> TradableInstrumentID index, and bidirectional MergedInstrument mappings.
class RefDataStore {
public:
    RefDataStore() = default;

    void onContractDef(LogicalChannelIndex ch_idx, const ContractDefMsg& msg);
    void onOutrightDef(LogicalChannelIndex ch_idx, const OutrightDefMsg& msg);
    void onStrategyDef(LogicalChannelIndex ch_idx, const StrategyDefMsg& msg);
    void onPriceLimits(LogicalChannelIndex ch_idx, const PriceLimitsMsg& msg);

    void clearAll();
    void clearChannel(LogicalChannelIndex ch_idx);

    const ContractMeta* findContract(const std::string& contract_code) const;
    const InstrumentMeta* findInstrument(uint64_t tradable_instrument_id) const;

    // Resolves TradableInstrumentID to MergedTradableInstrumentID if merged today, else returns self.
    uint64_t resolveActiveInstrumentId(uint64_t tradable_instrument_id) const;

    // Reverse lookup: returns all TradableInstrumentIDs whose MergedTradableInstrumentID == merged_id.
    std::vector<uint64_t> getMergedConstituents(uint64_t merged_id) const;

    // Returns all registered TradableInstrumentIDs belonging to contract_code.
    const std::vector<uint64_t>& getInstrumentsForContract(const std::string& contract_code) const;

    // Count of defined tradable instruments (301 + 302).
    size_t definedInstrumentCount() const noexcept { return defined_instrument_count_; }
    size_t contractCount() const noexcept { return contracts_.size(); }

private:
    void linkContractInstrument(const std::string& contract_code, uint64_t inst_id);
    void updateMergedMapping(uint64_t inst_id, uint64_t old_merged_id, uint64_t new_merged_id);
    void rebuildIndices();

    std::unordered_map<std::string, ContractMeta>            contracts_;
    std::unordered_map<uint64_t, InstrumentMeta>             instruments_;
    std::unordered_map<std::string, std::vector<uint64_t>>   contract_to_instruments_;
    std::unordered_map<uint64_t, uint64_t>                   merged_forward_;
    std::unordered_map<uint64_t, std::vector<uint64_t>>      merged_reverse_;
    size_t                                                   defined_instrument_count_ = 0;
    static const std::vector<uint64_t>                       kEmptyVec_;
};

} // namespace lme::md
