add_executable(dsp_render_cli render_cli.cpp)
target_link_libraries(dsp_render_cli PRIVATE dsp_core)

add_executable(dsp_offline_compare offline_compare_cli.cpp)
target_link_libraries(dsp_offline_compare PRIVATE dsp_core)

add_executable(dsp_fx_cli fx_process_cli.cpp)
target_link_libraries(dsp_fx_cli PRIVATE dsp_core)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(dsp_fx_cli PRIVATE -Wall -Wextra -Wpedantic)
endif()
