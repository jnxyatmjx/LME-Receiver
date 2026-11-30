#include "lme/recovery/recovery_coordinator.h"

#include <cstring>

namespace lme::md {

namespace {

inline uint16_t readLeU16(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(p[0]) |
           (static_cast<uint16_t>(p[1]) << 8);
}

inline uint32_t readLeU32(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

} // namespace

RecoveryCoordinator::RecoveryCoordinator(const ReceiverConfig& cfg,
                                         ISequencedEventSink& sink,
                                         MetricsRegistry& metrics,
                                         AsyncLogger* logger,
                                         IRetransmissionClient* custom_rts_client)
    : cfg_(cfg),
      sink_(sink),
      metrics_(metrics),
      logger_(logger),
      rts_client_(custom_rts_client ? *custom_rts_client : default_rts_client_),
      line_silence_warn_ns_(cfg.recovery_policy.line_silence_warn_ms * 1000000ULL),
      channel_blackout_ns_(cfg.recovery_policy.channel_blackout_ms * 1000000ULL),
      intraday_restart_blackout_ns_(cfg.recovery_policy.intraday_restart_blackout_ms * 1000000ULL),
      seq_reset_dedup_window_ns_(cfg.recovery_policy.seq_reset_dedup_window_ms * 1000000ULL) {
    const size_t num_ch = cfg_.logical_channels.size();
    arbitrators_.reserve(num_ch);
    is_dr_channel_.assign(num_ch, false);
    liveness_.resize(num_ch);
    channel_seq_reset_epoch_.assign(num_ch, 0);

    for (auto& f : channel_resync_req_) f.store(false, std::memory_order_relaxed);
    for (auto& f : desired_rfs_join_) f.store(false, std::memory_order_relaxed);

    // Determine topology, primary ch_id, and enabled lines for each logical channel from config.
    for (size_t i = 0; i < num_ch; ++i) {
        const auto& ch_cfg = cfg_.logical_channels[i];
        bool has_rt = false;
        bool has_rfs = false;
        bool has_dr = (ch_cfg.category == ChannelCategory::DrControl);
        uint16_t primary_ch_id = 0;

        for (const auto& ep : cfg_.endpoints) {
            if (!ep.enabled || ep.logical_channel_idx != static_cast<LogicalChannelIndex>(i)) {
                continue;
            }
            liveness_[i].channel_has_endpoints = true;
            const uint8_t l_idx = (ep.line == FeedLine::LineB) ? 1u : 0u;
            liveness_[i].line_enabled[l_idx] = true;

            if (ep.stream_role == StreamRole::Realtime) {
                has_rt = true;
                if (primary_ch_id == 0) primary_ch_id = ep.ch_id;
            } else if (ep.stream_role == StreamRole::Refresh) {
                has_rfs = true;
                if (primary_ch_id == 0) primary_ch_id = ep.ch_id;
            } else if (ep.stream_role == StreamRole::DrSignal) {
                has_dr = true;
                if (primary_ch_id == 0) primary_ch_id = ep.ch_id;
            }
        }

        is_dr_channel_[i] = has_dr;
        ChannelTopology topo = ChannelTopology::DualStream;
        if (has_dr || (has_rt && !has_rfs)) {
            topo = ChannelTopology::RealtimeOnly;
        } else if (!has_rt && has_rfs) {
            topo = ChannelTopology::RefreshOnly;
        } else if (!has_rt && !has_rfs) {
            topo = (ch_cfg.category == ChannelCategory::TradeReplay)
                       ? ChannelTopology::RefreshOnly
                       : ChannelTopology::RealtimeOnly;
        }

        bool parent_initially_ready = (ch_cfg.depends_on_ref_idx == kInvalidChannelIndex);
        if (!parent_initially_ready && ch_cfg.depends_on_ref_idx < i) {
            parent_initially_ready = arbitrators_[ch_cfg.depends_on_ref_idx]->isRefDataReady();
        }

        arbitrators_.push_back(std::make_unique<ChannelArbitrator>(
            static_cast<LogicalChannelIndex>(i),
            ch_cfg,
            topo,
            primary_ch_id,
            cfg_.recovery_policy,
            parent_initially_ready,
            sink_,
            rts_client_,
            metrics_,
            logger_));
    }

    // Second pass in case a child channel appeared before its RefData parent in start_of_day mode.
    for (size_t i = 0; i < num_ch; ++i) {
        const auto dep = cfg_.logical_channels[i].depends_on_ref_idx;
        if (dep != kInvalidChannelIndex && dep < num_ch && arbitrators_[dep]->isRefDataReady()) {
            (void)arbitrators_[i]->onParentRefDataReady(monotonicNowNs());
        }
    }

    syncDesiredRfsJoinFlags();
}

bool RecoveryCoordinator::tryPushRawPacket(const RawPacketEvent& pkt) noexcept {
    processPacket(pkt, 0);
    return true;
}

void RecoveryCoordinator::requestChannelResync(LogicalChannelIndex ch_idx) noexcept {
    if (ch_idx < kMaxLogicalChannels) {
        channel_resync_req_[ch_idx].store(true, std::memory_order_release);
    }
}

void RecoveryCoordinator::requestForceFullResync() noexcept {
    force_full_resync_req_.store(true, std::memory_order_release);
}

void RecoveryCoordinator::syncDesiredRfsJoinFlags() noexcept {
    for (size_t i = 0; i < arbitrators_.size() && i < kMaxLogicalChannels; ++i) {
        desired_rfs_join_[i].store(arbitrators_[i]->isRefreshSubscriptionDesired(),
                                   std::memory_order_relaxed);
    }
}

void RecoveryCoordinator::emitGlobalLifecycle(LifecycleAction action,
                                              MessageSource src,
                                              LogicalChannelIndex ch_idx,
                                              uint16_t ch_id,
                                              uint16_t msg_type,
                                              uint64_t send_time_ns,
                                              uint64_t rx_hw_ns) noexcept {
    std::memset(&scratch_ev_, 0, sizeof(SequencedEvent) - kMaxXdpMsgBytes);
    scratch_ev_.is_lifecycle_event = true;
    scratch_ev_.lifecycle_action = action;
    scratch_ev_.msg_source = src;
    scratch_ev_.logical_channel_idx = ch_idx;
    scratch_ev_.ch_id = ch_id;
    scratch_ev_.msg_seq_num = 0;
    scratch_ev_.pkt_send_time_ns = send_time_ns;
    scratch_ev_.rx_hw_ns = rx_hw_ns;
    scratch_ev_.msg_type = msg_type;
    scratch_ev_.msg_size = 0;

    if (!sink_.tryPushSequencedEvent(scratch_ev_)) {
        metrics_.arb_queue_drops_total.fetch_add(1, std::memory_order_relaxed);
    }
}

void RecoveryCoordinator::executeFullMarketResync(LifecycleAction reset_action,
                                                  MessageSource src,
                                                  uint16_t ch_id,
                                                  uint16_t msg_type,
                                                  uint32_t new_seq_no,
                                                  uint64_t send_time_ns,
                                                  uint64_t rx_hw_ns,
                                                  uint64_t mono_now_ns) noexcept {
    if (reset_action != LifecycleAction::None) {
        emitGlobalLifecycle(reset_action, src, 0, ch_id, msg_type, send_time_ns, rx_hw_ns);
    }

    // Two-phase RFS rebuild: RefData channels have no parent dependency (parent_ready = true ->
    // REFRESHING_BOUNDARY immediately); dependent MarketData/TradeReplay channels enter WAIT_REF_DEP
    // (with background RFS pre-collection) until their parent RefData channel reaches REF_DATA_READY.
    for (size_t i = 0; i < arbitrators_.size(); ++i) {
        const bool no_dep = (cfg_.logical_channels[i].depends_on_ref_idx == kInvalidChannelIndex);
        arbitrators_[i]->beginCoordinatedFullResync(new_seq_no, no_dep, mono_now_ns);
    }
    // If start_of_day mode made a RealtimeOnly RefData channel immediately ready, propagate it.
    for (size_t i = 0; i < arbitrators_.size(); ++i) {
        if (cfg_.logical_channels[i].category == ChannelCategory::RefData &&
            arbitrators_[i]->isRefDataReady()) {
            propagateRefDataReady(static_cast<LogicalChannelIndex>(i), mono_now_ns);
        }
    }
    syncDesiredRfsJoinFlags();
}

void RecoveryCoordinator::propagateRefDataReady(LogicalChannelIndex ref_ch_idx, uint64_t mono_now_ns) noexcept {
    if (logger_) {
        logger_->log(AsyncLogger::Producer::Recovery, LogSeverity::Info,
                     "RefData channel '%s' reached REF_DATA_READY; releasing dependent channels",
                     cfg_.logical_channels[ref_ch_idx].name.c_str());
    }
    for (size_t i = 0; i < arbitrators_.size(); ++i) {
        if (cfg_.logical_channels[i].depends_on_ref_idx == ref_ch_idx) {
            const auto child_res = arbitrators_[i]->onParentRefDataReady(mono_now_ns);
            if (child_res.escalated_to_single_channel_rfs) {
                wakeTradeReplayForChannel(static_cast<LogicalChannelIndex>(i), mono_now_ns);
            }
        }
    }
    syncDesiredRfsJoinFlags();
}

void RecoveryCoordinator::wakeTradeReplayForChannel(LogicalChannelIndex md_ch_idx, uint64_t mono_now_ns) noexcept {
    if (md_ch_idx >= cfg_.logical_channels.size()) {
        return;
    }
    const auto& md_cfg = cfg_.logical_channels[md_ch_idx];
    if (md_cfg.category != ChannelCategory::MarketData) {
        return;
    }
    // Wake TradeReplay (e.g. 614) sharing the same RefData parent to fill any 341 trades missed
    // during L1/L2 RFS recovery (DESIGN 6.3 item 4 & 13.1).
    for (size_t i = 0; i < arbitrators_.size(); ++i) {
        const auto& tr_cfg = cfg_.logical_channels[i];
        if (tr_cfg.category == ChannelCategory::TradeReplay &&
            (tr_cfg.depends_on_ref_idx == md_cfg.depends_on_ref_idx ||
             tr_cfg.depends_on_ref_idx == kInvalidChannelIndex)) {
            (void)arbitrators_[i]->triggerSingleChannelRfs(mono_now_ns);
        }
    }
    syncDesiredRfsJoinFlags();
}

void RecoveryCoordinator::pollAsyncRequests(uint64_t mono_now_ns) noexcept {
    if (force_full_resync_req_.exchange(false, std::memory_order_acq_rel)) {
        in_halted_dr_ = false;
        upstream_blackout_ = false;
        if (logger_) {
            logger_->log(AsyncLogger::Producer::Recovery, LogSeverity::Warn,
                         "Executing operator force_full_resync (SIGUSR1): clearing all caches and starting two-phase RFS");
        }
        executeFullMarketResync(LifecycleAction::ResetAllMarketData,
                                MessageSource::Realtime,
                                0, 0, 1u, 0, 0, mono_now_ns);
    }

    for (size_t i = 0; i < arbitrators_.size() && i < kMaxLogicalChannels; ++i) {
        if (channel_resync_req_[i].exchange(false, std::memory_order_acq_rel)) {
            if (logger_) {
                logger_->log(AsyncLogger::Producer::Recovery, LogSeverity::Error,
                             "Executing single-channel RFS rebuild requested by BusinessEngine for channel=%s",
                             cfg_.logical_channels[i].name.c_str());
            }
            if (arbitrators_[i]->triggerSingleChannelRfs(mono_now_ns)) {
                wakeTradeReplayForChannel(static_cast<LogicalChannelIndex>(i), mono_now_ns);
            }
            syncDesiredRfsJoinFlags();
        }
    }
}

void RecoveryCoordinator::handleDrPacket(const RawPacketEvent& pkt, uint64_t mono_now_ns) noexcept {
    XdpPacketHeader hdr{};
    if (!validateXdpPacket(pkt.payload, pkt.payload_len, hdr)) {
        metrics_.channels[pkt.logical_channel_idx].corrupt_xdp_packets.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    auto& lv = liveness_[pkt.logical_channel_idx];
    const uint8_t l_idx = (pkt.line_id == FeedLine::LineB) ? 1u : 0u;
    lv.line_last_rx_mono_ns[l_idx] = mono_now_ns;
    lv.line_warned[l_idx] = false;
    lv.channel_last_rx_mono_ns = mono_now_ns;
    lv.channel_blackout_marked = false;
    last_any_traffic_mono_ns_ = mono_now_ns;

    if (hdr.msg_count == 0) {
        return; // Normal 2s DR channel heartbeat
    }

    // Site Failover DR Signal (105) processing (DESIGN 6.7 item 2 / Developer Guide 8.8 / Spec 3.4.3).
    // NOTE on the "< 5 minutes" requirement (Developer Guide 8.8 & SUMMARY 8.2):
    // LME states that the interval from primary site shutdown (loss of all multicast data) to
    // DRStatus=2 broadcast "can be as short as 5 minutes" (a LOWER bound on exchange failover time).
    // Therefore, client switchover preparation (clearing all caches, subscribing refresh channels,
    // and initiating rebuild) MUST complete FASTER than 5 minutes — executed immediately below
    // with zero artificial sleeps or waits.
    size_t offset = sizeof(XdpPacketHeader);
    for (uint8_t i = 0; i < hdr.msg_count; ++i) {
        const uint8_t* mptr = pkt.payload + offset;
        const uint16_t msize = readLeU16(mptr);
        const uint16_t mtype = readLeU16(mptr + 2);
        offset += msize;

        if (mtype != kMsgTypeDrSignal || msize < 8) {
            continue;
        }

        const uint32_t dr_status = readLeU32(mptr + 4);
        metrics_.dr_signal_status.store(dr_status, std::memory_order_relaxed);

        if (dr_status == 1u) {
            dr_completed_handled_ = false;
            upstream_blackout_ = false;
            if (!in_halted_dr_) {
                in_halted_dr_ = true;
                if (logger_) {
                    logger_->log(AsyncLogger::Producer::Recovery, LogSeverity::Alert,
                                 "DR Signal (105) DRStatus=1 received: clearing all market data and entering HALTED_DR");
                }
                emitGlobalLifecycle(LifecycleAction::ResetAllMarketData, MessageSource::Realtime,
                                    pkt.logical_channel_idx, pkt.ch_id, kMsgTypeDrSignal,
                                    hdr.send_time, pkt.rx_hw_ns);
                for (size_t c = 0; c < arbitrators_.size(); ++c) {
                    if (!is_dr_channel_[c]) {
                        arbitrators_[c]->enterHaltedDr();
                    }
                }
                syncDesiredRfsJoinFlags();
            }
        } else if (dr_status == 2u) {
            // ONLY the FIRST DRStatus=2 transition triggers the full two-phase RFS rebuild;
            // subsequent periodic DRStatus=2 broadcasts until end-of-day are ignored!
            if (!dr_completed_handled_) {
                const bool already_cleared_in_dr1 = in_halted_dr_;
                dr_completed_handled_ = true;
                in_halted_dr_ = false;
                upstream_blackout_ = false;
                rts_client_.onSiteFailoverCompleted();

                if (logger_) {
                    logger_->log(AsyncLogger::Producer::Recovery, LogSeverity::Warn,
                                 "DR Signal (105) first DRStatus=2 received: immediately starting two-phase RFS rebuild");
                }
                const LifecycleAction act = already_cleared_in_dr1
                                                ? LifecycleAction::None
                                                : LifecycleAction::ResetAllMarketData;
                executeFullMarketResync(act, MessageSource::Realtime,
                                        pkt.ch_id, kMsgTypeDrSignal, 1u,
                                        hdr.send_time, pkt.rx_hw_ns, mono_now_ns);
            }
        }
    }
}

void RecoveryCoordinator::handleRealtimeSeqReset(LogicalChannelIndex source_ch_idx,
                                                 uint32_t new_seq_no,
                                                 uint16_t ch_id,
                                                 uint64_t send_time_ns,
                                                 uint64_t rx_hw_ns,
                                                 uint64_t mono_now_ns) noexcept {
    // Concurrent Sequence Reset (100) idempotent merge (DESIGN 6.6 item 4):
    // If another channel ALREADY initiated a full-market reset epoch within seq_reset_dedup_window_ns_
    // and source_ch_idx has not yet joined that epoch, merge source_ch_idx into the active epoch
    // without wiping RefData/other channels that have already started or completed post-reset RFS!
    // Conversely, if source_ch_idx ALREADY joined the active epoch and receives a NEW 100 (with a
    // distinct packet timestamp, e.g. LMEsource Second Start-of-Day per DESIGN 6.4 item 1), start a
    // brand-new full-market reset epoch!
    const bool within_active_epoch =
        (active_seq_reset_epoch_ > 0) &&
        (mono_now_ns >= active_seq_reset_mono_ns_) &&
        ((mono_now_ns - active_seq_reset_mono_ns_) <= seq_reset_dedup_window_ns_) &&
        (channel_seq_reset_epoch_[source_ch_idx] < active_seq_reset_epoch_);

    if (within_active_epoch) {
        channel_seq_reset_epoch_[source_ch_idx] = active_seq_reset_epoch_;
        arbitrators_[source_ch_idx]->joinActiveSeqResetEpoch(new_seq_no, mono_now_ns);
        syncDesiredRfsJoinFlags();
        if (logger_) {
            logger_->log(AsyncLogger::Producer::Recovery, LogSeverity::Info,
                         "Merged concurrent Realtime Sequence Reset (100) from channel=%s into epoch=%llu",
                         cfg_.logical_channels[source_ch_idx].name.c_str(),
                         static_cast<unsigned long long>(active_seq_reset_epoch_));
        }
        return;
    }

    ++active_seq_reset_epoch_;
    active_seq_reset_mono_ns_ = mono_now_ns;
    channel_seq_reset_epoch_[source_ch_idx] = active_seq_reset_epoch_;

    if (logger_) {
        logger_->log(AsyncLogger::Producer::Recovery, LogSeverity::Warn,
                     "Realtime Sequence Reset (100) on channel=%s -> FULL-MARKET reset (epoch=%llu)",
                     cfg_.logical_channels[source_ch_idx].name.c_str(),
                     static_cast<unsigned long long>(active_seq_reset_epoch_));
    }

    // DESIGN 2.3.3: Full-market Sequence Reset is signaled to BusinessEngine via
    // LifecycleAction::ResetChannelState with msg_source == Realtime and msg_type == 100.
    executeFullMarketResync(LifecycleAction::ResetChannelState,
                            MessageSource::Realtime,
                            ch_id,
                            kMsgTypeSequenceReset,
                            new_seq_no,
                            send_time_ns,
                            rx_hw_ns,
                            mono_now_ns);
}

void RecoveryCoordinator::processPacket(const RawPacketEvent& pkt, uint64_t mono_now_ns) noexcept {
    const uint64_t now_ns = (mono_now_ns != 0) ? mono_now_ns : monotonicNowNs();
    if (!clock_initialized_) {
        clock_initialized_ = true;
        start_mono_ns_ = now_ns;
        last_any_traffic_mono_ns_ = now_ns;
        for (size_t i = 0; i < liveness_.size(); ++i) {
            liveness_[i].line_last_rx_mono_ns[0] = now_ns;
            liveness_[i].line_last_rx_mono_ns[1] = now_ns;
            liveness_[i].channel_last_rx_mono_ns = now_ns;
            arbitrators_[i]->seedInitialClock(now_ns);
        }
    }

    pollAsyncRequests(now_ns);

    if (pkt.logical_channel_idx >= arbitrators_.size()) {
        return;
    }

    if (pkt.stream_role == StreamRole::DrSignal || is_dr_channel_[pkt.logical_channel_idx]) {
        handleDrPacket(pkt, now_ns);
        return;
    }

    // Intraday Restart traffic return (DESIGN 6.5 / Developer Guide 8.6):
    // If all channels were silent > intraday_restart_blackout_ms with no DR 105 (UPSTREAM_BLACKOUT),
    // as soon as valid traffic returns on ANY channel, execute full market reset + two-phase RFS
    // WITHOUT waiting for a Sequence Reset (100)!
    if (upstream_blackout_ && !in_halted_dr_) {
        XdpPacketHeader probe_hdr{};
        if (validateXdpPacket(pkt.payload, pkt.payload_len, probe_hdr)) {
            upstream_blackout_ = false;
            if (logger_) {
                logger_->log(AsyncLogger::Producer::Recovery, LogSeverity::Warn,
                             "Traffic resumed after UPSTREAM_BLACKOUT on channel=%s: executing full reset + two-phase RFS",
                             cfg_.logical_channels[pkt.logical_channel_idx].name.c_str());
            }
            executeFullMarketResync(LifecycleAction::ResetAllMarketData,
                                    MessageSource::Realtime,
                                    pkt.ch_id, 0, 1u,
                                    probe_hdr.send_time, pkt.rx_hw_ns, now_ns);
        }
    }

    ArbitratorStepResult res = arbitrators_[pkt.logical_channel_idx]->onPacket(pkt, now_ns);
    if (res.valid_packet_accepted) {
        auto& lv = liveness_[pkt.logical_channel_idx];
        const uint8_t l_idx = (pkt.line_id == FeedLine::LineB) ? 1u : 0u;
        lv.line_last_rx_mono_ns[l_idx] = now_ns;
        lv.line_warned[l_idx] = false;
        lv.channel_last_rx_mono_ns = now_ns;
        lv.channel_blackout_marked = false;
        last_any_traffic_mono_ns_ = now_ns;
    }

    if (res.realtime_seq_reset_detected) {
        XdpPacketHeader hdr{};
        (void)validateXdpPacket(pkt.payload, pkt.payload_len, hdr);
        handleRealtimeSeqReset(pkt.logical_channel_idx,
                               res.seq_reset_new_seq_no,
                               pkt.ch_id,
                               hdr.send_time,
                               pkt.rx_hw_ns,
                               now_ns);
        // If the same UDP packet bundled trailing messages after the 100 message, spool/process them now!
        if (hdr.msg_count > 1u) {
            (void)arbitrators_[pkt.logical_channel_idx]->onPacket(pkt, now_ns);
        }
        return;
    }

    if (res.became_ref_data_ready) {
        propagateRefDataReady(pkt.logical_channel_idx, now_ns);
    }
    if (res.escalated_to_single_channel_rfs) {
        wakeTradeReplayForChannel(pkt.logical_channel_idx, now_ns);
    }
    syncDesiredRfsJoinFlags();
}

void RecoveryCoordinator::onTimerTick(uint64_t mono_now_ns) noexcept {
    const uint64_t now_ns = (mono_now_ns != 0) ? mono_now_ns : monotonicNowNs();
    if (!clock_initialized_) {
        clock_initialized_ = true;
        start_mono_ns_ = now_ns;
        last_any_traffic_mono_ns_ = now_ns;
        for (size_t i = 0; i < liveness_.size(); ++i) {
            liveness_[i].line_last_rx_mono_ns[0] = now_ns;
            liveness_[i].line_last_rx_mono_ns[1] = now_ns;
            liveness_[i].channel_last_rx_mono_ns = now_ns;
            arbitrators_[i]->seedInitialClock(now_ns);
        }
    }

    pollAsyncRequests(now_ns);

    if (in_halted_dr_) {
        return;
    }

    for (size_t i = 0; i < arbitrators_.size(); ++i) {
        if (is_dr_channel_[i]) {
            continue;
        }
        const ArbitratorStepResult res = arbitrators_[i]->onTimerTick(now_ns);
        if (res.became_ref_data_ready) {
            propagateRefDataReady(static_cast<LogicalChannelIndex>(i), now_ns);
        }
        if (res.escalated_to_single_channel_rfs) {
            wakeTradeReplayForChannel(static_cast<LogicalChannelIndex>(i), now_ns);
        }

        // Per-line silence warning (P1) and per-channel blackout check (DESIGN 8.2 & 9.2)
        auto& lv = liveness_[i];
        if (!lv.channel_has_endpoints) {
            continue;
        }
        // Skip silence alarms on RefreshOnly channels that have finished syncing (IDLE_SYNCED)
        if (arbitrators_[i]->topology() == ChannelTopology::RefreshOnly &&
            arbitrators_[i]->state() == ChannelRuntimeState::Normal) {
            continue;
        }

        for (uint8_t line = 0; line < 2u; ++line) {
            if (!lv.line_enabled[line]) continue;
            if (line_silence_warn_ns_ > 0 &&
                now_ns >= lv.line_last_rx_mono_ns[line] &&
                (now_ns - lv.line_last_rx_mono_ns[line]) > line_silence_warn_ns_ &&
                !lv.line_warned[line]) {
                lv.line_warned[line] = true;
                if (logger_) {
                    logger_->log(AsyncLogger::Producer::Recovery, LogSeverity::Warn,
                                 "Single-line silence > %llu ms on channel=%s line=%c",
                                 static_cast<unsigned long long>(cfg_.recovery_policy.line_silence_warn_ms),
                                 cfg_.logical_channels[i].name.c_str(),
                                 line == 0 ? 'A' : 'B');
                }
            }
        }

        if (channel_blackout_ns_ > 0 &&
            now_ns >= lv.channel_last_rx_mono_ns &&
            (now_ns - lv.channel_last_rx_mono_ns) > channel_blackout_ns_ &&
            !lv.channel_blackout_marked) {
            lv.channel_blackout_marked = true;
            arbitrators_[i]->markStaleExternal();
            if (logger_) {
                logger_->log(AsyncLogger::Producer::Recovery, LogSeverity::Error,
                             "CHANNEL_BLACKOUT > %llu ms on channel=%s (both lines silent)",
                             static_cast<unsigned long long>(cfg_.recovery_policy.channel_blackout_ms),
                             cfg_.logical_channels[i].name.c_str());
            }
        }
    }

    // All-channel silence > intraday_restart_blackout_ms with no DR 105 -> UPSTREAM_BLACKOUT (DESIGN 6.5)
    if (!upstream_blackout_ && intraday_restart_blackout_ns_ > 0 &&
        now_ns >= last_any_traffic_mono_ns_ &&
        (now_ns - last_any_traffic_mono_ns_) > intraday_restart_blackout_ns_) {
        upstream_blackout_ = true;
        for (size_t i = 0; i < arbitrators_.size(); ++i) {
            if (!is_dr_channel_[i]) {
                arbitrators_[i]->markStaleExternal();
            }
        }
        if (logger_) {
            logger_->log(AsyncLogger::Producer::Recovery, LogSeverity::Alert,
                         "UPSTREAM_BLACKOUT detected: all channels silent > %llu ms without DR 105",
                         static_cast<unsigned long long>(cfg_.recovery_policy.intraday_restart_blackout_ms));
        }
    }

    syncDesiredRfsJoinFlags();
}

} // namespace lme::md
