#include <AudioToolbox/AudioToolbox.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include "dsplab/poly_synth.hpp"
#include "dsplab/spsc_queue.hpp"

namespace {

enum class CmdType : uint8_t { NoteOn, NoteOff, SetCutoff, SetDrive, AllNotesOff };

struct EngineCommand {
  CmdType type = CmdType::AllNotesOff;
  int32_t note = 60;
  float value = 0.0f;
};

struct RtEngineState {
  dsplab::PolySynth synth;
  dsplab::SpscQueue<EngineCommand, 256> cmdQueue;
  double sampleRate = 48000.0;

  // Lock-free callback timing telemetry
  std::atomic<uint64_t> callbackCount{0};
  std::atomic<uint64_t> xrunCount{0};
  std::atomic<uint32_t> lastCallbackUs{0};
  std::atomic<uint32_t> maxCallbackUs{0};
  std::atomic<uint32_t> lastFrames{0};
};

OSStatus coreAudioRenderCallback(void* inRefCon,
                                 AudioUnitRenderActionFlags* /*ioActionFlags*/,
                                 const AudioTimeStamp* /*inTimeStamp*/,
                                 UInt32 /*inBusNumber*/,
                                 UInt32 inNumberFrames,
                                 AudioBufferList* ioData) {
  auto* state = static_cast<RtEngineState*>(inRefCon);
  const auto t0 = std::chrono::steady_clock::now();

  // Drain lock-free command queue from UI/CLI thread
  EngineCommand cmd;
  while (state->cmdQueue.tryPop(cmd)) {
    switch (cmd.type) {
      case CmdType::NoteOn:
        state->synth.noteOn(cmd.note, cmd.value);
        break;
      case CmdType::NoteOff:
        state->synth.noteOff(cmd.note);
        break;
      case CmdType::SetCutoff: {
        auto p = state->synth.params();
        p.cutoffHz = cmd.value;
        state->synth.setParams(p);
        break;
      }
      case CmdType::SetDrive: {
        auto p = state->synth.params();
        p.drive = cmd.value;
        state->synth.setParams(p);
        break;
      }
      case CmdType::AllNotesOff:
        state->synth.reset();
        break;
    }
  }

  // Non-interleaved float32 stereo buffers from CoreAudio
  if (ioData->mNumberBuffers >= 2) {
    auto* outL = static_cast<float*>(ioData->mBuffers[0].mData);
    auto* outR = static_cast<float*>(ioData->mBuffers[1].mData);
    state->synth.process(outL, outR, static_cast<size_t>(inNumberFrames));
  }

  const auto t1 = std::chrono::steady_clock::now();
  const auto elapsedUs = static_cast<uint32_t>(
      std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count());
  const double budgetUs = (static_cast<double>(inNumberFrames) / state->sampleRate) * 1e6;

  state->callbackCount.fetch_add(1, std::memory_order_relaxed);
  state->lastFrames.store(inNumberFrames, std::memory_order_relaxed);
  state->lastCallbackUs.store(elapsedUs, std::memory_order_relaxed);
  if (static_cast<double>(elapsedUs) > budgetUs) {
    state->xrunCount.fetch_add(1, std::memory_order_relaxed);
  }
  uint32_t prevMax = state->maxCallbackUs.load(std::memory_order_relaxed);
  while (elapsedUs > prevMax &&
         !state->maxCallbackUs.compare_exchange_weak(prevMax, elapsedUs, std::memory_order_relaxed)) {}

  return noErr;
}

} // namespace

int main(int argc, char** argv) {
  const bool selfTest = (argc > 1 && std::string(argv[1]) == "--self-test");

  RtEngineState state;
  state.sampleRate = 48000.0;
  state.synth.prepare(state.sampleRate, 2048);

  AudioComponentDescription desc{};
  desc.componentType = kAudioUnitType_Output;
  desc.componentSubType = kAudioUnitSubType_DefaultOutput;
  desc.componentManufacturer = kAudioUnitManufacturer_Apple;

  AudioComponent comp = AudioComponentFindNext(nullptr, &desc);
  if (!comp) {
    std::cerr << "Failed to find macOS DefaultOutput AudioUnit.\n";
    return 1;
  }

  AudioUnit outputUnit = nullptr;
  if (AudioComponentInstanceNew(comp, &outputUnit) != noErr) {
    std::cerr << "Failed to create AudioUnit instance.\n";
    return 1;
  }

  AudioStreamBasicDescription asbd{};
  asbd.mSampleRate = state.sampleRate;
  asbd.mFormatID = kAudioFormatLinearPCM;
  asbd.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked | kAudioFormatFlagIsNonInterleaved;
  asbd.mFramesPerPacket = 1;
  asbd.mChannelsPerFrame = 2;
  asbd.mBitsPerChannel = 32;
  asbd.mBytesPerFrame = sizeof(float);
  asbd.mBytesPerPacket = sizeof(float);

  AudioUnitSetProperty(outputUnit, kAudioUnitProperty_StreamFormat,
                       kAudioUnitScope_Input, 0, &asbd, sizeof(asbd));

  AURenderCallbackStruct cb{};
  cb.inputProc = coreAudioRenderCallback;
  cb.inputProcRefCon = &state;
  AudioUnitSetProperty(outputUnit, kAudioUnitProperty_SetRenderCallback,
                       kAudioUnitScope_Input, 0, &cb, sizeof(cb));

  if (AudioUnitInitialize(outputUnit) != noErr) {
    std::cerr << "AudioUnitInitialize failed.\n";
    AudioComponentInstanceDispose(outputUnit);
    return 1;
  }

  if (AudioOutputUnitStart(outputUnit) != noErr) {
    std::cerr << "AudioOutputUnitStart failed.\n";
    AudioUnitUninitialize(outputUnit);
    AudioComponentInstanceDispose(outputUnit);
    return 1;
  }

  if (selfTest) {
    state.cmdQueue.tryPush({CmdType::NoteOn, 60, 0.5f});
    state.cmdQueue.tryPush({CmdType::NoteOn, 64, 0.5f});
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    state.cmdQueue.tryPush({CmdType::AllNotesOff, 0, 0.0f});
    std::cout << "[RT Self-Test] Callbacks: " << state.callbackCount.load()
              << " | Block: " << state.lastFrames.load()
              << " | Last: " << state.lastCallbackUs.load() << " us"
              << " | Max: " << state.maxCallbackUs.load() << " us"
              << " | XRUNs: " << state.xrunCount.load() << "\n";
  } else {
    std::cout << "=== DspLab Standalone CoreAudio Engine (48 kHz, Lock-Free SPSC) ===\n"
              << "Commands:\n"
              << "  1 = Cmaj7 chord   2 = Amin9 chord   3 = Fmaj7 chord   0 = All Notes Off\n"
              << "  [ / ] = Cutoff -/+   d = Toggle Drive (1.5x / 5.0x)   s = Stats   q = Quit\n";

    float cutoff = 1800.0f;
    float drive = 1.5f;
    std::string line;
    while (std::cout << "> " && std::getline(std::cin, line)) {
      if (line == "q") break;
      if (line == "1") {
        state.cmdQueue.tryPush({CmdType::AllNotesOff, 0, 0.0f});
        for (int n : {48, 55, 59, 64}) state.cmdQueue.tryPush({CmdType::NoteOn, n, 0.75f});
      } else if (line == "2") {
        state.cmdQueue.tryPush({CmdType::AllNotesOff, 0, 0.0f});
        for (int n : {45, 52, 55, 59, 64}) state.cmdQueue.tryPush({CmdType::NoteOn, n, 0.75f});
      } else if (line == "3") {
        state.cmdQueue.tryPush({CmdType::AllNotesOff, 0, 0.0f});
        for (int n : {41, 48, 52, 57}) state.cmdQueue.tryPush({CmdType::NoteOn, n, 0.75f});
      } else if (line == "0") {
        state.cmdQueue.tryPush({CmdType::AllNotesOff, 0, 0.0f});
      } else if (line == "[") {
        cutoff = std::max(120.0f, cutoff * 0.7f);
        state.cmdQueue.tryPush({CmdType::SetCutoff, 0, cutoff});
        std::cout << "Cutoff -> " << cutoff << " Hz\n";
      } else if (line == "]") {
        cutoff = std::min(16000.0f, cutoff * 1.4f);
        state.cmdQueue.tryPush({CmdType::SetCutoff, 0, cutoff});
        std::cout << "Cutoff -> " << cutoff << " Hz\n";
      } else if (line == "d") {
        drive = (drive < 3.0f) ? 5.0f : 1.5f;
        state.cmdQueue.tryPush({CmdType::SetDrive, 0, drive});
        std::cout << "2x Oversampled Drive -> " << drive << "x\n";
      } else if (line == "s") {
        const uint32_t frames = state.lastFrames.load();
        const double budgetUs = (static_cast<double>(frames) / state.sampleRate) * 1e6;
        std::cout << "Callbacks: " << state.callbackCount.load()
                  << " | Block: " << frames << " (" << (budgetUs / 1000.0) << " ms budget)"
                  << " | Last: " << state.lastCallbackUs.load() << " us"
                  << " | Max: " << state.maxCallbackUs.load() << " us"
                  << " | XRUNs: " << state.xrunCount.load() << "\n";
      }
    }
  }

  AudioOutputUnitStop(outputUnit);
  AudioUnitUninitialize(outputUnit);
  AudioComponentInstanceDispose(outputUnit);
  return 0;
}
