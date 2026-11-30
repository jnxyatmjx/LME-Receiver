#pragma once

#include "lme/async_logger.h"
#include "lme/common.h"
#include "lme/config.h"
#include "lme/metrics.h"
#include "lme/reception/endpoint_router.h"

#include <cstddef>
#include <cstdint>
#include <ctime>
#include <sys/types.h>

namespace lme::md {

// Runtime dlopen/dlsym ExaNIC X10 kernel-bypass adapter (DESIGN 11.1).
// Reuses ONLY the 5 ExaNIC operations + release calls from main_parse.cpp:
//   - exanic_acquire_handle / exanic_release_handle
//   - exanic_acquire_rx_buffer / exanic_release_rx_buffer
//   - exanic_receive_frame
//   - exanic_expand_timestamp
//   - exanic_cycles_to_timespec
// Reports cleanly unavailable if libexanic.so is not installed on the host.
class ExaNicRxAdapter {
public:
    struct exanic_handle_opaque;
    struct exanic_rx_opaque;
    using exanic_t          = exanic_handle_opaque;
    using exanic_rx_t       = exanic_rx_opaque;
    using exanic_cycles32_t = uint32_t;
    using exanic_cycles_t   = uint64_t;

    ExaNicRxAdapter(const ReceiverConfig& cfg,
                    const EndpointRouter& router,
                    IRawPacketSink& sink,
                    MetricsRegistry& metrics,
                    AsyncLogger* logger = nullptr);
    ~ExaNicRxAdapter();

    ExaNicRxAdapter(const ExaNicRxAdapter&) = delete;
    ExaNicRxAdapter& operator=(const ExaNicRxAdapter&) = delete;

    bool isLibraryAvailable() const noexcept { return dl_handle_ != nullptr; }
    bool open();
    void close();
    bool isOpen() const noexcept { return exanic_ != nullptr && exanic_rx_ != nullptr; }

    // Non-blocking busy-spin poll for up to max_frames frames per call.
    size_t pollOnce(size_t max_frames = 64) noexcept;

private:
    bool loadSymbols() noexcept;

    using AcquireHandleFn    = exanic_t* (*)(const char* device_name);
    using ReleaseHandleFn    = void (*)(exanic_t* exanic);
    using AcquireRxBufferFn  = exanic_rx_t* (*)(exanic_t* exanic, int port_num, int buffer_num);
    using ReleaseRxBufferFn  = void (*)(exanic_rx_t* rx);
    using ReceiveFrameFn     = ssize_t (*)(exanic_rx_t* rx, char* rx_buf, size_t rx_buf_size,
                                           exanic_cycles32_t* timestamp);
    using ExpandTimestampFn  = exanic_cycles_t (*)(exanic_t* exanic, exanic_cycles32_t timestamp);
    using CyclesToTimespecFn = void (*)(exanic_t* exanic, exanic_cycles_t timestamp, struct timespec* ts);

    const ReceiverConfig& cfg_;
    const EndpointRouter& router_;
    IRawPacketSink&       sink_;
    MetricsRegistry&      metrics_;
    AsyncLogger*          logger_;

    void*              dl_handle_ = nullptr;
    AcquireHandleFn    fn_acquire_handle_ = nullptr;
    ReleaseHandleFn    fn_release_handle_ = nullptr;
    AcquireRxBufferFn  fn_acquire_rx_buffer_ = nullptr;
    ReleaseRxBufferFn  fn_release_rx_buffer_ = nullptr;
    ReceiveFrameFn     fn_receive_frame_ = nullptr;
    ExpandTimestampFn  fn_expand_timestamp_ = nullptr;
    CyclesToTimespecFn fn_cycles_to_timespec_ = nullptr;

    exanic_t*      exanic_ = nullptr;
    exanic_rx_t*   exanic_rx_ = nullptr;
    RawPacketEvent scratch_ev_{};
};

} // namespace lme::md
