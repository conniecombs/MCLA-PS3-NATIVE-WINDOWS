/* Bulk NV4097 uploads. Both the register shadow and write counters
 * are observable. Only use this path for linear data with no callbacks. */
#pragma once
#include <immintrin.h>
#include <string.h>
#include "rsx_dispatch.h"

static inline u32 mcla_read_command(const u8* bytes)
{
    u32 v;
    memcpy(&v,bytes,4);
    return __builtin_bswap32(v);
}

static __attribute__((target("ssse3"))) inline void mcla_linear_words(
    rsx_dispatch *r, u32 first, const u8 *source, u32 count, u8 *mirror)
{
    u32 *regs=r->regs+(first>>2), *seen=r->seen+(first>>2);
    const __m128i swizzle=_mm_setr_epi8(3,2,1,0,7,6,5,4,11,10,9,8,15,14,13,12);
    const __m128i one=_mm_set1_epi32(1);
    u32 i=0;
    for (;i+4<=count;i+=4) {
        __m128i be=_mm_loadu_si128((const __m128i*)(source+4*i));
        __m128i v=_mm_shuffle_epi8(be,swizzle);
        __m128i n=_mm_loadu_si128((const __m128i*)(seen+i));
        _mm_storeu_si128((__m128i*)(regs+i),v);
        _mm_storeu_si128((__m128i*)(seen+i),_mm_add_epi32(n,one));
        if (mirror) _mm_storeu_si128((__m128i*)(mirror+4*i),v);
    }
    for (;i<count;++i) {
        u32 v=mcla_read_command(source+4*i);
        regs[i]=v;
        ++seen[i];
        if (mirror) memcpy(mirror+4*i,&v,4);
    }
}

static inline int mcla_linear_upload(rsx_dispatch *r,u32 first,const u8 *source,u32 count)
{
    if (!count || count>2047 || first>=0x2000 || (first&3)) return 0;
    const u32 end=first+4*count;
    // The program cursor advances at the last lane of each vec4, even
    // if the packet begins halfway through an instruction.
    if (first>=0xb80 && end<=0xc00) {
        u32 lane=((first-0xb80)>>2)&3;
        u32 *load=&r->regs[0x1e9c/4];
        if (*load>=RSX_DSP_VP_INSTR) return 0;
        u32 word=*load*4+lane;
        if (word+count>RSX_DSP_VP_WORDS) return 0;
        mcla_linear_words(r,first,source,count,(u8*)(r->vp+word));
        *load+=(lane+count)/4;
        return 1;
    }
    if (first>=0x1efc && end<=0x1f80) {
        // The constant cursor is explicit. The load register is often
        // the first word of a single packet containing several constants.
        const u32 set=first==0x1efc;
        const u32 slot=set ? mcla_read_command(source) : r->regs[0x1efc/4];
        if (slot>=RSX_DSP_NUM_CONSTANTS) return 0;
        const u32 word=slot*4+((first+set*4-0x1f00)>>2);
        if (word+count-set>RSX_DSP_NUM_CONSTANTS*4) return 0;
        if (set) {
            ++r->seen[first>>2];
            r->regs[first>>2]=slot;
            first+=4;
            source+=4;
            --count;
        }
        mcla_linear_words(r,first,source,count,(u8*)r->constants+word*4);
        return 1;
    }
    // Ordinary surfaces, blending, fixed state and vertex array offsets.
    if ((first>=0x200 && end<=0xa80) || (first>=0xc00 && end<=0x1500) ||
        (first>=0x1600 && end<=0x1800) || (first>=0x1d00 && end<=0x1d6c) ||
        (first>=0x1d78 && end<=0x1d94) || (first>=0x1d98 && end<=0x1e40) ||
        (first>=0x1e80 && end<=0x1efc) || (first>=0x1f80 && end<=0x2000)) {
        mcla_linear_words(r,first,source,count,NULL);
        return 1;
    }
    return 0;
}

/* Texture descriptors are eight words per unit, plus a separate array
 * of one-word extensions. Preserve the decode cache on identical writes.
 * All fields are register-only in the pinned RSX dispatcher. */
static inline int mcla_texture_words(rsx_dispatch *r, u32 first, const u8 *src,
                                     u32 count, u32 *valid)
{
    if (!count || count>128 || (first&3) || first>=0x1c00) return 0;
    u32 end=first+4*count;
    int main=first>=0x1a00;
    if (main ? end>0x1c00 : (first<0x1840 || end>0x1880)) return 0;
    u32 mask=0;
    for (u32 i=0;i<count;++i) {
        const u32 method=first+4*i, slot=method>>2;
        const u32 v=mcla_read_command(src+4*i);
        const u32 unit=main ? (method-0x1a00)>>5 : (method-0x1840)>>2;
        mask|=(u32)(r->regs[slot]!=v)<<unit;
        ++r->seen[slot];
        r->regs[slot]=v;
    }
    *valid &= ~mask;
    return 1;
}
