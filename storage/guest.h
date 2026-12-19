#pragma once
#include "ppu_context.h"
#include "ps3emu/error_codes.h"
#include "ps3emu/guest_call.h"
#include <cstring>
#include <string>

extern "C" {
extern uint8_t* vm_base;
extern uint32_t ppu_vm_size;
void ps3_hle_register_ctx(uint32_t, const char*, void (*)(ppu_context*));
}

namespace storage {

inline bool valid(uint32_t address, size_t count) {
    const uint64_t end = ppu_vm_size ? ppu_vm_size : (1ULL << 32);
    return vm_base && address && address < end && count <= end - address;
}

inline void result(ppu_context* ctx, int32_t status) {
    ctx->gpr[3] = static_cast<uint64_t>(static_cast<int64_t>(status));
}

void cache_mount(ppu_context* ctx);
void install_saves();

}  // namespace storage
