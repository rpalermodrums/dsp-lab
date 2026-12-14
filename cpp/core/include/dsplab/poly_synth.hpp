#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "dsplab/adsr.hpp"
#include "dsplab/delay.hpp"
#include "dsplab/oscillator.hpp"
#include "dsplab/smoother.hpp"
#include "dsplab/svf.hpp"

namespace dsplab {

struct SynthParams {
  Waveform waveform = Waveform::Saw;
  float cutoffHz = 1800.0f;
  float resonanceQ = 1.5f;
  float attackSec = 0.01f;
  float decaySec = 0.18f;
  float sustainLevel = 0.65f;
  float releaseSec = 0.30f;
  float delayTimeSec = 0.28f;
  float delayFeedback = 0.35f;
  float delayMix = 0.25f;
  float masterGain = 0.35f;
};

/// 8-voice polyphonic subtractive synth (PolyBLEP + TPT SVF + ADSR + Stereo Delay).
/// Zero allocations and zero locks inside process().
class PolySynth {
public:
  static constexpr size_t kMaxVoices = 8;

  void prepare(double sampleRate, size_t /*maxBlockSize*/) {
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;

    for (auto& v : voices_) {
      v.osc.prepare(sampleRate_);
      v.filter.prepare(sampleRate_);
      v.filter.setMode(SvfMode::Lowpass);
      v.env.prepare(sampleRate_);
      v.active = false;
      v.midiNote = -1;
      v.age = 0;
    }

    delayL_.prepare(sampleRate_, 2.0f);
    delayR_.prepare(sampleRate_, 2.0f);

    cutoffSmoother_.prepare(sampleRate_, 12.0f);
    qSmoother_.prepare(sampleRate_, 12.0f);
    gainSmoother_.prepare(sampleRate_, 10.0f);
    delayTimeSmoother_.prepare(sampleRate_, 25.0f);
    delayMixSmoother_.prepare(sampleRate_, 10.0f);

    reset();
  }

  void reset() noexcept {
    for (auto& v : voices_) {
      v.osc.reset();
      v.filter.reset();
      v.env.reset();
      v.active = false;
      v.midiNote = -1;
      v.age = 0;
    }
    delayL_.reset();
    delayR_.reset();
    cutoffSmoother_.reset(params_.cutoffHz);
    qSmoother_.reset(params_.resonanceQ);
    gainSmoother_.reset(params_.masterGain);
    delayTimeSmoother_.reset(params_.delayTimeSec);
    delayMixSmoother_.reset(params_.delayMix);
    noteCounter_ = 0;
  }

  void setParams(const SynthParams& p) noexcept {
    params_ = p;
    cutoffSmoother_.setTarget(std::clamp(p.cutoffHz, 20.0f, static_cast<float>(sampleRate_ * 0.45)));
    qSmoother_.setTarget(std::clamp(p.resonanceQ, 0.5f, 12.0f));
    gainSmoother_.setTarget(std::clamp(p.masterGain, 0.0f, 1.5f));
    delayTimeSmoother_.setTarget(std::clamp(p.delayTimeSec, 0.01f, 1.5f));
    delayMixSmoother_.setTarget(std::clamp(p.delayMix, 0.0f, 1.0f));
    for (auto& v : voices_) {
      v.osc.setWaveform(p.waveform);
      v.env.setParams(p.attackSec, p.decaySec, p.sustainLevel, p.releaseSec);
    }
  }

  [[nodiscard]] const SynthParams& params() const noexcept { return params_; }

  void noteOn(int midiNote, float velocity) noexcept {
    if (velocity <= 0.0f) {
      noteOff(midiNote);
      return;
    }
    Voice* chosen = nullptr;

    // 1. Reuse an idle voice if available
    for (auto& v : voices_) {
      if (!v.env.isActive()) {
        chosen = &v;
        break;
      }
    }
    // 2. Otherwise steal the oldest active voice
    if (!chosen) {
      chosen = &voices_[0];
      for (auto& v : voices_) {
        if (v.age < chosen->age) chosen = &v;
      }
    }

    const double freq = 440.0 * std::pow(2.0, (static_cast<double>(midiNote) - 69.0) / 12.0);
    chosen->midiNote = midiNote;
    chosen->velocity = std::clamp(velocity, 0.0f, 1.0f);
    chosen->age = ++noteCounter_;
    chosen->active = true;
    chosen->osc.setWaveform(params_.waveform);
    chosen->osc.setFrequency(freq);
    chosen->osc.reset(0.0);
    chosen->filter.reset();
    chosen->env.setParams(params_.attackSec, params_.decaySec, params_.sustainLevel, params_.releaseSec);
    chosen->env.noteOn();
  }

  void noteOff(int midiNote) noexcept {
    for (auto& v : voices_) {
      if (v.active && v.midiNote == midiNote) {
        v.env.noteOff();
        v.active = false;
      }
    }
  }

  /// Renders stereo non-interleaved output into outL and outR (overwrites buffers).
  void process(float* outL, float* outR, size_t numFrames) noexcept {
    const float fb = std::clamp(params_.delayFeedback, 0.0f, 0.92f);

    for (size_t i = 0; i < numFrames; ++i) {
      const float cutoff = cutoffSmoother_.next();
      const float q = qSmoother_.next();
      const float gain = gainSmoother_.next();
      const float delaySec = delayTimeSmoother_.next();
      const float mix = delayMixSmoother_.next();

      float sum = 0.0f;
      for (auto& v : voices_) {
        if (!v.env.isActive()) continue;
        const float envVal = v.env.next();
        const float raw = v.osc.next() * v.velocity * envVal;
        v.filter.setParams(cutoff, q);
        sum += v.filter.processSample(raw);
      }

      // Soft-clip sum lightly to keep extreme chord + resonance stacks musical
      const float dry = std::tanh(sum * 0.5f) * gain;

      // Stereo delay with slight R-channel offset for natural width
      const float delayedL = delayL_.readSeconds(delaySec);
      const float delayedR = delayR_.readSeconds(delaySec * 1.125f);

      delayL_.push(dry + delayedR * fb);
      delayR_.push(dry + delayedL * fb);

      outL[i] = dry * (1.0f - mix) + delayedL * mix;
      outR[i] = dry * (1.0f - mix) + delayedR * mix;
    }
  }

private:
  struct Voice {
    PolyBlepOscillator osc;
    TptSvf filter;
    AdsrEnvelope env;
    int midiNote = -1;
    float velocity = 0.0f;
    uint64_t age = 0;
    bool active = false;
  };

  double sampleRate_ = 48000.0;
  SynthParams params_{};
  std::array<Voice, kMaxVoices> voices_{};
  uint64_t noteCounter_ = 0;

  FractionalDelayLine delayL_;
  FractionalDelayLine delayR_;

  OnePoleSmoother cutoffSmoother_;
  OnePoleSmoother qSmoother_;
  OnePoleSmoother gainSmoother_;
  OnePoleSmoother delayTimeSmoother_;
  OnePoleSmoother delayMixSmoother_;
};

} // namespace dsplab
