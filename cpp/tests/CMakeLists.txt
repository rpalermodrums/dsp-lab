add_executable(dsp_tests dsp_tests.cpp)
target_link_libraries(dsp_tests PRIVATE dsp_core)
add_test(NAME dsp_core_tests COMMAND dsp_tests)
