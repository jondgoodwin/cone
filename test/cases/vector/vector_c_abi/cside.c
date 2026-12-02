/* The C side of vector_c_abi: SIMD values passed and returned by value as the
   platform's C compiler passes its own 128-bit vectors, in both directions. On
   x86 these are __m128, __m128i and __m128d: on Win64 C passes one through a
   pointer to a copy and returns it in XMM0; on System V it passes and returns
   it in XMM registers. On arm64 they are NEON's float32x4_t, int32x4_t and
   float64x2_t, passed and returned in v registers. The Cone side declares the
   same functions with Vector[f32, 4], Vector[i32, 4] and Vector[f64, 2], so
   that what matches is the ABI and not a reading of it. */
#if defined(__aarch64__) || defined(_M_ARM64)
#include <arm_neon.h>
typedef float32x4_t V4F;
typedef int32x4_t V4I;
typedef float64x2_t V2D;
#define ADD_PS(a, b) vaddq_f32(a, b)
#define ADD_EPI32(a, b) vaddq_s32(a, b)
#define SCALE_PD(v, k) vmulq_n_f64(v, k)
#define STORE_PS(t, v) vst1q_f32(t, v)
#define STORE_EPI32(t, v) vst1q_s32(t, v)
static V4F set_ps(float e3, float e2, float e1, float e0) {
    float lanes[4] = { e0, e1, e2, e3 };
    return vld1q_f32(lanes);
}
static V4I set_epi32(int e3, int e2, int e1, int e0) {
    int lanes[4] = { e0, e1, e2, e3 };
    return vld1q_s32(lanes);
}
#else
#include <emmintrin.h>
typedef __m128 V4F;
typedef __m128i V4I;
typedef __m128d V2D;
#define ADD_PS(a, b) _mm_add_ps(a, b)
#define ADD_EPI32(a, b) _mm_add_epi32(a, b)
#define SCALE_PD(v, k) _mm_mul_pd(v, _mm_set1_pd(k))
#define STORE_PS(t, v) _mm_storeu_ps(t, v)
#define STORE_EPI32(t, v) _mm_storeu_si128((__m128i *)(t), v)
#define set_ps _mm_set_ps
#define set_epi32 _mm_set_epi32
#endif

#if defined(_MSC_VER)
#define EXPORT __declspec(dllexport)
#else
#define EXPORT
#endif

/* Cone calling C */
EXPORT V4F cv_add(V4F a, V4F b) { return ADD_PS(a, b); }

EXPORT float cv_sum(V4F v) {
    float t[4];
    STORE_PS(t, v);
    return t[0] + t[1] + t[2] + t[3];
}

EXPORT V4I cv_iadd(V4I a, V4I b) { return ADD_EPI32(a, b); }

EXPORT V2D cv_dscale(V2D v, double k) { return SCALE_PD(v, k); }

/* several vectors and scalars among the registers, in an order that mixes them */
EXPORT float cv_mixed(int n, V4F a, double d, V4F b, float f) {
    float t[4], u[4];
    STORE_PS(t, a);
    STORE_PS(u, b);
    return (float)n + t[0] + u[3] + (float)d + f;
}

/* C calling Cone's own C-named functions */
extern V4F cone_scale(V4F v, float k);
extern V4I cone_ibump(V4I v);

EXPORT float c_via_cone_scale(void) {
    float t[4];
    V4F r = cone_scale(set_ps(4.0f, 3.0f, 2.0f, 1.0f), 2.0f);
    STORE_PS(t, r);
    return t[0] + t[1] + t[2] + t[3];
}

EXPORT int c_via_cone_ibump(void) {
    int t[4];
    V4I r = cone_ibump(set_epi32(40, 30, 20, 10));
    STORE_EPI32(t, r);
    return t[0] * 1000 + t[1] * 100 + t[2] * 10 + t[3] - 3000;
}
