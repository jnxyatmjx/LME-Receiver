#pragma once

#include <cstddef>
#include <cstdint>
#include <ctime>
#include <type_traits>

namespace lme::md {

// Compact logical channel index assigned at startup (0 .. N-1).
using LogicalChannelIndex = uint16_t;
inline constexpr LogicalChannelIndex kInvalidChannelIndex = 0xFFFFu;
inline constexpr size_t kMaxLogicalChannels = 64;
inline constexpr size_t kMaxEndpoints = 256;

// Stream role (DESIGN 2.3.1 / Interface Spec 2.1 & 3.4.3)
enum class StreamRole : uint8_t {
    Realtime = 0,
    Refresh  = 1,
    DrSignal = 2
};

// Redundant feed line identifier (DESIGN 2.3.1 / Developer Guide 2.1)
enum class FeedLine : uint8_t {
    LineA = 0,
    LineB = 1
};

// Functional channel category for RefData gating and recovery coordination (DESIGN 2.3.1)
enum class ChannelCategory : uint8_t {
    RefData     = 0,
    MarketData  = 1,
    TradeReplay = 2,
    DrControl   = 3
};

// Interface Spec 3.2: maximum packet size is 1500 bytes.
inline constexpr size_t kMaxUdpPayloadBytes = 1500;

// Layer 1 -> Layer 2 contract (DESIGN 2.3.2)
struct alignas(64) RawPacketEvent {
    uint64_t            rx_hw_ns;
    LogicalChannelIndex logical_channel_idx;
    uint16_t            ch_id;
    uint16_t            payload_len;
    StreamRole          stream_role;
    FeedLine            line_id;
    uint32_t            src_ip_be;
    uint8_t             payload[kMaxUdpPayloadBytes];
};
static_assert(std::is_trivially_copyable_v<RawPacketEvent>, "RawPacketEvent must be trivially copyable");

class IRawPacketSink {
public:
    virtual ~IRawPacketSink() = default;
    virtual bool tryPushRawPacket(const RawPacketEvent& pkt) noexcept = 0;
};

#pragma pack(push, 1)
// Transport packet header (16 bytes, Little-Endian, Interface Spec 3.2.1)
struct XdpPacketHeader {
    uint16_t pkt_size;
    uint8_t  msg_count;
    char     filler;
    uint32_t seq_num;
    uint64_t send_time;
};
static_assert(sizeof(XdpPacketHeader) == 16, "XdpPacketHeader must be 16 bytes");

// Common message header (4 bytes, Little-Endian, Interface Spec 3.3)
struct XdpMsgHeader {
    uint16_t msg_size;
    uint16_t msg_type;
};
static_assert(sizeof(XdpMsgHeader) == 4, "XdpMsgHeader must be 4 bytes");
#pragma pack(pop)

// Lifecycle actions emitted from Layer 2 to Layer 3 (DESIGN 2.3.3)
enum class LifecycleAction : uint8_t {
    None               = 0,
    MarkChannelStale   = 1,
    ResetChannelState  = 2,
    SnapshotBegin      = 3,
    SnapshotCommit     = 4,
    ChannelRecovered   = 5,
    ResetAllMarketData = 6
};

enum class MessageSource : uint8_t {
    Realtime        = 0,
    RefreshSnapshot = 1,
    Retransmission  = 2
};

inline constexpr size_t kMaxXdpMsgBytes = kMaxUdpPayloadBytes - sizeof(XdpPacketHeader);

// Layer 2 -> Layer 3 contract (DESIGN 2.3.3)
struct alignas(64) SequencedEvent {
    bool                is_lifecycle_event;
    LifecycleAction     lifecycle_action;
    MessageSource       msg_source;
    LogicalChannelIndex logical_channel_idx;
    uint16_t            ch_id;
    uint32_t            msg_seq_num;
    uint64_t            pkt_send_time_ns;
    uint64_t            rx_hw_ns;
    uint16_t            msg_type;
    uint16_t            msg_size;
    uint8_t             msg_bytes[kMaxXdpMsgBytes];
};
static_assert(std::is_trivially_copyable_v<SequencedEvent>, "SequencedEvent must be trivially copyable");

class ISequencedEventSink {
public:
    virtual ~ISequencedEventSink() = default;
    virtual bool tryPushSequencedEvent(const SequencedEvent& ev) noexcept = 0;
};

// Extension point: TCP Retransmission Service client interface (DESIGN 2.3.4)
class IRetransmissionClient {
public:
    virtual ~IRetransmissionClient() = default;
    virtual bool isAvailable() const noexcept = 0;
    virtual bool requestRetransmit(uint16_t ch_id, uint32_t begin_seq, uint32_t end_seq) noexcept = 0;
    virtual void onSiteFailoverCompleted() noexcept = 0;
};

// Extension point: Order Book builder plugin interface (DESIGN 2.3.4)
class IOrderBookBuilder {
public:
    virtual ~IOrderBookBuilder() = default;
    virtual void onChannelReset() noexcept = 0;
    virtual void onChannelStale() noexcept = 0;
    virtual void onOrderBookClear(uint64_t tradable_instrument_id, uint64_t time_of_event) noexcept = 0;
    virtual bool onBookMessage(uint16_t msg_type, MessageSource src,
                               const uint8_t* msg_bytes, uint16_t msg_size) noexcept = 0;
};

// Control MsgType constants (consumed in Layer 2)
inline constexpr uint16_t kMsgTypeSequenceReset   = 100;
inline constexpr uint16_t kMsgTypeDrSignal        = 105;
inline constexpr uint16_t kMsgTypeRefreshComplete = 203;

inline uint64_t monotonicNowNs() noexcept {
    struct timespec ts {};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL + static_cast<uint64_t>(ts.tv_nsec);
}

inline uint64_t realtimeNowNs() noexcept {
    struct timespec ts {};
    clock_gettime(CLOCK_REALTIME, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL + static_cast<uint64_t>(ts.tv_nsec);
}

} // namespace lme::md
