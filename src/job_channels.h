#pragma once
#include <stdlib.h>

// Included only by the two specialized, synchronous SPURS job images.
// The SDK keeps these six parameters and three results on the SPU context.
// Commands, tag updates, mailbox operations and waits stay in the SDK.
static __declspec(thread) int mcla_latch_mode;

static __declspec(noinline) int mcla_check_latches(void) {
    const char* value=getenv("MCLA_JOB_LATCHES");
    const int slow=(value && *value=='0') || getenv("SPU_CHHIST") ||
        getenv("SPU_POLLTRACE") || getenv("SPU_PCSAMPLE") || getenv("MCLA_SHARED_MFC");
    mcla_latch_mode=slow ? -1 : 1;
    return !slow;
}

static __forceinline int mcla_job_latches(void) {
    return mcla_latch_mode ? mcla_latch_mode>0 : mcla_check_latches();
}

static __forceinline void mcla_job_write(spu_context* ctx, uint32_t ch, u128 value) {
    if (ch==MFC_LSA || ch==MFC_EAH || ch==MFC_EAL || ch==MFC_Size ||
        ch==MFC_TagID || ch==MFC_WrTagMask) {
        if (mcla_job_latches()) {
            const uint32_t v=value._u32[0];
            switch (ch) {
                case MFC_LSA:       ctx->mfc_lsa=v;      return;
                case MFC_EAH:       ctx->mfc_eah=v;      return;
                case MFC_EAL:       ctx->mfc_eal=v;      return;
                case MFC_Size:      ctx->mfc_size=v;     return;
                case MFC_TagID:     ctx->mfc_tag=v&31u;  return;
                case MFC_WrTagMask: ctx->mfc_tag_mask=v; return;
            }
        }
    }
    spu_wrch(ctx,ch,value);
}

static __forceinline u128 mcla_job_read(spu_context* ctx, uint32_t ch) {
    if ((ch==MFC_RdTagStat || ch==MFC_RdTagMask || ch==MFC_RdAtomicStat) &&
        !ctx->stop_request && mcla_job_latches()) {
        uint32_t v=ch==MFC_RdTagStat ? ctx->mfc_tag_status :
                   ch==MFC_RdTagMask ? ctx->mfc_tag_mask : ctx->atomic_stat;
        return spu_make_preferred_u32(v);
    }
    return spu_rdch(ctx,ch);
}

#define spu_wrch(ctx,ch,value) mcla_job_write((ctx),(ch),(value))
#define spu_rdch(ctx,ch) mcla_job_read((ctx),(ch))
