#pragma once

#include "lme/common.h"

#include <cstdint>
#include <string>
#include <vector>

namespace lme::md {

enum class ReceiverMode : uint8_t {
    Socket = 0,
    Exanic = 1
};

enum class RfsSubscriptionMode : uint8_t {
    AlwaysJoinedSoftGate = 0,
    OnDemand             = 1
};

enum class BookLevel : uint8_t {
    None = 0,
    L1   = 1,
    L2   = 2,
    L3   = 3
};

struct ExanicConfig {
    std::string         device = "exanic2";
    int                 rx_port = 0;
    std::string         igmp_interface_ip = "";
    RfsSubscriptionMode rfs_subscription_mode = RfsSubscriptionMode::AlwaysJoinedSoftGate;
};

struct RecoveryPolicyConfig {
    std::string startup_mode = "auto_intraday_safe";
    uint64_t    gap_arbitration_wait_ms = 50;
    uint64_t    rfs_reorder_wait_ms = 10;
    uint32_t    max_small_gap_msgs = 128;
    uint64_t    heartbeat_interval_ms = 2000;
    uint64_t    line_silence_warn_ms = 6000;
    uint64_t    channel_blackout_ms = 10000;
    uint64_t    intraday_restart_blackout_ms = 30000;
    uint64_t    rfs_snapshot_interval_expected_ms = 45000;
    // Global 600s (10 min; measured from round anchor): must cover one full anchored round plus
    // margin — 705 refresh round measured exactly 480s on 2026-12-09; IOR_RefData Ch-ID 700 round ~150s.
    // Trade-off: a genuinely stuck RFS on a ~45s-round channel takes up to 10 min to report timeout.
    uint64_t    rfs_cycle_timeout_ms = 600000;
    uint64_t    seq_reset_dedup_window_ms = 5000;
    uint32_t    realtime_spool_capacity_msgs = 262144;
};

struct PersistenceConfig {
    bool        enabled = true;
    std::string base_dir = "mdlog";
    uint64_t    flush_interval_ms = 1000;
    size_t      queue_capacity = 524288;
    bool        l1 = true;
    bool        l2 = true;
    bool        trade = true;
    bool        instrument_state = true;
    bool        indicative_open = true;
    bool        eod_stats = true;
    bool        contract_def = true;
    bool        outright_def = true;
    bool        strategy_def = true;
    bool        price_limits = true;
    bool        instrument_def = true;
    bool        tradable_instrument_def = true;
    bool        futures_l3_order_by_order = true;
    bool        futures_intraday_stats = true;
    bool        ior_status_orders_trade = true;
    bool        prm_ref_prices = true;
    bool        prm_daily_summary_positions = true;
    bool        prm_daily_summary_warrants = true;
};

struct LogicalChannelConfig {
    std::string         name;
    ChannelCategory     category = ChannelCategory::MarketData;
    BookLevel           book_level = BookLevel::None;
    std::string         product_group;
    std::string         depends_on_ref;
    LogicalChannelIndex depends_on_ref_idx = kInvalidChannelIndex;
};

struct EndpointConfig {
    std::string         channel_name;
    LogicalChannelIndex logical_channel_idx = kInvalidChannelIndex;
    uint16_t            ch_id = 0;
    std::string         multicast_ip;
    uint32_t            multicast_ip_be = 0;
    uint16_t            port = 0;
    StreamRole          stream_role = StreamRole::Realtime;
    std::string         product_group;
    FeedLine            line = FeedLine::LineA;
    bool                enabled = true;
};

struct ReceiverConfig {
    ReceiverMode                      receiver_mode = ReceiverMode::Socket;
    ExanicConfig                      exanic;
    RecoveryPolicyConfig              recovery_policy;
    PersistenceConfig                 persistence;
    std::vector<LogicalChannelConfig> logical_channels;
    std::vector<EndpointConfig>       endpoints;
};

// Parse and validate YAML configuration from file or string.
// Throws std::runtime_error on syntax or validation failure.
ReceiverConfig loadReceiverConfig(const std::string& yaml_path);
ReceiverConfig parseReceiverConfigFromString(const std::string& yaml_text);
void resolveAndValidateConfig(ReceiverConfig& cfg);

} // namespace lme::md
