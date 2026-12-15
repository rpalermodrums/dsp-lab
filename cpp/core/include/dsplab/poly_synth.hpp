#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "dsplab/adsr.hpp"
#include "dsplab/delay.hpp"
#include "dsplab/ladder_filter.hpp"
#include "dsplab/lfo.hpp"
#include "dsplab/mod_matrix.hpp"
#include "dsplab/oscillator.hpp"
#include "dsplab/rt_attributes.hpp"
#include "dsplab/saturator.hpp"
#include "dsplab/smoother.hpp"
#include "dsplab/svf.hpp"
#include "dsplab/unison_osc.hpp"

namespace dsplab {

enum class FilterType : uint8_t {
  SvfLowpass = 0,
  Ladder24dB = 1
};

struct SynthParams {
  Waveform waveform = Waveform::Saw;
  float cutoffHz = 1800.0f;
  float resonanceQ = 1.5f;
  float filterEnvAmount = 0.45f; // -1.0 .. +1.0 (±4 octaves)
  float lfoRateHz = 1.8f;        // 0.05 .. 15.0 Hz
  float lfoDepth = 0.15f;        // 0.0 .. 1.0 (±2 octaves)
  float drive = 1.5f;            // 1.0 .. 8.0 (2x oversampled tanh)
  float attackSec = 0.01f;
  float decaySec = 0.18f;
  float sustainLevel = 0.65f;
  float releaseSec = 0.30f;
  float delayTimeSec = 0.28f;
  float delayFeedback = 0.35f;
  float delayMix = 0.25f;
  float masterGain = 0.35f;
  FilterType filterType = FilterType::SvfLowpass;
  int unisonVoices = 1;            // 1 .. 7 (default 1 preserves mono-osc parity)
  float unisonDetuneCents = 12.0f; // 0.0 .. 50.0 cents
};

/// 8-voice polyphonic subtractive synth:
/// PolyBLEP -> TPT SVF / Ladder (with Env + LFO + MPE cutoff mod) -> 2x Oversampled Drive -> Stereo Delay.
/// Includes ~3 ms anti-click fast-kill crossfade ramps on voice steal / active retrigger,
/// CC64 sustain-pedal state machine, panic(), and seekFlush().
/// Zero allocations and zero locks inside process() / MIDI callbacks.
class PolySynth {
public:
  static constexpr size_t kMaxVoices = 8;

  void prepare(double sampleRate, size_t /*maxBlockSize*/) {
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
    killRampLen_ = std::max<size_t>(1, static_cast<size_t>(std::lround(0.003 * sampleRate_)));

    for (auto& v : voices_) {
      v.osc.prepare(sampleRate_);
      v.filterL.prepare(sampleRate_);
      v.filterL.setMode(SvfMode::Lowpass);
      v.filterR.prepare(sampleRate_);
      v.filterR.setMode(SvfMode::Lowpass);
      v.ladderFilterL.prepare(sampleRate_);
      v.ladderFilterR.prepare(sampleRate_);
      v.env.prepare(sampleRate_);
      v.active = false;
      v.sustained = false;
      v.midiNote = -1;
      v.baseFreqHz = 440.0;
      v.pitchBendSemis = 0.0f;
      v.timbre = 0.0f;
      v.pressure = 0.0f;
      v.lastOutL = 0.0f;
      v.lastOutR = 0.0f;
      v.killStartL = 0.0f;
      v.killStartR = 0.0f;
      v.killFramesLeft = 0;
      v.age = 0;
    }

    lfo_.prepare(sampleRate_);
    saturatorL_.prepare(sampleRate_);
    saturatorR_.prepare(sampleRate_);
    delayL_.prepare(sampleRate_, 2.0f);
    delayR_.prepare(sampleRate_, 2.0f);

    cutoffSmoother_.prepare(sampleRate_, 12.0f);
    qSmoother_.prepare(sampleRate_, 12.0f);
    envAmtSmoother_.prepare(sampleRate_, 12.0f);
    lfoDepthSmoother_.prepare(sampleRate_, 12.0f);
    driveSmoother_.prepare(sampleRate_, 12.0f);
    gainSmoother_.prepare(sampleRate_, 10.0f);
    delayTimeSmoother_.prepare(sampleRate_, 25.0f);
    delayMixSmoother_.prepare(sampleRate_, 10.0f);

    reset();
  }

  void reset() noexcept {
    clearVoicesAndFx();
    lfo_.reset();
    cutoffSmoother_.reset(params_.cutoffHz);
    qSmoother_.reset(params_.resonanceQ);
    envAmtSmoother_.reset(params_.filterEnvAmount);
    lfoDepthSmoother_.reset(params_.lfoDepth);
    driveSmoother_.reset(params_.drive);
    gainSmoother_.reset(params_.masterGain);
    delayTimeSmoother_.reset(params_.delayTimeSec);
    delayMixSmoother_.reset(params_.delayMix);
    noteCounter_ = 0;
    sustainPedal_ = false;
    lastMasterOutL_ = 0.0f;
    lastMasterOutR_ = 0.0f;
    seekFadeStartL_ = 0.0f;
    seekFadeStartR_ = 0.0f;
    seekFadeFramesLeft_ = 0;
  }

  /// Immediate hard silence: zeroes all voices, filters, delays, sustain holds, and kill ramps.
  void panic() noexcept DSPLAB_NONBLOCKING {
    clearVoicesAndFx();
    sustainPedal_ = false;
    lastMasterOutL_ = 0.0f;
    lastMasterOutR_ = 0.0f;
    seekFadeStartL_ = 0.0f;
    seekFadeStartR_ = 0.0f;
    seekFadeFramesLeft_ = 0;
  }

  /// Transport seek flush: clears delays, sustained holds, and active voice states while
  /// applying a fast ~3 ms global linear fade-out from the last rendered output frame.
  void seekFlush() noexcept DSPLAB_NONBLOCKING {
    const float curL = lastMasterOutL_;
    const float curR = lastMasterOutR_;
    clearVoicesAndFx();
    sustainPedal_ = false;
    lastMasterOutL_ = 0.0f;
    lastMasterOutR_ = 0.0f;
    if (curL != 0.0f || curR != 0.0f) {
      seekFadeStartL_ = curL;
      seekFadeStartR_ = curR;
      seekFadeFramesLeft_ = killRampLen_;
    } else {
      seekFadeStartL_ = 0.0f;
      seekFadeStartR_ = 0.0f;
      seekFadeFramesLeft_ = 0;
    }
  }

  /// CC64 sustain pedal state machine:
  /// When down == true, noteOff() marks active notes as sustained instead of releasing.
  /// When down == false, all sustained voices whose keys were released enter env.noteOff().
  void setSustainPedal(bool down) noexcept DSPLAB_NONBLOCKING {
    sustainPedal_ = down;
    if (!down) {
      for (auto& v : voices_) {
        if (v.sustained) {
          v.sustained = false;
          if (!v.active) {
            v.env.noteOff();
          }
        }
      }
    }
  }

  [[nodiscard]] bool sustainPedal() const noexcept DSPLAB_NONBLOCKING { return sustainPedal_; }

  void setParams(const SynthParams& p) noexcept {
    params_ = p;
    params_.unisonVoices = std::clamp(p.unisonVoices, 1, UnisonOscillator::kMaxUnisonVoices);
    params_.unisonDetuneCents = std::clamp(p.unisonDetuneCents, 0.0f, 50.0f);
    cutoffSmoother_.setTarget(std::clamp(p.cutoffHz, 20.0f, static_cast<float>(sampleRate_ * 0.45)));
    qSmoother_.setTarget(std::clamp(p.resonanceQ, 0.5f, 12.0f));
    envAmtSmoother_.setTarget(std::clamp(p.filterEnvAmount, -1.0f, 1.0f));
    lfo_.setRateHz(p.lfoRateHz);
    lfoDepthSmoother_.setTarget(std::clamp(p.lfoDepth, 0.0f, 1.0f));
    driveSmoother_.setTarget(std::clamp(p.drive, 1.0f, 8.0f));
    gainSmoother_.setTarget(std::clamp(p.masterGain, 0.0f, 1.5f));
    delayTimeSmoother_.setTarget(std::clamp(p.delayTimeSec, 0.01f, 1.5f));
    delayMixSmoother_.setTarget(std::clamp(p.delayMix, 0.0f, 1.0f));
    for (auto& v : voices_) {
      v.osc.setWaveform(params_.waveform);
      v.osc.setUnison(params_.unisonVoices, params_.unisonDetuneCents);
      v.env.setParams(p.attackSec, p.decaySec, p.sustainLevel, p.releaseSec);
    }
  }

  [[nodiscard]] const SynthParams& params() const noexcept { return params_; }
  [[nodiscard]] int voiceMidiNote(size_t index) const noexcept {
    return index < kMaxVoices ? voices_[index].midiNote : -1;
  }
  [[nodiscard]] bool voiceIsReleasing(size_t index) const noexcept {
    return index < kMaxVoices ? voices_[index].env.isReleasing() : false;
  }
  [[nodiscard]] bool voiceIsSustained(size_t index) const noexcept {
    return index < kMaxVoices ? voices_[index].sustained : false;
  }

  void noteOn(int midiNote, float velocity) noexcept DSPLAB_NONBLOCKING {
    if (velocity <= 0.0f) {
      noteOff(midiNote);
      return;
    }
    Voice* chosen = nullptr;

    // 0. If the exact same MIDI note is already active or pedal-sustained, retrigger its slot cleanly
    for (auto& v : voices_) {
      if ((v.active || v.sustained) && v.midiNote == midiNote) {
        chosen = &v;
        break;
      }
    }

    // 1. Prefer completely idle voices (no envelope and no residual kill ramp), then idle envelopes
    if (!chosen) {
      for (auto& v : voices_) {
        if (!v.env.isActive() && v.killFramesLeft == 0) {
          chosen = &v;
          break;
        }
      }
    }
    if (!chosen) {
      for (auto& v : voices_) {
        if (!v.env.isActive()) {
          chosen = &v;
          break;
        }
      }
    }

    // 2. Release-stage-first stealing: lowest envelope level (tie-break: oldest age)
    if (!chosen) {
      for (auto& v : voices_) {
        if (v.env.isReleasing()) {
          if (!chosen ||
              v.env.level() < chosen->env.level() ||
              (v.env.level() == chosen->env.level() && v.age < chosen->age)) {
            chosen = &v;
          }
        }
      }
    }

    // 3. Fallback: oldest active/sustained voice
    if (!chosen) {
      chosen = &voices_[0];
      for (auto& v : voices_) {
        if (v.age < chosen->age) chosen = &v;
      }
    }

    // Capture current instantaneous stereo output for ~3 ms anti-click crossfade when stealing/retriggering.
    // When chosen was completely idle, curL == curR == 0.0f and killFramesLeft stays 0 (bit-exact parity).
    float curL = chosen->env.isActive() ? chosen->lastOutL : 0.0f;
    float curR = chosen->env.isActive() ? chosen->lastOutR : 0.0f;
    if (chosen->killFramesLeft > 0) {
      const float frac = static_cast<float>(chosen->killFramesLeft) / static_cast<float>(killRampLen_);
      curL += chosen->killStartL * frac;
      curR += chosen->killStartR * frac;
    }
    if (curL != 0.0f || curR != 0.0f) {
      chosen->killStartL = curL;
      chosen->killStartR = curR;
      chosen->killFramesLeft = killRampLen_;
    } else {
      chosen->killStartL = 0.0f;
      chosen->killStartR = 0.0f;
      chosen->killFramesLeft = 0;
    }
    chosen->lastOutL = 0.0f;
    chosen->lastOutR = 0.0f;

    const double freq = 440.0 * std::pow(2.0, (static_cast<double>(midiNote) - 69.0) / 12.0);
    chosen->midiNote = midiNote;
    chosen->baseFreqHz = freq;
    chosen->pitchBendSemis = 0.0f;
    chosen->timbre = 0.0f;
    chosen->pressure = 0.0f;
    chosen->velocity = std::clamp(velocity, 0.0f, 1.0f);
    chosen->age = ++noteCounter_;
    chosen->active = true;
    chosen->sustained = false;
    chosen->osc.setWaveform(params_.waveform);
    chosen->osc.setUnison(params_.unisonVoices, params_.unisonDetuneCents);
    chosen->osc.setFrequency(freq);
    chosen->osc.reset(0.0);
    chosen->filterL.reset();
    chosen->filterR.reset();
    chosen->ladderFilterL.reset();
    chosen->ladderFilterR.reset();
    chosen->env.setParams(params_.attackSec, params_.decaySec, params_.sustainLevel, params_.releaseSec);
    chosen->env.noteOn();
  }

  void noteOff(int midiNote) noexcept DSPLAB_NONBLOCKING {
    for (auto& v : voices_) {
      if (v.active && v.midiNote == midiNote) {
        v.active = false;
        if (sustainPedal_) {
          v.sustained = true;
        } else {
          v.sustained = false;
          v.env.noteOff();
        }
      }
    }
  }

  /// Per-note MPE expression:
  /// - pitchBendSemis: pitch offset in semitones (default 0.0)
  /// - timbre: -1.0 .. +1.0 (±2 octaves filter cutoff offset, default 0.0)
  /// - pressure: 0.0 .. 1.0 (gain and filter resonance boost, default 0.0)
  void setNoteExpression(int midiNote, float pitchBendSemis, float timbre, float pressure) noexcept DSPLAB_NONBLOCKING {
    const float clampedBend = std::clamp(pitchBendSemis, -48.0f, 48.0f);
    const float clampedTimbre = std::clamp(timbre, -1.0f, 1.0f);
    const float clampedPressure = std::clamp(pressure, 0.0f, 1.0f);
    for (auto& v : voices_) {
      if (v.env.isActive() && v.midiNote == midiNote) {
        v.pitchBendSemis = clampedBend;
        v.timbre = clampedTimbre;
        v.pressure = clampedPressure;
      }
    }
  }

  /// Renders stereo non-interleaved output into outL and outR (overwrites buffers).
  void process(float* outL, float* outR, size_t numFrames) noexcept DSPLAB_NONBLOCKING {
    const float fb = std::clamp(params_.delayFeedback, 0.0f, 0.92f);
    const float maxCutoff = static_cast<float>(sampleRate_ * 0.45);
    const float invKillLen = 1.0f / static_cast<float>(killRampLen_);

    for (size_t i = 0; i < numFrames; ++i) {
      const float baseCutoff = cutoffSmoother_.next();
      const float q = qSmoother_.next();
      const float envAmt = envAmtSmoother_.next();
      const float lfoMod = lfo_.next() * lfoDepthSmoother_.next() * 2.0f; // ±2 octaves
      const float drive = driveSmoother_.next();
      const float gain = gainSmoother_.next();
      const float delaySec = delayTimeSmoother_.next();
      const float mix = delayMixSmoother_.next();

      float sumL = 0.0f;
      float sumR = 0.0f;
      for (auto& v : voices_) {
        if (!v.env.isActive()) {
          v.lastOutL = 0.0f;
          v.lastOutR = 0.0f;
          if (v.killFramesLeft > 0) {
            const float frac = static_cast<float>(v.killFramesLeft) * invKillLen;
            sumL += v.killStartL * frac;
            sumR += v.killStartR * frac;
            --v.killFramesLeft;
          }
          continue;
        }
        if (v.pitchBendSemis != 0.0f) {
          v.osc.setFrequency(v.baseFreqHz * std::pow(2.0, static_cast<double>(v.pitchBendSemis) / 12.0));
        } else {
          v.osc.setFrequency(v.baseFreqHz);
        }
        const float envVal = v.env.next();
        const StereoSample oscSample = v.osc.next();
        const float amp = v.velocity * envVal * (1.0f + v.pressure * 0.5f);
        const float rawL = oscSample.left * amp;
        const float rawR = oscSample.right * amp;

        // Exponential octave modulation (Env + LFO + MPE Timbre ±2 octaves) -> musical pitch-proportional sweeps
        const float octaves = envVal * envAmt * 4.0f + lfoMod + v.timbre * 2.0f;
        const float modCutoff = std::clamp(baseCutoff * std::exp2(octaves), 20.0f, maxCutoff);
        const float voiceQ = std::clamp(q + v.pressure * 3.0f, 0.5f, 12.0f);
        float voiceL = 0.0f;
        float voiceR = 0.0f;
        if (params_.filterType == FilterType::Ladder24dB) {
          const float ladderRes = std::clamp((voiceQ - 0.5f) / 11.5f, 0.0f, 1.0f);
          v.ladderFilterL.setParams(modCutoff, ladderRes);
          v.ladderFilterR.setParams(modCutoff, ladderRes);
          voiceL = v.ladderFilterL.processSample(rawL);
          voiceR = v.ladderFilterR.processSample(rawR);
        } else {
          v.filterL.setParams(modCutoff, voiceQ);
          v.filterR.setParams(modCutoff, voiceQ);
          voiceL = v.filterL.processSample(rawL);
          voiceR = v.filterR.processSample(rawR);
        }
        v.lastOutL = voiceL;
        v.lastOutR = voiceR;
        if (v.killFramesLeft > 0) {
          const float frac = static_cast<float>(v.killFramesLeft) * invKillLen;
          voiceL += v.killStartL * frac;
          voiceR += v.killStartR * frac;
          --v.killFramesLeft;
        }
        sumL += voiceL;
        sumR += voiceR;
      }

      // 2x oversampled soft saturation + master gain (per-channel to preserve unison stereo width)
      const float dryL = saturatorL_.processSample(sumL * 0.45f, drive) * gain;
      const float dryR = saturatorR_.processSample(sumR * 0.45f, drive) * gain;

      // Stereo delay with slight R-channel offset for natural width
      const float delayedL = delayL_.readSeconds(delaySec);
      const float delayedR = delayR_.readSeconds(delaySec * 1.125f);

      delayL_.push(dryL + delayedR * fb);
      delayR_.push(dryR + delayedL * fb);

      float finalL = dryL * (1.0f - mix) + delayedL * mix;
      float finalR = dryR * (1.0f - mix) + delayedR * mix;
      if (seekFadeFramesLeft_ > 0) {
        const float frac = static_cast<float>(seekFadeFramesLeft_) * invKillLen;
        finalL += seekFadeStartL_ * frac;
        finalR += seekFadeStartR_ * frac;
        --seekFadeFramesLeft_;
      }
      lastMasterOutL_ = finalL;
      lastMasterOutR_ = finalR;
      outL[i] = finalL;
      outR[i] = finalR;
    }
  }

private:
  struct Voice {
    UnisonOscillator osc;
    TptSvf filterL;
    TptSvf filterR;
    LadderFilter ladderFilterL;
    LadderFilter ladderFilterR;
    AdsrEnvelope env;
    int midiNote = -1;
    double baseFreqHz = 440.0;
    float pitchBendSemis = 0.0f;
    float timbre = 0.0f;
    float pressure = 0.0f;
    float velocity = 0.0f;
    float lastOutL = 0.0f;
    float lastOutR = 0.0f;
    float killStartL = 0.0f;
    float killStartR = 0.0f;
    size_t killFramesLeft = 0;
    uint64_t age = 0;
    bool active = false;
    bool sustained = false;
  };

  void clearVoicesAndFx() noexcept DSPLAB_NONBLOCKING {
    for (auto& v : voices_) {
      v.osc.reset();
      v.filterL.reset();
      v.filterR.reset();
      v.ladderFilterL.reset();
      v.ladderFilterR.reset();
      v.env.reset();
      v.active = false;
      v.sustained = false;
      v.midiNote = -1;
      v.baseFreqHz = 440.0;
      v.pitchBendSemis = 0.0f;
      v.timbre = 0.0f;
      v.pressure = 0.0f;
      v.lastOutL = 0.0f;
      v.lastOutR = 0.0f;
      v.killStartL = 0.0f;
      v.killStartR = 0.0f;
      v.killFramesLeft = 0;
      v.age = 0;
    }
    saturatorL_.reset();
    saturatorR_.reset();
    delayL_.reset();
    delayR_.reset();
  }

  double sampleRate_ = 48000.0;
  size_t killRampLen_ = 144; // ~3 ms at 48 kHz
  SynthParams params_{};
  std::array<Voice, kMaxVoices> voices_{};
  uint64_t noteCounter_ = 0;
  bool sustainPedal_ = false;

  float lastMasterOutL_ = 0.0f;
  float lastMasterOutR_ = 0.0f;
  float seekFadeStartL_ = 0.0f;
  float seekFadeStartR_ = 0.0f;
  size_t seekFadeFramesLeft_ = 0;

  SineLfo lfo_;
  OversampledSaturator saturatorL_;
  OversampledSaturator saturatorR_;
  FractionalDelayLine delayL_;
  FractionalDelayLine delayR_;

  OnePoleSmoother cutoffSmoother_;
  OnePoleSmoother qSmoother_;
  OnePoleSmoother envAmtSmoother_;
  OnePoleSmoother lfoDepthSmoother_;
  OnePoleSmoother driveSmoother_;
  OnePoleSmoother gainSmoother_;
  OnePoleSmoother delayTimeSmoother_;
  OnePoleSmoother delayMixSmoother_;
};

} // namespace dsplab
