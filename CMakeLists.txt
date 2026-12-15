cmake_minimum_required(VERSION 3.22)
project(dsp_lab VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(DSP_LAB_BUILD_TESTS "Build automated DSP verification tests" ON)
option(DSP_LAB_BUILD_CLI "Build offline WAV rendering & comparison CLIs" ON)
option(DSP_LAB_BUILD_ENGINE "Build standalone real-time CoreAudio engine" ON)
option(DSP_LAB_BUILD_PLUGIN "Build JUCE AU/VST3/Standalone audio plugin" OFF)
option(DSP_LAB_ENABLE_RTSAN "Enable Clang RealtimeSanitizer" OFF)

if(DSP_LAB_ENABLE_RTSAN)
  include(CheckCXXCompilerFlag)
  set(CMAKE_REQUIRED_LINK_OPTIONS "-fsanitize=realtime")
  check_cxx_compiler_flag("-fsanitize=realtime" DSP_LAB_COMPILER_SUPPORTS_RTSAN)
  unset(CMAKE_REQUIRED_LINK_OPTIONS)
  if(DSP_LAB_COMPILER_SUPPORTS_RTSAN)
    add_compile_options(-fsanitize=realtime)
    add_link_options(-fsanitize=realtime)
  else()
    message(WARNING "DSP_LAB_ENABLE_RTSAN is ON, but compiler does not support -fsanitize=realtime")
  endif()
endif()

add_subdirectory(cpp/core)

if(DSP_LAB_BUILD_TESTS)
  enable_testing()
  add_subdirectory(cpp/tests)
endif()

if(DSP_LAB_BUILD_CLI)
  add_subdirectory(cpp/cli)
endif()

if(DSP_LAB_BUILD_ENGINE AND APPLE)
  add_subdirectory(cpp/engine)
endif()

if(DSP_LAB_BUILD_PLUGIN)
  add_subdirectory(cpp/plugin)
endif()
