add_library(dsp_core STATIC
  src/c_api.cpp
)

target_include_directories(dsp_core PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(dsp_core PUBLIC cxx_std_20)

add_library(dsp_core_shared SHARED
  src/c_api.cpp
)
target_include_directories(dsp_core_shared PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(dsp_core_shared PUBLIC cxx_std_20)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(dsp_core PRIVATE -Wall -Wextra -Wpedantic)
  target_compile_options(dsp_core_shared PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  include(CheckCXXCompilerFlag)
  check_cxx_compiler_flag("-Wfunction-effects" DSP_LAB_HAS_WFUNCTION_EFFECTS)
  if(DSP_LAB_HAS_WFUNCTION_EFFECTS)
    target_compile_options(dsp_core PRIVATE -Wfunction-effects -Werror=function-effects)
    target_compile_options(dsp_core_shared PRIVATE -Wfunction-effects -Werror=function-effects)
  endif()
endif()
