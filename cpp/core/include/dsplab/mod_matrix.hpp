#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace dsplab {

enum class ModSource : uint8_t {
  Env = 0,
  Lfo = 1,
  Velocity = 2
};

enum class ModDest : uint8_t {
  Cutoff = 0,
  Resonance = 1,
  Drive = 2,
  Gain = 3
};

inline constexpr size_t kModSourceCount = 3;
inline constexpr size_t kModDestCount = 4;

struct ModSlot {
  ModSource source = ModSource::Env;
  ModDest dest = ModDest::Cutoff;
  float depth = 0.0f; // Bipolar modulation depth
  bool enabled = false;
};

/// Zero-allocation fixed-slot modulation matrix (Surge XT FixedMatrix inspired).
/// Suitable for audio-thread evaluation with deterministic, bounded cost.
template <size_t MaxSlots = 8>
class FixedModMatrix {
public:
  static constexpr size_t kMaxSlots = MaxSlots;

  constexpr FixedModMatrix() noexcept = default;

  void setSlot(size_t index, ModSource source, ModDest dest, float depth, bool enabled = true) noexcept {
    if (index >= MaxSlots) return;
    slots_[index] = ModSlot{source, dest, depth, enabled};
  }

  void clearSlot(size_t index) noexcept {
    if (index >= MaxSlots) return;
    slots_[index] = ModSlot{};
  }

  void clear() noexcept {
    for (auto& slot : slots_) {
      slot = ModSlot{};
    }
  }

  [[nodiscard]] float evaluateDest(
      ModDest dest,
      const std::array<float, kModSourceCount>& sourceValues) const noexcept {
    float sum = 0.0f;
    for (const auto& slot : slots_) {
      if (!slot.enabled || slot.dest != dest) continue;
      const auto srcIdx = static_cast<size_t>(slot.source);
      if (srcIdx < kModSourceCount) {
        sum += sourceValues[srcIdx] * slot.depth;
      }
    }
    return sum;
  }

  [[nodiscard]] float evaluateDest(
      ModDest dest,
      float env,
      float lfo,
      float velocity) const noexcept {
    return evaluateDest(dest, std::array<float, kModSourceCount>{env, lfo, velocity});
  }

  [[nodiscard]] const ModSlot& slot(size_t index) const noexcept {
    return slots_[index < MaxSlots ? index : (MaxSlots - 1)];
  }

  [[nodiscard]] constexpr size_t capacity() const noexcept { return MaxSlots; }

private:
  std::array<ModSlot, MaxSlots> slots_{};
};

} // namespace dsplab
