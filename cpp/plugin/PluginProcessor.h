#pragma once

#include <array>
#include <atomic>
#include <cstdint>

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_audio_utils/juce_audio_utils.h>

#include "dsplab/poly_synth.hpp"

class DspLabSynthProcessor final : public juce::AudioProcessor {
public:
  static constexpr size_t kScopeSize = 256;

  DspLabSynthProcessor();
  ~DspLabSynthProcessor() override = default;

  void prepareToPlay(double sampleRate, int samplesPerBlock) override;
  void releaseResources() override;
  bool isBusesLayoutSupported(const BusesLayout& layouts) const override;
  void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

  juce::AudioProcessorEditor* createEditor() override;
  bool hasEditor() const override { return true; }

  const juce::String getName() const override { return JucePlugin_Name; }
  bool acceptsMidi() const override { return true; }
  bool producesMidi() const override { return false; }
  bool isMidiEffect() const override { return false; }
  double getTailLengthSeconds() const override { return 2.0; }

  int getNumPrograms() override { return 1; }
  int getCurrentProgram() override { return 0; }
  void setCurrentProgram(int) override {}
  const juce::String getProgramName(int) override { return {}; }
  void changeProgramName(int, const juce::String&) override {}

  void getStateInformation(juce::MemoryBlock& destData) override;
  void setStateInformation(const void* data, int sizeInBytes) override;

  // Lock-free UI telemetry readers (safe to call from the message/UI thread)
  float consumePeakL() noexcept { return peakL_.exchange(0.0f, std::memory_order_relaxed); }
  float consumePeakR() noexcept { return peakR_.exchange(0.0f, std::memory_order_relaxed); }
  void copyScopeSamples(std::array<float, kScopeSize>& dest) const noexcept;

  juce::AudioProcessorValueTreeState apvts;
  juce::MidiKeyboardState keyboardState;

private:
  static juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout();
  void syncParamsFromApvts() noexcept;

  dsplab::PolySynth synth_;

  std::atomic<float> peakL_{0.0f};
  std::atomic<float> peakR_{0.0f};
  std::array<std::atomic<float>, kScopeSize> scopeRing_{};
  std::atomic<uint32_t> scopeWriteIdx_{0};

  JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(DspLabSynthProcessor)
};
