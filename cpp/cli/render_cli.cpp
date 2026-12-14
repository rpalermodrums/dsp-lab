#include <algorithm>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include "dsplab/poly_synth.hpp"

namespace {

void writeLe16(std::ofstream& f, uint16_t v) {
  char b[2] = {static_cast<char>(v & 0xFF), static_cast<char>((v >> 8) & 0xFF)};
  f.write(b, 2);
}

void writeLe32(std::ofstream& f, uint32_t v) {
  char b[4] = {
      static_cast<char>(v & 0xFF),
      static_cast<char>((v >> 8) & 0xFF),
      static_cast<char>((v >> 16) & 0xFF),
      static_cast<char>((v >> 24) & 0xFF),
  };
  f.write(b, 4);
}

bool writeStereoWav16(const std::string& path, uint32_t sampleRate,
                      const std::vector<float>& left, const std::vector<float>& right) {
  std::ofstream f(path, std::ios::binary);
  if (!f) return false;

  const uint32_t numFrames = static_cast<uint32_t>(left.size());
  const uint16_t numChannels = 2;
  const uint16_t bitsPerSample = 16;
  const uint32_t dataBytes = numFrames * numChannels * (bitsPerSample / 8);

  f.write("RIFF", 4);
  writeLe32(f, 36 + dataBytes);
  f.write("WAVE", 4);

  f.write("fmt ", 4);
  writeLe32(f, 16);
  writeLe16(f, 1); // PCM
  writeLe16(f, numChannels);
  writeLe32(f, sampleRate);
  writeLe32(f, sampleRate * numChannels * (bitsPerSample / 8));
  writeLe16(f, numChannels * (bitsPerSample / 8));
  writeLe16(f, bitsPerSample);

  f.write("data", 4);
  writeLe32(f, dataBytes);

  for (size_t i = 0; i < numFrames; ++i) {
    const auto toInt16 = [](float s) -> uint16_t {
      const float clamped = std::clamp(s, -1.0f, 1.0f);
      return static_cast<uint16_t>(static_cast<int16_t>(clamped * 32767.0f));
    };
    writeLe16(f, toInt16(left[i]));
    writeLe16(f, toInt16(right[i]));
  }
  return static_cast<bool>(f);
}

} // namespace

int main(int argc, char** argv) {
  const std::string outPath = (argc > 1) ? argv[1] : "demo_synth.wav";
  constexpr uint32_t kSr = 48000;
  constexpr size_t kBlock = 128;
  constexpr size_t kTotalFrames = kSr * 4; // 4 seconds

  dsplab::PolySynth synth;
  synth.prepare(static_cast<double>(kSr), kBlock);

  dsplab::SynthParams p;
  p.waveform = dsplab::Waveform::Saw;
  p.cutoffHz = 1600.0f;
  p.resonanceQ = 2.2f;
  p.attackSec = 0.02f;
  p.decaySec = 0.25f;
  p.sustainLevel = 0.6f;
  p.releaseSec = 0.45f;
  p.delayTimeSec = 0.24f;
  p.delayFeedback = 0.38f;
  p.delayMix = 0.28f;
  p.masterGain = 0.45f;
  synth.setParams(p);

  std::vector<float> outL(kTotalFrames, 0.0f);
  std::vector<float> outR(kTotalFrames, 0.0f);

  // Simple 2-chord progression (Cmaj7 -> Amin9) with filter sweep
  for (size_t pos = 0; pos < kTotalFrames; pos += kBlock) {
    const size_t n = std::min(kBlock, kTotalFrames - pos);
    const double tSec = static_cast<double>(pos) / static_cast<double>(kSr);

    if (pos == 0) {
      for (int note : {48, 55, 59, 64}) synth.noteOn(note, 0.75f);
    } else if (pos == kSr * 15 / 10) {
      for (int note : {48, 55, 59, 64}) synth.noteOff(note);
      for (int note : {45, 52, 55, 59, 64}) synth.noteOn(note, 0.75f);
    } else if (pos == kSr * 3) {
      for (int note : {45, 52, 55, 59, 64}) synth.noteOff(note);
    }

    p.cutoffHz = 500.0f + static_cast<float>(2800.0 * (0.5 + 0.5 * std::sin(tSec * 2.5)));
    synth.setParams(p);

    synth.process(outL.data() + pos, outR.data() + pos, n);
  }

  if (!writeStereoWav16(outPath, kSr, outL, outR)) {
    std::cerr << "Failed to write " << outPath << "\n";
    return 1;
  }
  std::cout << "Rendered 4.0s stereo WAV to " << outPath << " (" << kSr << " Hz, 16-bit PCM)\n";
  return 0;
}
