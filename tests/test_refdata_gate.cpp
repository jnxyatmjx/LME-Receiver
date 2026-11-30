#include "helpers/packet_builder.h"

#include "lme/recovery/recovery_coordinator.h"

using namespace lme::md;
using namespace lme::md::test;

namespace {

// Verifies two-phase RefData gating with background snapshot pre-collection (DESIGN 6.4 & 12.1):
// L2 (612) and TradeReplay (614) complete their RFS snapshots BEFORE Core_Futures_RefData (615)
// finishes; neither L2 nor TradeReplay may emit a single SequencedEvent to BusinessEngine until
// Core_Futures_RefData commits and reaches REF_DATA_READY!
void testMarketChannelsHeldUntilParentRefDataReady() {
    auto cfg = makeStandardTestConfig();
    MetricsRegistry metrics;
    CapturedEventSink sink;
    RecoveryCoordinator coord(cfg, sink, metrics);

    const LogicalChannelIndex ref_ch = 0; // Core_Futures_RefData (115/615)
    const LogicalChannelIndex l2_ch  = 3; // Core_FuturesL2_AggBook (112/612) -> depends_on_ref = 0
    const LogicalChannelIndex tr_ch  = 4; // Core_Futures_TradeReplay (614)   -> depends_on_ref = 0
    uint64_t t_ns = 1000000000ULL;

    LME_ASSERT(coord.channel(ref_ch).state() == ChannelRuntimeState::Refreshing);
    LME_ASSERT(coord.channel(l2_ch).state() == ChannelRuntimeState::WaitRefDep);
    LME_ASSERT(coord.channel(tr_ch).state() == ChannelRuntimeState::WaitRefDep);

    // 1. L2 (612) completes a full RFS snapshot (LastSeqNum=10) + realtime seq=11 FIRST!
    coord.processPacket(makeRawPacket(l2_ch, 112, StreamRole::Realtime, FeedLine::LineA,
                        buildXdpPacketPayload(11, t_ns, {
                            buildAggregateOrderBookMsg(8001, {{20, 9550 * kPriceScale, 1, 20, 0, 0, 'B', 1, 0}})
                        })), t_ns);
    coord.processPacket(makeRawPacket(l2_ch, 612, StreamRole::Refresh, FeedLine::LineA,
                                      buildHeartbeatPayload(0, t_ns)), t_ns);
    coord.processPacket(makeRawPacket(l2_ch, 612, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(1, t_ns, {
                            buildAggregateOrderBookMsg(8001, {{10, 9500 * kPriceScale, 1, 10, 0, 0, 'B', 1, 0}}),
                            buildRefreshCompleteMsg(10)
                        })), t_ns);

    // 2. TradeReplay (614) ALSO completes its full RFS snapshot BEFORE RefData!
    coord.processPacket(makeRawPacket(tr_ch, 614, StreamRole::Refresh, FeedLine::LineA,
                                      buildHeartbeatPayload(0, t_ns)), t_ns);
    coord.processPacket(makeRawPacket(tr_ch, 614, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(1, t_ns, {
                            buildMarketDataTradeMsg(8001, 9001, 9500 * kPriceScale, 5),
                            buildRefreshCompleteMsg(0)
                        })), t_ns);

    // Assert: ZERO events delivered to Layer 3 while parent RefData is not ready!
    LME_ASSERT(sink.events.empty());
    LME_ASSERT(coord.channel(l2_ch).state() == ChannelRuntimeState::WaitRefDep);
    LME_ASSERT(coord.channel(tr_ch).state() == ChannelRuntimeState::WaitRefDep);

    // 3. Now Core_Futures_RefData (615) completes its RFS snapshot (LastSeqNum=4) + realtime seq=5!
    coord.processPacket(makeRawPacket(ref_ch, 115, StreamRole::Realtime, FeedLine::LineA,
                        buildXdpPacketPayload(5, t_ns, {buildPriceLimitsMsg(8001, 11000 * kPriceScale, 8000 * kPriceScale)})), t_ns);
    coord.processPacket(makeRawPacket(ref_ch, 615, StreamRole::Refresh, FeedLine::LineA,
                                      buildHeartbeatPayload(0, t_ns)), t_ns);
    coord.processPacket(makeRawPacket(ref_ch, 615, StreamRole::Refresh, FeedLine::LineA,
                        buildXdpPacketPayload(1, t_ns, {
                            buildOutrightDefMsg(8001, "CADF"),
                            buildRefreshCompleteMsg(4)
                        })), t_ns);

    // Assert: RefData, L2, and TradeReplay are ALL now in Normal!
    LME_ASSERT(coord.channel(ref_ch).state() == ChannelRuntimeState::Normal);
    LME_ASSERT(coord.channel(l2_ch).state() == ChannelRuntimeState::Normal);
    LME_ASSERT(coord.channel(tr_ch).state() == ChannelRuntimeState::Normal);

    // Verify delivery order in SequencedEvent stream: EVERY RefData snapshot/cutover event appeared
    // STRICTLY BEFORE the first L2 or TradeReplay event!
    int last_ref_idx = -1;
    int first_child_idx = -1;
    for (size_t i = 0; i < sink.events.size(); ++i) {
        const auto& ev = sink.events[i];
        if (ev.logical_channel_idx == ref_ch) {
            last_ref_idx = static_cast<int>(i);
        } else if (first_child_idx == -1 && (ev.logical_channel_idx == l2_ch || ev.logical_channel_idx == tr_ch)) {
            first_child_idx = static_cast<int>(i);
        }
    }
    LME_ASSERT(last_ref_idx >= 0 && first_child_idx > last_ref_idx);
    LME_ASSERT(sink.countMessages(kMsgTypeOutrightDef) == 1);
    LME_ASSERT(sink.countMessages(kMsgTypePriceLimits) == 1);
    LME_ASSERT(sink.countMessages(kMsgTypeAggregateOrderBook) == 2); // 1 snapshot + 1 realtime cutover
    LME_ASSERT(sink.countMessages(kMsgTypeMarketDataTrade) == 1);
}

} // namespace

int main() {
    testMarketChannelsHeldUntilParentRefDataReady();
    return 0;
}
