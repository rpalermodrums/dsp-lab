#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

#include "dsplab/poly_synth.hpp"
#include "dsplab/rt_attributes.hpp"

namespace dsplab {

struct PatternNote {
  int64_t startMilliQn = 0;
  int64_t durationMilliQn = 0;
  int32_t midiNote = 60;
  float velocity = 0.0f;
};

struct TransportState {
  uint64_t hardwareFrames = 0;
  int64_t arrangementMilliQn = 0;
  int32_t currentBar = 0;
  uint32_t activePatternId = 0;
  uint32_t pendingPatternId = 0;
  uint32_t overloadRecoveries = 0;
  int32_t humanTakeoverActive = 0;
};

/// Wave 7 Dual-Clock Musical Transport & Post-v1 Gate E9 Qualification Engine.
///
/// Tracks monotonic `hardwareFrames_` alongside an exact, overflow-free integer rational
/// musical clock (`1000 milli_qn = 1 quarter note`, `denom = 60 * srInt`, `+bpmMilli` per frame)
/// with zero floating-point phase accumulation drift even across 10^9+ frames.
///
/// Accompaniment patterns run on MPE channel 1 while live human notes run on channel 0,
/// supporting sample-accurate mid-block bar-quantized pattern handoff, live human takeover,
/// phase-preserving XRUN/overload recovery (`notifyOverload`), and zero-allocation RT execution.
class MusicalTransport {
public:
  static constexpr size_t kMaxPatternNotes = 32;
  static constexpr uint8_t kHumanChannel = 0;
  static constexpr uint8_t kPatternChannel = 1;
  static constexpr uint32_t kOverloadSeekFlushThreshold = 512;

  struct PatternSlot {
    uint32_t id = 0;
    int64_t lengthMilliQn = 4000;
    size_t numNotes = 0;
    std::array<PatternNote, kMaxPatternNotes> notes{};
    bool valid = false;
  };

  void prepare(double sampleRate, size_t maxBlockSize) {
    sampleRate_ = (std::isfinite(sampleRate) && sampleRate > 0.0) ? sampleRate : 48000.0;
    const long long roundedSr = std::llround(sampleRate_);
    srInt_ = roundedSr > 1 ? static_cast<uint64_t>(roundedSr) : 1ULL;
    bpmMilli_ = 120000ULL;
    beatsPerBar_ = 4;
    synth_.prepare(sampleRate_, maxBlockSize);
    reset();
  }

  void reset() noexcept DSPLAB_NONBLOCKING {
    synth_.reset();
    hardwareFrames_ = 0;
    milliQn_ = 0;
    numAccum_ = 0;
    active_ = PatternSlot{};
    pending_ = PatternSlot{};
    hasPending_ = false;
    freshlyActivated_ = false;
    lastProcessedMilliQn_ = -1;
    heldNoteActive_.fill(false);
    heldMidiNote_.fill(0);
    heldEndMilliQn_.fill(0);
    overloadRecoveries_ = 0;
    humanTakeoverActive_ = false;
  }

  void setTempo(double bpm, int32_t beatsPerBar) noexcept DSPLAB_NONBLOCKING {
    const double safeBpm = (std::isfinite(bpm) && bpm > 0.0) ? std::clamp(bpm, 1.0, 999.0) : 120.0;
    const long int roundedMilli = std::lround(safeBpm * 1000.0);
    bpmMilli_ = roundedMilli > 1 ? static_cast<uint64_t>(roundedMilli) : 1ULL;
    beatsPerBar_ = std::clamp<int32_t>(beatsPerBar, 1, 64);
  }

  int32_t stagePattern(uint32_t patternId,
                       int64_t lengthMilliQn,
                       const PatternNote* notes,
                       size_t numNotes,
                       bool quantizeToBar) noexcept DSPLAB_NONBLOCKING {
    if (lengthMilliQn <= 0 || numNotes > kMaxPatternNotes) {
      return -1;
    }
    if (numNotes > 0 && notes == nullptr) {
      return -1;
    }

    PatternSlot slot{};
    slot.id = patternId;
    slot.lengthMilliQn = lengthMilliQn;
    slot.numNotes = numNotes;
    slot.valid = true;
    for (size_t i = 0; i < numNotes; ++i) {
      PatternNote pn = notes[i];
      pn.midiNote = std::clamp<int32_t>(pn.midiNote, 0, 127);
      pn.velocity = std::isfinite(pn.velocity) ? std::clamp(pn.velocity, 0.0f, 1.0f) : 0.0f;
      slot.notes[i] = pn;
    }

    if (!active_.valid || !quantizeToBar) {
      releaseAllPatternNotes();
      active_ = slot;
      pending_ = PatternSlot{};
      hasPending_ = false;
      freshlyActivated_ = true;
    } else {
      pending_ = slot;
      hasPending_ = true;
    }
    return 0;
  }

  void humanNoteOn(int32_t midiNote, float velocity) noexcept DSPLAB_NONBLOCKING {
    if (!std::isfinite(velocity)) {
      return;
    }
    const int clampedNote = std::clamp<int>(static_cast<int>(midiNote), 0, 127);
    synth_.noteOnChannel(kHumanChannel, clampedNote, velocity);
  }

  void humanNoteOff(int32_t midiNote) noexcept DSPLAB_NONBLOCKING {
    const int clampedNote = std::clamp<int>(static_cast<int>(midiNote), 0, 127);
    synth_.noteOffChannel(kHumanChannel, clampedNote);
  }

  void setHumanTakeover(bool active) noexcept DSPLAB_NONBLOCKING {
    humanTakeoverActive_ = active;
    if (active) {
      releaseAllPatternNotes();
      freshlyActivated_ = false;
      lastProcessedMilliQn_ = milliQn_;
    } else {
      lastProcessedMilliQn_ = milliQn_;
    }
  }

  void notifyOverload(uint32_t droppedFrames) noexcept DSPLAB_NONBLOCKING {
    releaseAllPatternNotes();
    const int64_t barMilli = barMilliQn();
    const int64_t prevBar = milliQn_ / barMilli;
    advanceClockFrames(static_cast<uint64_t>(droppedFrames));
    const int64_t newBar = milliQn_ / barMilli;
    if (newBar > prevBar && hasPending_ && pending_.valid) {
      active_ = pending_;
      pending_ = PatternSlot{};
      hasPending_ = false;
    }
    freshlyActivated_ = false;
    lastProcessedMilliQn_ = milliQn_;
    ++overloadRecoveries_;
    if (droppedFrames >= kOverloadSeekFlushThreshold) {
      synth_.seekFlush();
    }
  }

  void panic() noexcept DSPLAB_NONBLOCKING {
    synth_.panic();
    heldNoteActive_.fill(false);
    heldMidiNote_.fill(0);
    heldEndMilliQn_.fill(0);
    freshlyActivated_ = false;
    lastProcessedMilliQn_ = milliQn_;
  }

  void getState(TransportState& outState) const noexcept DSPLAB_NONBLOCKING {
    outState.hardwareFrames = hardwareFrames_;
    outState.arrangementMilliQn = milliQn_;
    outState.currentBar = static_cast<int32_t>(milliQn_ / barMilliQn());
    outState.activePatternId = active_.valid ? active_.id : 0u;
    outState.pendingPatternId = (hasPending_ && pending_.valid) ? pending_.id : 0u;
    outState.overloadRecoveries = overloadRecoveries_;
    outState.humanTakeoverActive = humanTakeoverActive_ ? 1 : 0;
  }

  [[nodiscard]] TransportState state() const noexcept DSPLAB_NONBLOCKING {
    TransportState s{};
    getState(s);
    return s;
  }

  void process(float* outL, float* outR, size_t numFrames) noexcept DSPLAB_NONBLOCKING {
    if (numFrames == 0) {
      return;
    }

    size_t offset = 0;
    while (offset < numFrames) {
      evaluatePatternEventsAtCurrentClock();

      const int64_t nextTarget = computeNextEventMilliQn();
      size_t chunk = numFrames - offset;
      if (nextTarget < std::numeric_limits<int64_t>::max()) {
        const uint64_t framesToTarget = framesUntilMilliQn(nextTarget);
        if (framesToTarget < static_cast<uint64_t>(chunk)) {
          chunk = static_cast<size_t>(framesToTarget);
        }
      }

      if (outL != nullptr && outR != nullptr) {
        synth_.process(outL + offset, outR + offset, chunk);
      }

      const int64_t barMilli = barMilliQn();
      const int64_t prevBar = milliQn_ / barMilli;
      advanceClockFrames(static_cast<uint64_t>(chunk));
      const int64_t newBar = milliQn_ / barMilli;

      if (newBar > prevBar && hasPending_ && pending_.valid) {
        releaseAllPatternNotes();
        active_ = pending_;
        pending_ = PatternSlot{};
        hasPending_ = false;
        freshlyActivated_ = true;
      }

      offset += chunk;
    }

    // Release any pattern notes whose exact end landed on the block's final clock tick.
    releaseExpiredPatternNotes();
  }

  [[nodiscard]] PolySynth& synth() noexcept DSPLAB_NONBLOCKING { return synth_; }
  [[nodiscard]] const PolySynth& synth() const noexcept DSPLAB_NONBLOCKING { return synth_; }

private:
  [[nodiscard]] int64_t barMilliQn() const noexcept DSPLAB_NONBLOCKING {
    return static_cast<int64_t>(beatsPerBar_) * 1000LL;
  }

  [[nodiscard]] uint64_t denom() const noexcept DSPLAB_NONBLOCKING {
    return 60ULL * srInt_;
  }

  void advanceClockFrames(uint64_t frames) noexcept DSPLAB_NONBLOCKING {
    if (frames == 0) {
      return;
    }
    hardwareFrames_ += frames;
    const uint64_t d = denom();
    if (frames == 1) {
      numAccum_ += bpmMilli_;
      if (numAccum_ >= d) {
        milliQn_ += static_cast<int64_t>(numAccum_ / d);
        numAccum_ %= d;
      }
      return;
    }
    const unsigned __int128 totalNum =
        static_cast<unsigned __int128>(numAccum_) +
        static_cast<unsigned __int128>(frames) * static_cast<unsigned __int128>(bpmMilli_);
    const unsigned __int128 d128 = static_cast<unsigned __int128>(d);
    milliQn_ += static_cast<int64_t>(totalNum / d128);
    numAccum_ = static_cast<uint64_t>(totalNum % d128);
  }

  [[nodiscard]] uint64_t framesUntilMilliQn(int64_t targetMilliQn) const noexcept DSPLAB_NONBLOCKING {
    if (targetMilliQn <= milliQn_) {
      return 1ULL;
    }
    const uint64_t deltaMilli = static_cast<uint64_t>(targetMilliQn - milliQn_);
    const unsigned __int128 neededNum =
        static_cast<unsigned __int128>(deltaMilli) * static_cast<unsigned __int128>(denom()) -
        static_cast<unsigned __int128>(numAccum_);
    const unsigned __int128 b128 = static_cast<unsigned __int128>(bpmMilli_);
    const unsigned __int128 frames128 = (neededNum + b128 - 1u) / b128;
    if (frames128 == 0u) {
      return 1ULL;
    }
    if (frames128 > static_cast<unsigned __int128>(std::numeric_limits<uint64_t>::max())) {
      return std::numeric_limits<uint64_t>::max();
    }
    return static_cast<uint64_t>(frames128);
  }

  void releaseAllPatternNotes() noexcept DSPLAB_NONBLOCKING {
    for (size_t i = 0; i < kMaxPatternNotes; ++i) {
      if (heldNoteActive_[i]) {
        synth_.noteOffChannel(kPatternChannel, heldMidiNote_[i]);
        heldNoteActive_[i] = false;
        heldEndMilliQn_[i] = 0;
      }
    }
  }

  void releaseExpiredPatternNotes() noexcept DSPLAB_NONBLOCKING {
    for (size_t i = 0; i < kMaxPatternNotes; ++i) {
      if (heldNoteActive_[i] && milliQn_ >= heldEndMilliQn_[i]) {
        synth_.noteOffChannel(kPatternChannel, heldMidiNote_[i]);
        heldNoteActive_[i] = false;
        heldEndMilliQn_[i] = 0;
      }
    }
  }

  void evaluatePatternEventsAtCurrentClock() noexcept DSPLAB_NONBLOCKING {
    // Pass 1: release expired accompaniment notes first (prevents same-pitch adjacency cutoffs).
    releaseExpiredPatternNotes();

    if (!active_.valid || humanTakeoverActive_) {
      freshlyActivated_ = false;
      lastProcessedMilliQn_ = milliQn_;
      return;
    }

    const int64_t loopLen = active_.lengthMilliQn;
    if (loopLen <= 0 || active_.numNotes == 0) {
      freshlyActivated_ = false;
      lastProcessedMilliQn_ = milliQn_;
      return;
    }

    const int64_t loopBase = (milliQn_ / loopLen) * loopLen;
    const int64_t phase = milliQn_ % loopLen;

    // Pass 2: trigger newly active accompaniment notes on MPE channel 1.
    if (freshlyActivated_) {
      for (size_t i = 0; i < active_.numNotes; ++i) {
        const PatternNote& pn = active_.notes[i];
        if (pn.startMilliQn < 0 || pn.startMilliQn >= loopLen ||
            pn.durationMilliQn <= 0 || pn.velocity <= 0.0f) {
          continue;
        }
        const int64_t start = pn.startMilliQn;
        const int64_t end = start + std::min<int64_t>(pn.durationMilliQn, loopLen - start);
        if (phase >= start && phase < end) {
          if (heldNoteActive_[i]) {
            synth_.noteOffChannel(kPatternChannel, heldMidiNote_[i]);
          }
          synth_.noteOnChannel(kPatternChannel, pn.midiNote, pn.velocity);
          heldNoteActive_[i] = true;
          heldMidiNote_[i] = pn.midiNote;
          heldEndMilliQn_[i] = loopBase + end;
        }
      }
      freshlyActivated_ = false;
      lastProcessedMilliQn_ = milliQn_;
      return;
    }

    if (milliQn_ > lastProcessedMilliQn_) {
      for (size_t i = 0; i < active_.numNotes; ++i) {
        const PatternNote& pn = active_.notes[i];
        if (pn.startMilliQn < 0 || pn.startMilliQn >= loopLen ||
            pn.durationMilliQn <= 0 || pn.velocity <= 0.0f) {
          continue;
        }
        const int64_t start = pn.startMilliQn;
        const int64_t dur = std::min<int64_t>(pn.durationMilliQn, loopLen - start);
        int64_t latestOnset = loopBase + start;
        if (latestOnset > milliQn_) {
          latestOnset -= loopLen;
        }
        if (latestOnset >= 0 &&
            latestOnset > lastProcessedMilliQn_ &&
            milliQn_ < latestOnset + dur) {
          if (heldNoteActive_[i]) {
            synth_.noteOffChannel(kPatternChannel, heldMidiNote_[i]);
          }
          synth_.noteOnChannel(kPatternChannel, pn.midiNote, pn.velocity);
          heldNoteActive_[i] = true;
          heldMidiNote_[i] = pn.midiNote;
          heldEndMilliQn_[i] = latestOnset + dur;
        }
      }
      lastProcessedMilliQn_ = milliQn_;
    }
  }

  [[nodiscard]] int64_t computeNextEventMilliQn() const noexcept DSPLAB_NONBLOCKING {
    int64_t nextTarget = std::numeric_limits<int64_t>::max();

    if (hasPending_ && pending_.valid) {
      const int64_t barMilli = barMilliQn();
      const int64_t nextBarMilli = ((milliQn_ / barMilli) + 1LL) * barMilli;
      nextTarget = std::min(nextTarget, nextBarMilli);
    }

    for (size_t i = 0; i < kMaxPatternNotes; ++i) {
      if (heldNoteActive_[i] && heldEndMilliQn_[i] > milliQn_) {
        nextTarget = std::min(nextTarget, heldEndMilliQn_[i]);
      }
    }

    if (active_.valid && !humanTakeoverActive_ && active_.lengthMilliQn > 0 && active_.numNotes > 0) {
      const int64_t loopLen = active_.lengthMilliQn;
      const int64_t loopBase = (milliQn_ / loopLen) * loopLen;
      const int64_t phase = milliQn_ % loopLen;
      nextTarget = std::min(nextTarget, loopBase + loopLen);
      for (size_t i = 0; i < active_.numNotes; ++i) {
        const PatternNote& pn = active_.notes[i];
        if (pn.startMilliQn < 0 || pn.startMilliQn >= loopLen ||
            pn.durationMilliQn <= 0 || pn.velocity <= 0.0f) {
          continue;
        }
        const int64_t start = pn.startMilliQn;
        const int64_t end = start + std::min<int64_t>(pn.durationMilliQn, loopLen - start);
        if (start > phase) {
          nextTarget = std::min(nextTarget, loopBase + start);
        } else {
          nextTarget = std::min(nextTarget, loopBase + loopLen + start);
        }
        if (end > phase) {
          nextTarget = std::min(nextTarget, loopBase + end);
        }
      }
    }

    return nextTarget;
  }

  double sampleRate_ = 48000.0;
  uint64_t srInt_ = 48000ULL;
  uint64_t bpmMilli_ = 120000ULL;
  int32_t beatsPerBar_ = 4;

  uint64_t hardwareFrames_ = 0;
  int64_t milliQn_ = 0;
  uint64_t numAccum_ = 0;

  PatternSlot active_{};
  PatternSlot pending_{};
  bool hasPending_ = false;
  bool freshlyActivated_ = false;
  int64_t lastProcessedMilliQn_ = -1;

  std::array<bool, kMaxPatternNotes> heldNoteActive_{};
  std::array<int32_t, kMaxPatternNotes> heldMidiNote_{};
  std::array<int64_t, kMaxPatternNotes> heldEndMilliQn_{};

  uint32_t overloadRecoveries_ = 0;
  bool humanTakeoverActive_ = false;

  PolySynth synth_;
};

} // namespace dsplab
