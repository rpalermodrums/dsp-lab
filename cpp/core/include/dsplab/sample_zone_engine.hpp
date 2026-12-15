#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "dsplab/rt_attributes.hpp"

namespace dsplab {

/// Frame-accurate 16-zone / 16-voice sample-zone playback engine:
/// - Exact half-open [startFrame, endFrame) playback bounds with zero crop expansion
/// - Explicit fadeInFrames / fadeOutFrames (default 0 = zero implicit fades)
/// - velocitySensitivity in [0.0, 1.0] where 0.0 = fixed unity receiver gain
///   (matching Pocket's playable_export fixed-receiver-volume contract)
/// - 4-point Hermite cubic pitch-ratio interpolation (exact identity at pitchRatio == 1.0)
/// - Choke groups (0 = none; >0 chokes active voices in the same group via ~3 ms anti-click ramp)
/// - One-shot vs. gated playback modes
/// Zero allocations and zero locks inside noteOn(), noteOff(), reset(), and process().
class SampleZoneEngine {
public:
  static constexpr size_t kMaxZones = 16;
  static constexpr size_t kMaxVoices = 16;

  void prepare(double sampleRate, size_t /*maxBlockSize*/ = 512) noexcept {
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
    killRampLen_ = std::max<size_t>(1, static_cast<size_t>(std::lround(0.003 * sampleRate_)));
    reset();
  }

  /// Stops all active voices and clears kill ramps without unloading registered zones.
  void reset() noexcept DSPLAB_NONBLOCKING {
    for (auto& v : voices_) {
      v.playing = false;
      v.zoneIndex = 0;
      v.midiKey = -1;
      v.cursor = 0.0;
      v.pitchRatio = 1.0;
      v.gain = 1.0f;
      v.lastOutL = 0.0f;
      v.lastOutR = 0.0f;
      v.killStartL = 0.0f;
      v.killStartR = 0.0f;
      v.killFramesLeft = 0;
      v.age = 0;
    }
    triggerCounter_ = 0;
  }

  /// Unloads all zones and stops all voices (setup-time call).
  void clearZones() {
    reset();
    for (auto& z : zones_) {
      z = Zone{};
    }
  }

  /// Registers or updates a sample zone by copying PCM data during setup.
  /// Returns 0 on success, or -1 on invalid bounds / full zone table.
  int32_t loadZone(int32_t midiKey, const float* pcmL, const float* pcmR, size_t totalFrames,
                   size_t startFrame, size_t endFrame, bool oneShot = true,
                   int32_t chokeGroup = 0, float velocitySensitivity = 0.0f,
                   size_t fadeInFrames = 0, size_t fadeOutFrames = 0) {
    if (!pcmL || totalFrames == 0 || startFrame >= endFrame || endFrame > totalFrames) {
      return -1;
    }
    const float* srcR = pcmR ? pcmR : pcmL;

    size_t slot = kMaxZones;
    for (size_t i = 0; i < kMaxZones; ++i) {
      if (zones_[i].loaded && zones_[i].midiKey == midiKey) {
        slot = i;
        break;
      }
    }
    if (slot == kMaxZones) {
      for (size_t i = 0; i < kMaxZones; ++i) {
        if (!zones_[i].loaded) {
          slot = i;
          break;
        }
      }
    }
    if (slot == kMaxZones) {
      return -1;
    }

    // Stop any voice currently reading from this zone slot before mutating its PCM storage
    for (auto& v : voices_) {
      if (v.playing && v.zoneIndex == slot) {
        v.playing = false;
      }
    }

    Zone& z = zones_[slot];
    z.ownedL.assign(pcmL, pcmL + totalFrames);
    z.ownedR.assign(srcR, srcR + totalFrames);
    z.dataL = z.ownedL.data();
    z.dataR = z.ownedR.data();
    z.totalFrames = totalFrames;
    z.startFrame = startFrame;
    z.endFrame = endFrame;
    z.fadeInFrames = fadeInFrames;
    z.fadeOutFrames = fadeOutFrames;
    z.midiKey = midiKey;
    z.chokeGroup = std::max<int32_t>(0, chokeGroup);
    z.velocitySensitivity = std::clamp(velocitySensitivity, 0.0f, 1.0f);
    z.oneShot = oneShot;
    z.loaded = true;
    return 0;
  }

  /// Registers a zone referencing caller-owned persistent stereo buffers without copying.
  int32_t loadZoneView(int32_t midiKey, const float* pcmL, const float* pcmR, size_t totalFrames,
                       size_t startFrame, size_t endFrame, bool oneShot = true,
                       int32_t chokeGroup = 0, float velocitySensitivity = 0.0f,
                       size_t fadeInFrames = 0, size_t fadeOutFrames = 0) noexcept {
    if (!pcmL || totalFrames == 0 || startFrame >= endFrame || endFrame > totalFrames) {
      return -1;
    }
    const float* srcR = pcmR ? pcmR : pcmL;

    size_t slot = kMaxZones;
    for (size_t i = 0; i < kMaxZones; ++i) {
      if (zones_[i].loaded && zones_[i].midiKey == midiKey) {
        slot = i;
        break;
      }
    }
    if (slot == kMaxZones) {
      for (size_t i = 0; i < kMaxZones; ++i) {
        if (!zones_[i].loaded) {
          slot = i;
          break;
        }
      }
    }
    if (slot == kMaxZones) {
      return -1;
    }

    for (auto& v : voices_) {
      if (v.playing && v.zoneIndex == slot) {
        v.playing = false;
      }
    }

    Zone& z = zones_[slot];
    z.dataL = pcmL;
    z.dataR = srcR;
    z.totalFrames = totalFrames;
    z.startFrame = startFrame;
    z.endFrame = endFrame;
    z.fadeInFrames = fadeInFrames;
    z.fadeOutFrames = fadeOutFrames;
    z.midiKey = midiKey;
    z.chokeGroup = std::max<int32_t>(0, chokeGroup);
    z.velocitySensitivity = std::clamp(velocitySensitivity, 0.0f, 1.0f);
    z.oneShot = oneShot;
    z.loaded = true;
    return 0;
  }

  void noteOn(int32_t midiKey, float velocity, float pitchRatio = 1.0f) noexcept DSPLAB_NONBLOCKING {
    if (velocity <= 0.0f) {
      noteOff(midiKey);
      return;
    }

    size_t zoneIdx = kMaxZones;
    for (size_t i = 0; i < kMaxZones; ++i) {
      if (zones_[i].loaded && zones_[i].midiKey == midiKey) {
        zoneIdx = i;
        break;
      }
    }
    if (zoneIdx == kMaxZones) return;

    const Zone& targetZone = zones_[zoneIdx];

    // 1. Choke any playing voices in the same non-zero chokeGroup, or retriggering the same midiKey,
    //    transitioning their current output into a ~3 ms anti-click linear kill ramp.
    for (auto& v : voices_) {
      if (!v.playing) continue;
      const bool sameChoke =
          (targetZone.chokeGroup > 0) && (zones_[v.zoneIndex].chokeGroup == targetZone.chokeGroup);
      const bool sameKey = (v.midiKey == midiKey);
      if (sameChoke || sameKey) {
        triggerKillRamp(v);
      }
    }

    // 2. Select playback voice slot:
    //    (a) completely idle slot (!playing && killFramesLeft == 0)
    //    (b) non-playing slot (!playing, merging any active kill ramp seamlessly)
    //    (c) oldest playing voice (steal with 3 ms anti-click kill ramp)
    Voice* chosen = nullptr;
    for (auto& v : voices_) {
      if (!v.playing && v.killFramesLeft == 0) {
        chosen = &v;
        break;
      }
    }
    if (!chosen) {
      for (auto& v : voices_) {
        if (!v.playing) {
          chosen = &v;
          break;
        }
      }
    }
    if (!chosen) {
      chosen = &voices_[0];
      for (auto& v : voices_) {
        if (v.age < chosen->age) chosen = &v;
      }
      triggerKillRamp(*chosen);
    }

    const float vel = std::clamp(velocity, 0.0f, 1.0f);
    const float sens = targetZone.velocitySensitivity;
    // sens == 0.0f -> exact 1.0f fixed unity receiver gain regardless of trigger velocity
    const float gain = (1.0f - sens) + sens * vel;

    chosen->zoneIndex = zoneIdx;
    chosen->midiKey = midiKey;
    chosen->cursor = 0.0;
    chosen->pitchRatio = static_cast<double>(std::clamp(pitchRatio, 0.0625f, 16.0f));
    chosen->gain = gain;
    chosen->lastOutL = 0.0f;
    chosen->lastOutR = 0.0f;
    chosen->age = ++triggerCounter_;
    chosen->playing = true;
  }

  void noteOff(int32_t midiKey) noexcept DSPLAB_NONBLOCKING {
    for (auto& v : voices_) {
      if (v.playing && v.midiKey == midiKey) {
        const Zone& z = zones_[v.zoneIndex];
        if (!z.oneShot) {
          triggerKillRamp(v);
        }
      }
    }
  }

  /// Renders stereo non-interleaved output into outL and outR (overwrites buffers).
  void process(float* outL, float* outR, size_t numFrames) noexcept DSPLAB_NONBLOCKING {
    const float invKillLen = 1.0f / static_cast<float>(killRampLen_);

    for (size_t i = 0; i < numFrames; ++i) {
      float sumL = 0.0f;
      float sumR = 0.0f;

      for (auto& v : voices_) {
        if (v.playing) {
          const Zone& z = zones_[v.zoneIndex];
          const size_t zoneLen = z.endFrame - z.startFrame;
          if (!z.loaded || !z.dataL || !z.dataR || v.cursor >= static_cast<double>(zoneLen)) {
            v.playing = false;
            v.lastOutL = 0.0f;
            v.lastOutR = 0.0f;
          } else {
            const size_t relIdx = static_cast<size_t>(v.cursor);
            const float frac = static_cast<float>(v.cursor - static_cast<double>(relIdx));

            // Strictly clamp all 4 Hermite support indices inside [z.startFrame, z.endFrame - 1]
            // so zero samples outside [startFrame, endFrame) can ever bleed in.
            const size_t idx0 = z.startFrame + relIdx;
            const size_t idxM1 = (idx0 > z.startFrame) ? (idx0 - 1) : z.startFrame;
            const size_t lastValid = z.endFrame - 1;
            const size_t idx1 = (idx0 + 1 <= lastValid) ? (idx0 + 1) : lastValid;
            const size_t idx2 = (idx0 + 2 <= lastValid) ? (idx0 + 2) : lastValid;

            const float rawL = hermite4(frac, z.dataL[idxM1], z.dataL[idx0], z.dataL[idx1], z.dataL[idx2]);
            const float rawR = hermite4(frac, z.dataR[idxM1], z.dataR[idx0], z.dataR[idx1], z.dataR[idx2]);

            float envGain = v.gain;
            if (z.fadeInFrames > 0 && v.cursor < static_cast<double>(z.fadeInFrames)) {
              envGain *= std::clamp(
                  static_cast<float>(v.cursor) / static_cast<float>(z.fadeInFrames), 0.0f, 1.0f);
            }
            if (z.fadeOutFrames > 0) {
              const double rem = static_cast<double>(zoneLen) - v.cursor;
              if (rem < static_cast<double>(z.fadeOutFrames)) {
                envGain *= std::clamp(
                    static_cast<float>(rem) / static_cast<float>(z.fadeOutFrames), 0.0f, 1.0f);
              }
            }

            const float voiceL = rawL * envGain;
            const float voiceR = rawR * envGain;
            v.lastOutL = voiceL;
            v.lastOutR = voiceR;
            sumL += voiceL;
            sumR += voiceR;

            v.cursor += v.pitchRatio;
            if (v.cursor >= static_cast<double>(zoneLen)) {
              v.playing = false;
              v.lastOutL = 0.0f;
              v.lastOutR = 0.0f;
            }
          }
        }

        if (v.killFramesLeft > 0) {
          const float frac = static_cast<float>(v.killFramesLeft) * invKillLen;
          sumL += v.killStartL * frac;
          sumR += v.killStartR * frac;
          --v.killFramesLeft;
        }
      }

      outL[i] = sumL;
      outR[i] = sumR;
    }
  }

private:
  struct Zone {
    std::vector<float> ownedL;
    std::vector<float> ownedR;
    const float* dataL = nullptr;
    const float* dataR = nullptr;
    size_t totalFrames = 0;
    size_t startFrame = 0;
    size_t endFrame = 0;
    size_t fadeInFrames = 0;
    size_t fadeOutFrames = 0;
    int32_t midiKey = -1;
    int32_t chokeGroup = 0;
    float velocitySensitivity = 0.0f;
    bool oneShot = true;
    bool loaded = false;
  };

  struct Voice {
    size_t zoneIndex = 0;
    int32_t midiKey = -1;
    double cursor = 0.0;
    double pitchRatio = 1.0;
    float gain = 1.0f;
    float lastOutL = 0.0f;
    float lastOutR = 0.0f;
    float killStartL = 0.0f;
    float killStartR = 0.0f;
    size_t killFramesLeft = 0;
    uint64_t age = 0;
    bool playing = false;
  };

  /// 4-point 3rd-order Hermite (Catmull-Rom) interpolation.
  /// Exact identity (returns y0 bit-for-bit) when t == 0.0f.
  static float hermite4(float t, float ym1, float y0, float y1, float y2) noexcept DSPLAB_NONBLOCKING {
    if (t == 0.0f) return y0;
    const float c0 = y0;
    const float c1 = 0.5f * (y1 - ym1);
    const float c2 = ym1 - 2.5f * y0 + 2.0f * y1 - 0.5f * y2;
    const float c3 = 0.5f * (y2 - ym1) + 1.5f * (y0 - y1);
    return ((c3 * t + c2) * t + c1) * t + c0;
  }

  void triggerKillRamp(Voice& v) noexcept DSPLAB_NONBLOCKING {
    float curL = v.playing ? v.lastOutL : 0.0f;
    float curR = v.playing ? v.lastOutR : 0.0f;
    if (v.killFramesLeft > 0) {
      const float frac = static_cast<float>(v.killFramesLeft) / static_cast<float>(killRampLen_);
      curL += v.killStartL * frac;
      curR += v.killStartR * frac;
    }
    v.playing = false;
    v.lastOutL = 0.0f;
    v.lastOutR = 0.0f;
    if (curL != 0.0f || curR != 0.0f) {
      v.killStartL = curL;
      v.killStartR = curR;
      v.killFramesLeft = killRampLen_;
    } else {
      v.killStartL = 0.0f;
      v.killStartR = 0.0f;
      v.killFramesLeft = 0;
    }
  }

  double sampleRate_ = 48000.0;
  size_t killRampLen_ = 144; // ~3 ms at 48 kHz
  std::array<Zone, kMaxZones> zones_{};
  std::array<Voice, kMaxVoices> voices_{};
  uint64_t triggerCounter_ = 0;
};

} // namespace dsplab
