#pragma once

#include <array>
#include <memory>

#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include "PluginProcessor.h"

class DspLabLookAndFeel final : public juce::LookAndFeel_V4 {
public:
  DspLabLookAndFeel();

  void drawRotarySlider(juce::Graphics& g, int x, int y, int width, int height,
                        float sliderPosProportional, float rotaryStartAngle,
                        float rotaryEndAngle, juce::Slider& slider) override;
};

class DspLabSynthEditor final : public juce::AudioProcessorEditor, private juce::Timer {
public:
  explicit DspLabSynthEditor(DspLabSynthProcessor& proc);
  ~DspLabSynthEditor() override;

  void paint(juce::Graphics& g) override;
  void resized() override;

private:
  struct KnobControl {
    juce::Slider slider;
    juce::Label label;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> attachment;
  };

  void timerCallback() override;
  void setupKnob(KnobControl& ctrl, const juce::String& paramId, const juce::String& title);
  void drawSectionCard(juce::Graphics& g, juce::Rectangle<int> bounds, const juce::String& title) const;

  DspLabSynthProcessor& processor_;
  DspLabLookAndFeel lookAndFeel_;

  // Oscillator / Output
  juce::ComboBox waveformBox_;
  juce::Label waveformLabel_;
  std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> waveformAttachment_;
  KnobControl driveKnob_;
  KnobControl gainKnob_;

  // Filter & Modulation (TPT SVF + Env + LFO)
  KnobControl cutoffKnob_;
  KnobControl resonanceKnob_;
  KnobControl filterEnvKnob_;
  KnobControl lfoRateKnob_;
  KnobControl lfoDepthKnob_;

  // Envelope (ADSR)
  KnobControl attackKnob_;
  KnobControl decayKnob_;
  KnobControl sustainKnob_;
  KnobControl releaseKnob_;

  // Stereo Delay
  KnobControl delayTimeKnob_;
  KnobControl delayFeedbackKnob_;
  KnobControl delayMixKnob_;

  // Playable on-screen MIDI keyboard
  juce::MidiKeyboardComponent keyboard_;

  // Telemetry state (smoothed on UI timer)
  float meterL_ = 0.0f;
  float meterR_ = 0.0f;
  std::array<float, DspLabSynthProcessor::kScopeSize> scopeSamples_{};

  // Layout bounds cached for paint()
  juce::Rectangle<int> oscBounds_;
  juce::Rectangle<int> filterBounds_;
  juce::Rectangle<int> envBounds_;
  juce::Rectangle<int> delayBounds_;
  juce::Rectangle<int> scopeBounds_;
  juce::Rectangle<int> meterBounds_;

  JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(DspLabSynthEditor)
};
