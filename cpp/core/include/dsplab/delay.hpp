#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

namespace dsplab {

/// Power-of-two circular delay line with linear fractional interpolation.
/// All memory is allocated once inside prepare(); read/write are noexcept & allocation-free.
class FractionalDelayLine {
public:
  void prepare(double sampleRate, float maxDelaySeconds) {
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
    const size_t minSamples = static_cast<size_t>(std::ceil(sampleRate_ * std::max(0.01f, maxDelaySeconds))) + 4;
    size_t capacity = 1;
    while (capacity < minSamples) capacity <<= 1;
    buffer_.assign(capacity, 0.0f);
    mask_ = capacity - 1;
    writeIndex_ = 0;
  }

  void reset() noexcept {
    std::fill(buffer_.begin(), buffer_.end(), 0.0f);
    writeIndex_ = 0;
  }

  void push(float sample) noexcept {
    if (buffer_.empty()) return;
    buffer_[writeIndex_] = sample;
    writeIndex_ = (writeIndex_ + 1) & mask_;
  }

  [[nodiscard]] float readSamples(float delaySamples) const noexcept {
    if (buffer_.empty()) return 0.0f;
    const float maxDelay = static_cast<float>(buffer_.size() - 2);
    const float clamped = std::clamp(delaySamples, 0.0f, maxDelay);

    const float readPos = static_cast<float>(writeIndex_) - 1.0f - clamped;
    const float floorPos = std::floor(readPos);
    const float frac = readPos - floorPos;

    const size_t idx0 = static_cast<size_t>(static_cast<ptrdiff_t>(floorPos)) & mask_;
    const size_t idx1 = (idx0 + 1) & mask_;

    return buffer_[idx0] + frac * (buffer_[idx1] - buffer_[idx0]);
  }

  [[nodiscard]] float readSeconds(float delaySeconds) const noexcept {
    return readSamples(delaySeconds * static_cast<float>(sampleRate_));
  }

private:
  double sampleRate_ = 48000.0;
  std::vector<float> buffer_;
  size_t mask_ = 0;
  size_t writeIndex_ = 0;
};

} // namespace dsplab
