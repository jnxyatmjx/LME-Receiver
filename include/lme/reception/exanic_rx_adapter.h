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

#ifdef LME_EXANIC_STATIC_LINK
extern "C" {
#include <exanic/exanic.h>
#if __has_include(<exanic/fifo_rx.h>)
#include <exanic/fifo_rx.h>
#endif
#if __has_include(<exanic/time.h>)
#include <exanic/time.h>
#endif
}
#endif

namespace lme::md {

// ExaNIC X10 kernel-bypass adapter (DESIGN 11.1).
// Supports compile-time static linking (-DEXANIC_STATIC_LIB / LME_EXANIC_STATIC_LINK)
// or runtime dlopen/dlsym of libexanic.so (default).
// Reuses ONLY the 5 ExaNIC operations + release calls from main_parse.cpp:
//   - exanic_acquire_handle / exanic_release_handle
//   - exanic_acquire_rx_buffer / exanic_release_rx_buffer
//   - exanic_receive_frame
//   - exanic_expand_timestamp
//   - exanic_cycles_to_timespec
class ExaNicRxAdapter {
public:
#ifdef LME_EXANIC_STATIC_LINK
    using exanic_t          = ::exanic_t;
    using exanic_rx_t       = ::exanic_rx_t;
    using exanic_cycles32_t = ::exanic_cycles32_t;
    using exanic_cycles_t   = ::exanic_cycles_t;
#else
    struct exanic_handle_opaque;
    struct exanic_rx_opaque;
    using exanic_t          = exanic_handle_opaque;
    using exanic_rx_t       = exanic_rx_opaque;
    using exanic_cycles32_t = uint32_t;
    using exanic_cycles_t   = uint64_t;
#endif

    ExaNicRxAdapter(const ReceiverConfig& cfg,
                    const EndpointRouter& router,
                    IRawPacketSink& sink,
                    MetricsRegistry& metrics,
                    AsyncLogger* logger = nullptr);
    ~ExaNicRxAdapter();

    ExaNicRxAdapter(const ExaNicRxAdapter&) = delete;
    ExaNicRxAdapter& operator=(const ExaNicRxAdapter&) = delete;

#ifdef LME_EXANIC_STATIC_LINK
    bool isLibraryAvailable() const noexcept { return true; }
#else
    bool isLibraryAvailable() const noexcept { return dl_handle_ != nullptr; }
#endif
    bool open();
    void close();
    bool isOpen() const noexcept { return exanic_ != nullptr && exanic_rx_ != nullptr; }

    // Non-blocking busy-spin poll for up to max_frames frames per call.
    size_t pollOnce(size_t max_frames = 64) noexcept;

private:
#ifndef LME_EXANIC_STATIC_LINK
    bool loadSymbols() noexcept;

    using AcquireHandleFn    = exanic_t* (*)(const char* device_name);
    using ReleaseHandleFn    = void (*)(exanic_t* exanic);
    using AcquireRxBufferFn  = exanic_rx_t* (*)(exanic_t* exanic, int port_num, int buffer_num);
    using ReleaseRxBufferFn  = void (*)(exanic_rx_t* rx);
    using ReceiveFrameFn     = ssize_t (*)(exanic_rx_t* rx, char* rx_buf, size_t rx_buf_size,
                                           exanic_cycles32_t* timestamp);
    using ExpandTimestampFn  = exanic_cycles_t (*)(exanic_t* exanic, exanic_cycles32_t timestamp);
    using CyclesToTimespecFn = void (*)(exanic_t* exanic, exanic_cycles_t timestamp, struct timespec* ts);
#endif

    const ReceiverConfig& cfg_;
    const EndpointRouter& router_;
    IRawPacketSink&       sink_;
    MetricsRegistry&      metrics_;
    AsyncLogger*          logger_;

#ifndef LME_EXANIC_STATIC_LINK
    void*              dl_handle_ = nullptr;
    AcquireHandleFn    fn_acquire_handle_ = nullptr;
    ReleaseHandleFn    fn_release_handle_ = nullptr;
    AcquireRxBufferFn  fn_acquire_rx_buffer_ = nullptr;
    ReleaseRxBufferFn  fn_release_rx_buffer_ = nullptr;
    ReceiveFrameFn     fn_receive_frame_ = nullptr;
    ExpandTimestampFn  fn_expand_timestamp_ = nullptr;
    CyclesToTimespecFn fn_cycles_to_timespec_ = nullptr;
#endif

    exanic_t*      exanic_ = nullptr;
    exanic_rx_t*   exanic_rx_ = nullptr;
    RawPacketEvent scratch_ev_{};
};

} // namespace lme::md
