include(FetchContent)

FetchContent_Declare(
  JUCE
  GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
  GIT_TAG 8.0.4
  GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(JUCE)

juce_add_plugin(DspLabSynth
  COMPANY_NAME "DspLab"
  IS_SYNTH TRUE
  NEEDS_MIDI_INPUT TRUE
  NEEDS_MIDI_OUTPUT FALSE
  IS_MIDI_EFFECT FALSE
  EDITOR_WANTS_KEYBOARD_FOCUS TRUE
  COPY_PLUGIN_AFTER_BUILD TRUE
  PLUGIN_MANUFACTURER_CODE Dspl
  PLUGIN_CODE Dsyn
  FORMATS AU VST3 Standalone
  PRODUCT_NAME "DspLab Synth"
)

target_sources(DspLabSynth PRIVATE
  PluginProcessor.cpp
  PluginProcessor.h
  PluginEditor.cpp
  PluginEditor.h
)

target_compile_definitions(DspLabSynth PUBLIC
  JUCE_WEB_BROWSER=0
  JUCE_USE_CURL=0
  JUCE_VST3_CAN_REPLACE_VST2=0
)

target_link_libraries(DspLabSynth PRIVATE
  dsp_core
  juce::juce_audio_utils
  juce::juce_recommended_config_flags
  juce::juce_recommended_lto_flags
  juce::juce_recommended_warning_flags
)

option(DSP_LAB_ENABLE_CLAP "Build CLAP via clap-juce-extensions" OFF)

if(DSP_LAB_ENABLE_CLAP)
  FetchContent_Declare(
    clap_juce_extensions
    GIT_REPOSITORY https://github.com/free-audio/clap-juce-extensions.git
    GIT_TAG main
    GIT_SHALLOW TRUE
  )
  FetchContent_MakeAvailable(clap_juce_extensions)

  clap_juce_extensions_plugin(TARGET DspLabSynth
    CLAP_ID "com.dsplab.synth"
    CLAP_FEATURES instrument synthesizer stereo
  )
endif()
