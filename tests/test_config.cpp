#include "helpers/packet_builder.h"

#include "lme/config.h"
#include "lme/reception/endpoint_router.h"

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
    LME_ASSERT(prod.recovery_policy.rfs_cycle_timeout_ms == 100000);

    // Both shipped configs define the 6 logical channels and 20 multicast endpoints
    LME_ASSERT(prod.logical_channels.size() == 6);
    LME_ASSERT(testb.logical_channels.size() == 6);
    LME_ASSERT(prod.endpoints.size() == 20);
    LME_ASSERT(testb.endpoints.size() == 20);

    // Verify all shipped endpoints are valid multicast addresses, and Production vs Test B use distinct subnets/ports
    bool found_611_a_enabled = false;
    bool found_612_a_enabled = false;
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
    }
    // Verify the two open-item endpoints default to enabled: true per DESIGN 3.3 & 13.2
    LME_ASSERT(found_611_a_enabled);
    LME_ASSERT(found_612_a_enabled);

    EndpointRouter prod_router(prod);
    EndpointRouter testb_router(testb);
    LME_ASSERT(prod_router.routeCount() == 20);
    LME_ASSERT(testb_router.routeCount() == 20);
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
