#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "spu_dma.h"

// Observe every fallback without issuing DMA or blocking on a mailbox.
static unsigned writes,reads,channel;
static u128 last;
static void spu_wrch(spu_context* ctx, uint32_t ch, u128 value) {
    (void)ctx;
    ++writes;
    channel=ch;
    last=value;
}
static u128 spu_rdch(spu_context* ctx, uint32_t ch) {
    (void)ctx;
    ++reads;
    channel=ch;
    return spu_make_preferred_u32(0x2537);
}
#include "job_channels.h"
#include "rsx_publish.h"

static uint32_t seed=0xa8f82076u;
static uint32_t next_u32(void) {
    seed^=seed<<13;
    seed^=seed>>17;
    seed^=seed<<5;
    return seed;
}

#define CHECK(x) do { if (!(x)) { fprintf(stderr,"Channel check failed on line %d\n",__LINE__); return 1; } } while (0)
#define TEST_WRITE(ch) do { \
    spu_wrch(&out,ch,v); \
    mfc_channel_write(NULL,&ref,ch,v._u32[0]); \
} while (0)
#define TEST_READ(ch) do { \
    u128 actual=spu_rdch(&out,ch); \
    u128 expected=spu_make_preferred_u32(mfc_channel_read(NULL,&ref,ch)); \
    CHECK(memcmp(&actual,&expected,16)==0); \
} while (0)

int main(void) {
    {
        __declspec(align(16)) uint8_t dst[368] = {0}, src[368];
        for (unsigned i = 0; i < sizeof src; ++i) src[i] = (uint8_t)(i + 1);
        const uint32_t ea = 0x11001280, job = 0xa58880;
        CHECK(!mcla_ring_span(ea + 2, 4) && !mcla_ring_span(ea, 3));
        CHECK(!mcla_ring_span(0x10fffffc, 4) && !mcla_ring_span(0x11100000, 4));
        CHECK(mcla_ring_span(0x110ffffc, 4) && !mcla_ring_span(0x110ffffc, 8));
        CHECK(!mcla_geometry_put(job, ea, dst, src, 352));
        CHECK(!mcla_geometry_put(0xa44a00, ea, dst, src, 4));
        CHECK(dst[0] == 0 && dst[4] == 0);
        for (unsigned kind = 0; kind < 2; ++kind) {
            uint32_t wait = __builtin_bswap32((kind ? 1 : 0x20000000) | 0x1280);
            memcpy(dst, &wait, sizeof wait);
            CHECK(!mcla_geometry_put(job, ea + 4, dst, src, 352));
            CHECK(mcla_geometry_put(job, ea, dst, src, 352));
            CHECK(!memcmp(dst, src, 352) && dst[352] == 0);
            CHECK(mcla_ring_read(dst) == 0x01020304);
        }
        CHECK(mcla_geometry_put(job, ea, dst, src + 4, 4));
        CHECK(mcla_ring_read(dst) == 0x05060708 && dst[4] == 5);
    }
    static spu_context out,ref;
    static const char* gates[]={
        "SPU_CHHIST","SPU_POLLTRACE","SPU_PCSAMPLE","MCLA_SHARED_MFC","MCLA_JOB_LATCHES"
    };
    for (unsigned i=0;i<sizeof(gates)/sizeof(gates[0]);++i) _putenv_s(gates[i],"");
    u128 v;
    for (int i=0;i<50000;++i) {
        for (int j=0;j<4;++j) v._u32[j]=next_u32();
        TEST_WRITE(MFC_LSA);
        v._u32[0]=next_u32();
        TEST_WRITE(MFC_EAH);
        v._u32[0]=next_u32();
        TEST_WRITE(MFC_EAL);
        v._u32[0]=next_u32();
        TEST_WRITE(MFC_Size);
        v._u32[0]=next_u32();
        TEST_WRITE(MFC_TagID);
        v._u32[0]=next_u32();
        TEST_WRITE(MFC_WrTagMask);
        out.mfc_tag_status=ref.mfc_tag_status=next_u32();
        out.atomic_stat=ref.atomic_stat=next_u32();
        TEST_READ(MFC_RdAtomicStat);
        TEST_READ(MFC_RdTagMask);
        TEST_READ(MFC_RdTagStat);
        CHECK(!writes && !reads);
        CHECK(out.mfc_lsa==ref.mfc_lsa && out.mfc_eah==ref.mfc_eah && out.mfc_eal==ref.mfc_eal);
        CHECK(out.mfc_size==ref.mfc_size && out.mfc_tag==ref.mfc_tag && out.mfc_tag_mask==ref.mfc_tag_mask);
    }
    CHECK(memcmp(&out,&ref,sizeof(out))==0);
    for (unsigned i=0;i<128;++i) {
        if (i!=MFC_LSA && i!=MFC_EAH && i!=MFC_EAL && i!=MFC_Size && i!=MFC_TagID && i!=MFC_WrTagMask) {
            writes=0;
            spu_wrch(&out,i,v);
            CHECK(writes==1 && channel==i && memcmp(&v,&last,16)==0);
        }
        if (i!=MFC_RdAtomicStat && i!=MFC_RdTagMask && i!=MFC_RdTagStat) {
            reads=0;
            CHECK(spu_rdch(&out,i)._u32[0]==0x2537);
            CHECK(reads==1 && channel==i);
        }
    }
    out.stop_request=1;
    CHECK(spu_rdch(&out,MFC_RdAtomicStat)._u32[0]==0x2537);
    out.stop_request=0;
    for (unsigned i=0;i<sizeof(gates)/sizeof(gates[0]);++i) {
        _putenv_s(gates[i],"0");
        mcla_latch_mode=0;
        reads=writes=0;
        spu_wrch(&out,MFC_TagID,v);
        CHECK(writes==1 && channel==MFC_TagID);
        CHECK(spu_rdch(&out,MFC_RdTagStat)._u32[0]==0x2537);
        CHECK(reads==1 && channel==MFC_RdTagStat);
        _putenv_s(gates[i],"");
    }
    puts("SPU job channels matched SDK latches and all fallback checks");
    return 0;
}
