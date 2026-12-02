#include "helpers/packet_builder.h"

#include "lme/receiver.h"
#include "lme/reception/endpoint_router.h"
#include "lme/reception/rx_engine.h"

#include <arpa/inet.h>
#include <cstring>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

using namespace lme::md;
using namespace lme::md::test;

namespace {

struct RawCaptureSink final : public IRawPacketSink {
    std::vector<RawPacketEvent> pkts;
    bool tryPushRawPacket(const RawPacketEvent& pkt) noexcept override {
        pkts.push_back(pkt);
        return true;
    }
};

void testEthernetVlanIpv4OptionsPaddingAndRouting() {
    auto cfg = makeStandardTestConfig(19600);
    MetricsRegistry metrics;
    RawCaptureSink sink;
    RxEngine rx(cfg, sink, metrics);

    const auto& ep0 = cfg.endpoints[0]; // Core_Futures_RefData 115 Line A on 127.0.0.1:19600
    const auto payload = buildXdpPacketPayload(1, 555000ULL, {buildPriceLimitsMsg(101, 500, 100)});

    // 1. Standard Ethernet + IPv4 (IHL=5) + UDP + 18B trailing Ethernet padding/FCS:
    //    Payload length MUST equal exact UDP uh_ulen - 8 (excluding trailing pad/FCS!).
    auto f_std = buildEthernetIpv4UdpFrame("10.1.0.1", 40000, ep0.multicast_ip, ep0.port, payload, {}, 5, 18);
    LME_ASSERT(rx.processEthernetFrame(f_std.data(), f_std.size(), 999111ULL, 1000ULL));
    LME_ASSERT(sink.pkts.size() == 1);
    LME_ASSERT(sink.pkts[0].payload_len == payload.size());
    LME_ASSERT(sink.pkts[0].ch_id == 115 && sink.pkts[0].line_id == FeedLine::LineA);
    LME_ASSERT(sink.pkts[0].rx_hw_ns == 999111ULL);

    // 2. Single 802.1Q VLAN (0x8100) + IPv4 options (IHL=7, 28B header) + different source IP (DC2):
    auto f_vlan1 = buildEthernetIpv4UdpFrame("10.2.0.99", 40001, ep0.multicast_ip, ep0.port,
                                             payload, {0x8100u}, 7, 4);
    LME_ASSERT(rx.processEthernetFrame(f_vlan1.data(), f_vlan1.size(), 999222ULL, 2000ULL));
    LME_ASSERT(sink.pkts.size() == 2);
    LME_ASSERT(sink.pkts[1].payload_len == payload.size());
    LME_ASSERT(sink.pkts[1].src_ip_be != sink.pkts[0].src_ip_be); // Source IP agnostic routing!

    // 3. Stacked QinQ 802.1ad (0x88A8) + 802.1Q (0x8100):
    auto f_qinq = buildEthernetIpv4UdpFrame("10.2.0.99", 40001, ep0.multicast_ip, ep0.port,
                                            payload, {0x88A8u, 0x8100u}, 5, 0);
    LME_ASSERT(rx.processEthernetFrame(f_qinq.data(), f_qinq.size(), 999333ULL, 3000ULL));
    LME_ASSERT(sink.pkts.size() == 3);

    // 4. Unsubscribed destination port -> filtered and counted in rx_unsubscribed_filtered_total
    auto f_unsub = buildEthernetIpv4UdpFrame("10.1.0.1", 40000, "127.0.0.1", 29999, payload);
    LME_ASSERT(!rx.processEthernetFrame(f_unsub.data(), f_unsub.size(), 999444ULL, 4000ULL));
    LME_ASSERT(metrics.rx_unsubscribed_filtered_total.load() == 1);

    // 5. Truncated frame rejected
    LME_ASSERT(!rx.processEthernetFrame(f_std.data(), 20, 999555ULL, 5000ULL));
}

void testEndToEndLoopbackUdpPipelineThreads() {
    auto cfg = makeStandardTestConfig(28400);
    cfg.recovery_policy.startup_mode = "start_of_day";

    LmeReceiver receiver(cfg, {}, 1024);
    LME_ASSERT(receiver.start());

    const auto xdp = buildXdpPacketPayload(1, 123456ULL, {buildOutrightDefMsg(9090, "CADF")});

    // Attempt kernel UDP loopback send first; if sandbox blocks outbound sendto (EPERM/EACCES),
    // inject an Ethernet/IPv4/UDP frame into the live RxEngine so the running ArbRecoveryThread,
    // BizEngineThread, and AsyncIoCtrlThread still process it end-to-end across SPSC queues!
    bool udp_sent = false;
    int tx_fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (tx_fd >= 0) {
        sockaddr_in dst{};
        dst.sin_family = AF_INET;
        dst.sin_port = htons(cfg.endpoints[0].port);
        LME_ASSERT(::inet_pton(AF_INET, cfg.endpoints[0].multicast_ip.c_str(), &dst.sin_addr) == 1);
        const ssize_t sent = ::sendto(tx_fd, xdp.data(), xdp.size(), 0,
                                      reinterpret_cast<const sockaddr*>(&dst), sizeof(dst));
        udp_sent = (sent == static_cast<ssize_t>(xdp.size()));
        ::close(tx_fd);
    }

    if (!udp_sent) {
        auto frame = buildEthernetIpv4UdpFrame("10.1.0.1", 40000,
                                               cfg.endpoints[0].multicast_ip,
                                               cfg.endpoints[0].port,
                                               xdp);
        LME_ASSERT(receiver.rxEngine().processEthernetFrame(frame.data(), frame.size(), 123456ULL));
    }

    // Wait up to 500ms for the 4-thread SPSC pipeline to route, arbitrate, and register instrument 9090
    struct timespec ts {};
    ts.tv_sec = 0;
    ts.tv_nsec = 5000000L; // 5 ms poll
    for (int iter = 0; iter < 100; ++iter) {
        if (receiver.metrics().biz_instruments_registered.load() == 1) {
            break;
        }
        ::nanosleep(&ts, nullptr);
    }

    receiver.stop();
    LME_ASSERT(receiver.metrics().biz_instruments_registered.load() == 1);
    LME_ASSERT(receiver.businessEngine().refData().findInstrument(9090) != nullptr);
}

void testExanicModeFailFastWhenUnavailable() {
    auto cfg = makeStandardTestConfig(28900);
    cfg.receiver_mode = ReceiverMode::Exanic;
    cfg.exanic.device = "exanic_nonexistent_dev";

    LmeReceiver receiver(cfg, {}, 1024);
#ifdef LME_EXANIC_STATIC_LINK
    LME_ASSERT(receiver.rxEngine().exanicAdapter().isLibraryAvailable());
#endif
    LME_ASSERT(!receiver.start());
    LME_ASSERT(!receiver.isRunning());
    LME_ASSERT(!receiver.rxEngine().exanicAdapter().isOpen());
}

} // namespace

int main() {
    testEthernetVlanIpv4OptionsPaddingAndRouting();
    testEndToEndLoopbackUdpPipelineThreads();
    testExanicModeFailFastWhenUnavailable();
    return 0;
}
