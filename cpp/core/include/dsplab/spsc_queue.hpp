#pragma once

#include <array>
#include <atomic>
#include <cstddef>

namespace dsplab {

/// Wait-free Single-Producer Single-Consumer (SPSC) ring buffer.
/// Capacity must be a power of two. Safe for UI/CLI -> Audio-thread messaging.
template <typename T, size_t Capacity>
class SpscQueue {
  static_assert((Capacity & (Capacity - 1)) == 0 && Capacity >= 2,
                "SpscQueue Capacity must be a power of two >= 2");

public:
  bool tryPush(const T& item) noexcept {
    const size_t w = writeIdx_.load(std::memory_order_relaxed);
    const size_t nextW = (w + 1) & kMask;
    if (nextW == readIdx_.load(std::memory_order_acquire)) {
      return false; // full
    }
    buffer_[w] = item;
    writeIdx_.store(nextW, std::memory_order_release);
    return true;
  }

  bool tryPop(T& out) noexcept {
    const size_t r = readIdx_.load(std::memory_order_relaxed);
    if (r == writeIdx_.load(std::memory_order_acquire)) {
      return false; // empty
    }
    out = buffer_[r];
    readIdx_.store((r + 1) & kMask, std::memory_order_release);
    return true;
  }

  [[nodiscard]] size_t approxSize() const noexcept {
    const size_t w = writeIdx_.load(std::memory_order_acquire);
    const size_t r = readIdx_.load(std::memory_order_acquire);
    return (w - r) & kMask;
  }

private:
  static constexpr size_t kMask = Capacity - 1;
  std::array<T, Capacity> buffer_{};
  alignas(64) std::atomic<size_t> writeIdx_{0};
  alignas(64) std::atomic<size_t> readIdx_{0};
};

} // namespace dsplab
