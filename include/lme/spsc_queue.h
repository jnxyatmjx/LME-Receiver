#pragma once

#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstring>
#include <new>
#include <stdexcept>
#include <type_traits>

namespace lme::md {

// Default SPSC ring capacity between layers (DESIGN 4.2: 65,536 slots = 2^16).
// Backing storage is allocated as raw 64-byte-aligned memory without eager memset
// so zero malloc occurs in the hot path while untouched virtual pages consume zero RSS.
inline constexpr size_t kDefaultLayerQueueCapacity = 65536;

// Default Layer 2 -> Layer 3 SPSC ring capacity sized for full-round RFS snapshot cutover bursts (262,144 slots = 2^18).
inline constexpr size_t kDefaultArbToBizQueueCapacity = 262144;

template <typename T>
class SpscQueue {
    static_assert(std::is_trivially_copyable_v<T>, "SpscQueue<T> requires trivially copyable T");

public:
    explicit SpscQueue(size_t capacity_pow2 = kDefaultLayerQueueCapacity)
        : capacity_(roundUpPow2(capacity_pow2)),
          mask_(capacity_ - 1),
          slots_(static_cast<T*>(::operator new[](capacity_ * sizeof(T), std::align_val_t{64}))) {}

    ~SpscQueue() {
        ::operator delete[](slots_, std::align_val_t{64});
    }

    SpscQueue(const SpscQueue&) = delete;
    SpscQueue& operator=(const SpscQueue&) = delete;

    bool tryPush(const T& item) noexcept {
        const size_t w = write_idx_.load(std::memory_order_relaxed);
        const size_t r = cached_read_idx_;
        if (w - r == capacity_) {
            cached_read_idx_ = read_idx_.load(std::memory_order_acquire);
            if (w - cached_read_idx_ == capacity_) {
                return false;
            }
        }
        std::memcpy(&slots_[w & mask_], &item, sizeof(T));
        write_idx_.store(w + 1, std::memory_order_release);
        return true;
    }

    bool tryPop(T& out) noexcept {
        const size_t r = read_idx_.load(std::memory_order_relaxed);
        const size_t w = cached_write_idx_;
        if (r == w) {
            cached_write_idx_ = write_idx_.load(std::memory_order_acquire);
            if (r == cached_write_idx_) {
                return false;
            }
        }
        std::memcpy(&out, &slots_[r & mask_], sizeof(T));
        read_idx_.store(r + 1, std::memory_order_release);
        return true;
    }

    size_t sizeApprox() const noexcept {
        const size_t w = write_idx_.load(std::memory_order_acquire);
        const size_t r = read_idx_.load(std::memory_order_acquire);
        return w >= r ? (w - r) : 0;
    }

    size_t capacity() const noexcept { return capacity_; }

private:
    static size_t roundUpPow2(size_t n) {
        if (n < 2) return 2;
        size_t p = 1;
        while (p < n) {
            p <<= 1;
        }
        return p;
    }

    const size_t capacity_;
    const size_t mask_;
    T* const     slots_;

    alignas(64) std::atomic<size_t> write_idx_{0};
    size_t                          cached_read_idx_{0};

    alignas(64) std::atomic<size_t> read_idx_{0};
    size_t                          cached_write_idx_{0};
};

} // namespace lme::md
