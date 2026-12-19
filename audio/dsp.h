#pragma once
#include <immintrin.h>

// Used only after the SDK's SPU helpers, and only for the music mixer and
// its effects. The task enters this mode *after* Media Foundation returns.
#ifdef __cplusplus
extern "C" {
#endif
extern __declspec(thread) int mcla_dsp_active;
void mcla_dsp_enter(void);
void mcla_dsp_leave(void);
#ifdef __cplusplus
}
#endif

static inline __m128 dsp_load(u128 a) {
    __m128 x;
    memcpy(&x, &a, sizeof(x));
    return x;
}

static inline u128 dsp_pack(__m128 x) {
    // All SPU zero results have a positive sign, including underflow.
    x = _mm_andnot_ps(_mm_cmpeq_ps(x, _mm_setzero_ps()), x);
    u128 r;
    memcpy(&r, &x, sizeof(r));
    return r;
}

// IEEE interpretations differ for exponent 255. Round-to-zero also
// saturates overflows to FLT_MAX on x86. Use the SDK for both cases.
static inline __m128i dsp_abs(__m128 x) {
    return _mm_and_si128(_mm_castps_si128(x), _mm_set1_epi32(0x7fffffff));
}

static inline int dsp_common(__m128 r) {
    // Only add, subtract, multiply and fused multiply-add reach this test.
    // For all four, a host infinity or NaN input necessarily produces an
    // infinity or NaN. Checking the result also catches saturated overflow.
    return !_mm_movemask_epi8(_mm_cmpgt_epi32(dsp_abs(r), _mm_set1_epi32(0x7f7ffffe)));
}

// Keep one FMA target in this translation unit. This keeps the executable
// usable on Windows CPUs lacking FMA and avoids a separate AVX2 build.
#if defined(__FMA__)
static __forceinline __m128 __vectorcall
#else
static __attribute__((target("fma"), noinline)) __m128 __vectorcall
#endif
dsp_fused(__m128 x, __m128 y, __m128 z) {
    return _mm_fmadd_ps(x, y, z);
}

enum dsp_op { DSP_ADD, DSP_SUB, DSP_MUL, DSP_MADD, DSP_MSUB, DSP_NMSUB,
              DSP_DADD, DSP_DSUB, DSP_DMUL, DSP_ROUND };

static __attribute__((noinline)) u128 dsp_reference(enum dsp_op op, u128 a, u128 b, u128 c) {
    const unsigned saved = mcla_dsp_active ? _mm_getcsr() : 0;
    if (saved) _mm_setcsr(_MM_MASK_MASK);
    u128 r;
    switch (op) {
    case DSP_ADD:   r = spu_fa(a,b); break;
    case DSP_SUB:   r = spu_fs(a,b); break;
    case DSP_MUL:   r = spu_fm(a,b); break;
    case DSP_MADD:  r = spu_fma(a,b,c); break;
    case DSP_MSUB:  r = spu_fms(a,b,c); break;
    case DSP_NMSUB: r = spu_fnms(a,b,c); break;
    case DSP_DADD:  r = spu_dfa(a,b); break;
    case DSP_DSUB:  r = spu_dfs(a,b); break;
    case DSP_DMUL:  r = spu_dfm(a,b); break;
    case DSP_ROUND: r = spu_frds(a); break;
    default:        r = spu_zero(); break;
    }
    if (saved) _mm_setcsr(saved);
    return r;
}

static __forceinline u128 dsp_op4(enum dsp_op op, u128 a, u128 b, u128 c) {
    if (mcla_dsp_active) {
        __m128 x = dsp_load(a), y = dsp_load(b), z = dsp_load(c), r;
        if (op == DSP_ADD) r = _mm_add_ps(x, y);
        else if (op == DSP_SUB) r = _mm_sub_ps(x, y);
        else if (op == DSP_MUL) r = _mm_mul_ps(x, y);
        else {
            const __m128 sign = _mm_castsi128_ps(_mm_set1_epi32((int)0x80000000u));
            if (op == DSP_NMSUB) x = _mm_xor_ps(x, sign);
            if (op == DSP_MSUB) z = _mm_xor_ps(z, sign);
            r = dsp_fused(x, y, z);
        }
        if (dsp_common(r)) return dsp_pack(r);
    }
    return dsp_reference(op, a, b, c);
}

#define spu_fa(a,b)     dsp_op4(DSP_ADD, (a), (b), spu_zero())
#define spu_fs(a,b)     dsp_op4(DSP_SUB, (a), (b), spu_zero())
#define spu_fm(a,b)     dsp_op4(DSP_MUL, (a), (b), spu_zero())
#define spu_fma(a,b,c)  dsp_op4(DSP_MADD, (a), (b), (c))
#define spu_fms(a,b,c)  dsp_op4(DSP_MSUB, (a), (b), (c))
#define spu_fnms(a,b,c) dsp_op4(DSP_NMSUB, (a), (b), (c))
// The mixer's few double-precision operations retain round-to-nearest.
#define spu_dfa(a,b)    dsp_reference(DSP_DADD, (a), (b), spu_zero())
#define spu_dfs(a,b)    dsp_reference(DSP_DSUB, (a), (b), spu_zero())
#define spu_dfm(a,b)    dsp_reference(DSP_DMUL, (a), (b), spu_zero())
#define spu_frds(a)     dsp_reference(DSP_ROUND, (a), spu_zero(), spu_zero())
