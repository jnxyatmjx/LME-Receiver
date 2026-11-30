#include "lme/recovery/channel_arbitrator.h"

#include <cstdlib>
#include <cstring>
#include <new>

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

// ============================================================================
// RealtimeMessageSpool
// ============================================================================

size_t RealtimeMessageSpool::roundUpPow2(size_t n) noexcept {
    if (n < 16u) return 16u;
    size_t p = 16u;
    while (p < n) {
        p <<= 1u;
    }
    return p;
}

RealtimeMessageSpool::RealtimeMessageSpool(size_t capacity_msgs, size_t arena_bytes)
    : capacity_(roundUpPow2(capacity_msgs)),
      mask_(capacity_ - 1u),
      arena_size_(roundUpPow2(arena_bytes)),
      arena_mask_(arena_size_ - 1u),
      history_cap_(capacity_ * 2u),
      history_mask_(history_cap_ - 1u) {
    // calloc maps demand-zeroed anonymous pages without eagerly touching physical RSS.
    slots_ = static_cast<Slot*>(std::calloc(capacity_, sizeof(Slot)));
    if (!slots_) {
        throw std::bad_alloc();
    }
    arena_ = static_cast<uint8_t*>(::operator new[](arena_size_, std::align_val_t{64}));
    history_ = static_cast<HistoryEntry*>(::operator new[](history_cap_ * sizeof(HistoryEntry), std::align_val_t{64}));
}

RealtimeMessageSpool::~RealtimeMessageSpool() {
    ::operator delete[](history_, std::align_val_t{64});
    ::operator delete[](arena_, std::align_val_t{64});
    std::free(slots_);
}

void RealtimeMessageSpool::evictOldestHistoryEntry() noexcept {
    while (history_head_ < history_tail_) {
        const HistoryEntry& he = history_[history_head_ & history_mask_];
        ++history_head_;
        Slot& s = slots_[he.seq_num & mask_];
        if (s.seq_num == he.seq_num && s.arena_pos == he.arena_pos) {
            s.seq_num = 0;
            if (count_ > 0) --count_;
            overflow_evicted_ = true;
            arena_oldest_pos_ = (history_head_ < history_tail_)
                                    ? history_[history_head_ & history_mask_].arena_pos
                                    : arena_write_pos_;
            return;
        }
    }
    arena_oldest_pos_ = arena_write_pos_;
}

RealtimeMessageSpool::InsertResult RealtimeMessageSpool::insert(uint32_t seq_num,
                                                                uint16_t ch_id,
                                                                FeedLine line_id,
                                                                uint64_t pkt_send_time_ns,
                                                                uint64_t rx_hw_ns,
                                                                uint64_t arrival_mono_ns,
                                                                uint16_t msg_type,
                                                                uint16_t msg_size,
                                                                const uint8_t* msg_bytes) noexcept {
    if (seq_num == 0 || msg_size > kMaxXdpMsgBytes || msg_size > arena_size_) {
        return InsertResult::DroppedTooOld;
    }

    Slot& slot = slots_[seq_num & mask_];
    if (slot.seq_num == seq_num) {
        return InsertResult::Duplicate;
    }

    InsertResult result = InsertResult::Inserted;
    if (slot.seq_num != 0) {
        // Ring index collision across capacity_ window: keep newer, drop older (DESIGN 10 line 800).
        if (seq_num < slot.seq_num) {
            overflow_evicted_ = true;
            return InsertResult::DroppedTooOld;
        }
        // Evict older message at this ring index
        slot.seq_num = 0;
        if (count_ > 0) --count_;
        overflow_evicted_ = true;
        result = InsertResult::EvictedOldest;
    }

    // Ensure contiguous slice in circular byte arena (no wrap split inside a single message).
    const size_t offset_in_arena = static_cast<size_t>(arena_write_pos_ & arena_mask_);
    if (offset_in_arena + msg_size > arena_size_) {
        arena_write_pos_ += (arena_size_ - offset_in_arena);
    }

    // Reclaim oldest arena or history entries if full ("keep new, drop old", DESIGN 10).
    while ((history_tail_ - history_head_) >= history_cap_ ||
           (count_ > 0 && (arena_write_pos_ + msg_size - arena_oldest_pos_) > arena_size_)) {
        evictOldestHistoryEntry();
        result = InsertResult::EvictedOldest;
    }

    if (count_ == 0) {
        arena_oldest_pos_ = arena_write_pos_;
    }

    const uint64_t write_pos = arena_write_pos_;
    std::memcpy(arena_ + (write_pos & arena_mask_), msg_bytes, msg_size);
    arena_write_pos_ += msg_size;

    slot.seq_num = seq_num;
    slot.ch_id = ch_id;
    slot.msg_type = msg_type;
    slot.msg_size = msg_size;
    slot.line_id = static_cast<uint8_t>(line_id);
    slot.arena_pos = write_pos;
    slot.pkt_send_time_ns = pkt_send_time_ns;
    slot.rx_hw_ns = rx_hw_ns;
    slot.arrival_mono_ns = arrival_mono_ns;

    HistoryEntry& he = history_[history_tail_ & history_mask_];
    he.seq_num = seq_num;
    he.arena_pos = write_pos;
    he.arena_end = arena_write_pos_;
    ++history_tail_;

    ++count_;
    if (count_ > high_watermark_) {
        high_watermark_ = count_;
    }
    return result;
}

bool RealtimeMessageSpool::peek(uint32_t seq_num, SpooledMessageView& out) const noexcept {
    if (seq_num == 0 || count_ == 0) {
        return false;
    }
    const Slot& slot = slots_[seq_num & mask_];
    if (slot.seq_num != seq_num) {
        return false;
    }
    out.seq_num = slot.seq_num;
    out.ch_id = slot.ch_id;
    out.msg_type = slot.msg_type;
    out.msg_size = slot.msg_size;
    out.line_id = static_cast<FeedLine>(slot.line_id);
    out.pkt_send_time_ns = slot.pkt_send_time_ns;
    out.rx_hw_ns = slot.rx_hw_ns;
    out.arrival_mono_ns = slot.arrival_mono_ns;
    out.bytes = arena_ + (slot.arena_pos & arena_mask_);
    return true;
}

void RealtimeMessageSpool::erase(uint32_t seq_num) noexcept {
    if (seq_num == 0 || count_ == 0) {
        return;
    }
    Slot& slot = slots_[seq_num & mask_];
    if (slot.seq_num == seq_num) {
        slot.seq_num = 0;
        --count_;
        while (history_head_ < history_tail_) {
            const HistoryEntry& front = history_[history_head_ & history_mask_];
            const Slot& fs = slots_[front.seq_num & mask_];
            if (fs.seq_num == front.seq_num && fs.arena_pos == front.arena_pos) {
                arena_oldest_pos_ = front.arena_pos;
                break;
            }
            ++history_head_;
        }
        if (count_ == 0) {
            history_head_ = history_tail_;
            arena_oldest_pos_ = arena_write_pos_;
        }
    }
}

void RealtimeMessageSpool::clear() noexcept {
    while (history_head_ < history_tail_) {
        const HistoryEntry& he = history_[history_head_ & history_mask_];
        ++history_head_;
        Slot& s = slots_[he.seq_num & mask_];
        if (s.seq_num == he.seq_num) {
            s.seq_num = 0;
        }
    }
    history_head_ = 0;
    history_tail_ = 0;
    arena_write_pos_ = 0;
    arena_oldest_pos_ = 0;
    count_ = 0;
    overflow_evicted_ = false;
}

void RealtimeMessageSpool::discardUpTo(uint32_t last_seq_num) noexcept {
    if (count_ == 0 || last_seq_num == 0) {
        return;
    }
    uint64_t new_tail = history_head_;
    for (uint64_t pos = history_head_; pos < history_tail_; ++pos) {
        const HistoryEntry he = history_[pos & history_mask_];
        Slot& s = slots_[he.seq_num & mask_];
        if (s.seq_num != he.seq_num || s.arena_pos != he.arena_pos) {
            continue; // Already erased
        }
        if (s.seq_num <= last_seq_num && s.msg_type != kMsgTypeSequenceReset) {
            s.seq_num = 0;
            if (count_ > 0) --count_;
        } else {
            history_[new_tail & history_mask_] = he;
            ++new_tail;
        }
    }
    history_tail_ = new_tail;
    if (history_head_ < history_tail_) {
        arena_oldest_pos_ = history_[history_head_ & history_mask_].arena_pos;
    } else {
        history_head_ = 0;
        history_tail_ = 0;
        arena_write_pos_ = 0;
        arena_oldest_pos_ = 0;
    }
}

uint32_t RealtimeMessageSpool::findSmallestSeqAbove(uint32_t after_seq, uint64_t* out_arrival_mono_ns) noexcept {
    if (count_ == 0) {
        return 0;
    }
    uint32_t best_seq = 0;
    uint64_t best_arrival = 0;
    uint64_t new_tail = history_head_;

    for (uint64_t pos = history_head_; pos < history_tail_; ++pos) {
        const HistoryEntry he = history_[pos & history_mask_];
        const Slot& s = slots_[he.seq_num & mask_];
        if (s.seq_num != he.seq_num || s.arena_pos != he.arena_pos) {
            continue;
        }
        history_[new_tail & history_mask_] = he;
        ++new_tail;
        if (s.seq_num > after_seq && (best_seq == 0 || s.seq_num < best_seq)) {
            best_seq = s.seq_num;
            best_arrival = s.arrival_mono_ns;
        }
    }
    history_tail_ = new_tail;
    if (history_head_ < history_tail_) {
        arena_oldest_pos_ = history_[history_head_ & history_mask_].arena_pos;
    }
    if (best_seq != 0 && out_arrival_mono_ns) {
        *out_arrival_mono_ns = best_arrival;
    }
    return best_seq;
}

// ============================================================================
// ChannelArbitrator
// ============================================================================

ChannelArbitrator::ChannelArbitrator(LogicalChannelIndex ch_idx,
                                     const LogicalChannelConfig& ch_cfg,
                                     ChannelTopology topology,
                                     uint16_t primary_ch_id,
                                     const RecoveryPolicyConfig& policy,
                                     bool parent_ref_initially_ready,
                                     ISequencedEventSink& sink,
                                     IRetransmissionClient& rts_client,
                                     MetricsRegistry& metrics,
                                     AsyncLogger* logger)
    : ch_idx_(ch_idx),
      ch_cfg_(ch_cfg),
      topology_(topology),
      primary_ch_id_(primary_ch_id),
      policy_(policy),
      gap_wait_ns_(policy.gap_arbitration_wait_ms * 1000000ULL),
      seq_reset_dedup_window_ns_(policy.seq_reset_dedup_window_ms * 1000000ULL),
      sink_(sink),
      rts_client_(rts_client),
      metrics_(metrics),
      logger_(logger),
      spool_(policy.realtime_spool_capacity_msgs),
      rfs_(ch_idx, ch_cfg.name, policy, metrics, logger),
      parent_ref_ready_(parent_ref_initially_ready) {
    if (ch_cfg_.category == ChannelCategory::DrControl) {
        ref_data_ready_ = true;
        setState(ChannelRuntimeState::Normal);
    } else if (policy_.startup_mode == "start_of_day" && topology_ != ChannelTopology::RefreshOnly) {
        if (parent_ref_ready_) {
            if (ch_cfg_.category == ChannelCategory::RefData) {
                ref_data_ready_ = true;
            }
            setState(ChannelRuntimeState::Normal);
        } else {
            setState(ChannelRuntimeState::WaitRefDep);
        }
    } else {
        // Default: auto_intraday_safe (DESIGN 3.3 & 5.2 & 6.4).
        // Pass 0 for initial timestamp so RfsSynchronizer anchors to the first real or simulated clock tick.
        if (!parent_ref_ready_) {
            if (topology_ == ChannelTopology::DualStream || topology_ == ChannelTopology::RefreshOnly) {
                rfs_.startSync(0);
            }
            setState(ChannelRuntimeState::WaitRefDep);
        } else if (topology_ == ChannelTopology::DualStream || topology_ == ChannelTopology::RefreshOnly) {
            rfs_.startSync(0);
            setState(ChannelRuntimeState::Refreshing);
        } else {
            if (ch_cfg_.category == ChannelCategory::RefData) {
                ref_data_ready_ = true;
            }
            setState(ChannelRuntimeState::Normal);
        }
    }
}

void ChannelArbitrator::setState(ChannelRuntimeState s) noexcept {
    state_ = s;
    MetricChannelState ms = MetricChannelState::Normal;
    switch (s) {
        case ChannelRuntimeState::Normal:     ms = MetricChannelState::Normal; break;
        case ChannelRuntimeState::GapWait:    ms = MetricChannelState::GapWait; break;
        case ChannelRuntimeState::Refreshing: ms = MetricChannelState::Refreshing; break;
        case ChannelRuntimeState::WaitRefDep: ms = MetricChannelState::WaitRefDep; break;
        case ChannelRuntimeState::HaltedDr:   ms = MetricChannelState::HaltedDr; break;
    }
    metrics_.channels[ch_idx_].state.store(static_cast<uint8_t>(ms), std::memory_order_relaxed);
}

void ChannelArbitrator::updateSpoolMetrics() noexcept {
    metrics_.channels[ch_idx_].spool_occupancy_msgs.store(spool_.count(), std::memory_order_relaxed);
    metrics_.channels[ch_idx_].spool_high_watermark.store(spool_.highWatermark(), std::memory_order_relaxed);
}

bool ChannelArbitrator::isRefreshSubscriptionDesired() const noexcept {
    if (topology_ == ChannelTopology::RealtimeOnly) {
        return false;
    }
    return rfs_.isSyncActive();
}

void ChannelArbitrator::emitLifecycle(LifecycleAction action,
                                      MessageSource src,
                                      uint16_t ch_id,
                                      uint32_t seq_num,
                                      uint16_t msg_type,
                                      uint64_t send_time_ns,
                                      uint64_t rx_hw_ns) noexcept {
    std::memset(&scratch_seq_ev_, 0, sizeof(SequencedEvent) - kMaxXdpMsgBytes);
    scratch_seq_ev_.is_lifecycle_event = true;
    scratch_seq_ev_.lifecycle_action = action;
    scratch_seq_ev_.msg_source = src;
    scratch_seq_ev_.logical_channel_idx = ch_idx_;
    scratch_seq_ev_.ch_id = (ch_id != 0) ? ch_id : primary_ch_id_;
    scratch_seq_ev_.msg_seq_num = seq_num;
    scratch_seq_ev_.pkt_send_time_ns = send_time_ns;
    scratch_seq_ev_.rx_hw_ns = rx_hw_ns;
    scratch_seq_ev_.msg_type = msg_type;
    scratch_seq_ev_.msg_size = 0;

    if (!sink_.tryPushSequencedEvent(scratch_seq_ev_)) {
        metrics_.arb_queue_drops_total.fetch_add(1, std::memory_order_relaxed);
    }
}

void ChannelArbitrator::emitOrderedMessage(MessageSource src,
                                           uint16_t ch_id,
                                           uint32_t seq_num,
                                           uint64_t send_time_ns,
                                           uint64_t rx_hw_ns,
                                           uint16_t msg_type,
                                           uint16_t msg_size,
                                           const uint8_t* msg_bytes) noexcept {
    scratch_seq_ev_.is_lifecycle_event = false;
    scratch_seq_ev_.lifecycle_action = LifecycleAction::None;
    scratch_seq_ev_.msg_source = src;
    scratch_seq_ev_.logical_channel_idx = ch_idx_;
    scratch_seq_ev_.ch_id = ch_id;
    scratch_seq_ev_.msg_seq_num = seq_num;
    scratch_seq_ev_.pkt_send_time_ns = send_time_ns;
    scratch_seq_ev_.rx_hw_ns = rx_hw_ns;
    scratch_seq_ev_.msg_type = msg_type;
    scratch_seq_ev_.msg_size = msg_size;
    std::memcpy(scratch_seq_ev_.msg_bytes, msg_bytes, msg_size);

    if (!sink_.tryPushSequencedEvent(scratch_seq_ev_)) {
        metrics_.arb_queue_drops_total.fetch_add(1, std::memory_order_relaxed);
    }
}

bool ChannelArbitrator::isDuplicateRealtimeSeqReset(uint32_t pkt_seq,
                                                    uint64_t send_time_ns,
                                                    uint64_t mono_now_ns) const noexcept {
    if (!has_last_rt_reset_) {
        return false;
    }
    if (pkt_seq != last_rt_reset_pkt_seq_ || send_time_ns != last_rt_reset_send_time_ns_) {
        return false;
    }
    if (mono_now_ns >= last_rt_reset_mono_ns_ &&
        (mono_now_ns - last_rt_reset_mono_ns_) > seq_reset_dedup_window_ns_) {
        return false;
    }
    return true;
}

void ChannelArbitrator::recordRealtimeSeqReset(uint32_t pkt_seq,
                                               uint64_t send_time_ns,
                                               uint64_t mono_now_ns) noexcept {
    has_last_rt_reset_ = true;
    last_rt_reset_pkt_seq_ = pkt_seq;
    last_rt_reset_send_time_ns_ = send_time_ns;
    last_rt_reset_mono_ns_ = mono_now_ns;
}

void ChannelArbitrator::markStaleExternal() noexcept {
    if (!stale_emitted_ && ch_cfg_.category != ChannelCategory::DrControl) {
        stale_emitted_ = true;
        emitLifecycle(LifecycleAction::MarkChannelStale, MessageSource::Realtime, primary_ch_id_);
    }
}

void ChannelArbitrator::enterHaltedDr() noexcept {
    spool_.clear();
    updateSpoolMetrics();
    rfs_.stopSync();
    parent_ref_ready_ = (ch_cfg_.depends_on_ref_idx == kInvalidChannelIndex);
    ref_data_ready_ = false;
    stale_emitted_ = true;
    is_single_channel_rfs_ = false;
    degraded_l2_unrecoverable_gap_ = false;
    gap_missing_begin_ = 0;
    gap_target_end_ = 0;
    setState(ChannelRuntimeState::HaltedDr);
}

void ChannelArbitrator::beginCoordinatedFullResync(uint32_t new_seq_no,
                                                   bool parent_ref_ready,
                                                   uint64_t mono_now_ns) noexcept {
    spool_.clear();
    updateSpoolMetrics();
    rfs_.stopSync();

    next_seq_num_ = (new_seq_no == 0) ? 1u : new_seq_no;
    parent_ref_ready_ = parent_ref_ready;
    ref_data_ready_ = false;
    stale_emitted_ = true;
    is_single_channel_rfs_ = false;
    degraded_l2_unrecoverable_gap_ = false;
    gap_missing_begin_ = 0;
    gap_target_end_ = 0;

    if (ch_cfg_.category == ChannelCategory::DrControl) {
        ref_data_ready_ = true;
        stale_emitted_ = false;
        setState(ChannelRuntimeState::Normal);
        return;
    }

    if (topology_ == ChannelTopology::DualStream || topology_ == ChannelTopology::RefreshOnly) {
        rfs_.startSync(mono_now_ns);
        if (parent_ref_ready_) {
            setState(ChannelRuntimeState::Refreshing);
        } else {
            setState(ChannelRuntimeState::WaitRefDep);
        }
    } else {
        // RealtimeOnly data channel (e.g. L1 without 611)
        if (parent_ref_ready_) {
            if (ch_cfg_.category == ChannelCategory::RefData) {
                ref_data_ready_ = true;
            }
            stale_emitted_ = false;
            setState(ChannelRuntimeState::Normal);
        } else {
            setState(ChannelRuntimeState::WaitRefDep);
        }
    }
}

void ChannelArbitrator::joinActiveSeqResetEpoch(uint32_t new_seq_no, uint64_t mono_now_ns) noexcept {
    // Discard any pre-100 messages buffered before this channel's own Sequence Reset (100) arrived,
    // reset next_seq_num_ = new_seq_no, and keep ongoing RFS collection running cleanly.
    spool_.clear();
    updateSpoolMetrics();
    next_seq_num_ = (new_seq_no == 0) ? 1u : new_seq_no;
    degraded_l2_unrecoverable_gap_ = false;
    gap_missing_begin_ = 0;
    gap_target_end_ = 0;

    if (topology_ == ChannelTopology::DualStream && !rfs_.isSyncActive() && state_ != ChannelRuntimeState::Normal) {
        rfs_.startSync(mono_now_ns);
    }
}

bool ChannelArbitrator::triggerSingleChannelRfs(uint64_t mono_now_ns) noexcept {
    if (state_ == ChannelRuntimeState::HaltedDr || ch_cfg_.category == ChannelCategory::DrControl) {
        return false;
    }

    if (topology_ == ChannelTopology::RefreshOnly) {
        // Wake IDLE_SYNCED TradeReplay (614) for one round of trade collection!
        if (!rfs_.isSyncActive()) {
            rfs_.startSync(mono_now_ns);
            setState(parent_ref_ready_ ? ChannelRuntimeState::Refreshing : ChannelRuntimeState::WaitRefDep);
            return true;
        }
        return false;
    }

    if (topology_ == ChannelTopology::RealtimeOnly) {
        if (!stale_emitted_) {
            stale_emitted_ = true;
            emitLifecycle(LifecycleAction::MarkChannelStale, MessageSource::Realtime, primary_ch_id_);
        }
        if (ch_cfg_.book_level == BookLevel::L2) {
            degraded_l2_unrecoverable_gap_ = true;
            if (logger_) {
                logger_->log(AsyncLogger::Producer::Recovery, LogSeverity::Alert,
                             "L2 channel=%s requested RFS rebuild but has no Refresh endpoint enabled; staying Stale!",
                             ch_cfg_.name.c_str());
            }
        }
        return false;
    }

    if (state_ == ChannelRuntimeState::Refreshing || state_ == ChannelRuntimeState::WaitRefDep) {
        return false; // Already refreshing
    }

    if (!stale_emitted_) {
        stale_emitted_ = true;
        emitLifecycle(LifecycleAction::MarkChannelStale, MessageSource::Realtime, primary_ch_id_);
    }
    is_single_channel_rfs_ = true;
    rfs_.startSync(mono_now_ns);
    setState(parent_ref_ready_ ? ChannelRuntimeState::Refreshing : ChannelRuntimeState::WaitRefDep);
    return true;
}

void ChannelArbitrator::drainContiguousSpool() noexcept {
    RealtimeMessageSpool::SpooledMessageView view{};
    while (spool_.peek(next_seq_num_, view)) {
        const uint8_t line_idx = (view.line_id == FeedLine::LineB) ? 1u : 0u;
        metrics_.channels[ch_idx_].line_first_arrival[line_idx].fetch_add(1, std::memory_order_relaxed);

        emitOrderedMessage(MessageSource::Realtime,
                           view.ch_id,
                           view.seq_num,
                           view.pkt_send_time_ns,
                           view.rx_hw_ns,
                           view.msg_type,
                           view.msg_size,
                           view.bytes);
        spool_.erase(next_seq_num_);
        ++next_seq_num_;
    }
    updateSpoolMetrics();
}

void ChannelArbitrator::commitHeldSnapshotAndCutover(uint64_t mono_now_ns, ArbitratorStepResult& res) noexcept {
    if (!rfs_.hasCompletedSnapshot() || !parent_ref_ready_) {
        return;
    }

    const uint32_t last_seq = rfs_.completedLastSeqNum();
    const uint16_t snap_chid = rfs_.completedChId();
    const uint64_t snap_send = rfs_.completedSendTimeNs();
    const uint64_t snap_rx   = rfs_.completedRxHwNs();

    if (topology_ == ChannelTopology::RefreshOnly) {
        // TradeReplay (614): deliver one full round of 341 trades for idempotent dedup, then enter IDLE_SYNCED.
        emitLifecycle(LifecycleAction::SnapshotBegin, MessageSource::RefreshSnapshot,
                      snap_chid, 0, 0, snap_send, snap_rx);
        const size_t cnt = rfs_.bufferedMessageCount();
        for (size_t i = 0; i < cnt; ++i) {
            const auto& m = rfs_.bufferedMessageMeta(i);
            emitOrderedMessage(MessageSource::RefreshSnapshot, m.ch_id, m.seq_num,
                               m.pkt_send_time_ns, m.rx_hw_ns, m.msg_type, m.msg_size,
                               rfs_.bufferedMessageBytes(m));
        }
        emitLifecycle(LifecycleAction::SnapshotCommit, MessageSource::RefreshSnapshot,
                      snap_chid, last_seq, kMsgTypeRefreshComplete, snap_send, snap_rx);
        rfs_.consumeCompletedSnapshot(mono_now_ns);
        stale_emitted_ = false;
        emitLifecycle(LifecycleAction::ChannelRecovered, MessageSource::RefreshSnapshot,
                      snap_chid, last_seq, 0, snap_send, snap_rx);
        setState(ChannelRuntimeState::Normal); // IDLE_SYNCED
        return;
    }

    // DualStream: emit single-channel ResetChannelState (RefreshSnapshot, 203) -> SnapshotBegin ->
    // buffered snapshot messages -> SnapshotCommit(LastSeqNum), then CUTOVER (DESIGN 5.3 & 6.3).
    emitLifecycle(LifecycleAction::ResetChannelState, MessageSource::RefreshSnapshot,
                  snap_chid, last_seq, kMsgTypeRefreshComplete, snap_send, snap_rx);
    emitLifecycle(LifecycleAction::SnapshotBegin, MessageSource::RefreshSnapshot,
                  snap_chid, 0, 0, snap_send, snap_rx);

    const size_t cnt = rfs_.bufferedMessageCount();
    for (size_t i = 0; i < cnt; ++i) {
        const auto& m = rfs_.bufferedMessageMeta(i);
        emitOrderedMessage(MessageSource::RefreshSnapshot, m.ch_id, m.seq_num,
                           m.pkt_send_time_ns, m.rx_hw_ns, m.msg_type, m.msg_size,
                           rfs_.bufferedMessageBytes(m));
    }

    emitLifecycle(LifecycleAction::SnapshotCommit, MessageSource::RefreshSnapshot,
                  snap_chid, last_seq, kMsgTypeRefreshComplete, snap_send, snap_rx);
    rfs_.consumeCompletedSnapshot(mono_now_ns);

    // CUTOVER: drop spooled realtime messages <= LastSeqNum; LastSeqNum == 0 -> nextSeqNum = 1.
    spool_.discardUpTo(last_seq);
    next_seq_num_ = (last_seq == 0u) ? 1u : (last_seq + 1u);
    drainContiguousSpool();

    if (spool_.empty() && !spool_.hadOverflowEviction()) {
        stale_emitted_ = false;
        is_single_channel_rfs_ = false;
        emitLifecycle(LifecycleAction::ChannelRecovered, MessageSource::Realtime,
                      primary_ch_id_, (next_seq_num_ > 1u ? next_seq_num_ - 1u : 0u), 0, snap_send, snap_rx);
        setState(ChannelRuntimeState::Normal);
        if (ch_cfg_.category == ChannelCategory::RefData && !ref_data_ready_) {
            ref_data_ready_ = true;
            res.became_ref_data_ready = true;
        }
    } else {
        // Remaining spooled messages have a hole > LastSeqNum + 1 (DESIGN 5.2: CUTOVER -> GAP_WAIT or RFS).
        uint64_t next_hole_arrival = mono_now_ns;
        const uint32_t min_above = spool_.findSmallestSeqAbove(next_seq_num_ - 1u, &next_hole_arrival);
        if (spool_.hadOverflowEviction() || min_above == 0u ||
            (min_above - next_seq_num_) > policy_.max_small_gap_msgs) {
            spool_.clearOverflowFlag();
            rfs_.startSync(mono_now_ns);
            setState(ChannelRuntimeState::Refreshing);
        } else {
            metrics_.channels[ch_idx_].gaps_detected.fetch_add(1, std::memory_order_relaxed);
            gap_missing_begin_ = next_seq_num_;
            gap_target_end_ = min_above - 1u;
            gap_start_mono_ns_ = mono_now_ns;
            setState(ChannelRuntimeState::GapWait);
        }
    }
}

void ChannelArbitrator::escalateGapToRecovery(uint64_t mono_now_ns, ArbitratorStepResult& res) noexcept {
    // Check reserved RTS extension point first (Phase 1 NullRetransmissionClient always returns false).
    if (rts_client_.isAvailable() && gap_target_end_ >= next_seq_num_) {
        if (rts_client_.requestRetransmit(primary_ch_id_, next_seq_num_, gap_target_end_)) {
            return;
        }
    }

    metrics_.channels[ch_idx_].gaps_escalated_rfs.fetch_add(1, std::memory_order_relaxed);
    if (!stale_emitted_) {
        stale_emitted_ = true;
        emitLifecycle(LifecycleAction::MarkChannelStale, MessageSource::Realtime, primary_ch_id_, next_seq_num_);
    }

    if (topology_ == ChannelTopology::DualStream) {
        if (logger_) {
            logger_->log(AsyncLogger::Producer::Recovery, LogSeverity::Warn,
                         "Gap [%u..%u] on channel=%s escalated to single-channel RFS",
                         next_seq_num_, gap_target_end_, ch_cfg_.name.c_str());
        }
        is_single_channel_rfs_ = true;
        res.escalated_to_single_channel_rfs = true;
        rfs_.startSync(mono_now_ns);
        setState(parent_ref_ready_ ? ChannelRuntimeState::Refreshing : ChannelRuntimeState::WaitRefDep);
        return;
    }

    // DESIGN Section 10 Asymmetry when Refresh stream is disabled / absent:
    // - L1 (321 Top Of Book is full-overwrite): allowed to skip gap after MarkChannelStale so subsequent
    //   321 messages self-heal per instrument.
    // - L2 (322 Aggregate Order Book is stateful delta): MUST NEVER skip a gap! Stay Stale + P0 Alert.
    if (ch_cfg_.book_level == BookLevel::L1) {
        const uint32_t skip_to = spool_.findSmallestSeqAbove(next_seq_num_ - 1u);
        if (skip_to > next_seq_num_) {
            if (logger_) {
                logger_->log(AsyncLogger::Producer::Recovery, LogSeverity::Warn,
                             "Degraded L1 channel=%s (no 611 refresh) skipping gap [%u..%u] after MarkChannelStale",
                             ch_cfg_.name.c_str(), next_seq_num_, skip_to - 1u);
            }
            next_seq_num_ = skip_to;
            drainContiguousSpool();
        } else if (gap_target_end_ >= next_seq_num_) {
            next_seq_num_ = gap_target_end_ + 1u;
        }
        if (spool_.empty()) {
            stale_emitted_ = false;
            emitLifecycle(LifecycleAction::ChannelRecovered, MessageSource::Realtime,
                          primary_ch_id_, next_seq_num_ - 1u);
            setState(ChannelRuntimeState::Normal);
        } else {
            const uint32_t next_rem = spool_.findSmallestSeqAbove(next_seq_num_ - 1u, &gap_start_mono_ns_);
            gap_missing_begin_ = next_seq_num_;
            gap_target_end_ = (next_rem > 0u) ? (next_rem - 1u) : next_seq_num_;
            setState(ChannelRuntimeState::GapWait);
        }
    } else {
        // L2 (or RefData) without Refresh: NEVER skip gap; lock channel in Stale state and emit P0 alert!
        degraded_l2_unrecoverable_gap_ = true;
        setState(ChannelRuntimeState::Refreshing);
        if (logger_) {
            logger_->log(AsyncLogger::Producer::Recovery, LogSeverity::Alert,
                         "L2/stateful channel=%s encountered unhealed gap [%u..%u] with no Refresh stream; "
                         "refusing to skip gap and keeping book Stale!",
                         ch_cfg_.name.c_str(), next_seq_num_, gap_target_end_);
        }
    }
}

ArbitratorStepResult ChannelArbitrator::onParentRefDataReady(uint64_t mono_now_ns) noexcept {
    ArbitratorStepResult res{};
    parent_ref_ready_ = true;
    if (state_ != ChannelRuntimeState::WaitRefDep) {
        return res;
    }

    if (topology_ == ChannelTopology::DualStream || topology_ == ChannelTopology::RefreshOnly) {
        if (rfs_.hasCompletedSnapshot()) {
            commitHeldSnapshotAndCutover(mono_now_ns, res);
        } else {
            if (!rfs_.isSyncActive()) {
                rfs_.startSync(mono_now_ns);
            }
            setState(ChannelRuntimeState::Refreshing);
        }
        return res;
    }

    // RealtimeOnly channel released from WaitRefDep:
    drainContiguousSpool();
    if (spool_.empty()) {
        stale_emitted_ = false;
        setState(ChannelRuntimeState::Normal);
    } else {
        const uint32_t min_seq = spool_.findSmallestSeqAbove(next_seq_num_ - 1u, &gap_start_mono_ns_);
        const uint32_t gap_len = (min_seq > next_seq_num_) ? (min_seq - next_seq_num_) : 1u;
        metrics_.channels[ch_idx_].gaps_detected.fetch_add(1, std::memory_order_relaxed);
        gap_missing_begin_ = next_seq_num_;
        gap_target_end_ = min_seq - 1u;
        if (gap_len > policy_.max_small_gap_msgs) {
            escalateGapToRecovery(mono_now_ns, res);
        } else {
            setState(ChannelRuntimeState::GapWait);
        }
    }
    return res;
}

ArbitratorStepResult ChannelArbitrator::handleRefreshPacket(const RawPacketEvent& pkt,
                                                            uint64_t mono_now_ns) noexcept {
    ArbitratorStepResult res{};
    if (state_ == ChannelRuntimeState::HaltedDr) {
        return res;
    }

    // Soft-gate in AlwaysJoinedSoftGate mode: ignore Refresh packets when channel is Normal / IDLE_SYNCED.
    if (!rfs_.isSyncActive()) {
        XdpPacketHeader tmp{};
        if (validateXdpPacket(pkt.payload, pkt.payload_len, tmp)) {
            res.valid_packet_accepted = true;
        } else {
            metrics_.channels[ch_idx_].corrupt_xdp_packets.fetch_add(1, std::memory_order_relaxed);
        }
        return res;
    }

    const RfsPacketOutcome rfs_out = rfs_.onRefreshPacket(pkt, mono_now_ns);
    if (rfs_out != RfsPacketOutcome::CorruptPacket) {
        res.valid_packet_accepted = true;
    }

    if (rfs_out == RfsPacketOutcome::SnapshotReady && parent_ref_ready_) {
        commitHeldSnapshotAndCutover(mono_now_ns, res);
    }
    return res;
}

ArbitratorStepResult ChannelArbitrator::handleRealtimePacket(const RawPacketEvent& pkt,
                                                             const XdpPacketHeader& hdr,
                                                             uint64_t mono_now_ns) noexcept {
    ArbitratorStepResult res{};
    res.valid_packet_accepted = true;

    if (state_ == ChannelRuntimeState::HaltedDr) {
        return res;
    }

    // 1. Scan for Realtime Sequence Reset (MsgType == 100) BEFORE sequence filtering (DESIGN 6.1.1 & 6.6).
    if (hdr.msg_count > 0) {
        size_t scan_off = sizeof(XdpPacketHeader);
        for (uint8_t i = 0; i < hdr.msg_count; ++i) {
            const uint8_t* mptr = pkt.payload + scan_off;
            const uint16_t msize = readLeU16(mptr);
            const uint16_t mtype = readLeU16(mptr + 2);
            if (mtype == kMsgTypeSequenceReset) {
                if (isDuplicateRealtimeSeqReset(hdr.seq_num, hdr.send_time, mono_now_ns)) {
                    metrics_.channels[ch_idx_].dup_msgs_skipped.fetch_add(1, std::memory_order_relaxed);
                    if (hdr.msg_count == 1u) {
                        metrics_.channels[ch_idx_].dup_packets_skipped.fetch_add(1, std::memory_order_relaxed);
                        return res;
                    }
                    break;
                }
                recordRealtimeSeqReset(hdr.seq_num, hdr.send_time, mono_now_ns);
                uint32_t new_seq_no = (msize >= 8) ? readLeU32(mptr + 4) : 1u;
                if (new_seq_no == 0u) new_seq_no = 1u;

                res.realtime_seq_reset_detected = true;
                res.seq_reset_new_seq_no = new_seq_no;
                // Note: RecoveryCoordinator will execute full-market reset / epoch merge on all channels.
                // If this packet also bundled trailing post-reset messages after 100, they will be
                // handled below once coordinator resets state, or coordinator handles 100 first.
                return res;
            }
            scan_off += msize;
        }
    }

    // If L2 channel without Refresh encountered an unrecoverable gap, keep Stale and refuse all deltas!
    if (degraded_l2_unrecoverable_gap_) {
        return res;
    }

    // 2. Heartbeat branch (msg_count == 0): NEVER advances next_seq_num_!
    if (hdr.msg_count == 0) {
        // NOTE (Known Protocol Blind Spot — DESIGN 6.1.1 & SUMMARY 8.4):
        // Heartbeat tail-loss detection is strictly guarded by (next_seq_num_ > 1) because
        // prior to the first message of the session (e.g. Start of Day with LastSeqNum == 0),
        // LMEsource publishes Heartbeats carrying SeqNum = 1 (Developer Guide 6.3.2.2.3 Note).
        // Therefore, when next_seq_num_ == 1, if message #1 is lost on both lines and followed
        // by a SeqNum = 1 Heartbeat, the Heartbeat cannot distinguish "no message sent yet"
        // from "message #1 lost"; that gap is only exposed when message #2 arrives.
        if (state_ == ChannelRuntimeState::Normal && next_seq_num_ > 1u && hdr.seq_num >= next_seq_num_) {
            const uint32_t gap_len = hdr.seq_num - next_seq_num_ + 1u;
            metrics_.channels[ch_idx_].gaps_detected.fetch_add(1, std::memory_order_relaxed);
            gap_missing_begin_ = next_seq_num_;
            gap_target_end_ = hdr.seq_num;
            gap_start_mono_ns_ = mono_now_ns;

            if (gap_len > policy_.max_small_gap_msgs) {
                escalateGapToRecovery(mono_now_ns, res);
            } else {
                setState(ChannelRuntimeState::GapWait);
            }
        } else if (state_ == ChannelRuntimeState::GapWait && hdr.seq_num > gap_target_end_) {
            gap_target_end_ = hdr.seq_num;
            if ((gap_target_end_ - next_seq_num_ + 1u) > policy_.max_small_gap_msgs) {
                escalateGapToRecovery(mono_now_ns, res);
            }
        }
        return res;
    }

    // 3. If waiting on RefData or collecting RFS snapshot, spool all incoming Realtime messages!
    if (state_ == ChannelRuntimeState::WaitRefDep || state_ == ChannelRuntimeState::Refreshing) {
        size_t offset = sizeof(XdpPacketHeader);
        for (uint8_t i = 0; i < hdr.msg_count; ++i) {
            const uint8_t* mptr = pkt.payload + offset;
            const uint16_t msize = readLeU16(mptr);
            const uint16_t mtype = readLeU16(mptr + 2);
            const uint32_t cur_seq = hdr.seq_num + static_cast<uint32_t>(i);
            offset += msize;
            if (mtype == kMsgTypeSequenceReset) continue;

            const auto ins = spool_.insert(cur_seq, pkt.ch_id, pkt.line_id, hdr.send_time,
                                           pkt.rx_hw_ns, mono_now_ns, mtype, msize, mptr);
            if (ins == RealtimeMessageSpool::InsertResult::Duplicate) {
                metrics_.channels[ch_idx_].dup_msgs_skipped.fetch_add(1, std::memory_order_relaxed);
            }
        }
        updateSpoolMetrics();
        return res;
    }

    // 4. Normal / GapWait message-level FCFS arbitration (DESIGN 6.1.1 & Developer Guide 6.2.2)
    const uint64_t pkt_end_seq = static_cast<uint64_t>(hdr.seq_num) + static_cast<uint64_t>(hdr.msg_count);
    if (pkt_end_seq <= static_cast<uint64_t>(next_seq_num_)) {
        // Entire packet is duplicate!
        metrics_.channels[ch_idx_].dup_packets_skipped.fetch_add(1, std::memory_order_relaxed);
        return res;
    }

    if (hdr.seq_num <= next_seq_num_) {
        // Packet covers next_seq_num_ (exact hit or heterogeneous framing partial overlap)!
        const bool was_in_gap_wait = (state_ == ChannelRuntimeState::GapWait);
        const uint8_t line_idx = (pkt.line_id == FeedLine::LineB) ? 1u : 0u;

        size_t offset = sizeof(XdpPacketHeader);
        for (uint8_t i = 0; i < hdr.msg_count; ++i) {
            const uint8_t* mptr = pkt.payload + offset;
            const uint16_t msize = readLeU16(mptr);
            const uint16_t mtype = readLeU16(mptr + 2);
            const uint32_t cur_seq = hdr.seq_num + static_cast<uint32_t>(i);
            offset += msize;

            if (mtype == kMsgTypeSequenceReset) continue;

            if (cur_seq < next_seq_num_) {
                metrics_.channels[ch_idx_].dup_msgs_skipped.fetch_add(1, std::memory_order_relaxed);
                continue;
            }
            if (cur_seq == next_seq_num_) {
                // Erase from spool if a later part of a heterogeneous packet had been spooled earlier
                spool_.erase(cur_seq);
                metrics_.channels[ch_idx_].line_first_arrival[line_idx].fetch_add(1, std::memory_order_relaxed);
                emitOrderedMessage(MessageSource::Realtime, pkt.ch_id, cur_seq, hdr.send_time,
                                   pkt.rx_hw_ns, mtype, msize, mptr);
                ++next_seq_num_;
            }
        }

        // Drain any contiguous messages waiting in realtime_spool!
        drainContiguousSpool();

        if (was_in_gap_wait) {
            if (spool_.empty() && next_seq_num_ > gap_target_end_) {
                metrics_.channels[ch_idx_].gaps_healed_by_line.fetch_add(1, std::memory_order_relaxed);
                gap_missing_begin_ = 0;
                gap_target_end_ = 0;
                if (stale_emitted_) {
                    stale_emitted_ = false;
                    is_single_channel_rfs_ = false;
                    emitLifecycle(LifecycleAction::ChannelRecovered, MessageSource::Realtime,
                                  pkt.ch_id, next_seq_num_ - 1u, 0, hdr.send_time, pkt.rx_hw_ns);
                }
                setState(ChannelRuntimeState::Normal);
                if (ch_cfg_.category == ChannelCategory::RefData && !ref_data_ready_) {
                    ref_data_ready_ = true;
                    res.became_ref_data_ready = true;
                }
            } else if (next_seq_num_ > gap_missing_begin_) {
                // First hole healed, advanced to a second discontinuous hole in spool (DESIGN 6.2 item 2)!
                metrics_.channels[ch_idx_].gaps_healed_by_line.fetch_add(1, std::memory_order_relaxed);
                uint64_t hole_arrival = mono_now_ns;
                const uint32_t next_rem = spool_.findSmallestSeqAbove(next_seq_num_ - 1u, &hole_arrival);
                gap_missing_begin_ = next_seq_num_;
                if (next_rem > next_seq_num_) {
                    gap_target_end_ = next_rem - 1u;
                    gap_start_mono_ns_ = hole_arrival;
                }
            }
        }
        return res;
    }

    // 5. Out-of-order / sequence gap: hdr.seq_num > next_seq_num_
    size_t offset = sizeof(XdpPacketHeader);
    for (uint8_t i = 0; i < hdr.msg_count; ++i) {
        const uint8_t* mptr = pkt.payload + offset;
        const uint16_t msize = readLeU16(mptr);
        const uint16_t mtype = readLeU16(mptr + 2);
        const uint32_t cur_seq = hdr.seq_num + static_cast<uint32_t>(i);
        offset += msize;
        if (mtype == kMsgTypeSequenceReset) continue;

        const auto ins = spool_.insert(cur_seq, pkt.ch_id, pkt.line_id, hdr.send_time,
                                       pkt.rx_hw_ns, mono_now_ns, mtype, msize, mptr);
        if (ins == RealtimeMessageSpool::InsertResult::Duplicate) {
            metrics_.channels[ch_idx_].dup_msgs_skipped.fetch_add(1, std::memory_order_relaxed);
        }
    }
    updateSpoolMetrics();

    const uint32_t gap_len = hdr.seq_num - next_seq_num_;
    if (state_ == ChannelRuntimeState::Normal) {
        metrics_.channels[ch_idx_].gaps_detected.fetch_add(1, std::memory_order_relaxed);
        gap_missing_begin_ = next_seq_num_;
        gap_target_end_ = hdr.seq_num - 1u;
        gap_start_mono_ns_ = mono_now_ns;

        if (gap_len > policy_.max_small_gap_msgs || spool_.hadOverflowEviction()) {
            spool_.clearOverflowFlag();
            escalateGapToRecovery(mono_now_ns, res);
        } else {
            setState(ChannelRuntimeState::GapWait);
        }
    } else if (state_ == ChannelRuntimeState::GapWait) {
        if (hdr.seq_num - 1u > gap_target_end_) {
            gap_target_end_ = hdr.seq_num - 1u;
        }
        if (gap_len > policy_.max_small_gap_msgs || spool_.hadOverflowEviction()) {
            spool_.clearOverflowFlag();
            escalateGapToRecovery(mono_now_ns, res);
        }
    }
    return res;
}

ArbitratorStepResult ChannelArbitrator::onPacket(const RawPacketEvent& pkt, uint64_t mono_now_ns) noexcept {
    if (pkt.stream_role == StreamRole::Refresh) {
        return handleRefreshPacket(pkt, mono_now_ns);
    }

    XdpPacketHeader hdr{};
    if (!validateXdpPacket(pkt.payload, pkt.payload_len, hdr)) {
        metrics_.channels[ch_idx_].corrupt_xdp_packets.fetch_add(1, std::memory_order_relaxed);
        return ArbitratorStepResult{};
    }

    ArbitratorStepResult res = handleRealtimePacket(pkt, hdr, mono_now_ns);

    // If packet had bundled business messages AFTER a Sequence Reset (100) in the same UDP datagram,
    // note LMEsource sends 100 standalone at Start of Day, while RecoveryCoordinator resets state on 100.
    return res;
}

ArbitratorStepResult ChannelArbitrator::onTimerTick(uint64_t mono_now_ns) noexcept {
    ArbitratorStepResult res{};
    if (state_ == ChannelRuntimeState::HaltedDr || degraded_l2_unrecoverable_gap_) {
        return res;
    }

    if (state_ == ChannelRuntimeState::GapWait) {
        if (mono_now_ns >= gap_start_mono_ns_ && (mono_now_ns - gap_start_mono_ns_) >= gap_wait_ns_) {
            escalateGapToRecovery(mono_now_ns, res);
        }
    }

    if (rfs_.isSyncActive()) {
        (void)rfs_.onTimerTick(mono_now_ns);
        if (rfs_.hasCompletedSnapshot() && parent_ref_ready_) {
            commitHeldSnapshotAndCutover(mono_now_ns, res);
        }
    }

    return res;
}

} // namespace lme::md
