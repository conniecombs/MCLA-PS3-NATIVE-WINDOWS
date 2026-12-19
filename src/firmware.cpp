#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <cstdint>
#include "pools.h"
#include <cstdio>
#include "ppu_recomp.h"

extern "C" void ps3_hle_register_ctx(uint32_t, const char*, void(*)(ppu_context*));

namespace {
using U = uint32_t;
mcla::Pools pools;
void memory_pool(ppu_context *c) {
    U out = U(c->gpr[3]), id = 0;
    if (!out || (out & 3)) { c->gpr[3] = 0x8001000d; return; }
    auto result = pools.create(U(c->gpr[4]), c->gpr[5], c->gpr[6], c->gpr[7], id);
    if (!result) vm_write32(out, id);
    c->gpr[3] = result;
}
void ls_pattern(ppu_context *c) {
    U out = U(c->gpr[3]);
    std::array<U,4> words;
    if (!out) { c->gpr[3] = 0x80410911; return; }
    if (out & 15) { c->gpr[3] = 0x80410910; return; }
    if (!mcla::ls_pattern(U(c->gpr[4]), U(c->gpr[5]), words)) {
        c->gpr[3] = 0x80410902;
        return;
    }
    for (U i=0; i<4; ++i) vm_write32(out+i*4,words[i]);
    c->gpr[3] = 0;
}
void ip_parse(ppu_context *c) {
    U family = U(c->gpr[3]), src = U(c->gpr[4]), dst = U(c->gpr[5]);
    int win_family = family == 2 ? AF_INET : family == 28 ? AF_INET6 : AF_UNSPEC;
    c->gpr[3] = UINT64_MAX;
    if (!src || !dst || src > UINT32_MAX-64 || dst > UINT32_MAX-16 || !win_family) return;
    char input[65]{};
    memcpy(input, vm_base+src, 64);
    IN6_ADDR raw{};
    int status = InetPtonA(win_family,input,&raw);
    if (status == 1) memcpy(vm_base+dst,&raw,family==2 ? 4 : 16);
    c->gpr[3] = int64_t(status);
}

// The SDK's static job dispatcher terminates at an invalid dispatch regardless
// of the guest preference. Record the preference here, including the call site.
void set_job_error_policy(ppu_context *ctx) {
    auto attr = static_cast<uint32_t>(ctx->gpr[3]);
    auto halt = static_cast<uint8_t>(ctx->gpr[4]) != 0;
    if (!attr || (attr & 7)) {
        ctx->gpr[3] = attr ? 0x80410a10u : 0x80410a11u;
        return;
    }
    fprintf(stderr,"[spurs] chain attr=%#x haltOnError=%d lr=%#x (AOT misses always stop)\n",
            attr, int(halt), static_cast<uint32_t>(ctx->lr));
    ctx->gpr[3] = 0;
}
}

void install_title_hle() {
    ps3_hle_register_ctx(0x9197915f,"cellSpursTaskGenerateLsPattern",ls_pattern);
    ps3_hle_register_ctx(0x8af3825e,"inet_pton",ip_parse);
    ps3_hle_register_ctx(0xca9a60bf,"sys_mempool_create",memory_pool);
    ps3_hle_register_ctx(0x05c65656,"sys_mempool_try_allocate_block",
        [](ppu_context *c){ c->gpr[3] = pools.take(U(c->gpr[3])); });
    ps3_hle_register_ctx(0x608212fc,"sys_mempool_free_block",
        [](ppu_context *c){ c->gpr[3] = pools.give(U(c->gpr[3]),U(c->gpr[4])); });
    ps3_hle_register_ctx(0x9d3c0f81,"sys_mempool_destroy",
        [](ppu_context *c){ c->gpr[3] = pools.destroy(U(c->gpr[3])); });
    ps3_hle_register_ctx(0xbb68d76e, "cellSpursJobChainAttributeSetHaltOnError",set_job_error_policy);
}
