#include "lme/recovery/rfs_synchronizer.h"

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

inline uint64_t readLeU64(const uint8_t* p) noexcept {
    return static_cast<uint64_t>(readLeU32(p)) |
           (static_cast<uint64_t>(readLeU32(p + 4)) << 32);
}

} // namespace

bool validateXdpPacket(const uint8_t* payload, uint16_t payload_len, XdpPacketHeader& out_hdr) noexcept {
    if (!payload || payload_len < sizeof(XdpPacketHeader) || payload_len > kMaxUdpPayloadBytes) {
        return false;
    }

    out_hdr.pkt_size  = readLeU16(payload + 0);
    out_hdr.msg_count = payload[2];
    out_hdr.filler    = static_cast<char>(payload[3]);
    out_hdr.seq_num   = readLeU32(payload + 4);
    out_hdr.send_time = readLeU64(payload + 8);

    if (out_hdr.pkt_size != payload_len) {
        return false;
    }

    if (out_hdr.msg_count == 0) {
        return out_hdr.pkt_size == sizeof(XdpPacketHeader);
    }

    size_t offset = sizeof(XdpPacketHeader);
    for (uint8_t i = 0; i < out_hdr.msg_count; ++i) {
        if (offset + sizeof(XdpMsgHeader) > out_hdr.pkt_size) {
            return false;
        }
        const uint16_t msg_size = readLeU16(payload + offset);
        if (msg_size < sizeof(XdpMsgHeader) || offset + msg_size > out_hdr.pkt_size) {
            return false;
        }
        offset += msg_size;
    }
    return offset == out_hdr.pkt_size;
}

RfsSynchronizer::RfsSynchronizer(LogicalChannelIndex ch_idx,
                                 const std::string& channel_name,
                                 const RecoveryPolicyConfig& policy,
                                 MetricsRegistry& metrics,
                                 AsyncLogger* logger,
                                 size_t arena_bytes)
    : ch_idx_(ch_idx),
      channel_name_(channel_name),
      reorder_wait_ns_(policy.rfs_reorder_wait_ms * 1000000ULL),
      cycle_timeout_ns_(policy.rfs_cycle_timeout_ms * 1000000ULL),
      seq_reset_dedup_window_ns_(policy.seq_reset_dedup_window_ms * 1000000ULL),
      metrics_(metrics),
      logger_(logger),
      arena_capacity_(arena_bytes),
      arena_(static_cast<uint8_t*>(::operator new[](arena_bytes, std::align_val_t{64}))) {
    msg_meta_.resize(kDefaultMaxSnapshotMsgs);
}

RfsSynchronizer::~RfsSynchronizer() {
    ::operator delete[](arena_, std::align_val_t{64});
}

void RfsSynchronizer::clearRoundBuffers() noexcept {
    arena_used_ = 0;
    msg_count_ = 0;
    if (reorder_count_ > 0) {
        for (auto& slot : reorder_slots_) {
            slot.seq_num = 0;
        }
        reorder_count_ = 0;
    }
    reorder_gap_active_ = false;
    reorder_gap_start_mono_ns_ = 0;
    reorder_has_203_ = false;
    reorder_203_seq_ = 0;
}

void RfsSynchronizer::startSync(uint64_t mono_now_ns) noexcept {
    clearRoundBuffers();
    state_ = RfsSyncState::SeekingBoundary;
    expected_seq_ = 0;
    allow_seq_one_anchor_ = false;
    sync_start_mono_ns_ = mono_now_ns;
    completed_last_seq_num_ = 0;
    metrics_.channels[ch_idx_].rfs_started.fetch_add(1, std::memory_order_relaxed);
}

void RfsSynchronizer::stopSync() noexcept {
    clearRoundBuffers();
    state_ = RfsSyncState::Idle;
    expected_seq_ = 0;
    allow_seq_one_anchor_ = false;
    consecutive_timeouts_ = 0;
}

void RfsSynchronizer::consumeCompletedSnapshot(uint64_t mono_now_ns) noexcept {
    if (mono_now_ns >= sync_start_mono_ns_ && sync_start_mono_ns_ > 0) {
        const uint64_t dur_ms = (mono_now_ns - sync_start_mono_ns_) / 1000000ULL;
        metrics_.channels[ch_idx_].rfs_last_duration_ms.store(dur_ms, std::memory_order_relaxed);
    }
    metrics_.channels[ch_idx_].rfs_succeeded.fetch_add(1, std::memory_order_relaxed);
    stopSync();
}

bool RfsSynchronizer::isDuplicateRefreshReset(uint32_t pkt_seq,
                                              uint64_t send_time_ns,
                                              uint64_t mono_now_ns) const noexcept {
    if (!has_last_rfs_reset_) {
        return false;
    }
    if (pkt_seq != last_rfs_reset_pkt_seq_ || send_time_ns != last_rfs_reset_send_time_ns_) {
        return false;
    }
    if (mono_now_ns >= last_rfs_reset_mono_ns_ &&
        (mono_now_ns - last_rfs_reset_mono_ns_) > seq_reset_dedup_window_ns_) {
        return false;
    }
    return true;
}

RfsPacketOutcome RfsSynchronizer::abortCurrentRound(bool restart_from_203,
                                                    uint32_t boundary_seq_203,
                                                    uint64_t mono_now_ns) noexcept {
    metrics_.channels[ch_idx_].rfs_aborted_gap.fetch_add(1, std::memory_order_relaxed);
    if (logger_) {
        logger_->log(AsyncLogger::Producer::Recovery, LogSeverity::Warn,
                     "RFS round aborted due to sequence gap on channel=%s (expected_seq=%u)",
                     channel_name_.c_str(), expected_seq_);
    }
    clearRoundBuffers();
    if (restart_from_203) {
        state_ = RfsSyncState::Collecting;
        expected_seq_ = boundary_seq_203 + 1u;
        allow_seq_one_anchor_ = false;
        // Invariant: cycle timeout measures one anchored round, not time since sync start.
        sync_start_mono_ns_ = mono_now_ns;
    } else {
        state_ = RfsSyncState::SeekingBoundary;
        expected_seq_ = 0;
        allow_seq_one_anchor_ = false;
    }
    return RfsPacketOutcome::RoundAbortedGap;
}

bool RfsSynchronizer::appendSnapshotMessage(uint16_t ch_id,
                                            uint32_t seq_num,
                                            uint64_t pkt_send_time_ns,
                                            uint64_t rx_hw_ns,
                                            uint16_t msg_type,
                                            uint16_t msg_size,
                                            const uint8_t* msg_bytes) noexcept {
    if (msg_count_ >= msg_meta_.size() || arena_used_ + msg_size > arena_capacity_) {
        return false;
    }
    std::memcpy(arena_ + arena_used_, msg_bytes, msg_size);
    RfsBufferedMessageMeta& m = msg_meta_[msg_count_++];
    m.ch_id = ch_id;
    m.msg_type = msg_type;
    m.msg_size = msg_size;
    m.seq_num = seq_num;
    m.arena_offset = static_cast<uint32_t>(arena_used_);
    m.pkt_send_time_ns = pkt_send_time_ns;
    m.rx_hw_ns = rx_hw_ns;
    arena_used_ += msg_size;
    return true;
}

RfsPacketOutcome RfsSynchronizer::processOrderedCollectingMessage(uint16_t ch_id,
                                                                  uint32_t seq_num,
                                                                  uint64_t pkt_send_time_ns,
                                                                  uint64_t rx_hw_ns,
                                                                  uint16_t msg_type,
                                                                  uint16_t msg_size,
                                                                  const uint8_t* msg_bytes) noexcept {
    if (msg_type == kMsgTypeRefreshComplete) {
        if (msg_size < 8) {
            return abortCurrentRound(false, 0);
        }
        completed_last_seq_num_ = readLeU32(msg_bytes + 4);
        completed_ch_id_ = ch_id;
        completed_send_time_ns_ = pkt_send_time_ns;
        completed_rx_hw_ns_ = rx_hw_ns;
        expected_seq_ = seq_num + 1u;

        // Clear any leftover reorder state while keeping msg_meta_ & arena_ intact for commit.
        if (reorder_count_ > 0) {
            for (auto& slot : reorder_slots_) {
                slot.seq_num = 0;
            }
            reorder_count_ = 0;
        }
        reorder_gap_active_ = false;
        reorder_has_203_ = false;
        consecutive_timeouts_ = 0;
        state_ = RfsSyncState::CompletedHeld;
        return RfsPacketOutcome::SnapshotReady;
    }

    if (!appendSnapshotMessage(ch_id, seq_num, pkt_send_time_ns, rx_hw_ns, msg_type, msg_size, msg_bytes)) {
        if (logger_) {
            logger_->log(AsyncLogger::Producer::Recovery, LogSeverity::Error,
                         "RFS snapshot arena capacity exceeded on channel=%s; aborting round",
                         channel_name_.c_str());
        }
        return abortCurrentRound(false, 0);
    }
    expected_seq_ = seq_num + 1u;
    return RfsPacketOutcome::None;
}

RfsPacketOutcome RfsSynchronizer::drainReorderSlots() noexcept {
    while (reorder_count_ > 0) {
        ReorderSlot& slot = reorder_slots_[expected_seq_ & (kReorderCapacity - 1u)];
        if (slot.seq_num != expected_seq_) {
            break;
        }
        const uint32_t s_seq = slot.seq_num;
        const uint16_t s_chid = slot.ch_id;
        const uint16_t s_type = slot.msg_type;
        const uint16_t s_size = slot.msg_size;
        const uint64_t s_send = slot.pkt_send_time_ns;
        const uint64_t s_rxhw = slot.rx_hw_ns;
        slot.seq_num = 0;
        --reorder_count_;

        const RfsPacketOutcome out =
            processOrderedCollectingMessage(s_chid, s_seq, s_send, s_rxhw, s_type, s_size, slot.bytes);
        if (out != RfsPacketOutcome::None) {
            return out;
        }
    }
    if (reorder_count_ == 0) {
        reorder_gap_active_ = false;
    }
    return RfsPacketOutcome::None;
}

void RfsSynchronizer::insertReorderSlot(uint16_t ch_id,
                                        uint32_t seq_num,
                                        uint64_t pkt_send_time_ns,
                                        uint64_t rx_hw_ns,
                                        uint16_t msg_type,
                                        uint16_t msg_size,
                                        const uint8_t* msg_bytes,
                                        uint64_t mono_now_ns) noexcept {
    ReorderSlot& slot = reorder_slots_[seq_num & (kReorderCapacity - 1u)];
    if (slot.seq_num == seq_num) {
        return; // Duplicate on RFS redundant line
    }
    if (slot.seq_num == 0) {
        ++reorder_count_;
    }
    slot.seq_num = seq_num;
    slot.ch_id = ch_id;
    slot.msg_type = msg_type;
    slot.msg_size = msg_size;
    slot.pkt_send_time_ns = pkt_send_time_ns;
    slot.rx_hw_ns = rx_hw_ns;
    std::memcpy(slot.bytes, msg_bytes, msg_size);

    if (!reorder_gap_active_) {
        reorder_gap_active_ = true;
        reorder_gap_start_mono_ns_ = mono_now_ns;
    }
    if (msg_type == kMsgTypeRefreshComplete) {
        reorder_has_203_ = true;
        reorder_203_seq_ = seq_num;
    }
}

RfsPacketOutcome RfsSynchronizer::onRefreshPacket(const RawPacketEvent& pkt, uint64_t mono_now_ns) noexcept {
    if (state_ == RfsSyncState::Idle) {
        return RfsPacketOutcome::None;
    }
    ensureStartTimestamp(mono_now_ns);

    XdpPacketHeader hdr{};
    if (!validateXdpPacket(pkt.payload, pkt.payload_len, hdr)) {
        metrics_.channels[ch_idx_].corrupt_xdp_packets.fetch_add(1, std::memory_order_relaxed);
        return RfsPacketOutcome::CorruptPacket;
    }

    // Check for Sequence Reset (100) on the Refresh stream first (DESIGN 6.6 item 3 & DG 8.7):
    // A 100 on a Refresh stream clears ONLY this channel's rfs_snapshot_buffer, NEVER a market reset.
    if (hdr.msg_count > 0) {
        size_t scan_off = sizeof(XdpPacketHeader);
        for (uint8_t i = 0; i < hdr.msg_count; ++i) {
            const uint8_t* mptr = pkt.payload + scan_off;
            const uint16_t msize = readLeU16(mptr);
            const uint16_t mtype = readLeU16(mptr + 2);
            if (mtype == kMsgTypeSequenceReset) {
                if (isDuplicateRefreshReset(hdr.seq_num, hdr.send_time, mono_now_ns)) {
                    // Duplicate 100 from other RFS line; ignore the 100 and process any trailing msgs normally.
                    break;
                }
                has_last_rfs_reset_ = true;
                last_rfs_reset_pkt_seq_ = hdr.seq_num;
                last_rfs_reset_send_time_ns_ = hdr.send_time;
                last_rfs_reset_mono_ns_ = mono_now_ns;

                uint32_t new_seq_no = (msize >= 8) ? readLeU32(mptr + 4) : 1u;
                if (new_seq_no == 0) new_seq_no = 1u;

                clearRoundBuffers();
                state_ = RfsSyncState::Collecting;
                expected_seq_ = new_seq_no;
                allow_seq_one_anchor_ = false;
                // Invariant: cycle timeout measures one anchored round, not time since sync start.
                sync_start_mono_ns_ = mono_now_ns;
                if (logger_) {
                    logger_->log(AsyncLogger::Producer::Recovery, LogSeverity::Warn,
                                 "Refresh-stream Sequence Reset (100) on channel=%s; cleared RFS buffer only",
                                 channel_name_.c_str());
                }

                // Process any subsequent messages after 100 in the same packet if present.
                size_t post_off = scan_off + msize;
                uint32_t post_seq = new_seq_no;
                RfsPacketOutcome res = RfsPacketOutcome::RefreshStreamSeqReset;
                for (uint8_t j = static_cast<uint8_t>(i + 1u); j < hdr.msg_count; ++j) {
                    const uint8_t* pm = pkt.payload + post_off;
                    const uint16_t psize = readLeU16(pm);
                    const uint16_t ptype = readLeU16(pm + 2);
                    const RfsPacketOutcome sub = processOrderedCollectingMessage(
                        pkt.ch_id, post_seq, hdr.send_time, pkt.rx_hw_ns, ptype, psize, pm);
                    if (sub == RfsPacketOutcome::SnapshotReady || sub == RfsPacketOutcome::RoundAbortedGap) {
                        return sub;
                    }
                    ++post_seq;
                    post_off += psize;
                }
                return res;
            }
            scan_off += msize;
        }
    }

    // If we already hold a completed snapshot waiting on parent RefData gate, keep it intact.
    if (state_ == RfsSyncState::CompletedHeld) {
        return RfsPacketOutcome::None;
    }

    // Heartbeat handling on Refresh stream (msg_count == 0)
    if (hdr.msg_count == 0) {
        if (state_ == RfsSyncState::SeekingBoundary) {
            // Case 1 (Developer Guide 6.3.2.2.3): First packet is Heartbeat (channel idle between cycles).
            clearRoundBuffers();
            if (hdr.seq_num == 0) {
                expected_seq_ = 1u;
                allow_seq_one_anchor_ = false;
            } else if (hdr.seq_num == 1u) {
                expected_seq_ = 2u;
                allow_seq_one_anchor_ = true;
            } else {
                expected_seq_ = hdr.seq_num + 1u;
                allow_seq_one_anchor_ = false;
            }
            state_ = RfsSyncState::Collecting;
            // Invariant: cycle timeout measures one anchored round, not time since sync start.
            sync_start_mono_ns_ = mono_now_ns;
            return RfsPacketOutcome::None;
        }

        if (state_ == RfsSyncState::Collecting) {
            if (reorder_gap_active_ && mono_now_ns >= reorder_gap_start_mono_ns_ &&
                (mono_now_ns - reorder_gap_start_mono_ns_) >= reorder_wait_ns_) {
                return abortCurrentRound(reorder_has_203_, reorder_203_seq_, mono_now_ns);
            }
            if (expected_seq_ > 1u && !allow_seq_one_anchor_ && hdr.seq_num >= expected_seq_) {
                if (reorder_wait_ns_ == 0 || (hdr.seq_num - expected_seq_) >= kReorderCapacity) {
                    return abortCurrentRound(false, 0, mono_now_ns);
                }
                if (!reorder_gap_active_) {
                    reorder_gap_active_ = true;
                    reorder_gap_start_mono_ns_ = mono_now_ns;
                }
            }
        }
        return RfsPacketOutcome::None;
    }

    // Data packet handling (msg_count > 0)
    RfsPacketOutcome outcome = RfsPacketOutcome::None;
    size_t offset = sizeof(XdpPacketHeader);

    for (uint8_t i = 0; i < hdr.msg_count; ++i) {
        const uint8_t* mptr = pkt.payload + offset;
        const uint16_t msize = readLeU16(mptr);
        const uint16_t mtype = readLeU16(mptr + 2);
        const uint32_t cur_seq = hdr.seq_num + static_cast<uint32_t>(i);
        offset += msize;

        if (mtype == kMsgTypeSequenceReset) {
            continue; // Duplicate 100 skipped above
        }

        if (state_ == RfsSyncState::SeekingBoundary) {
            if (mtype == kMsgTypeRefreshComplete) {
                // Case 2 & end of Case 3 (Developer Guide 6.3.2.2.3):
                // Refresh Complete (203) closes the prior partial round and anchors the next round!
                clearRoundBuffers();
                expected_seq_ = cur_seq + 1u;
                allow_seq_one_anchor_ = false;
                state_ = RfsSyncState::Collecting;
                // Invariant: cycle timeout measures one anchored round, not time since sync start.
                sync_start_mono_ns_ = mono_now_ns;
            }
            // Case 3: non-203 messages in SeekingBoundary belong to an incomplete mid-round and are discarded.
            continue;
        }

        if (state_ == RfsSyncState::Collecting) {
            // If a prior reorder gap timed out OR a new round (> reorder_203_seq_) has already started
            // while the prior round still had a missing packet, abort the prior round cleanly.
            if (reorder_gap_active_) {
                const bool timed_out = (mono_now_ns >= reorder_gap_start_mono_ns_) &&
                                       ((mono_now_ns - reorder_gap_start_mono_ns_) >= reorder_wait_ns_);
                const bool next_round_started = reorder_has_203_ && (cur_seq > reorder_203_seq_);
                if (timed_out || next_round_started) {
                    const bool has_203 = reorder_has_203_;
                    const uint32_t b203 = reorder_203_seq_;
                    outcome = abortCurrentRound(has_203, b203, mono_now_ns);
                    if (!has_203) {
                        // Now back in SeekingBoundary; check if this message itself is 203!
                        if (mtype == kMsgTypeRefreshComplete) {
                            expected_seq_ = cur_seq + 1u;
                            state_ = RfsSyncState::Collecting;
                            // Invariant: cycle timeout measures one anchored round, not time since sync start.
                            sync_start_mono_ns_ = mono_now_ns;
                        }
                        continue;
                    }
                    // Otherwise we anchored at b203 + 1 and fall through to process cur_seq in Round 2!
                }
            }

            if (allow_seq_one_anchor_ && msg_count_ == 0 && cur_seq == 1u) {
                expected_seq_ = 1u;
                allow_seq_one_anchor_ = false;
            }

            if (cur_seq < expected_seq_) {
                // Duplicate RFS message from redundant line
                continue;
            }

            if (cur_seq == expected_seq_) {
                allow_seq_one_anchor_ = false;
                const RfsPacketOutcome step = processOrderedCollectingMessage(
                    pkt.ch_id, cur_seq, hdr.send_time, pkt.rx_hw_ns, mtype, msize, mptr);
                if (step == RfsPacketOutcome::SnapshotReady || step == RfsPacketOutcome::RoundAbortedGap) {
                    return step;
                }
                const RfsPacketOutcome drained = drainReorderSlots();
                if (drained == RfsPacketOutcome::SnapshotReady || drained == RfsPacketOutcome::RoundAbortedGap) {
                    return drained;
                }
            } else {
                // cur_seq > expected_seq_: RFS sequence gap
                allow_seq_one_anchor_ = false;
                const uint32_t gap_span = cur_seq - expected_seq_;
                if (reorder_wait_ns_ == 0 || gap_span >= kReorderCapacity) {
                    const bool is_203 = (mtype == kMsgTypeRefreshComplete);
                    outcome = abortCurrentRound(is_203, cur_seq, mono_now_ns);
                } else {
                    insertReorderSlot(pkt.ch_id, cur_seq, hdr.send_time, pkt.rx_hw_ns,
                                      mtype, msize, mptr, mono_now_ns);
                }
            }
        }
    }

    return outcome;
}

RfsPacketOutcome RfsSynchronizer::onTimerTick(uint64_t mono_now_ns) noexcept {
    if (state_ == RfsSyncState::Idle || state_ == RfsSyncState::CompletedHeld) {
        return RfsPacketOutcome::None;
    }
    ensureStartTimestamp(mono_now_ns);

    RfsPacketOutcome out = RfsPacketOutcome::None;
    if (state_ == RfsSyncState::Collecting && reorder_gap_active_) {
        if (mono_now_ns >= reorder_gap_start_mono_ns_ &&
            (mono_now_ns - reorder_gap_start_mono_ns_) >= reorder_wait_ns_) {
            out = abortCurrentRound(reorder_has_203_, reorder_203_seq_, mono_now_ns);
        }
    }

    if (cycle_timeout_ns_ > 0 && sync_start_mono_ns_ > 0 &&
        mono_now_ns >= sync_start_mono_ns_ &&
        (mono_now_ns - sync_start_mono_ns_) >= cycle_timeout_ns_) {
        metrics_.channels[ch_idx_].rfs_timeout.fetch_add(1, std::memory_order_relaxed);
        ++consecutive_timeouts_;
        if (logger_) {
            const LogSeverity sev = (consecutive_timeouts_ >= 2u) ? LogSeverity::Alert : LogSeverity::Error;
            logger_->log(AsyncLogger::Producer::Recovery, sev,
                         "RFS sync timeout (#%u) on channel=%s after %llu ms; restarting boundary search",
                         consecutive_timeouts_, channel_name_.c_str(),
                         static_cast<unsigned long long>((mono_now_ns - sync_start_mono_ns_) / 1000000ULL));
        }
        clearRoundBuffers();
        state_ = RfsSyncState::SeekingBoundary;
        expected_seq_ = 0;
        allow_seq_one_anchor_ = false;
        sync_start_mono_ns_ = mono_now_ns;
    }

    return out;
}

} // namespace lme::md
