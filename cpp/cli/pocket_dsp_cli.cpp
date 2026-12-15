#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#if !defined(_WIN32)
  #include <fcntl.h>
  #include <unistd.h>
#endif

#include "dsplab/c_api.h"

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

std::string jsonEscape(const std::string& s) {
  std::ostringstream oss;
  for (unsigned char c : s) {
    switch (c) {
      case '"':  oss << "\\\""; break;
      case '\\': oss << "\\\\"; break;
      case '\b': oss << "\\b"; break;
      case '\f': oss << "\\f"; break;
      case '\n': oss << "\\n"; break;
      case '\r': oss << "\\r"; break;
      case '\t': oss << "\\t"; break;
      default:
        if (c < 0x20) {
          oss << "\\u" << std::hex << std::setw(4) << std::setfill('0') << static_cast<int>(c) << std::dec;
        } else {
          oss << static_cast<char>(c);
        }
        break;
    }
  }
  return oss.str();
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
      const float clean = std::isfinite(s) ? s : 0.0f;
      const long q = std::lround(clean * 32768.0f);
      const long clamped = std::clamp<long>(q, -32768L, 32767L);
      return static_cast<uint16_t>(static_cast<int16_t>(clamped));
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

double dftToneAmplitude(const float* samples, size_t n, double sr, double freqHz) {
  constexpr double kTwoPi = 6.28318530717958647692528676655900576;
  const double omega = kTwoPi * freqHz / sr;
  double re = 0.0;
  double im = 0.0;
  for (size_t i = 0; i < n; ++i) {
    const double ang = omega * static_cast<double>(i);
    re += static_cast<double>(samples[i]) * std::cos(ang);
    im -= static_cast<double>(samples[i]) * std::sin(ang);
  }
  return 2.0 * std::hypot(re, im) / static_cast<double>(n);
}

double estimateDominantFreqHz(const float* samples, size_t n, double sr) {
  constexpr double kTwoPi = 6.28318530717958647692528676655900576;
  std::vector<float> win(n);
  for (size_t i = 0; i < n; ++i) {
    const double w = 0.5 * (1.0 - std::cos(kTwoPi * static_cast<double>(i) / static_cast<double>(n - 1)));
    win[i] = static_cast<float>(static_cast<double>(samples[i]) * w);
  }
  double bestHz = 440.0;
  double bestAmp = -1.0;
  for (int f = 360; f <= 520; f += 2) {
    const double amp = dftToneAmplitude(win.data(), n, sr, static_cast<double>(f));
    if (amp > bestAmp) {
      bestAmp = amp;
      bestHz = static_cast<double>(f);
    }
  }
  double fineHz = bestHz;
  double fineAmp = bestAmp;
  for (int step = -12; step <= 12; ++step) {
    const double cand = bestHz + 0.25 * static_cast<double>(step);
    const double amp = dftToneAmplitude(win.data(), n, sr, cand);
    if (amp > fineAmp) {
      fineAmp = amp;
      fineHz = cand;
    }
  }
  return fineHz;
}

int runSelfTestJson() {
  constexpr double kTwoPi = 6.28318530717958647692528676655900576;

  // 1. KaiserSincResampler 44.1k -> 48k -> 44.1k SNR check
  constexpr double kSr44 = 44100.0;
  constexpr double kSr48 = 48000.0;
  constexpr size_t kN44 = 22050;
  std::vector<float> srcL(kN44), srcR(kN44);
  for (size_t i = 0; i < kN44; ++i) {
    srcL[i] = static_cast<float>(0.85 * std::sin(kTwoPi * 1000.0 * static_cast<double>(i) / kSr44));
    srcR[i] = static_cast<float>(0.85 * std::cos(kTwoPi * 1000.0 * static_cast<double>(i) / kSr44));
  }

  const size_t n48 = dsplab_sinc_output_frames(kN44, kSr44, kSr48);
  std::vector<float> midL(n48), midR(n48);
  size_t written48 = 0;
  const int32_t rcUp = dsplab_sinc_resample_stereo(srcL.data(), srcR.data(), kN44, kSr44, kSr48,
                                                   midL.data(), midR.data(), n48, &written48);

  const size_t nRt = dsplab_sinc_output_frames(written48, kSr48, kSr44);
  std::vector<float> rtL(nRt), rtR(nRt);
  size_t writtenRt = 0;
  const int32_t rcDn = dsplab_sinc_resample_stereo(midL.data(), midR.data(), written48, kSr48, kSr44,
                                                   rtL.data(), rtR.data(), nRt, &writtenRt);

  double sigPow = 0.0;
  double errPow = 0.0;
  if (rcUp == 0 && rcDn == 0 && writtenRt == kN44) {
    for (size_t i = 128; i + 128 < kN44; ++i) {
      const double dl = static_cast<double>(rtL[i]) - static_cast<double>(srcL[i]);
      const double dr = static_cast<double>(rtR[i]) - static_cast<double>(srcR[i]);
      sigPow += static_cast<double>(srcL[i]) * srcL[i] + static_cast<double>(srcR[i]) * srcR[i];
      errPow += dl * dl + dr * dr;
    }
  }
  const double sincSnrDb = 10.0 * std::log10(sigPow / std::max(1.0e-20, errPow));

  // 2. TransientPhaseVocoder 1.25x & 0.80x 440 Hz pitch preservation
  constexpr size_t kPvocIn = 48000;
  std::vector<float> toneL(kPvocIn), toneR(kPvocIn);
  for (size_t i = 0; i < kPvocIn; ++i) {
    toneL[i] = static_cast<float>(0.75 * std::sin(kTwoPi * 440.0 * static_cast<double>(i) / kSr48));
    toneR[i] = static_cast<float>(0.75 * std::cos(kTwoPi * 440.0 * static_cast<double>(i) / kSr48));
  }
  const size_t nSlow = dsplab_pvoc_output_frames(kPvocIn, 1.25);
  std::vector<float> slowL(nSlow), slowR(nSlow);
  size_t wSlow = 0;
  const int32_t rcSlow = dsplab_pvoc_time_stretch_stereo(toneL.data(), toneR.data(), kPvocIn, kSr48, 1.25,
                                                         slowL.data(), slowR.data(), nSlow, &wSlow);
  const double slowFreqHz = (rcSlow == 0 && wSlow > 16384)
      ? estimateDominantFreqHz(slowL.data() + 4096, 16384, kSr48)
      : 0.0;

  const size_t nFast = dsplab_pvoc_output_frames(kPvocIn, 0.80);
  std::vector<float> fastL(nFast), fastR(nFast);
  size_t wFast = 0;
  const int32_t rcFast = dsplab_pvoc_time_stretch_stereo(toneL.data(), toneR.data(), kPvocIn, kSr48, 0.80,
                                                         fastL.data(), fastR.data(), nFast, &wFast);
  const double fastFreqHz = (rcFast == 0 && wFast > 16384)
      ? estimateDominantFreqHz(fastL.data() + 4096, 16384, kSr48)
      : 0.0;

  // 3. ITU-R BS.1770-4 loudness & 4x True-Peak
  constexpr size_t kLufsFrames = 168000; // 3.5 s @ 48 kHz
  const double calAmp = std::pow(10.0, -0.691 / 20.0);
  std::vector<float> calSine(kLufsFrames);
  std::vector<float> fullSine(kLufsFrames);
  for (size_t i = 0; i < kLufsFrames; ++i) {
    const double s = std::sin(kTwoPi * 1000.0 * static_cast<double>(i) / kSr48);
    fullSine[i] = static_cast<float>(s);
    calSine[i] = static_cast<float>(calAmp * s);
  }
  dsplab_aural_metrics_t mFull{};
  dsplab_aural_metrics_t mCal{};
  const int32_t rcMFull = dsplab_aural_measure_stereo(fullSine.data(), fullSine.data(), kLufsFrames,
                                                      0, kLufsFrames, kSr48, &mFull);
  const int32_t rcMCal = dsplab_aural_measure_stereo(calSine.data(), calSine.data(), kLufsFrames,
                                                     0, kLufsFrames, kSr48, &mCal);

  constexpr size_t kTpFrames = 12000;
  constexpr double kPi = 3.14159265358979323846264338327950288;
  std::vector<float> tpCos(kTpFrames);
  for (size_t i = 0; i < kTpFrames; ++i) {
    double env = 1.0;
    if (i < 64) env = static_cast<double>(i) / 64.0;
    else if (kTpFrames - 1 - i < 64) env = static_cast<double>(kTpFrames - 1 - i) / 64.0;
    tpCos[i] = static_cast<float>(env * std::sqrt(2.0) * std::cos(0.5 * kPi * static_cast<double>(i) + 0.25 * kPi));
  }
  dsplab_aural_metrics_t mTp{};
  const int32_t rcMTp = dsplab_aural_measure_stereo(tpCos.data(), tpCos.data(), kTpFrames,
                                                    0, kTpFrames, kSr48, &mTp);

  // 4. Mid-Side zero-phase Stem EQ isolation
  constexpr size_t kStemFrames = 24000;
  std::vector<float> compL(kStemFrames), compR(kStemFrames), stemMidL(kStemFrames), stemMidR(kStemFrames);
  for (size_t i = 0; i < kStemFrames; ++i) {
    const float m = static_cast<float>(0.45 * std::sin(kTwoPi * 440.0 * static_cast<double>(i) / kSr48));
    const float s = static_cast<float>(0.45 * std::sin(kTwoPi * 1760.0 * static_cast<double>(i) / kSr48));
    compL[i] = m + s;
    compR[i] = m - s;
  }
  const int32_t rcStem = dsplab_stem_eq_mid_side(compL.data(), compR.data(), kStemFrames, kSr48,
                                                 0.0f, 900.0f, 1.0f, 0.0f,
                                                 stemMidL.data(), stemMidR.data());
  const double amp440 = dftToneAmplitude(stemMidL.data() + 2400, 19200, kSr48, 440.0);
  const double amp1760 = dftToneAmplitude(stemMidL.data() + 2400, 19200, kSr48, 1760.0);
  const double stemIsoDb = 20.0 * std::log10(std::max(1.0e-12, amp440) / std::max(1.0e-12, amp1760));

  const bool pass =
      (rcUp == 0 && rcDn == 0 && sincSnrDb > 65.0) &&
      (rcSlow == 0 && std::abs(slowFreqHz - 440.0) <= 6.0) &&
      (rcFast == 0 && std::abs(fastFreqHz - 440.0) <= 6.0) &&
      (rcMFull == 0 && std::abs(mFull.integrated_lufs - 0.0) <= 0.15) &&
      (rcMCal == 0 && std::abs(mCal.integrated_lufs - (-0.691)) <= 0.15) &&
      (rcMTp == 0 && mTp.true_peak_dbtp > 2.5) &&
      (rcStem == 0 && stemIsoDb > 40.0);

  std::cout << std::fixed << std::setprecision(4)
            << "{\n"
            << "  \"schema\": \"dsplab.self-test/v1\",\n"
            << "  \"backend\": \"cpp\",\n"
            << "  \"status\": \"" << (pass ? "ok" : "failed") << "\",\n"
            << "  \"evidence_kind\": \"measurement\",\n"
            << "  \"human_listening\": \"not_performed\",\n"
            << "  \"profiles\": [\n"
            << "    \"dsplab_sinc/v1\",\n"
            << "    \"dsplab_pvoc_transient/v1\",\n"
            << "    \"dsplab_aural_measure/v1\",\n"
            << "    \"dsplab_stem_eq/v1\"\n"
            << "  ],\n"
            << "  \"metrics\": {\n"
            << "    \"sinc_roundtrip_snr_db\": " << sincSnrDb << ",\n"
            << "    \"pvoc_125x_freq_hz\": " << slowFreqHz << ",\n"
            << "    \"pvoc_080x_freq_hz\": " << fastFreqHz << ",\n"
            << "    \"bs1770_0dbfs_1khz_stereo_lufs\": " << mFull.integrated_lufs << ",\n"
            << "    \"bs1770_cal_1khz_stereo_lufs\": " << mCal.integrated_lufs << ",\n"
            << "    \"true_peak_fs4_45deg_dbtp\": " << mTp.true_peak_dbtp << ",\n"
            << "    \"spectral_centroid_1khz_hz\": " << mFull.spectral_centroid_hz << ",\n"
            << "    \"stem_eq_mid_isolation_db\": " << stemIsoDb << "\n"
            << "  }\n"
            << "}\n";

  return pass ? 0 : 1;
}

int runResample(const std::string& inPath, const std::string& outPath, const std::string& targetSrStr) {
  std::error_code ec;
  if (std::filesystem::exists(outPath, ec)) {
    std::cerr << "Error: refusing to overwrite existing output file '" << outPath << "'\n";
    return 1;
  }

  int targetSrInt = 0;
  try {
    targetSrInt = std::stoi(targetSrStr);
  } catch (...) {
    std::cerr << "Error: invalid target sample rate '" << targetSrStr << "'\n";
    return 1;
  }
  if (targetSrInt <= 0) {
    std::cerr << "Error: target sample rate must be positive\n";
    return 1;
  }

  WavData wav;
  std::string err;
  if (!readWavFile(inPath, wav, err)) {
    std::cerr << "Error: " << err << "\n";
    return 1;
  }
  if (wav.left.empty()) {
    std::cerr << "Error: input WAV has 0 frames\n";
    return 1;
  }

  const double srcSr = static_cast<double>(wav.sampleRate);
  const double dstSr = static_cast<double>(targetSrInt);
  const size_t inFrames = wav.left.size();
  const size_t expectedOut = dsplab_sinc_output_frames(inFrames, srcSr, dstSr);
  std::vector<float> outL(std::max<size_t>(1, expectedOut), 0.0f);
  std::vector<float> outR(std::max<size_t>(1, expectedOut), 0.0f);
  size_t written = 0;

  const int32_t rc = dsplab_sinc_resample_stereo(wav.left.data(), wav.right.data(), inFrames,
                                                 srcSr, dstSr,
                                                 outL.data(), outR.data(), outL.size(), &written);
  if (rc != 0) {
    std::cerr << "Error: dsplab_sinc_resample_stereo failed with code " << rc << "\n";
    return 1;
  }
  outL.resize(written);
  outR.resize(written);

  if (!writeStereoWav16Exclusive(outPath, static_cast<uint32_t>(targetSrInt), outL, outR, err)) {
    std::cerr << "Error: " << err << "\n";
    return 1;
  }

  std::cout << "{\n"
            << "  \"schema\": \"dsplab.dsp-resample/v1\",\n"
            << "  \"profile\": \"dsplab_sinc/v1\",\n"
            << "  \"backend\": \"cpp\",\n"
            << "  \"input_path\": \"" << jsonEscape(inPath) << "\",\n"
            << "  \"output_path\": \"" << jsonEscape(outPath) << "\",\n"
            << "  \"src_sr\": " << wav.sampleRate << ",\n"
            << "  \"target_sr\": " << targetSrInt << ",\n"
            << "  \"input_frames\": " << inFrames << ",\n"
            << "  \"output_frames\": " << written << ",\n"
            << "  \"human_listening\": \"not_performed\"\n"
            << "}\n";
  return 0;
}

int runMeasure(const std::string& inPath) {
  WavData wav;
  std::string err;
  if (!readWavFile(inPath, wav, err)) {
    std::cerr << "Error: " << err << "\n";
    return 1;
  }
  if (wav.left.empty()) {
    std::cerr << "Error: input WAV has 0 frames\n";
    return 1;
  }

  dsplab_aural_metrics_t m{};
  const int32_t rc = dsplab_aural_measure_stereo(wav.left.data(), wav.right.data(), wav.left.size(),
                                                 0, wav.left.size(), static_cast<double>(wav.sampleRate), &m);
  if (rc != 0) {
    std::cerr << "Error: dsplab_aural_measure_stereo failed with code " << rc << "\n";
    return 1;
  }

  std::cout << std::fixed << std::setprecision(4)
            << "{\n"
            << "  \"schema\": \"dsplab.aural-measurement/v1\",\n"
            << "  \"profile\": \"dsplab_aural_measure/v1\",\n"
            << "  \"backend\": \"cpp\",\n"
            << "  \"evidence_kind\": \"measurement\",\n"
            << "  \"coverage\": {\n"
            << "    \"start_frame\": " << m.analyzed_start_frame << ",\n"
            << "    \"end_frame\": " << m.analyzed_end_frame << ",\n"
            << "    \"sample_rate_hz\": " << wav.sampleRate << "\n"
            << "  },\n"
            << "  \"integrated_lufs\": " << m.integrated_lufs << ",\n"
            << "  \"max_momentary_lufs\": " << m.max_momentary_lufs << ",\n"
            << "  \"max_short_term_lufs\": " << m.max_short_term_lufs << ",\n"
            << "  \"true_peak_dbtp\": " << m.true_peak_dbtp << ",\n"
            << "  \"true_peak_frame\": " << m.true_peak_frame << ",\n"
            << "  \"spectral_centroid_hz\": " << m.spectral_centroid_hz << ",\n"
            << "  \"mean_spectral_flux\": " << m.mean_spectral_flux << "\n"
            << "}\n";
  return 0;
}

void printUsage(const char* prog) {
  std::cerr << "Usage:\n"
            << "  " << prog << " --self-test-json\n"
            << "  " << prog << " --resample <in.wav> <out.wav> <target_sr>\n"
            << "  " << prog << " --measure <in.wav>\n";
}

} // namespace

int main(int argc, char** argv) {
  if (argc == 2 && (std::string(argv[1]) == "--help" || std::string(argv[1]) == "-h")) {
    printUsage(argv[0]);
    return 0;
  }
  if (argc == 2 && std::string(argv[1]) == "--self-test-json") {
    return runSelfTestJson();
  }
  if (argc == 5 && std::string(argv[1]) == "--resample") {
    return runResample(argv[2], argv[3], argv[4]);
  }
  if (argc == 3 && std::string(argv[1]) == "--measure") {
    return runMeasure(argv[2]);
  }

  printUsage(argv[0]);
  return 1;
}
