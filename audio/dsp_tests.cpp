#include <stdio.h>
#include <stdint.h>

#include "spu_helpers.h"
#include "dsp.h"
#include "../src/job_simd.h"

static uint32_t seed = 0x0891bc45u;
static uint32_t next_bits(void) {
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}

static u128 random_vector(int distribution) {
    static const uint32_t boundary[] = {
        0, 0x80000000, 0x00000001, 0x007fffff,
        0x80000001, 0x807fffff, 0x00800000, 0x80800000,
        0x7fffffff, 0x7f800000, 0x7fc00000, 0x7f7fffff,
        0x3f800000, 0x3f000000, 0xbf800000, 0xff7fffff
    };
    u128 v;
    for (int i = 0; i < 4; ++i) {
        uint32_t x = next_bits();
        if (distribution == 1) x = boundary[x & 15];
        if (distribution == 2) x = (x & 0x83ffffffu) | 0x3c000000u;
        v._u32[i] = x;
    }
    return v;
}

#define CHECK_OP(expr, op) do { \
    u128 ref = dsp_reference(op, a,b,c); \
    u128 value = expr; \
    if (memcmp(&ref,&value,16)) { \
        mcla_dsp_leave(); \
        fprintf(stderr,"Mismatch in %s at step %d\n", #expr,n); \
        for(int j=0;j<4;++j) \
            fprintf(stderr,"%08x %08x %08x -> %08x, expected %08x\n",a._u32[j],b._u32[j],c._u32[j],value._u32[j],ref._u32[j]); \
        return 1; \
    } \
} while(0)

int main(void) {
    const unsigned before = _mm_getcsr();
    mcla_dsp_enter();
    const int fast = mcla_dsp_active;
    for (int n = 0; n < 50000; ++n) {
        u128 a = random_vector(n % 3), b = random_vector(n % 3), c = random_vector(n % 3);
        const u128 actual[]={spu_fcgt(a,b),spu_gbh(a),spu_shufb(a,b,c),
                             mcla_gather_words(a),mcla_shift_quad(a,n),mcla_mag_equal(a,b),
                             mcla_u16_16(a)};
        const u128 expected[]={spu_fcgt_ref(a,b),spu_gbh_ref(a),spu_shufb_ref(a,b,c),
                               spu_gb_ref(a),spu_shlqbii(a,n),spu_fcmeq_ref(a,b),
                               spu_cuflt_ref(a,139)};
        for (unsigned i=0;i<sizeof(actual)/sizeof(actual[0]);++i) {
            if (memcmp(&actual[i],&expected[i],16)) {
                fprintf(stderr,"SPU vector mismatch in operation %u at step %d\n",i,n);
                return 3;
            }
        }
        if (fast) {
            CHECK_OP(mcla_loop_fma(a,b,c), DSP_MADD);
            CHECK_OP(mcla_loop_fnms(a,b,c), DSP_NMSUB);
            CHECK_OP(mcla_loop_fm(a,b), DSP_MUL);
            CHECK_OP(mcla_loop_fs(a,b), DSP_SUB);
        }
        CHECK_OP(spu_fa(a,b), DSP_ADD);
        CHECK_OP(spu_fs(a,b), DSP_SUB);
        CHECK_OP(spu_fm(a,b), DSP_MUL);
        CHECK_OP(spu_fma(a,b,c), DSP_MADD);
        CHECK_OP(spu_fms(a,b,c), DSP_MSUB);
        CHECK_OP(spu_fnms(a,b,c), DSP_NMSUB);
    }
    mcla_dsp_leave();
    // The SDK can raise sticky status bits while leaving MXCSR control intact.
    const unsigned mask = fast ? ~0u : ~_MM_EXCEPT_MASK;
    if (((_mm_getcsr() ^ before) & mask) || mcla_dsp_active) return 2;
    printf("DSP arithmetic matched the SDK, FMA enabled = %d\n",fast);

    return 0;
}
