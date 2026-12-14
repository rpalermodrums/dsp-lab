add_library(dsp_core STATIC
  src/c_api.cpp
)

target_include_directories(dsp_core PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(dsp_core PUBLIC cxx_std_20)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(dsp_core PRIVATE -Wall -Wextra -Wpedantic)
endif()
