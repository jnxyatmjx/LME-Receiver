#include "helpers/packet_builder.h"

#include "lme/business/business_engine.h"
#include "lme/recovery/null_retransmission_client.h"
#include "lme/recovery/recovery_coordinator.h"

using namespace lme::md;
using namespace lme::md::test;

namespace {

// Tests Site Failover via DR Signal (105) on Ch-ID 81 (DESIGN 6.7 item 2 & 12.1):
//   1. DRStatus=1 -> immediate ResetAllMarketData + HALTED_DR + clear all spools;
//   2. FIRST DRStatus=2 (from DC2 source IP) -> immediate two-phase full RFS rebuild;
//   3. Subsequent repeated DRStatus=2 broadcasts ignored;
//   4. Wall-clock preparation + rebuild duration verified << 5 minutes (Developer Guide 8.8).
void testSiteFailoverDr105LifecycleAndTiming() {
    auto cfg = makeStandardTestConfig();
    MetricsRegistry metrics;
    NullRetransmissionClient rts;
    BusinessEngine biz(cfg, metrics);
    RecoveryCoordinator coord(cfg, biz, metrics, nullptr, &rts);

    const LogicalChannelIndex ref_ch = 0;
    const LogicalChannelIndex l2_ch  = 3;
    const LogicalChannelIndex dr_ch  = 5;
    uint64_t t_ns = 1000000000ULL;

    // 1. Sync DC1 market state (source IP simulating DC1 subnet: 0x834956D5)
    constexpr uint32_t kDc1SrcIpBe = 0x834956D5u;
    constexpr uint32_t kDc2SrcIpBe = 0x934956D5u;

    coord.processPacket(makeRawPacket(ref_ch, 615, StreamRole::Refresh, FeedLine::LineA,
                                      buildHeartbeatPayload(0, t_ns), t_ns, kDc1SrcIpBe), t_ns);
    coord.processPacket(makeRawPacket(ref_ch, 615, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(1, t_ns, {
                            buildOutrightDefMsg(1111, "CADF"),
                            buildRefreshCompleteMsg(20)
                        }), t_ns, kDc1SrcIpBe), t_ns);

    coord.processPacket(makeRawPacket(l2_ch, 612, StreamRole::Refresh, FeedLine::LineA,
                                      buildHeartbeatPayload(0, t_ns), t_ns, kDc1SrcIpBe), t_ns);
    coord.processPacket(makeRawPacket(l2_ch, 612, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(1, t_ns, {
                            buildAggregateOrderBookMsg(1111, {{15, 9200 * kPriceScale, 1, 15, 0, 0, 'B', 1, 0}}),
                            buildRefreshCompleteMsg(20)
                        }), t_ns, kDc1SrcIpBe), t_ns);

    LME_ASSERT(biz.refData().findInstrument(1111) != nullptr);
    LME_ASSERT(biz.findL2Book(1111) != nullptr);

    // Measure wall-clock time of client switchover preparation + RFS rebuild (< 5 minutes target!)
    const uint64_t wall_start_ns = monotonicNowNs();

    // 2. Primary site fails -> DR_Signal (Ch-ID 81) broadcasts DRStatus = 1 (from DC2 starting at seq=1)
    t_ns += 1000000ULL;
    coord.processPacket(makeRawPacket(dr_ch, 81, StreamRole::DrSignal, FeedLine::LineA,
                        buildXdpPacketPayload(1, t_ns, {buildDrSignalMsg(1)}),
                        t_ns, kDc2SrcIpBe), t_ns);

    LME_ASSERT(coord.isHaltedDr());
    LME_ASSERT(coord.drSignalStatus() == 1u);
    LME_ASSERT(coord.channel(ref_ch).state() == ChannelRuntimeState::HaltedDr);
    LME_ASSERT(coord.channel(l2_ch).state() == ChannelRuntimeState::HaltedDr);
    LME_ASSERT(biz.refData().definedInstrumentCount() == 0);
    LME_ASSERT(biz.findL2Book(1111) == nullptr);

    // Repeated DRStatus = 1 on Line B and subsequent cycles are idempotent
    const uint64_t resets_after_dr1 = biz.fullMarketResetsCount();
    coord.processPacket(makeRawPacket(dr_ch, 81, StreamRole::DrSignal, FeedLine::LineB,
                        buildXdpPacketPayload(1, t_ns, {buildDrSignalMsg(1)}),
                        t_ns, kDc2SrcIpBe), t_ns);
    t_ns += 2000000000ULL;
    coord.processPacket(makeRawPacket(dr_ch, 81, StreamRole::DrSignal, FeedLine::LineA,
                        buildXdpPacketPayload(2, t_ns, {buildDrSignalMsg(1)}),
                        t_ns, kDc2SrcIpBe), t_ns);
    LME_ASSERT(biz.fullMarketResetsCount() == resets_after_dr1);

    // 3. Backup site ready -> FIRST DRStatus = 2 arrives: immediately starts two-phase RFS rebuild!
    t_ns += 2000000000ULL;
    coord.processPacket(makeRawPacket(dr_ch, 81, StreamRole::DrSignal, FeedLine::LineA,
                        buildXdpPacketPayload(3, t_ns, {buildDrSignalMsg(2)}),
                        t_ns, kDc2SrcIpBe), t_ns);

    LME_ASSERT(!coord.isHaltedDr());
    LME_ASSERT(coord.drSignalStatus() == 2u);
    LME_ASSERT(rts.siteFailoverCount() == 1u);
    LME_ASSERT(coord.channel(ref_ch).state() == ChannelRuntimeState::Refreshing); // Phase 1: RefData
    LME_ASSERT(coord.channel(l2_ch).state() == ChannelRuntimeState::WaitRefDep);  // Phase 2 gated

    // Feed DC2 RFS snapshots (same multicast dst, DC2 src IP) — L2 arrives first, held until RefData!
    coord.processPacket(makeRawPacket(l2_ch, 612, StreamRole::Refresh, FeedLine::LineA,
                                      buildHeartbeatPayload(0, t_ns), t_ns, kDc2SrcIpBe), t_ns);
    coord.processPacket(makeRawPacket(l2_ch, 612, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(1, t_ns, {
                            buildAggregateOrderBookMsg(2222, {{50, 9400 * kPriceScale, 1, 50, 0, 0, 'B', 1, 0}}),
                            buildRefreshCompleteMsg(5)
                        }), t_ns, kDc2SrcIpBe), t_ns);
    LME_ASSERT(biz.findL2Book(2222) == nullptr); // Held until RefData ready!

    coord.processPacket(makeRawPacket(ref_ch, 615, StreamRole::Refresh, FeedLine::LineA,
                                      buildHeartbeatPayload(0, t_ns), t_ns, kDc2SrcIpBe), t_ns);
    coord.processPacket(makeRawPacket(ref_ch, 615, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(1, t_ns, {
                            buildOutrightDefMsg(2222, "CADF"),
                            buildRefreshCompleteMsg(5)
                        }), t_ns, kDc2SrcIpBe), t_ns);

    const uint64_t wall_elapsed_ns = monotonicNowNs() - wall_start_ns;
    constexpr uint64_t kFiveMinutesNs = 5ULL * 60ULL * 1000000000ULL;
    LME_ASSERT(wall_elapsed_ns < kFiveMinutesNs); // Switchover preparation + rebuild << 5 minutes!

    LME_ASSERT(coord.channel(ref_ch).state() == ChannelRuntimeState::Normal);
    LME_ASSERT(coord.channel(l2_ch).state() == ChannelRuntimeState::Normal);
    LME_ASSERT(biz.refData().findInstrument(2222) != nullptr);
    LME_ASSERT(biz.findL2Book(2222) != nullptr && biz.findL2Book(2222)->bids[0].price == 9400 * kPriceScale);

    // 4. Subsequent periodic DRStatus = 2 broadcasts for the rest of the day MUST be ignored!
    t_ns += 2000000000ULL;
    coord.processPacket(makeRawPacket(dr_ch, 81, StreamRole::DrSignal, FeedLine::LineA,
                        buildXdpPacketPayload(4, t_ns, {buildDrSignalMsg(2)}),
                        t_ns, kDc2SrcIpBe), t_ns);
    coord.processPacket(makeRawPacket(dr_ch, 81, StreamRole::DrSignal, FeedLine::LineB,
                        buildXdpPacketPayload(4, t_ns, {buildDrSignalMsg(2)}),
                        t_ns, kDc2SrcIpBe), t_ns);

    LME_ASSERT(rts.siteFailoverCount() == 1u);
    LME_ASSERT(coord.channel(l2_ch).state() == ChannelRuntimeState::Normal);
    LME_ASSERT(biz.findL2Book(2222) != nullptr);
}

} // namespace

int main() {
    testSiteFailoverDr105LifecycleAndTiming();
    return 0;
}
