#pragma once

#include <algorithm>
#include <cstdint>

namespace dsplab {

/// Simple real-time safe ADSR envelope generator.
class AdsrEnvelope {
public:
  enum class Stage : uint8_t { Idle, Attack, Decay, Sustain, Release };

  void prepare(double sampleRate) noexcept {
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
    recalcRates();
  }

  void reset() noexcept {
    stage_ = Stage::Idle;
    level_ = 0.0f;
  }

  void setParams(float attackSec, float decaySec, float sustainLevel, float releaseSec) noexcept {
    attackSec_ = std::max(0.001f, attackSec);
    decaySec_ = std::max(0.001f, decaySec);
    sustainLevel_ = std::clamp(sustainLevel, 0.0f, 1.0f);
    releaseSec_ = std::max(0.002f, releaseSec);
    recalcRates();
  }

  void noteOn() noexcept { stage_ = Stage::Attack; }

  void noteOff() noexcept {
    if (stage_ != Stage::Idle) {
      stage_ = Stage::Release;
      releaseRate_ = level_ / static_cast<float>(releaseSec_ * sampleRate_);
      if (releaseRate_ <= 0.0f) {
        level_ = 0.0f;
        stage_ = Stage::Idle;
      }
    }
  }

  [[nodiscard]] bool isActive() const noexcept { return stage_ != Stage::Idle; }
  [[nodiscard]] bool isReleasing() const noexcept { return stage_ == Stage::Release; }
  [[nodiscard]] float level() const noexcept { return level_; }
  [[nodiscard]] Stage stage() const noexcept { return stage_; }

  [[nodiscard]] float next() noexcept {
    switch (stage_) {
      case Stage::Idle:
        return 0.0f;

      case Stage::Attack:
        level_ += attackRate_;
        if (level_ >= 1.0f) {
          level_ = 1.0f;
          stage_ = Stage::Decay;
        }
        return level_;

      case Stage::Decay:
        level_ -= decayRate_;
        if (level_ <= sustainLevel_) {
          level_ = sustainLevel_;
          stage_ = Stage::Sustain;
        }
        return level_;

      case Stage::Sustain:
        level_ = sustainLevel_;
        return level_;

      case Stage::Release:
        level_ -= releaseRate_;
        if (level_ <= 0.0f) {
          level_ = 0.0f;
          stage_ = Stage::Idle;
        }
        return level_;
    }
    return 0.0f;
  }

private:
  void recalcRates() noexcept {
    attackRate_ = 1.0f / static_cast<float>(attackSec_ * sampleRate_);
    decayRate_ = (1.0f - sustainLevel_) / static_cast<float>(decaySec_ * sampleRate_);
  }

  double sampleRate_ = 48000.0;
  float attackSec_ = 0.01f;
  float decaySec_ = 0.15f;
  float sustainLevel_ = 0.7f;
  float releaseSec_ = 0.25f;

  float attackRate_ = 0.002f;
  float decayRate_ = 0.0001f;
  float releaseRate_ = 0.0001f;

  Stage stage_ = Stage::Idle;
  float level_ = 0.0f;
};

} // namespace dsplab
