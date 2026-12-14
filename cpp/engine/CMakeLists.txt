if(APPLE)
  add_executable(dsp_rt_engine rt_engine.cpp)
  target_link_libraries(dsp_rt_engine PRIVATE
    dsp_core
    "-framework AudioToolbox"
    "-framework CoreAudio"
    "-framework CoreFoundation"
  )
endif()
