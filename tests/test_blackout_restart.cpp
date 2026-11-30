#include "helpers/packet_builder.h"

#include "lme/business/business_engine.h"
#include "lme/recovery/recovery_coordinator.h"

using namespace lme::md;
using namespace lme::md::test;

namespace {

// Tests LMEsource Intraday Restart detection (DESIGN 6.5 / Developer Guide 8.6):
//   1. All-channel silence > intraday_restart_blackout_ms (30s) with no DR 105 -> UPSTREAM_BLACKOUT;
//   2. Traffic returns WITHOUT any Sequence Reset (100) (arbitrary SeqNum=500) ->
//      immediately clears all market data and executes full two-phase RFS rebuild;
//   3. Operator SIGUSR1 force_full_resync trigger executes full reset + two-phase RFS rebuild.
void testUpstreamBlackoutIntradayRestartAndForceResync() {
    auto cfg = makeStandardTestConfig();
    MetricsRegistry metrics;
    AsyncLogger logger;
    BusinessEngine biz(cfg, metrics, &logger);
    RecoveryCoordinator coord(cfg, biz, metrics, &logger);

    const LogicalChannelIndex ref_ch = 0;
    const LogicalChannelIndex l2_ch  = 3;
    uint64_t t_ns = 1000000000ULL;

    // 1. Populate healthy pre-outage market state (instrument 7001)
    coord.processPacket(makeRawPacket(ref_ch, 615, StreamRole::Refresh, FeedLine::LineA,
                                      buildHeartbeatPayload(0, t_ns)), t_ns);
    coord.processPacket(makeRawPacket(ref_ch, 615, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(1, t_ns, {
                            buildOutrightDefMsg(7001, "CADF"),
                            buildRefreshCompleteMsg(10)
                        })), t_ns);

    coord.processPacket(makeRawPacket(l2_ch, 612, StreamRole::Refresh, FeedLine::LineA,
                                      buildHeartbeatPayload(0, t_ns)), t_ns);
    coord.processPacket(makeRawPacket(l2_ch, 612, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(1, t_ns, {
                            buildAggregateOrderBookMsg(7001, {{20, 9100 * kPriceScale, 1, 20, 0, 0, 'B', 1, 0}}),
                            buildRefreshCompleteMsg(10)
                        })), t_ns);

    LME_ASSERT(biz.refData().findInstrument(7001) != nullptr);
    LME_ASSERT(biz.findL2Book(7001) != nullptr && !biz.findL2Book(7001)->is_stale);
    LME_ASSERT(!coord.isUpstreamBlackout());

    // 2. All channels go completely silent for 35 seconds (> 30s intraday_restart_blackout_ms) with NO DR 105:
    t_ns += 35000000000ULL;
    coord.onTimerTick(t_ns);

    LME_ASSERT(coord.isUpstreamBlackout());
    LME_ASSERT(biz.findL2Book(7001)->is_stale); // Marked Stale during blackout!

    // 3. Traffic returns on 112 with arbitrary SeqNum = 501 (NO Sequence Reset 100!):
    //    Coordinator MUST immediately wipe all pre-blackout caches and start two-phase RFS rebuild!
    const uint64_t resets_before = biz.fullMarketResetsCount();
    t_ns += 1000000ULL;
    coord.processPacket(makeRawPacket(l2_ch, 112, StreamRole::Realtime, FeedLine::LineA,
                        buildXdpPacketPayload(501, t_ns, {
                            buildAggregateOrderBookMsg(7002, {{35, 9450 * kPriceScale, 1, 35, 0, 0, 'B', 1, 0}})
                        })), t_ns);

    LME_ASSERT(!coord.isUpstreamBlackout());
    LME_ASSERT(biz.fullMarketResetsCount() == resets_before + 1);
    LME_ASSERT(biz.refData().findInstrument(7001) == nullptr); // Old cache wiped!
    LME_ASSERT(biz.findL2Book(7001) == nullptr);
    LME_ASSERT(coord.channel(ref_ch).state() == ChannelRuntimeState::Refreshing);
    LME_ASSERT(coord.channel(l2_ch).state() == ChannelRuntimeState::WaitRefDep);
    LME_ASSERT(coord.channel(l2_ch).spool().count() == 1); // Returning pkt 501 spooled for cutover!

    // Complete post-restart two-phase RFS rebuild (LastSeqNum=500 -> spooled 501 cuts over cleanly!)
    coord.processPacket(makeRawPacket(ref_ch, 615, StreamRole::Refresh, FeedLine::LineA,
                                      buildHeartbeatPayload(0, t_ns)), t_ns);
    coord.processPacket(makeRawPacket(ref_ch, 615, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(1, t_ns, {
                            buildOutrightDefMsg(7002, "CADF"),
                            buildRefreshCompleteMsg(50)
                        })), t_ns);

    coord.processPacket(makeRawPacket(l2_ch, 612, StreamRole::Refresh, FeedLine::LineA,
                                      buildHeartbeatPayload(0, t_ns)), t_ns);
    coord.processPacket(makeRawPacket(l2_ch, 612, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(1, t_ns, {
                            buildAggregateOrderBookMsg(7002, {{10, 9400 * kPriceScale, 1, 10, 0, 0, 'B', 1, 0}}),
                            buildRefreshCompleteMsg(500)
                        })), t_ns);

    LME_ASSERT(coord.channel(ref_ch).state() == ChannelRuntimeState::Normal);
    LME_ASSERT(coord.channel(l2_ch).state() == ChannelRuntimeState::Normal);
    LME_ASSERT(biz.refData().findInstrument(7002) != nullptr);
    // Snapshot 9400@L1 + spooled seq 501 (9450@L1) -> bid_depth == 2!
    LME_ASSERT(biz.findL2Book(7002)->bid_depth == 2 &&
               biz.findL2Book(7002)->bids[0].price == 9450 * kPriceScale);

    // 4. Test SIGUSR1 operator force_full_resync trigger
    coord.requestForceFullResync();
    coord.onTimerTick(t_ns += 1000000ULL);
    LME_ASSERT(biz.fullMarketResetsCount() == resets_before + 2);
    LME_ASSERT(biz.refData().definedInstrumentCount() == 0);
    LME_ASSERT(coord.channel(ref_ch).state() == ChannelRuntimeState::Refreshing);
    LME_ASSERT(coord.channel(l2_ch).state() == ChannelRuntimeState::WaitRefDep);
}

} // namespace

int main() {
    testUpstreamBlackoutIntradayRestartAndForceResync();
    return 0;
}
