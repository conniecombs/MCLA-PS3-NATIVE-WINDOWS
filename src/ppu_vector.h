// The VMX register file is big-endian. Keep each multiply-add fused and
// preserve NJ flushing, signed zero, canonical NaN and operand aliasing.
#pragma once
#include "ppu_vmx.h"
#include <immintrin.h>

static inline __m128i mcla_vmx_words(__m128i v)
{
    return _mm_shuffle_epi8(v,_mm_setr_epi8(3,2,1,0,7,6,5,4,11,10,9,8,15,14,13,12));
}

static inline __m128i mcla_vmx_flush(__m128i v)
{
    const __m128i exponent=_mm_and_si128(v,_mm_set1_epi32(0x7f800000));
    const __m128i small=_mm_cmpeq_epi32(exponent,_mm_setzero_si128());
    return _mm_andnot_si128(_mm_and_si128(small,_mm_set1_epi32(0x7fffff)),v);
}

template<bool subtract>
static inline void mcla_vmx_fused(void* dst, const void* a, const void* b, const void* c, unsigned vscr)
{
    auto read=[vscr](const void* src) {
        auto bits=mcla_vmx_words(_mm_loadu_si128(static_cast<const __m128i*>(src)));
        return _mm_castsi128_ps((vscr&0x10000) ? mcla_vmx_flush(bits) : bits);
    };
    __m128 x=read(a), y=read(b), z=read(c);
    // Negating the rounded difference preserves the exact sign of a
    // cancelling subtraction, including -0 when all operands are +0.
    __m128 value=subtract ? _mm_xor_ps(_mm_fmsub_ps(x,z,y),_mm_set1_ps(-0.f))
                          : _mm_fmadd_ps(x,z,y);
    __m128i bits=_mm_castps_si128(value);
    const auto absolute=_mm_and_si128(bits,_mm_set1_epi32(0x7fffffff));
    const auto nan=_mm_cmpgt_epi32(absolute,_mm_set1_epi32(0x7f800000));
    bits=_mm_blendv_epi8(bits,_mm_set1_epi32(0x7fc00000),nan);
    if (vscr&0x10000) bits=mcla_vmx_flush(bits);
    _mm_storeu_si128(static_cast<__m128i*>(dst),mcla_vmx_words(bits));
}

#ifndef MCLA_TEST_VMX
#define vmx_vmaddfp mcla_vmx_fused<false>
#define vmx_vnmsubfp mcla_vmx_fused<true>
#endif
