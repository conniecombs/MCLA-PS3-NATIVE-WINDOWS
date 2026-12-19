/* Shader structure is stable across many draws. Inline constants can change
 * on every draw, so the unmodified decoder still uploads them every time.
 * Only reuse metadata after comparing all instruction words. */
#include <immintrin.h>

typedef struct mcla_fp_info {
    u32 size, sampled, gamma, expand;
    u64 seed, hash;
    u8 program[4096];
    u8 instruction[4096 / 16];
} mcla_fp_info;

static int mcla_fp_mode = -1;

static int mcla_fp_match(const mcla_fp_info* entry, const u8* data, u32 size)
{
    if (entry->size != size) return 0;
    for (u32 p=0; p<size; p+=16) {
        if (!entry->instruction[p/16]) continue;
        if (memcmp(entry->program+p, data+p, 16)) return 0;
    }
    return 1;
}

static mcla_fp_info* mcla_fp_lookup(const u8* data, u32 size)
{
    static mcla_fp_info entries[128][2];
    static u8 current[128];
    if (mcla_fp_mode < 0) {
        const char *option = getenv("MCLA_RSX_FP_MEMO");
        mcla_fp_mode = !option ? 1 : !strcmp(option,"verify") ? 2 : strcmp(option,"0") != 0;
    }
    if (!mcla_fp_mode || !data || !size || (size & 15) || size > sizeof entries[0][0].program)
        return NULL;
    // The first instruction is always structural. The bucket choice has
    // no effect on correctness, even when unrelated programs collide.
    u64 head;
    memcpy(&head,data,sizeof head);
    const u32 bucket = (u32)(((head ^ size) * 0x9e3779b97f4a7c15ull) >> 57);
    mcla_fp_info* ways=entries[bucket];
    u8* last=current+bucket;
    if (mcla_fp_match(&ways[*last],data,size)) return &ways[*last];
    *last ^= 1;
    mcla_fp_info* e=&ways[*last];
    if (mcla_fp_match(e,data,size)) return e;
    e->size=size;
    memcpy(e->program,data,size);
    memset(e->instruction,1,size/16);
    for (u32 p=0;p<size;p+=16) {
        const u32 x=rsx_fp_read_word(data+p+4);
        const u32 y=rsx_fp_read_word(data+p+8);
        const u32 z=rsx_fp_read_word(data+p+12);
        if (y >> 31) {
            // Control flow uses a different operand layout.
            memset(e->instruction,1,size/16);
            break;
        }
        if (((x&3)==2 || (y&3)==2 || (z&3)==2) && p+16<size) {
            p+=16;
            e->instruction[p/16]=0;
        }
    }
    u8 all[16];
    memset(all,1,sizeof all);
    e->sampled=rsx_fp_texture_units(data,size);
    e->gamma=rsx_fp_texture_gamma_units(data,size,all);
    e->expand=rsx_fp_texture_expand_units(data,size,all);
    e->hash=0;
    return e;
}

static u32 mcla_fp_enabled(const u8* channels)
{
    __m128i inactive=_mm_cmpeq_epi8(_mm_loadu_si128((const __m128i*)channels),_mm_setzero_si128());
    return 65535u ^ (u32)_mm_movemask_epi8(inactive);
}

static u64 mcla_fp_key(mcla_fp_info* memo, const u8* data, u32 size, u64 seed)
{
    if (!memo) return rsx_fp_structural_hash(data,size,seed);
    if (!memo->hash || memo->seed != seed) {
        memo->seed=seed;
        memo->hash=rsx_fp_structural_hash(data,size,seed);
    }
    if (mcla_fp_mode==2 && memo->hash!=rsx_fp_structural_hash(data,size,seed)) {
        fprintf(stderr,"[display] Fragment program key mismatch\n");
        abort();
    }
    return memo->hash;
}
