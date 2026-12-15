#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#if !defined(_WIN32)
  #include <fcntl.h>
  #include <unistd.h>
#endif

#include "dsplab/fx_processor.hpp"

namespace {

uint16_t readLe16(const uint8_t* p) noexcept {
  return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

uint32_t readLe32(const uint8_t* p) noexcept {
  return static_cast<uint32_t>(p[0]) |
         (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}

void appendLe16(std::vector<uint8_t>& buf, uint16_t v) {
  buf.push_back(static_cast<uint8_t>(v & 0xFF));
  buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
}

void appendLe32(std::vector<uint8_t>& buf, uint32_t v) {
  buf.push_back(static_cast<uint8_t>(v & 0xFF));
  buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
  buf.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
  buf.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
}

struct WavData {
  uint32_t sampleRate = 48000;
  std::vector<float> left;
  std::vector<float> right;
};

bool readWavFile(const std::string& path, WavData& out, std::string& err) {
  std::ifstream f(path, std::ios::binary | std::ios::ate);
  if (!f) {
    err = "Cannot open input WAV: " + path;
    return false;
  }
  const auto endPos = f.tellg();
  if (endPos < 44) {
    err = "Input WAV too small: " + path;
    return false;
  }
  const size_t fileSize = static_cast<size_t>(endPos);
  f.seekg(0, std::ios::beg);
  std::vector<uint8_t> bytes(fileSize);
  if (!f.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(fileSize))) {
    err = "Failed to read input WAV bytes: " + path;
    return false;
  }

  if (std::memcmp(bytes.data(), "RIFF", 4) != 0 || std::memcmp(bytes.data() + 8, "WAVE", 4) != 0) {
    err = "Invalid RIFF/WAVE header in: " + path;
    return false;
  }

  bool haveFmt = false;
  bool haveData = false;
  uint16_t audioFormat = 0;
  uint16_t numChannels = 0;
  uint32_t sampleRate = 0;
  uint16_t bitsPerSample = 0;
  const uint8_t* dataPtr = nullptr;
  size_t dataSize = 0;

  size_t offset = 12;
  while (offset + 8 <= fileSize) {
    const uint8_t* chunkHdr = bytes.data() + offset;
    const uint32_t chunkSize = readLe32(chunkHdr + 4);
    const size_t payloadOffset = offset + 8;
    if (payloadOffset > fileSize) break;
    const size_t availSize = std::min<size_t>(chunkSize, fileSize - payloadOffset);

    if (std::memcmp(chunkHdr, "fmt ", 4) == 0 && availSize >= 16) {
      audioFormat = readLe16(bytes.data() + payloadOffset);
      numChannels = readLe16(bytes.data() + payloadOffset + 2);
      sampleRate = readLe32(bytes.data() + payloadOffset + 4);
      bitsPerSample = readLe16(bytes.data() + payloadOffset + 14);
      if (audioFormat == 0xFFFE && availSize >= 40) {
        audioFormat = readLe16(bytes.data() + payloadOffset + 24);
      }
      haveFmt = true;
    } else if (std::memcmp(chunkHdr, "data", 4) == 0) {
      dataPtr = bytes.data() + payloadOffset;
      dataSize = availSize;
      haveData = true;
      break;
    }

    const size_t padded = static_cast<size_t>(chunkSize) + (chunkSize & 1u);
    if (payloadOffset + padded < payloadOffset) break;
    offset = payloadOffset + padded;
  }

  if (!haveFmt || !haveData || numChannels == 0 || numChannels > 2 || sampleRate == 0) {
    err = "Unsupported or incomplete WAV format (expected 1- or 2-channel PCM16 or Float32)";
    return false;
  }

  const bool isPcm16 = (audioFormat == 1 && bitsPerSample == 16);
  const bool isFloat32 = (audioFormat == 3 && bitsPerSample == 32);
  if (!isPcm16 && !isFloat32) {
    err = "Unsupported WAV sample encoding (supported: 16-bit PCM or 32-bit IEEE float)";
    return false;
  }

  const size_t bytesPerSample = bitsPerSample / 8;
  const size_t frameStride = bytesPerSample * numChannels;
  const size_t numFrames = dataSize / frameStride;

  out.sampleRate = sampleRate;
  out.left.resize(numFrames);
  out.right.resize(numFrames);

  for (size_t i = 0; i < numFrames; ++i) {
    const uint8_t* frame = dataPtr + i * frameStride;
    float sL = 0.0f;
    float sR = 0.0f;
    if (isPcm16) {
      const int16_t iL = static_cast<int16_t>(readLe16(frame));
      sL = static_cast<float>(iL) / 32768.0f;
      if (numChannels == 2) {
        const int16_t iR = static_cast<int16_t>(readLe16(frame + 2));
        sR = static_cast<float>(iR) / 32768.0f;
      } else {
        sR = sL;
      }
    } else {
      std::memcpy(&sL, frame, sizeof(float));
      if (numChannels == 2) {
        std::memcpy(&sR, frame + sizeof(float), sizeof(float));
      } else {
        sR = sL;
      }
    }
    out.left[i] = std::isfinite(sL) ? sL : 0.0f;
    out.right[i] = std::isfinite(sR) ? sR : 0.0f;
  }

  return true;
}

WavData generateDemoDrySignal(uint32_t sampleRate = 48000) {
  WavData demo;
  demo.sampleRate = sampleRate;
  const size_t dryFrames = static_cast<size_t>(sampleRate) * 2; // 2.0s dry transient bursts
  demo.left.assign(dryFrames, 0.0f);
  demo.right.assign(dryFrames, 0.0f);

  // 4 spaced harmonic transient bursts with stereo pings + exponential decay
  const std::array<double, 4> burstTimesSec = {0.02, 0.45, 0.90, 1.35};
  const std::array<double, 4> burstFreqsHz = {220.0, 329.63, 440.0, 587.33};
  constexpr double kTwoPi = 6.283185307179586476925286766559;

  for (size_t b = 0; b < burstTimesSec.size(); ++b) {
    const size_t start = static_cast<size_t>(burstTimesSec[b] * static_cast<double>(sampleRate));
    const size_t len = std::min<size_t>(static_cast<size_t>(0.22 * sampleRate), dryFrames - start);
    const double f0 = burstFreqsHz[b];
    const float panL = (b % 2 == 0) ? 0.95f : 0.55f;
    const float panR = (b % 2 == 0) ? 0.55f : 0.95f;

    for (size_t k = 0; k < len; ++k) {
      const double t = static_cast<double>(k) / static_cast<double>(sampleRate);
      const float env = static_cast<float>(std::exp(-t * 16.0));
      // Brief transient click + 3 harmonics (slightly above 0 dBFS on burst 2 to exercise limiter)
      const float harm = static_cast<float>(
          0.70 * std::sin(kTwoPi * f0 * t) +
          0.35 * std::sin(kTwoPi * (2.0 * f0) * t) +
          0.20 * std::sin(kTwoPi * (3.0 * f0) * t));
      const float amp = (b == 2) ? 1.25f : 0.85f;
      demo.left[start + k] += harm * env * amp * panL;
      demo.right[start + k] += harm * env * amp * panR;
    }
  }
  return demo;
}

bool writeStereoWav16Exclusive(const std::string& path, uint32_t sampleRate,
                               const std::vector<float>& left, const std::vector<float>& right,
                               std::string& err) {
  std::error_code ec;
  if (std::filesystem::exists(path, ec)) {
    err = "Refusing to overwrite existing output path: " + path;
    return false;
  }

  const uint32_t numFrames = static_cast<uint32_t>(left.size());
  const uint16_t numChannels = 2;
  const uint16_t bitsPerSample = 16;
  const uint32_t dataBytes = numFrames * numChannels * (bitsPerSample / 8);

  std::vector<uint8_t> outBytes;
  outBytes.reserve(44 + dataBytes);

  outBytes.insert(outBytes.end(), {'R', 'I', 'F', 'F'});
  appendLe32(outBytes, 36 + dataBytes);
  outBytes.insert(outBytes.end(), {'W', 'A', 'V', 'E'});

  outBytes.insert(outBytes.end(), {'f', 'm', 't', ' '});
  appendLe32(outBytes, 16);
  appendLe16(outBytes, 1); // PCM
  appendLe16(outBytes, numChannels);
  appendLe32(outBytes, sampleRate);
  appendLe32(outBytes, sampleRate * numChannels * (bitsPerSample / 8));
  appendLe16(outBytes, numChannels * (bitsPerSample / 8));
  appendLe16(outBytes, bitsPerSample);

  outBytes.insert(outBytes.end(), {'d', 'a', 't', 'a'});
  appendLe32(outBytes, dataBytes);

  for (size_t i = 0; i < numFrames; ++i) {
    const auto toInt16 = [](float s) noexcept -> uint16_t {
      const float clamped = std::clamp(std::isfinite(s) ? s : 0.0f, -1.0f, 1.0f);
      return static_cast<uint16_t>(static_cast<int16_t>(std::lround(clamped * 32767.0f)));
    };
    appendLe16(outBytes, toInt16(left[i]));
    appendLe16(outBytes, toInt16(right[i]));
  }

#if !defined(_WIN32)
  const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0644);
  if (fd < 0) {
    err = "Refusing to overwrite or unable to create output path: " + path;
    return false;
  }
  size_t totalWritten = 0;
  while (totalWritten < outBytes.size()) {
    const ssize_t n = ::write(fd, outBytes.data() + totalWritten, outBytes.size() - totalWritten);
    if (n <= 0) {
      ::close(fd);
      err = "Write error while writing WAV: " + path;
      return false;
    }
    totalWritten += static_cast<size_t>(n);
  }
  ::close(fd);
  return true;
#else
  std::ofstream f(path, std::ios::binary);
  if (!f) {
    err = "Unable to open output path for writing: " + path;
    return false;
  }
  f.write(reinterpret_cast<const char*>(outBytes.data()),
          static_cast<std::streamsize>(outBytes.size()));
  return static_cast<bool>(f);
#endif
}

void printUsage(const char* prog) {
  std::cerr << "Usage:\n"
            << "  " << prog << " --demo <output.wav> [options]\n"
            << "  " << prog << " <input.wav> <output.wav> [options]\n"
            << "Options:\n"
            << "  --chorus-mix <0..1>       Stereo chorus wet mix (default 0.20)\n"
            << "  --phaser-mix <0..1>       Stereo phaser wet mix (default 0.15)\n"
            << "  --thresh-db <-60..0>      Compressor threshold dB (default -12.0)\n"
            << "  --ratio <1..20>           Compressor ratio (default 3.0)\n"
            << "  --ceiling-db <-36..0>     Lookahead limiter ceiling dB (default -0.3)\n"
            << "  --reverb-mix <0..1>       8x8 FDN reverb wet mix (default 0.30)\n"
            << "  --reverb-decay <0..0.96>  8x8 FDN reverb feedback decay (default 0.84)\n"
            << "  --reverb-damping <0..0.95> 8x8 FDN HF damping (default 0.35)\n";
}

} // namespace

int main(int argc, char** argv) {
  bool demoMode = false;
  std::vector<std::string> positional;

  float chorusMix = 0.20f;
  float phaserMix = 0.15f;
  float threshDb = -12.0f;
  float ratio = 3.0f;
  float ceilingDb = -0.3f;
  float reverbMix = 0.30f;
  float reverbDecay = 0.84f;
  float reverbDamping = 0.35f;

  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    auto nextFloat = [&](float& dst) -> bool {
      if (i + 1 >= argc) return false;
      dst = std::stof(argv[++i]);
      return true;
    };
    if (arg == "--demo") {
      demoMode = true;
    } else if (arg == "--help" || arg == "-h") {
      printUsage(argv[0]);
      return 0;
    } else if (arg == "--output" && i + 1 < argc) {
      positional.push_back(argv[++i]);
    } else if (arg == "--input" && i + 1 < argc) {
      positional.insert(positional.begin(), argv[++i]);
    } else if (arg == "--chorus-mix") {
      if (!nextFloat(chorusMix)) { printUsage(argv[0]); return 1; }
    } else if (arg == "--phaser-mix") {
      if (!nextFloat(phaserMix)) { printUsage(argv[0]); return 1; }
    } else if (arg == "--thresh-db") {
      if (!nextFloat(threshDb)) { printUsage(argv[0]); return 1; }
    } else if (arg == "--ratio") {
      if (!nextFloat(ratio)) { printUsage(argv[0]); return 1; }
    } else if (arg == "--ceiling-db") {
      if (!nextFloat(ceilingDb)) { printUsage(argv[0]); return 1; }
    } else if (arg == "--reverb-mix") {
      if (!nextFloat(reverbMix)) { printUsage(argv[0]); return 1; }
    } else if (arg == "--reverb-decay") {
      if (!nextFloat(reverbDecay)) { printUsage(argv[0]); return 1; }
    } else if (arg == "--reverb-damping") {
      if (!nextFloat(reverbDamping)) { printUsage(argv[0]); return 1; }
    } else if (!arg.empty() && arg[0] == '-') {
      std::cerr << "Unknown option: " << arg << "\n";
      printUsage(argv[0]);
      return 1;
    } else {
      positional.push_back(arg);
    }
  }

  std::string inPath;
  std::string outPath;
  if (demoMode) {
    if (positional.size() != 1) {
      printUsage(argv[0]);
      return 1;
    }
    outPath = positional[0];
  } else {
    if (positional.size() != 2) {
      printUsage(argv[0]);
      return 1;
    }
    inPath = positional[0];
    outPath = positional[1];
  }

  // Fail fast before doing any DSP work if output path already exists
  std::error_code existsEc;
  if (std::filesystem::exists(outPath, existsEc)) {
    std::cerr << "Error: refusing to overwrite existing output file '" << outPath << "'\n";
    return 1;
  }

  WavData dry;
  if (demoMode) {
    dry = generateDemoDrySignal(48000);
  } else {
    std::string readErr;
    if (!readWavFile(inPath, dry, readErr)) {
      std::cerr << "Error: " << readErr << "\n";
      return 1;
    }
  }

  constexpr size_t kBlockSize = 256;
  dsplab::DspEffectProcessor fx;
  fx.prepare(static_cast<double>(dry.sampleRate), kBlockSize);
  fx.setParam(dsplab::DspEffectProcessor::ChorusMix, chorusMix);
  fx.setParam(dsplab::DspEffectProcessor::PhaserMix, phaserMix);
  fx.setParam(dsplab::DspEffectProcessor::CompThreshDb, threshDb);
  fx.setParam(dsplab::DspEffectProcessor::CompRatio, ratio);
  fx.setParam(dsplab::DspEffectProcessor::LimiterCeilingDb, ceilingDb);
  fx.setParam(dsplab::DspEffectProcessor::ReverbMix, reverbMix);
  fx.setParam(dsplab::DspEffectProcessor::ReverbDecay, reverbDecay);
  fx.setParam(dsplab::DspEffectProcessor::ReverbDamping, reverbDamping);

  const size_t tailFrames =
      std::min<size_t>(fx.tailSamples(), static_cast<size_t>(dry.sampleRate) * 2);
  const size_t totalFrames = dry.left.size() + tailFrames;

  dry.left.resize(totalFrames, 0.0f);
  dry.right.resize(totalFrames, 0.0f);

  std::vector<float> wetL(totalFrames, 0.0f);
  std::vector<float> wetR(totalFrames, 0.0f);

  for (size_t pos = 0; pos < totalFrames; pos += kBlockSize) {
    const size_t n = std::min<size_t>(kBlockSize, totalFrames - pos);
    fx.process(dry.left.data() + pos, dry.right.data() + pos,
               wetL.data() + pos, wetR.data() + pos, n);
  }

  std::string writeErr;
  if (!writeStereoWav16Exclusive(outPath, dry.sampleRate, wetL, wetR, writeErr)) {
    std::cerr << "Error: " << writeErr << "\n";
    return 1;
  }

  std::cout << "Processed " << totalFrames << " stereo frames (" << dry.sampleRate
            << " Hz, latency=" << fx.latencySamples() << " samples) -> " << outPath << "\n";
  return 0;
}
