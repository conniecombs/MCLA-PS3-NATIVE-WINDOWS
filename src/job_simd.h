#pragma once
// In the host register file each 32-bit word is little-endian. Transform
// the selector, leaving source bytes and destination lanes in host order.
// PSHUFB already returns zero for selectors with bit 7 set. An independent
// eight-entry table supplies the two nonzero special selector groups.
static __forceinline u128 mcla_shuffle_bytes(u128 a, u128 b, u128 selector) {
    __m128i x,y,s;
    memcpy(&x,&a,16);
    memcpy(&y,&b,16);
    memcpy(&s,&selector,16);
    const __m128i index=_mm_xor_si128(s,_mm_set1_epi8(3));
#if defined(__AVX512VBMI__) && defined(__AVX512VL__) && defined(__AVX512BW__)
    // The low five bits select from the concatenated vectors. Preserve
    // SHUFB's high-bit fill modes through a separate byte mask.
    const __m128i normal=_mm_maskz_permutex2var_epi8(
        (__mmask16)~_mm_movepi8_mask(s),x,index,y);
#else
    const __m128i first=_mm_shuffle_epi8(x,index);
    const __m128i second=_mm_shuffle_epi8(y,index);
    const __m128i normal=_mm_blendv_epi8(first,second,_mm_slli_epi16(s,3));
#endif
    const __m128i group=_mm_and_si128(_mm_srli_epi16(s,5),_mm_set1_epi8(7));
    const __m128i fill=_mm_shuffle_epi8(_mm_setr_epi8(0,0,0,0,0,0,-1,-128,
                                                    0,0,0,0,0,0,0,0),group);
    __m128i bytes=_mm_or_si128(normal,fill);
    u128 result;
    memcpy(&result,&bytes,16);
    return result;
}
#define spu_shufb(a,b,c) mcla_shuffle_bytes((a),(b),(c))

// CUFLT with immediate 139 converts an unsigned 16.16 fixed-point value
// by truncating the mantissa. Every nonzero result is a normal float.
// Add the implicit leading bit to the biased exponent, with zero masked out.
static __forceinline u128 mcla_u16_16(u128 a) {
#if defined(__AVX512CD__) && defined(__AVX512VL__)
    __m128i x;
    memcpy(&x,&a,16);
    const __m128i zeros=_mm_lzcnt_epi32(x);
    const __m128i top=_mm_srli_epi32(_mm_sllv_epi32(x,zeros),8);
    const __m128i bias=_mm_sub_epi32(_mm_set1_epi32(127+31-16-1),zeros);
    const __m128i result=_mm_maskz_add_epi32(_mm_test_epi32_mask(x,x),
                                            _mm_slli_epi32(bias,23),top);
    memcpy(&a,&result,16);
    return a;
#else
    return spu_cuflt(a,139);
#endif
}

// SPU extended singles treat both signs of zero and subnormals as zero.
// Exponent 255 is ordered normally. Compare signed magnitudes as integers
// so the host does not reinterpret those values as infinities or NaNs.
static __forceinline __m128i mcla_spu_key(u128 a) {
    __m128i x;
    memcpy(&x,&a,16);
    const __m128i mag=_mm_and_si128(x,_mm_set1_epi32(0x7fffffff));
    const __m128i normal=_mm_cmpgt_epi32(mag,_mm_set1_epi32(0x007fffff));
    return _mm_sign_epi32(_mm_and_si128(normal,mag),x);
}
static __forceinline u128 mcla_compare_gt(u128 a,u128 b) {
    __m128i mask=_mm_cmpgt_epi32(mcla_spu_key(a),mcla_spu_key(b));
    u128 result;
    memcpy(&result,&mask,16);
    return result;
}
static __forceinline u128 mcla_gather_halfwords(u128 a) {
    __m128i x;
    memcpy(&x,&a,16);
    const __m128i order=_mm_setr_epi8(12,14,8,10,4,6,0,2,-1,-1,-1,-1,-1,-1,-1,-1);
    u128 result=spu_zero();
    result._u32[0]=_mm_movemask_epi8(_mm_shuffle_epi8(_mm_slli_epi16(x,7),order));
    return result;
}
#define spu_fcgt(a,b) mcla_compare_gt((a),(b))
#define spu_gbh(a) mcla_gather_halfwords((a))

static __forceinline __m128i mcla_bits(u128 a) {
    __m128i v;
    memcpy(&v,&a,16);
    return v;
}
static __forceinline u128 mcla_quad(__m128i v) {
    u128 a;
    memcpy(&a,&v,16);
    return a;
}
static __forceinline u128 mcla_constant(uint64_t lo,uint64_t hi) {
    return mcla_quad(_mm_set_epi64x((long long)hi,(long long)lo));
}
static __forceinline int mcla_expected(u128 value,u128 pattern) {
    __m128i difference=_mm_xor_si128(mcla_bits(value),mcla_bits(pattern));
    return _mm_testz_si128(difference,difference);
}

static __forceinline u128 mcla_shift_quad(u128 a,int count) {
    __m128i v=mcla_bits(a);
    const int shift=count&7;
    __m128i carry=_mm_srli_epi32(_mm_srli_si128(v,4),32-shift);
    return mcla_quad(_mm_or_si128(_mm_slli_epi32(v,shift),carry));
}
static __forceinline u128 mcla_gather_words(u128 a) {
    u128 r=spu_zero();
    __m128i v=_mm_shuffle_epi32(mcla_bits(a),0x1b);
    r._u32[0]=_mm_movemask_ps(_mm_castsi128_ps(_mm_slli_epi32(v,31)));
    return r;
}
static __forceinline u128 mcla_mag_equal(u128 a,u128 b) {
    __m128i x=dsp_abs(dsp_load(a)), y=dsp_abs(dsp_load(b));
    __m128i tiny=_mm_cmpgt_epi32(_mm_set1_epi32(0x00800000),_mm_max_epi32(x,y));
    return mcla_quad(_mm_or_si128(tiny,_mm_cmpeq_epi32(x,y)));
}

// Pure loops already checked the thread's floating point mode on entry.
// Retain extended exponent and overflow handling at each operation.
static __forceinline u128 mcla_loop_fp(enum dsp_op op,u128 a,u128 b,u128 c) {
    __m128 x=dsp_load(a),y=dsp_load(b),z=dsp_load(c),result;
    if (op==DSP_MUL) result=_mm_mul_ps(x,y);
    else if (op==DSP_SUB) result=_mm_sub_ps(x,y);
    else {
        if (op==DSP_NMSUB) x=_mm_xor_ps(x,_mm_set1_ps(-0.0f));
        result=dsp_fused(x,y,z);
    }
    if (__builtin_expect(!dsp_common(result),0)) return dsp_reference(op,a,b,c);
    return dsp_pack(result);
}
#define mcla_loop_fma(a,b,c)  mcla_loop_fp(DSP_MADD,(a),(b),(c))
#define mcla_loop_fnms(a,b,c) mcla_loop_fp(DSP_NMSUB,(a),(b),(c))
#define mcla_loop_fs(a,b)     mcla_loop_fp(DSP_SUB,(a),(b),spu_zero())
#define mcla_loop_fm(a,b)     mcla_loop_fp(DSP_MUL,(a),(b),spu_zero())

#ifdef MCLA_JOB_STORE
extern __declspec(thread) uint64_t mcla_written_pages;
static __forceinline void mcla_store_mark(uint32_t offset) {
    mcla_written_pages |= UINT64_C(1) << ((offset & SPU_LS_MASK) >> 12);
}
static __forceinline void mcla_store_quad(spu_context *ctx, uint32_t offset, u128 value) {
    mcla_store_mark(offset);
    spu_ls_write128(ctx, offset, value);
}
#define spu_ls_write128(ctx, offset, value) mcla_store_quad((ctx),(offset),(value))
#endif

// Used only inside a closed arithmetic loop with both LS watches disabled.
// The SDK diagnostics and all DMA continue through the regular entry points.
static __forceinline u128 mcla_read_quad(const spu_context *ctx, uint32_t offset) {
    const unsigned char *p=ctx->ls+(offset & (SPU_LS_MASK & ~15u));
    __m128i v=_mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)p),
                               _mm_setr_epi8(3,2,1,0,7,6,5,4,11,10,9,8,15,14,13,12));
    u128 result;
    memcpy(&result,&v,16);
    return result;
}
static __forceinline void mcla_write_quad(spu_context *ctx, uint32_t offset, u128 value) {
#ifdef MCLA_JOB_STORE
    mcla_store_mark(offset);
#endif
    unsigned char *p=ctx->ls+(offset & (SPU_LS_MASK & ~15u));
    __m128i v;
    memcpy(&v,&value,16);
    _mm_storeu_si128((__m128i*)p,_mm_shuffle_epi8(v,
                      _mm_setr_epi8(3,2,1,0,7,6,5,4,11,10,9,8,15,14,13,12)));
}
