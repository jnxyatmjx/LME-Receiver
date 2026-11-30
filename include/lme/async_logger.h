#pragma once

#include "lme/common.h"
#include "lme/spsc_queue.h"

#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace lme::md {

enum class LogSeverity : uint8_t {
    Info  = 0,
    Warn  = 1, // P2 / P1 operational notices and degradations
    Error = 2, // P1 / P0 errors
    Alert = 3  // P0 critical alerts
};

struct alignas(64) LogEntry {
    uint64_t    timestamp_ns;
    LogSeverity severity;
    char        text[240];
};
static_assert(std::is_trivially_copyable_v<LogEntry>, "LogEntry must be trivially copyable");

// Dedicated per-producer lock-free SPSC log queues drained solely by AsyncIoCtrlThread.
// Zero locks and zero fflush in any hot-path producer thread (DESIGN 4.1 & 9.2).
class AsyncLogger {
public:
    enum class Producer : uint8_t {
        Reception = 0,
        Recovery  = 1,
        Business  = 2,
        Control   = 3
    };

    explicit AsyncLogger(size_t queue_capacity_per_producer = 4096)
        : rx_q_(queue_capacity_per_producer),
          arb_q_(queue_capacity_per_producer),
          biz_q_(queue_capacity_per_producer),
          ctrl_q_(queue_capacity_per_producer) {}

    void log(Producer prod, LogSeverity sev, const char* fmt, ...) noexcept {
        LogEntry entry{};
        entry.timestamp_ns = realtimeNowNs();
        entry.severity = sev;
        va_list args;
        va_start(args, fmt);
        std::vsnprintf(entry.text, sizeof(entry.text), fmt, args);
        va_end(args);

        switch (prod) {
            case Producer::Reception: rx_q_.tryPush(entry); break;
            case Producer::Recovery:  arb_q_.tryPush(entry); break;
            case Producer::Business:  biz_q_.tryPush(entry); break;
            case Producer::Control:   ctrl_q_.tryPush(entry); break;
        }
    }

    // Called ONLY on AsyncIoCtrlThread (or during shutdown drain).
    size_t drainToStreams(FILE* out_stream = stdout, FILE* err_stream = stderr) noexcept {
        size_t count = 0;
        count += drainSingle(rx_q_, out_stream, err_stream);
        count += drainSingle(arb_q_, out_stream, err_stream);
        count += drainSingle(biz_q_, out_stream, err_stream);
        count += drainSingle(ctrl_q_, out_stream, err_stream);
        if (count > 0) {
            if (out_stream) std::fflush(out_stream);
            if (err_stream && err_stream != out_stream) std::fflush(err_stream);
        }
        return count;
    }

private:
    static const char* severityLabel(LogSeverity s) noexcept {
        switch (s) {
            case LogSeverity::Info:  return "INFO";
            case LogSeverity::Warn:  return "WARN";
            case LogSeverity::Error: return "ERROR";
            case LogSeverity::Alert: return "P0-ALERT";
        }
        return "INFO";
    }

    static size_t drainSingle(SpscQueue<LogEntry>& q, FILE* out_s, FILE* err_s) noexcept {
        size_t n = 0;
        LogEntry e{};
        while (q.tryPop(e)) {
            FILE* target = (e.severity == LogSeverity::Error || e.severity == LogSeverity::Alert)
                               ? (err_s ? err_s : stdout)
                               : (out_s ? out_s : stdout);
            const unsigned long long sec = static_cast<unsigned long long>(e.timestamp_ns / 1000000000ULL);
            const unsigned long long us  = static_cast<unsigned long long>((e.timestamp_ns % 1000000000ULL) / 1000ULL);
            std::fprintf(target, "[%llu.%06llu][%s] %s\n", sec, us, severityLabel(e.severity), e.text);
            ++n;
        }
        return n;
    }

    SpscQueue<LogEntry> rx_q_;
    SpscQueue<LogEntry> arb_q_;
    SpscQueue<LogEntry> biz_q_;
    SpscQueue<LogEntry> ctrl_q_;
};

} // namespace lme::md
