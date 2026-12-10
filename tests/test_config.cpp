#include "helpers/packet_builder.h"

#include "lme/config.h"
#include "lme/receiver.h"
#include "lme/reception/endpoint_router.h"
#include "lme/recovery/rfs_synchronizer.h"
#include "lme/spsc_queue.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdexcept>
#include <string>

using namespace lme::md;

namespace {

void testShippedProductionAndTestBYamlConfigs() {
    const std::string root_dir = LME_PROJECT_SOURCE_DIR;
    const ReceiverConfig prod = loadReceiverConfig(root_dir + "/config/lme_receiver.yaml");
    const ReceiverConfig testb = loadReceiverConfig(root_dir + "/config/lme_receiver_testb.yaml");

    LME_ASSERT(prod.receiver_mode == ReceiverMode::Socket);
    LME_ASSERT(testb.receiver_mode == ReceiverMode::Socket);
    LME_ASSERT(prod.exanic.rfs_subscription_mode == RfsSubscriptionMode::AlwaysJoinedSoftGate);
    LME_ASSERT(prod.recovery_policy.gap_arbitration_wait_ms == 50);
    LME_ASSERT(prod.recovery_policy.max_small_gap_msgs == 128);
    LME_ASSERT(prod.recovery_policy.intraday_restart_blackout_ms == 30000);
    LME_ASSERT(prod.recovery_policy.rfs_snapshot_interval_expected_ms == 45000);
    // Global 600000 ms (600s): 705 refresh round measured 480s on 2026-12-09 + margin; IOR_RefData 700 round ~150s
    LME_ASSERT(prod.recovery_policy.rfs_cycle_timeout_ms == 600000);
    LME_ASSERT(testb.recovery_policy.rfs_snapshot_interval_expected_ms == 45000);
    LME_ASSERT(testb.recovery_policy.rfs_cycle_timeout_ms == 600000);
    LME_ASSERT(ReceiverConfig{}.recovery_policy.rfs_cycle_timeout_ms == 600000);

    // Both shipped configs define the 13 logical channels and 48 multicast endpoints (including IOR_RefData 200/700)
    LME_ASSERT(prod.logical_channels.size() == 13);
    LME_ASSERT(testb.logical_channels.size() == 13);
    LME_ASSERT(prod.endpoints.size() == 48);
    LME_ASSERT(testb.endpoints.size() == 48);

    // Verify IOR_RefData logical channel properties (category RefData, empty depends_on_ref, C1..G3 product group)
    bool found_ior_prod = false;
    bool found_ior_testb = false;
    for (const auto& ch : prod.logical_channels) {
        if (ch.name == "IOR_RefData") {
            LME_ASSERT(ch.category == ChannelCategory::RefData);
            LME_ASSERT(ch.book_level == BookLevel::None);
            LME_ASSERT(ch.product_group == "C1,C2,C3,G1,G2,G3");
            LME_ASSERT(ch.depends_on_ref.empty());
            LME_ASSERT(ch.depends_on_ref_idx == kInvalidChannelIndex);
            found_ior_prod = true;
        }
    }
    for (const auto& ch : testb.logical_channels) {
        if (ch.name == "IOR_RefData") {
            LME_ASSERT(ch.category == ChannelCategory::RefData);
            LME_ASSERT(ch.product_group == "C1,C2,C3,G1,G2,G3");
            LME_ASSERT(ch.depends_on_ref.empty());
            LME_ASSERT(ch.depends_on_ref_idx == kInvalidChannelIndex);
            found_ior_testb = true;
        }
    }
    LME_ASSERT(found_ior_prod && found_ior_testb);

    // Verify all shipped endpoints are valid multicast addresses, and Production vs Test B use distinct subnets/ports
    bool found_611_a_enabled = false;
    bool found_612_a_enabled = false;
    size_t ior_enabled_eps = 0;
    for (size_t i = 0; i < prod.endpoints.size(); ++i) {
        const auto& ep_p = prod.endpoints[i];
        const auto& ep_t = testb.endpoints[i];
        LME_ASSERT(IN_MULTICAST(ntohl(ep_p.multicast_ip_be)));
        LME_ASSERT(IN_MULTICAST(ntohl(ep_t.multicast_ip_be)));
        LME_ASSERT(ep_p.ch_id == ep_t.ch_id);
        LME_ASSERT(ep_p.multicast_ip_be != ep_t.multicast_ip_be);
        LME_ASSERT(ep_p.port != ep_t.port);

        if (ep_p.ch_id == 611 && ep_p.stream_role == StreamRole::Refresh && ep_p.line == FeedLine::LineA) {
            found_611_a_enabled = ep_p.enabled;
        }
        if (ep_p.ch_id == 612 && ep_p.stream_role == StreamRole::Refresh && ep_p.line == FeedLine::LineA) {
            found_612_a_enabled = ep_p.enabled;
        }
        if (ep_p.channel_name == "IOR_RefData" && ep_p.enabled && ep_t.enabled) {
            LME_ASSERT(ep_p.ch_id == 200 || ep_p.ch_id == 700);
            ++ior_enabled_eps;
        }
    }
    // Verify the two open-item endpoints default to enabled: true per DESIGN 3.3 & 13.2
    LME_ASSERT(found_611_a_enabled);
    LME_ASSERT(found_612_a_enabled);
    LME_ASSERT(ior_enabled_eps == 4);

    EndpointRouter prod_router(prod);
    EndpointRouter testb_router(testb);
    LME_ASSERT(prod_router.routeCount() == 48);
    LME_ASSERT(testb_router.routeCount() == 48);

    // Verify RFS snapshot message limit, Layer 2 -> Layer 3 SPSC capacity, and persistence queue capacity
    // are all expanded to 524288 while leaving rx_to_arb queue capacity untouched at 65536
    LME_ASSERT(RfsSynchronizer::kDefaultSnapshotArenaBytes == 32u * 1024u * 1024u);
    LME_ASSERT(RfsSynchronizer::kDefaultMaxSnapshotMsgs == 524288u);
    LME_ASSERT(kDefaultArbToBizQueueCapacity == 524288u);
    LME_ASSERT(kDefaultLayerQueueCapacity == 65536u);
    LME_ASSERT(PersistenceConfig{}.queue_capacity == 524288u);
    LME_ASSERT(prod.persistence.queue_capacity == 524288u);
    LME_ASSERT(testb.persistence.queue_capacity == 524288u);
    LME_ASSERT(prod.persistence.futures_l3_order_by_order);
    LME_ASSERT(prod.persistence.futures_intraday_stats);
    LME_ASSERT(prod.persistence.ior_status_orders_trade);
    LME_ASSERT(prod.persistence.prm_ref_prices);
    LME_ASSERT(prod.persistence.prm_daily_summary_positions);
    LME_ASSERT(prod.persistence.prm_daily_summary_warrants);
    LME_ASSERT(testb.persistence.futures_l3_order_by_order);
    LME_ASSERT(testb.persistence.futures_intraday_stats);
    LME_ASSERT(testb.persistence.ior_status_orders_trade);
    LME_ASSERT(testb.persistence.prm_ref_prices);
    LME_ASSERT(testb.persistence.prm_daily_summary_positions);
    LME_ASSERT(testb.persistence.prm_daily_summary_warrants);

    ReceiverConfig loop_cfg = test::makeStandardTestConfig(29400);
    LmeReceiver default_receiver(loop_cfg);
    LME_ASSERT(default_receiver.rxToArbQueueCapacity() == 65536u);
    LME_ASSERT(default_receiver.arbToBizQueueCapacity() == 524288u);
}

void testEnabledFlagAndValidationErrors() {
    const std::string valid_yaml = R"(
receiver_mode: "socket"
logical_channels:
  - name: "Ref"
    category: "RefData"
  - name: "Book"
    category: "MarketData"
    book_level: "L2"
    depends_on_ref: "Ref"
endpoints:
  - { channel_name: "Ref",  ch_id: 115, multicast_ip: "127.0.0.1", port: 19501, stream_role: "Realtime", line: "A", enabled: true }
  - { channel_name: "Book", ch_id: 112, multicast_ip: "127.0.0.1", port: 19502, stream_role: "Realtime", line: "A", enabled: true }
  - { channel_name: "Book", ch_id: 612, multicast_ip: "127.0.0.1", port: 19503, stream_role: "Refresh",  line: "A", enabled: false }
)";
    ReceiverConfig cfg = parseReceiverConfigFromString(valid_yaml);
    EndpointRouter router(cfg);
    LME_ASSERT(router.routeCount() == 2); // Disabled 612 Line A excluded from active routes!

    auto expectThrows = [](const std::string& bad_yaml) {
        bool threw = false;
        try {
            (void)parseReceiverConfigFromString(bad_yaml);
        } catch (const std::runtime_error&) {
            threw = true;
        }
        LME_ASSERT(threw);
    };

    // Unknown depends_on_ref
    expectThrows(R"(
logical_channels:
  - name: "Book"
    category: "MarketData"
    depends_on_ref: "MissingRef"
endpoints: []
)");

    // Non-RefData depends_on_ref
    expectThrows(R"(
logical_channels:
  - name: "Other"
    category: "MarketData"
  - name: "Book"
    category: "MarketData"
    depends_on_ref: "Other"
endpoints: []
)");

    // Duplicate enabled (ip, port)
    expectThrows(R"(
logical_channels:
  - name: "Ref"
    category: "RefData"
endpoints:
  - { channel_name: "Ref", ch_id: 115, multicast_ip: "127.0.0.1", port: 19510, stream_role: "Realtime", line: "A", enabled: true }
  - { channel_name: "Ref", ch_id: 115, multicast_ip: "127.0.0.1", port: 19510, stream_role: "Realtime", line: "B", enabled: true }
)");
}

} // namespace

int main() {
    testShippedProductionAndTestBYamlConfigs();
    testEnabledFlagAndValidationErrors();
    return 0;
}
