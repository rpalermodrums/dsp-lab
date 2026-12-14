#include "PluginProcessor.h"
#include "PluginEditor.h"

#include <cmath>

DspLabSynthProcessor::DspLabSynthProcessor()
    : AudioProcessor(BusesProperties().withOutput("Output", juce::AudioChannelSet::stereo(), true)),
      apvts(*this, nullptr, "PARAMS", createParameterLayout()) {
  for (auto& s : scopeRing_) s.store(0.0f, std::memory_order_relaxed);
}

juce::AudioProcessorValueTreeState::ParameterLayout DspLabSynthProcessor::createParameterLayout() {
  std::vector<std::unique_ptr<juce::RangedAudioParameter>> params;

  params.push_back(std::make_unique<juce::AudioParameterChoice>(
      juce::ParameterID{"waveform", 1}, "Waveform", juce::StringArray{"Sine", "Saw", "Square"}, 1));
  params.push_back(std::make_unique<juce::AudioParameterFloat>(
      juce::ParameterID{"cutoff", 1}, "Cutoff",
      juce::NormalisableRange<float>(20.0f, 18000.0f, 1.0f, 0.25f), 1800.0f,
      juce::AudioParameterFloatAttributes().withLabel("Hz")));
  params.push_back(std::make_unique<juce::AudioParameterFloat>(
      juce::ParameterID{"resonance", 1}, "Resonance",
      juce::NormalisableRange<float>(0.5f, 10.0f, 0.01f, 0.5f), 1.5f,
      juce::AudioParameterFloatAttributes().withLabel("Q")));
  params.push_back(std::make_unique<juce::AudioParameterFloat>(
      juce::ParameterID{"filterEnvAmt", 1}, "Env Amt",
      juce::NormalisableRange<float>(-1.0f, 1.0f, 0.01f), 0.45f));
  params.push_back(std::make_unique<juce::AudioParameterFloat>(
      juce::ParameterID{"lfoRate", 1}, "LFO Rate",
      juce::NormalisableRange<float>(0.05f, 15.0f, 0.01f, 0.4f), 1.8f,
      juce::AudioParameterFloatAttributes().withLabel("Hz")));
  params.push_back(std::make_unique<juce::AudioParameterFloat>(
      juce::ParameterID{"lfoDepth", 1}, "LFO Depth",
      juce::NormalisableRange<float>(0.0f, 1.0f, 0.01f), 0.15f));
  params.push_back(std::make_unique<juce::AudioParameterFloat>(
      juce::ParameterID{"drive", 1}, "Drive",
      juce::NormalisableRange<float>(1.0f, 8.0f, 0.05f, 0.6f), 1.5f));
  params.push_back(std::make_unique<juce::AudioParameterFloat>(
      juce::ParameterID{"attack", 1}, "Attack",
      juce::NormalisableRange<float>(0.002f, 2.0f, 0.001f, 0.4f), 0.01f,
      juce::AudioParameterFloatAttributes().withLabel("s")));
  params.push_back(std::make_unique<juce::AudioParameterFloat>(
      juce::ParameterID{"decay", 1}, "Decay",
      juce::NormalisableRange<float>(0.005f, 3.0f, 0.001f, 0.4f), 0.18f,
      juce::AudioParameterFloatAttributes().withLabel("s")));
  params.push_back(std::make_unique<juce::AudioParameterFloat>(
      juce::ParameterID{"sustain", 1}, "Sustain",
      juce::NormalisableRange<float>(0.0f, 1.0f, 0.01f), 0.65f));
  params.push_back(std::make_unique<juce::AudioParameterFloat>(
      juce::ParameterID{"release", 1}, "Release",
      juce::NormalisableRange<float>(0.005f, 4.0f, 0.001f, 0.4f), 0.30f,
      juce::AudioParameterFloatAttributes().withLabel("s")));
  params.push_back(std::make_unique<juce::AudioParameterFloat>(
      juce::ParameterID{"delayTime", 1}, "Time",
      juce::NormalisableRange<float>(0.02f, 1.2f, 0.001f), 0.28f,
      juce::AudioParameterFloatAttributes().withLabel("s")));
  params.push_back(std::make_unique<juce::AudioParameterFloat>(
      juce::ParameterID{"delayFeedback", 1}, "Feedback",
      juce::NormalisableRange<float>(0.0f, 0.90f, 0.01f), 0.35f));
  params.push_back(std::make_unique<juce::AudioParameterFloat>(
      juce::ParameterID{"delayMix", 1}, "Mix",
      juce::NormalisableRange<float>(0.0f, 1.0f, 0.01f), 0.25f));
  params.push_back(std::make_unique<juce::AudioParameterFloat>(
      juce::ParameterID{"gain", 1}, "Gain",
      juce::NormalisableRange<float>(0.0f, 1.0f, 0.01f), 0.35f));

  return {params.begin(), params.end()};
}

void DspLabSynthProcessor::prepareToPlay(double sampleRate, int samplesPerBlock) {
  synth_.prepare(sampleRate, static_cast<size_t>(samplesPerBlock));
  syncParamsFromApvts();
  synth_.reset();
}

void DspLabSynthProcessor::releaseResources() {
  synth_.reset();
}

bool DspLabSynthProcessor::isBusesLayoutSupported(const BusesLayout& layouts) const {
  return layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
}

void DspLabSynthProcessor::syncParamsFromApvts() noexcept {
  dsplab::SynthParams p;
  p.waveform = static_cast<dsplab::Waveform>(
      static_cast<int>(apvts.getRawParameterValue("waveform")->load()));
  p.cutoffHz = apvts.getRawParameterValue("cutoff")->load();
  p.resonanceQ = apvts.getRawParameterValue("resonance")->load();
  p.filterEnvAmount = apvts.getRawParameterValue("filterEnvAmt")->load();
  p.lfoRateHz = apvts.getRawParameterValue("lfoRate")->load();
  p.lfoDepth = apvts.getRawParameterValue("lfoDepth")->load();
  p.drive = apvts.getRawParameterValue("drive")->load();
  p.attackSec = apvts.getRawParameterValue("attack")->load();
  p.decaySec = apvts.getRawParameterValue("decay")->load();
  p.sustainLevel = apvts.getRawParameterValue("sustain")->load();
  p.releaseSec = apvts.getRawParameterValue("release")->load();
  p.delayTimeSec = apvts.getRawParameterValue("delayTime")->load();
  p.delayFeedback = apvts.getRawParameterValue("delayFeedback")->load();
  p.delayMix = apvts.getRawParameterValue("delayMix")->load();
  p.masterGain = apvts.getRawParameterValue("gain")->load();
  synth_.setParams(p);
}

void DspLabSynthProcessor::processBlock(juce::AudioBuffer<float>& buffer,
                                        juce::MidiBuffer& midiMessages) {
  juce::ScopedNoDenormals noDenormals;
  syncParamsFromApvts();

  const int totalSamples = buffer.getNumSamples();
  keyboardState.processNextMidiBuffer(midiMessages, 0, totalSamples, true);

  float* outL = buffer.getWritePointer(0);
  float* outR = buffer.getNumChannels() > 1 ? buffer.getWritePointer(1) : outL;

  // Sample-accurate MIDI splitting within the audio block
  int currentSample = 0;
  for (const auto metadata : midiMessages) {
    const int eventSample = juce::jlimit(currentSample, totalSamples, metadata.samplePosition);
    if (eventSample > currentSample) {
      synth_.process(outL + currentSample, outR + currentSample,
                     static_cast<size_t>(eventSample - currentSample));
      currentSample = eventSample;
    }

    const auto msg = metadata.getMessage();
    if (msg.isNoteOn()) {
      synth_.noteOn(msg.getNoteNumber(), msg.getFloatVelocity());
    } else if (msg.isNoteOff()) {
      synth_.noteOff(msg.getNoteNumber());
    } else if (msg.isAllNotesOff() || msg.isAllSoundOff()) {
      synth_.reset();
    }
  }

  if (currentSample < totalSamples) {
    synth_.process(outL + currentSample, outR + currentSample,
                   static_cast<size_t>(totalSamples - currentSample));
  }

  // Lock-free telemetry update for UI meters & oscilloscope
  float blockPeakL = 0.0f;
  float blockPeakR = 0.0f;
  uint32_t wIdx = scopeWriteIdx_.load(std::memory_order_relaxed);
  for (int i = 0; i < totalSamples; ++i) {
    const float l = outL[i];
    const float r = outR[i];
    blockPeakL = std::max(blockPeakL, std::fabs(l));
    blockPeakR = std::max(blockPeakR, std::fabs(r));
    if ((i & 1) == 0) { // downsample 2x for wider visual scope window
      scopeRing_[wIdx & (kScopeSize - 1)].store(0.5f * (l + r), std::memory_order_relaxed);
      ++wIdx;
    }
  }
  scopeWriteIdx_.store(wIdx, std::memory_order_release);

  float prevL = peakL_.load(std::memory_order_relaxed);
  while (blockPeakL > prevL && !peakL_.compare_exchange_weak(prevL, blockPeakL, std::memory_order_relaxed)) {}
  float prevR = peakR_.load(std::memory_order_relaxed);
  while (blockPeakR > prevR && !peakR_.compare_exchange_weak(prevR, blockPeakR, std::memory_order_relaxed)) {}
}

void DspLabSynthProcessor::copyScopeSamples(std::array<float, kScopeSize>& dest) const noexcept {
  const uint32_t head = scopeWriteIdx_.load(std::memory_order_acquire);
  for (size_t i = 0; i < kScopeSize; ++i) {
    dest[i] = scopeRing_[(head + i) & (kScopeSize - 1)].load(std::memory_order_relaxed);
  }
}

juce::AudioProcessorEditor* DspLabSynthProcessor::createEditor() {
  return new DspLabSynthEditor(*this);
}

void DspLabSynthProcessor::getStateInformation(juce::MemoryBlock& destData) {
  auto state = apvts.copyState();
  std::unique_ptr<juce::XmlElement> xml(state.createXml());
  copyXmlToBinary(*xml, destData);
}

void DspLabSynthProcessor::setStateInformation(const void* data, int sizeInBytes) {
  std::unique_ptr<juce::XmlElement> xmlState(getXmlFromBinary(data, sizeInBytes));
  if (xmlState && xmlState->hasTagName(apvts.state.getType())) {
    apvts.replaceState(juce::ValueTree::fromXml(*xmlState));
  }
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() {
  return new DspLabSynthProcessor();
}
