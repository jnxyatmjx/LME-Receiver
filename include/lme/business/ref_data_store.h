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

// Non-electronic Instrument Definition (303) record keyed by InstrumentID (distinct namespace from TradableInstrumentID).
struct InstrumentDefRecord {
    LogicalChannelIndex source_channel_idx = kInvalidChannelIndex;
    uint64_t            pkt_send_time_ns = 0;
    InstrumentDefMsg    def{};
};

// Non-electronic Tradable Instrument Definition (304, Ring RK / Inter Office IO) record keyed by TradableInstrumentID,
// stored in a separate container from electronic instruments_ so 311 MarketStateContract never touches RK/IO contracts.
struct TradableInstrumentDefRecord {
    LogicalChannelIndex         source_channel_idx = kInvalidChannelIndex;
    uint64_t                    pkt_send_time_ns = 0;
    uint64_t                    tradable_instrument_id = 0;
    uint64_t                    instrument_id = kNullUint64;
    char                        trading_venue[3]{};
    uint32_t                    business_days_to_expiry = kNullUint32;
    uint32_t                    last_trading_date = kNullUint32;
    uint32_t                    tick_size_id = kNullUint32;
    char                        contract_code[13]{};
    char                        contract_type = ' ';
    char                        instrument_type = ' ';
    char                        trading_currency[4]{};
    char                        market_code[5]{};
    char                        market_segment_code[13]{};
    char                        product_code[3]{};
    uint64_t                    underlying_tradable_instrument_id = kNullUint64;
    uint32_t                    settlement_date = kNullUint32;
    uint32_t                    expiry_date = kNullUint32;
    char                        option_type = ' ';
    int64_t                     strike_price = kNullInt64;
    char                        cfi_code[7]{};
    char                        isin[13]{};
    uint8_t                     trade_at_reference = 0;
    char                        price_code[3]{};
    char                        prompt_date_label[7]{};
    char                        prompt_type = ' ';
    uint32_t                    option_strike_relative_position = kNullUint32;
    uint32_t                    strategy_type_code = kNullUint32;
    uint32_t                    strategy_leg_count = 0;
    std::vector<StrategyLegDef> legs;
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
    const InstrumentDefRecord& onInstrumentDef(LogicalChannelIndex ch_idx,
                                               uint64_t pkt_send_time_ns,
                                               const InstrumentDefMsg& msg);
    // Reassembles fragmented 304 messages via FragmentReassembler; returns completed record or nullptr if buffering/invalid.
    const TradableInstrumentDefRecord* onTradableInstrumentDef(LogicalChannelIndex ch_idx,
                                                               uint64_t pkt_send_time_ns,
                                                               const TradableInstrumentDefMsg& msg);

    void clearAll();
    void clearChannel(LogicalChannelIndex ch_idx);

    const ContractMeta* findContract(const std::string& contract_code) const;
    const InstrumentMeta* findInstrument(uint64_t tradable_instrument_id) const;
    const InstrumentDefRecord* findInstrumentDef(uint64_t instrument_id) const;
    const TradableInstrumentDefRecord* findNonElectronicTradableInstrument(uint64_t tradable_instrument_id) const;

    // Resolves TradableInstrumentID to MergedTradableInstrumentID if merged today, else returns self.
    uint64_t resolveActiveInstrumentId(uint64_t tradable_instrument_id) const;

    // Reverse lookup: returns all TradableInstrumentIDs whose MergedTradableInstrumentID == merged_id.
    std::vector<uint64_t> getMergedConstituents(uint64_t merged_id) const;

    // Returns all registered TradableInstrumentIDs belonging to contract_code.
    const std::vector<uint64_t>& getInstrumentsForContract(const std::string& contract_code) const;

    // Count of defined tradable instruments (301 + 302).
    size_t definedInstrumentCount() const noexcept { return defined_instrument_count_; }
    size_t contractCount() const noexcept { return contracts_.size(); }
    size_t instrumentDefCount() const noexcept { return instrument_defs_.size(); }
    size_t nonElectronicTradableCount() const noexcept { return non_elec_tradable_defs_.size(); }

private:
    struct TradableDefFragState {
        uint64_t                            tradable_instrument_id = 0;
        FragmentReassembler<StrategyLegDef> reassembler;
    };

    void linkContractInstrument(const std::string& contract_code, uint64_t inst_id);
    void updateMergedMapping(uint64_t inst_id, uint64_t old_merged_id, uint64_t new_merged_id);
    void rebuildIndices();

    std::unordered_map<std::string, ContractMeta>                  contracts_;
    std::unordered_map<uint64_t, InstrumentMeta>                   instruments_;
    std::unordered_map<std::string, std::vector<uint64_t>>         contract_to_instruments_;
    std::unordered_map<uint64_t, uint64_t>                         merged_forward_;
    std::unordered_map<uint64_t, std::vector<uint64_t>>            merged_reverse_;
    std::unordered_map<uint64_t, InstrumentDefRecord>              instrument_defs_;
    std::unordered_map<uint64_t, TradableInstrumentDefRecord>      non_elec_tradable_defs_;
    std::unordered_map<uint32_t, TradableDefFragState>             frag_304_by_channel_;
    size_t                                                         defined_instrument_count_ = 0;
    static const std::vector<uint64_t>                             kEmptyVec_;
};

} // namespace lme::md
