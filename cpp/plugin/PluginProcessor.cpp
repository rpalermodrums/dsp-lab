#include "PluginProcessor.h"

DspLabSynthProcessor::DspLabSynthProcessor()
    : AudioProcessor(BusesProperties().withOutput("Output", juce::AudioChannelSet::stereo(), true)),
      apvts(*this, nullptr, "PARAMS", createParameterLayout()) {}

juce::AudioProcessorValueTreeState::ParameterLayout DspLabSynthProcessor::createParameterLayout() {
  std::vector<std::unique_ptr<juce::RangedAudioParameter>> params;

  params.push_back(std::make_unique<juce::AudioParameterChoice>(
      juce::ParameterID{"waveform", 1}, "Waveform", juce::StringArray{"Sine", "Saw", "Square"}, 1));
  params.push_back(std::make_unique<juce::AudioParameterFloat>(
      juce::ParameterID{"cutoff", 1}, "Cutoff Hz",
      juce::NormalisableRange<float>(20.0f, 18000.0f, 1.0f, 0.25f), 1800.0f));
  params.push_back(std::make_unique<juce::AudioParameterFloat>(
      juce::ParameterID{"resonance", 1}, "Resonance Q",
      juce::NormalisableRange<float>(0.5f, 10.0f, 0.01f, 0.5f), 1.5f));
  params.push_back(std::make_unique<juce::AudioParameterFloat>(
      juce::ParameterID{"attack", 1}, "Attack s",
      juce::NormalisableRange<float>(0.002f, 2.0f, 0.001f, 0.4f), 0.01f));
  params.push_back(std::make_unique<juce::AudioParameterFloat>(
      juce::ParameterID{"decay", 1}, "Decay s",
      juce::NormalisableRange<float>(0.005f, 3.0f, 0.001f, 0.4f), 0.18f));
  params.push_back(std::make_unique<juce::AudioParameterFloat>(
      juce::ParameterID{"sustain", 1}, "Sustain",
      juce::NormalisableRange<float>(0.0f, 1.0f, 0.01f), 0.65f));
  params.push_back(std::make_unique<juce::AudioParameterFloat>(
      juce::ParameterID{"release", 1}, "Release s",
      juce::NormalisableRange<float>(0.005f, 4.0f, 0.001f, 0.4f), 0.30f));
  params.push_back(std::make_unique<juce::AudioParameterFloat>(
      juce::ParameterID{"delayTime", 1}, "Delay Time s",
      juce::NormalisableRange<float>(0.02f, 1.2f, 0.001f), 0.28f));
  params.push_back(std::make_unique<juce::AudioParameterFloat>(
      juce::ParameterID{"delayFeedback", 1}, "Delay Feedback",
      juce::NormalisableRange<float>(0.0f, 0.90f, 0.01f), 0.35f));
  params.push_back(std::make_unique<juce::AudioParameterFloat>(
      juce::ParameterID{"delayMix", 1}, "Delay Mix",
      juce::NormalisableRange<float>(0.0f, 1.0f, 0.01f), 0.25f));
  params.push_back(std::make_unique<juce::AudioParameterFloat>(
      juce::ParameterID{"gain", 1}, "Master Gain",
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
}

juce::AudioProcessorEditor* DspLabSynthProcessor::createEditor() {
  return new juce::GenericAudioProcessorEditor(*this);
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
