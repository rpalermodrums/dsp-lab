#include "PluginEditor.h"

namespace {
const juce::Colour kBgDark      {0xff111318};
const juce::Colour kCardBg      {0xff191d25};
const juce::Colour kCardBorder  {0xff2a303c};
const juce::Colour kAccentCyan  {0xff38bdf8};
const juce::Colour kAccentTeal  {0xff2dd4bf};
const juce::Colour kAccentAmber {0xfff59e0b};
const juce::Colour kTextPrimary {0xffe2e8f0};
const juce::Colour kTextMuted   {0xff94a3b8};
} // namespace

DspLabLookAndFeel::DspLabLookAndFeel() {
  setColour(juce::ComboBox::backgroundColourId, juce::Colour{0xff111318});
  setColour(juce::ComboBox::outlineColourId, kCardBorder);
  setColour(juce::ComboBox::textColourId, kTextPrimary);
  setColour(juce::ComboBox::arrowColourId, kAccentCyan);
  setColour(juce::PopupMenu::backgroundColourId, kCardBg);
  setColour(juce::PopupMenu::textColourId, kTextPrimary);
  setColour(juce::PopupMenu::highlightedBackgroundColourId, kAccentCyan.withAlpha(0.25f));
  setColour(juce::Slider::textBoxTextColourId, kTextPrimary);
  setColour(juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
  setColour(juce::Slider::textBoxBackgroundColourId, juce::Colour{0xff111318});
}

void DspLabLookAndFeel::drawRotarySlider(juce::Graphics& g, int x, int y, int width, int height,
                                         float sliderPosProportional, float rotaryStartAngle,
                                         float rotaryEndAngle, juce::Slider&) {
  const auto bounds = juce::Rectangle<float>(static_cast<float>(x), static_cast<float>(y),
                                             static_cast<float>(width), static_cast<float>(height))
                          .reduced(6.0f);
  const float radius = std::min(bounds.getWidth(), bounds.getHeight()) * 0.5f;
  const auto centre = bounds.getCentre();
  const float angle = rotaryStartAngle + sliderPosProportional * (rotaryEndAngle - rotaryStartAngle);

  // Track background arc
  juce::Path bgArc;
  bgArc.addCentredArc(centre.x, centre.y, radius - 2.0f, radius - 2.0f, 0.0f,
                      rotaryStartAngle, rotaryEndAngle, true);
  g.setColour(kCardBorder);
  g.strokePath(bgArc, juce::PathStrokeType(3.5f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

  // Active value arc
  juce::Path valArc;
  valArc.addCentredArc(centre.x, centre.y, radius - 2.0f, radius - 2.0f, 0.0f,
                       rotaryStartAngle, angle, true);
  g.setColour(kAccentCyan);
  g.strokePath(valArc, juce::PathStrokeType(3.5f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

  // Inner knob body
  const float innerR = radius * 0.68f;
  g.setColour(juce::Colour{0xff232834});
  g.fillEllipse(centre.x - innerR, centre.y - innerR, innerR * 2.0f, innerR * 2.0f);
  g.setColour(kCardBorder.brighter(0.2f));
  g.drawEllipse(centre.x - innerR, centre.y - innerR, innerR * 2.0f, innerR * 2.0f, 1.0f);

  // Pointer indicator
  juce::Path pointer;
  pointer.addRoundedRectangle(-1.6f, -innerR + 3.0f, 3.2f, innerR * 0.52f, 1.5f);
  g.setColour(kTextPrimary);
  g.fillPath(pointer, juce::AffineTransform::rotation(angle).translated(centre.x, centre.y));
}

DspLabSynthEditor::DspLabSynthEditor(DspLabSynthProcessor& proc)
    : AudioProcessorEditor(&proc),
      processor_(proc),
      keyboard_(proc.keyboardState, juce::MidiKeyboardComponent::horizontalKeyboard) {
  setLookAndFeel(&lookAndFeel_);

  // Waveform selector
  waveformBox_.addItemList({"Sine", "Saw", "Square"}, 1);
  waveformBox_.setJustificationType(juce::Justification::centred);
  addAndMakeVisible(waveformBox_);
  waveformAttachment_ = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment>(
      processor_.apvts, "waveform", waveformBox_);

  waveformLabel_.setText("WAVEFORM", juce::dontSendNotification);
  waveformLabel_.setJustificationType(juce::Justification::centred);
  waveformLabel_.setFont(juce::FontOptions(11.0f, juce::Font::bold));
  waveformLabel_.setColour(juce::Label::textColourId, kTextMuted);
  addAndMakeVisible(waveformLabel_);

  setupKnob(driveKnob_, "drive", "DRIVE 2x");
  setupKnob(gainKnob_, "gain", "GAIN");
  setupKnob(cutoffKnob_, "cutoff", "CUTOFF");
  setupKnob(resonanceKnob_, "resonance", "RESO Q");
  setupKnob(filterEnvKnob_, "filterEnvAmt", "ENV AMT");
  setupKnob(lfoRateKnob_, "lfoRate", "LFO HZ");
  setupKnob(lfoDepthKnob_, "lfoDepth", "LFO MOD");
  setupKnob(attackKnob_, "attack", "ATTACK");
  setupKnob(decayKnob_, "decay", "DECAY");
  setupKnob(sustainKnob_, "sustain", "SUSTAIN");
  setupKnob(releaseKnob_, "release", "RELEASE");
  setupKnob(delayTimeKnob_, "delayTime", "TIME");
  setupKnob(delayFeedbackKnob_, "delayFeedback", "FEEDBACK");
  setupKnob(delayMixKnob_, "delayMix", "MIX");

  keyboard_.setKeyWidth(25.0f);
  keyboard_.setAvailableRange(36, 84);
  keyboard_.setLowestVisibleKey(48);
  addAndMakeVisible(keyboard_);

  setSize(900, 480);
  startTimerHz(30);
}

DspLabSynthEditor::~DspLabSynthEditor() {
  stopTimer();
  setLookAndFeel(nullptr);
}

void DspLabSynthEditor::setupKnob(KnobControl& ctrl, const juce::String& paramId, const juce::String& title) {
  ctrl.slider.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
  ctrl.slider.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 72, 18);
  addAndMakeVisible(ctrl.slider);

  ctrl.label.setText(title, juce::dontSendNotification);
  ctrl.label.setJustificationType(juce::Justification::centred);
  ctrl.label.setFont(juce::FontOptions(11.0f, juce::Font::bold));
  ctrl.label.setColour(juce::Label::textColourId, kTextMuted);
  addAndMakeVisible(ctrl.label);

  ctrl.attachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(
      processor_.apvts, paramId, ctrl.slider);
}

void DspLabSynthEditor::timerCallback() {
  const float newL = processor_.consumePeakL();
  const float newR = processor_.consumePeakR();
  meterL_ = std::max(newL, meterL_ * 0.84f);
  meterR_ = std::max(newR, meterR_ * 0.84f);
  processor_.copyScopeSamples(scopeSamples_);
  repaint(scopeBounds_.getUnion(meterBounds_));
}

void DspLabSynthEditor::drawSectionCard(juce::Graphics& g, juce::Rectangle<int> bounds,
                                        const juce::String& title) const {
  g.setColour(kCardBg);
  g.fillRoundedRectangle(bounds.toFloat(), 10.0f);
  g.setColour(kCardBorder);
  g.drawRoundedRectangle(bounds.toFloat(), 10.0f, 1.0f);

  auto header = bounds.reduced(12, 8).removeFromTop(18);
  g.setColour(kAccentCyan);
  g.setFont(juce::FontOptions(11.5f, juce::Font::bold));
  g.drawText(title, header, juce::Justification::centredLeft);
}

void DspLabSynthEditor::paint(juce::Graphics& g) {
  g.fillAll(kBgDark);

  // Header bar
  auto header = getLocalBounds().removeFromTop(52).reduced(16, 8);
  g.setColour(kTextPrimary);
  g.setFont(juce::FontOptions(19.0f, juce::Font::bold));
  g.drawText("DSPLAB SYNTH", header.removeFromLeft(180), juce::Justification::centredLeft);

  g.setColour(kTextMuted);
  g.setFont(juce::FontOptions(12.0f));
  g.drawText("8-Voice PolyBLEP  |  Cytomic TPT SVF  |  Stereo Fractional Delay",
             header.removeFromLeft(360), juce::Justification::centredLeft);

  // Section cards
  drawSectionCard(g, oscBounds_, "OSC & 2x SATURATION");
  drawSectionCard(g, filterBounds_, "TPT SVF FILTER & MODULATION");
  drawSectionCard(g, envBounds_, "AMP / FILTER ENVELOPE (ADSR)");
  drawSectionCard(g, delayBounds_, "STEREO DELAY");

  // Live Oscilloscope
  g.setColour(kBgDark);
  g.fillRoundedRectangle(scopeBounds_.toFloat(), 6.0f);
  g.setColour(kCardBorder);
  g.drawRoundedRectangle(scopeBounds_.toFloat(), 6.0f, 1.0f);

  const float midY = static_cast<float>(scopeBounds_.getCentreY());
  g.setColour(kCardBorder.withAlpha(0.6f));
  g.drawHorizontalLine(scopeBounds_.getCentreY(), static_cast<float>(scopeBounds_.getX() + 4),
                       static_cast<float>(scopeBounds_.getRight() - 4));

  juce::Path wave;
  const auto innerScope = scopeBounds_.reduced(6, 6);
  for (size_t i = 0; i < scopeSamples_.size(); ++i) {
    const float normX = static_cast<float>(i) / static_cast<float>(scopeSamples_.size() - 1);
    const float px = static_cast<float>(innerScope.getX()) + normX * static_cast<float>(innerScope.getWidth());
    const float sample = juce::jlimit(-1.0f, 1.0f, scopeSamples_[i] * 1.4f);
    const float py = midY - sample * (static_cast<float>(innerScope.getHeight()) * 0.48f);
    if (i == 0) wave.startNewSubPath(px, py);
    else wave.lineTo(px, py);
  }
  g.setColour(kAccentTeal);
  g.strokePath(wave, juce::PathStrokeType(1.8f));

  // Stereo Peak Meters
  auto drawMeterBar = [&](juce::Rectangle<int> bar, float level) {
    g.setColour(kBgDark);
    g.fillRoundedRectangle(bar.toFloat(), 3.0f);
    const float clamped = juce::jlimit(0.0f, 1.0f, level);
    const int fillH = static_cast<int>(clamped * static_cast<float>(bar.getHeight()));
    if (fillH > 0) {
      auto filled = bar.withTop(bar.getBottom() - fillH);
      g.setColour(clamped > 0.88f ? kAccentAmber : kAccentTeal);
      g.fillRoundedRectangle(filled.toFloat(), 3.0f);
    }
  };
  auto mArea = meterBounds_;
  drawMeterBar(mArea.removeFromLeft(mArea.getWidth() / 2 - 2), meterL_);
  mArea.removeFromLeft(4);
  drawMeterBar(mArea, meterR_);
}

void DspLabSynthEditor::resized() {
  auto area = getLocalBounds().reduced(16, 12);

  // Header row (oscilloscope + meters sit on the right of the header)
  auto headerRow = area.removeFromTop(42);
  meterBounds_ = headerRow.removeFromRight(22).reduced(0, 3);
  headerRow.removeFromRight(8);
  scopeBounds_ = headerRow.removeFromRight(190).reduced(0, 2);

  area.removeFromTop(10);

  // Bottom MIDI keyboard
  auto kbArea = area.removeFromBottom(82);
  keyboard_.setBounds(kbArea);
  area.removeFromBottom(12);

  // Two rows of module cards
  auto topRow = area.removeFromTop(area.getHeight() / 2 - 5);
  area.removeFromTop(10);
  auto bottomRow = area;

  oscBounds_ = topRow.removeFromLeft(static_cast<int>(static_cast<float>(topRow.getWidth()) * 0.42f) - 5);
  topRow.removeFromLeft(10);
  filterBounds_ = topRow;

  envBounds_ = bottomRow.removeFromLeft(
      static_cast<int>(static_cast<float>(bottomRow.getWidth()) * 0.56f) - 5);
  bottomRow.removeFromLeft(10);
  delayBounds_ = bottomRow;

  auto placeKnob = [](KnobControl& k, juce::Rectangle<int> cell) {
    k.label.setBounds(cell.removeFromTop(16));
    k.slider.setBounds(cell);
  };

  // Oscillator & Saturation card contents
  auto oscInner = oscBounds_.reduced(10, 10);
  oscInner.removeFromTop(22);
  const int oscColW = oscInner.getWidth() / 3;
  auto wfCell = oscInner.removeFromLeft(oscColW).reduced(4, 14);
  waveformLabel_.setBounds(wfCell.removeFromTop(16));
  wfCell.removeFromTop(8);
  waveformBox_.setBounds(wfCell.removeFromTop(30));
  placeKnob(driveKnob_, oscInner.removeFromLeft(oscColW).reduced(3, 0));
  placeKnob(gainKnob_, oscInner.reduced(3, 0));

  // Filter & Modulation card contents (5 knobs)
  auto fltInner = filterBounds_.reduced(10, 10);
  fltInner.removeFromTop(22);
  const int fltColW = fltInner.getWidth() / 5;
  placeKnob(cutoffKnob_, fltInner.removeFromLeft(fltColW).reduced(2, 0));
  placeKnob(resonanceKnob_, fltInner.removeFromLeft(fltColW).reduced(2, 0));
  placeKnob(filterEnvKnob_, fltInner.removeFromLeft(fltColW).reduced(2, 0));
  placeKnob(lfoRateKnob_, fltInner.removeFromLeft(fltColW).reduced(2, 0));
  placeKnob(lfoDepthKnob_, fltInner.reduced(2, 0));

  // Envelope card contents
  auto envInner = envBounds_.reduced(12, 10);
  envInner.removeFromTop(22);
  const int envW = envInner.getWidth() / 4;
  placeKnob(attackKnob_, envInner.removeFromLeft(envW).reduced(3, 0));
  placeKnob(decayKnob_, envInner.removeFromLeft(envW).reduced(3, 0));
  placeKnob(sustainKnob_, envInner.removeFromLeft(envW).reduced(3, 0));
  placeKnob(releaseKnob_, envInner.reduced(3, 0));

  // Delay card contents
  auto dlyInner = delayBounds_.reduced(12, 10);
  dlyInner.removeFromTop(22);
  const int dlyW = dlyInner.getWidth() / 3;
  placeKnob(delayTimeKnob_, dlyInner.removeFromLeft(dlyW).reduced(4, 0));
  placeKnob(delayFeedbackKnob_, dlyInner.removeFromLeft(dlyW).reduced(4, 0));
  placeKnob(delayMixKnob_, dlyInner.reduced(4, 0));
}
