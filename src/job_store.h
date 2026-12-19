// Included by the private SPURS job adapter. A geometry job has two
// alternating local stores, one of which may still be read by the PPU.
// Only rebuild pages written during the inactive store's previous use.
#pragma once

__declspec(thread) uint64_t mcla_written_pages;
static uint64_t mcla_pages[MCLA_CHAINS][2];
static __declspec(thread) int mcla_page_mode;

static void mcla_mark_bytes(uint32_t address, uint32_t length)
{
    if (!length) return;
    if (address >= SPU_LS_SIZE || length > SPU_LS_SIZE-address) {
        mcla_written_pages=UINT64_MAX;
        return;
    }
    uint32_t first=address>>12;
    uint32_t last=(address+length-1)>>12;
    mcla_written_pages|=(UINT64_MAX<<first)&(UINT64_MAX>>(63-last));
}

void mcla_job_transfer(uint32_t cmd, uint32_t lsa, uint32_t size)
{
    switch (cmd) {
        case 0x20: case 0x21: case 0x22: // DMA to main memory
        case 0xb0: case 0xb4: return;    // atomic store
        case 0xd0: mcla_mark_bytes(lsa & ~127u,128); return;
        case 0x40: case 0x41: case 0x42: mcla_mark_bytes(lsa,size); return;
        default: mcla_written_pages=UINT64_MAX;
    }
}

static void mcla_prepare_store(unsigned worker, unsigned page, uint8_t* ls,
                               unsigned image, unsigned address, unsigned bytes)
{
    if (!mcla_page_mode) {
        const char* option=ps3_env_once("MCLA_LS_RESET");
        mcla_page_mode=option && !strcmp(option,"0") ? 1 :
                       option && !strcmp(option,"verify") ? 3 : 2;
    }
#if MCLA_JOB_VECTOR
    const int eligible=mcla_page_mode!=1 && image==0xa58880 &&
                       address==image && bytes==0x11300;
#else
    const int eligible=0;
#endif
    uint64_t mask=mcla_pages[worker][page];
    mcla_pages[worker][page]=0;
    const uint8_t* binary=vm_base+address;
    if (!eligible || !mask || mask==UINT64_MAX) {
        memset(ls+bytes,0,SPU_LS_SIZE-bytes);
        memcpy(ls,binary,bytes);
    } else {
        while (mask) {
            const unsigned first=(unsigned)__builtin_ctzll(mask);
            const uint64_t following=~mask & (UINT64_MAX<<first);
            const unsigned limit=following ? (unsigned)__builtin_ctzll(following) : 64;
            unsigned start=first<<12, end=limit<<12;
            if (start<bytes) {
                unsigned next=end<bytes ? end : bytes;
                memcpy(ls+start,binary+start,next-start);
                start=next;
            }
            if (start<end) memset(ls+start,0,end-start);
            mask=limit==64 ? 0 : mask & (UINT64_MAX<<limit);
        }
        if (mcla_page_mode==3) {
            static const uint8_t zero[SPU_LS_SIZE]={0};
            if (memcmp(ls,binary,bytes) || memcmp(ls+bytes,zero,SPU_LS_SIZE-bytes)) {
                unsigned i=0;
                while (i<SPU_LS_SIZE && ls[i]==(i<bytes ? binary[i] : 0)) ++i;
                fprintf(stderr,"[SPURS] LS reset mismatch on worker %u at %#x\n",worker,i);
                abort();
            }
        }
    }
    // The job manager writes the control block at the start and the
    // descriptor plus job context in the last page. DMA data is marked
    // at the copy sites. Any different raw job invalidates this snapshot.
    mcla_written_pages=eligible ? (UINT64_C(1)<<63)|1 : UINT64_MAX;
}
