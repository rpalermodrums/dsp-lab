#pragma once

#include <array>
#include <cmath>
#include <cstddef>

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
  #include <arm_neon.h>
  #define DSPLAB_SIMD_NEON 1
#elif defined(__SSE2__)
  #include <emmintrin.h>
  #if defined(__FMA__)
    #include <immintrin.h>
  #endif
  #define DSPLAB_SIMD_SSE2 1
#else
  #define DSPLAB_SIMD_SCALAR 1
#endif

namespace dsplab {

/// Portable 4-lane single-precision SIMD wrapper.
/// Uses ARM NEON on AArch64/ARM, SSE2 on x86_64, and a scalar fallback otherwise.
struct SimdFloat4 {
  static constexpr size_t kLanes = 4;

#if defined(DSPLAB_SIMD_NEON)
  float32x4_t v{};

  static constexpr const char* backendName() noexcept { return "NEON"; }

  static SimdFloat4 splat(float x) noexcept {
    SimdFloat4 out;
    out.v = vdupq_n_f32(x);
    return out;
  }

  static SimdFloat4 load(const float* ptr) noexcept {
    SimdFloat4 out;
    out.v = vld1q_f32(ptr);
    return out;
  }

  void store(float* ptr) const noexcept {
    vst1q_f32(ptr, v);
  }

  [[nodiscard]] SimdFloat4 operator+(const SimdFloat4& rhs) const noexcept {
    SimdFloat4 out;
    out.v = vaddq_f32(v, rhs.v);
    return out;
  }

  [[nodiscard]] SimdFloat4 operator-(const SimdFloat4& rhs) const noexcept {
    SimdFloat4 out;
    out.v = vsubq_f32(v, rhs.v);
    return out;
  }

  [[nodiscard]] SimdFloat4 operator*(const SimdFloat4& rhs) const noexcept {
    SimdFloat4 out;
    out.v = vmulq_f32(v, rhs.v);
    return out;
  }

  [[nodiscard]] static SimdFloat4 fma(const SimdFloat4& a, const SimdFloat4& b, const SimdFloat4& c) noexcept {
    SimdFloat4 out;
  #if defined(__aarch64__)
    out.v = vfmaq_f32(c.v, a.v, b.v);
  #else
    out.v = vmlaq_f32(c.v, a.v, b.v);
  #endif
    return out;
  }

  [[nodiscard]] float horizontalSum() const noexcept {
  #if defined(__aarch64__)
    return vaddvq_f32(v);
  #else
    const float32x2_t pair = vadd_f32(vget_low_f32(v), vget_high_f32(v));
    return vget_lane_f32(vpadd_f32(pair, pair), 0);
  #endif
  }

#elif defined(DSPLAB_SIMD_SSE2)
  __m128 v{};

  static constexpr const char* backendName() noexcept { return "SSE2"; }

  static SimdFloat4 splat(float x) noexcept {
    SimdFloat4 out;
    out.v = _mm_set1_ps(x);
    return out;
  }

  static SimdFloat4 load(const float* ptr) noexcept {
    SimdFloat4 out;
    out.v = _mm_loadu_ps(ptr);
    return out;
  }

  void store(float* ptr) const noexcept {
    _mm_storeu_ps(ptr, v);
  }

  [[nodiscard]] SimdFloat4 operator+(const SimdFloat4& rhs) const noexcept {
    SimdFloat4 out;
    out.v = _mm_add_ps(v, rhs.v);
    return out;
  }

  [[nodiscard]] SimdFloat4 operator-(const SimdFloat4& rhs) const noexcept {
    SimdFloat4 out;
    out.v = _mm_sub_ps(v, rhs.v);
    return out;
  }

  [[nodiscard]] SimdFloat4 operator*(const SimdFloat4& rhs) const noexcept {
    SimdFloat4 out;
    out.v = _mm_mul_ps(v, rhs.v);
    return out;
  }

  [[nodiscard]] static SimdFloat4 fma(const SimdFloat4& a, const SimdFloat4& b, const SimdFloat4& c) noexcept {
    SimdFloat4 out;
  #if defined(__FMA__)
    out.v = _mm_fmadd_ps(a.v, b.v, c.v);
  #else
    out.v = _mm_add_ps(_mm_mul_ps(a.v, b.v), c.v);
  #endif
    return out;
  }

  [[nodiscard]] float horizontalSum() const noexcept {
    __m128 shuf = _mm_shuffle_ps(v, v, _MM_SHUFFLE(2, 3, 0, 1));
    __m128 sums = _mm_add_ps(v, shuf);
    shuf = _mm_movehl_ps(shuf, sums);
    sums = _mm_add_ss(sums, shuf);
    return _mm_cvtss_f32(sums);
  }

#else
  alignas(16) std::array<float, 4> v{};

  static constexpr const char* backendName() noexcept { return "Scalar"; }

  static SimdFloat4 splat(float x) noexcept {
    return SimdFloat4{{x, x, x, x}};
  }

  static SimdFloat4 load(const float* ptr) noexcept {
    return SimdFloat4{{ptr[0], ptr[1], ptr[2], ptr[3]}};
  }

  void store(float* ptr) const noexcept {
    ptr[0] = v[0];
    ptr[1] = v[1];
    ptr[2] = v[2];
    ptr[3] = v[3];
  }

  [[nodiscard]] SimdFloat4 operator+(const SimdFloat4& rhs) const noexcept {
    return SimdFloat4{{v[0] + rhs.v[0], v[1] + rhs.v[1], v[2] + rhs.v[2], v[3] + rhs.v[3]}};
  }

  [[nodiscard]] SimdFloat4 operator-(const SimdFloat4& rhs) const noexcept {
    return SimdFloat4{{v[0] - rhs.v[0], v[1] - rhs.v[1], v[2] - rhs.v[2], v[3] - rhs.v[3]}};
  }

  [[nodiscard]] SimdFloat4 operator*(const SimdFloat4& rhs) const noexcept {
    return SimdFloat4{{v[0] * rhs.v[0], v[1] * rhs.v[1], v[2] * rhs.v[2], v[3] * rhs.v[3]}};
  }

  [[nodiscard]] static SimdFloat4 fma(const SimdFloat4& a, const SimdFloat4& b, const SimdFloat4& c) noexcept {
    return SimdFloat4{{
        std::fma(a.v[0], b.v[0], c.v[0]),
        std::fma(a.v[1], b.v[1], c.v[1]),
        std::fma(a.v[2], b.v[2], c.v[2]),
        std::fma(a.v[3], b.v[3], c.v[3])
    }};
  }

  [[nodiscard]] float horizontalSum() const noexcept {
    return (v[0] + v[1]) + (v[2] + v[3]);
  }
#endif
};

} // namespace dsplab
