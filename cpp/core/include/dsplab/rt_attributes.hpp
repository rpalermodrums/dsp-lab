#pragma once

// Portable real-time function attribute macro.
// Enables Clang's static/runtime nonblocking verification where supported.
#if defined(__has_cpp_attribute)
  #if __has_cpp_attribute(clang::nonblocking)
    #define DSPLAB_NONBLOCKING [[clang::nonblocking]]
  #else
    #define DSPLAB_NONBLOCKING
  #endif
#else
  #define DSPLAB_NONBLOCKING
#endif
