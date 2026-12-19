#define MCLA_TEST_VMX
#include "ppu_vector.h"
#include <cstdint>
#include <cstdio>

// Differential checks use the unmodified pinned helpers as the reference.
// Use arbitrary float bit patterns as well as exact cancellation and
// values just below and above the normal range, in both NJ modes.
int main()
{
    constexpr uint32_t edges[]={
        0,0x80000000,1,0x80000001,0x7fffff,0x807fffff,0x800000,0x80800000,
        0x3f800000,0xbf800000,0x3f800001,0x3f7fffff,0x7f7fffff,0xff7fffff,
        0x7f800000,0xff800000,0x7f800001,0x7fc00000,0xffe01234,0x3f000000
    };
    uint32_t seed=0x420b1u;
    auto random=[&seed]() {
        seed^=seed<<13;
        seed^=seed>>17;
        return seed^=seed<<5;
    };
    for (unsigned test=0; test<100000; ++test) {
        uint8_t inputs[3][16], expected[16], work[4][16];
        for (unsigned source=0; source<3; ++source) {
            for (unsigned lane=0; lane<4; ++lane) {
                unsigned divisor=source==0 ? 1 : source==1 ? 20 : 400;
                uint32_t value=test<8000 ? edges[(test/divisor+lane)%20] : random();
                vmx_sw(inputs[source],lane,value);
            }
        }
        for (unsigned nj=0; nj<2; ++nj) {
            const unsigned vscr=(nj<<16)|1;
            for (unsigned mode=0; mode<2; ++mode) {
                auto reference=mode ? vmx_vnmsubfp : vmx_vmaddfp;
                auto candidate=mode ? mcla_vmx_fused<true> : mcla_vmx_fused<false>;
                reference(expected,inputs[0],inputs[1],inputs[2],vscr);
                for (unsigned dst=0; dst<4; ++dst) {
                    memcpy(work,inputs,sizeof inputs);
                    candidate(work[dst],work[0],work[1],work[2],vscr);
                    if (memcmp(work[dst],expected,16)) {
                        std::fprintf(stderr,"VMX mismatch at test %u, NJ %u, op %u, destination %u\n",
                                     test,nj,mode,dst);
                        return 1;
                    }
                }
            }
        }
    }
    std::puts("VMX passed 1600000 vector comparisons.");
}
