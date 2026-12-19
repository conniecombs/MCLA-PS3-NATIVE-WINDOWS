#pragma once
#include "mp3.h"

// Called from just the two MP3 requests in the lifted Multistream worker.
// r92 is the cursor in the DMA window, r103 its total extent. A successful
// call returns a local-store pointer. Output planes have a 4096-byte stride.
static inline void mcla_mp3_call(spu_context* ctx, uint32_t continuation) {
    const uint32_t cursor = ctx->gpr[92]._u32[0];
    const uint32_t length = ctx->gpr[103]._u32[0];
    const MclaMp3Call call = {
        ctx->gpr[3]._u32[0], ctx->gpr[4]._u32[0], ctx->gpr[5]._u32[0],
        ctx->gpr[6]._u32[0], ctx->gpr[12]._u32[0],
        length > cursor ? length - cursor : 0
    };
    ctx->gpr[0] = spu_link(continuation);
    ctx->gpr[3] = spu_pref_u32(mcla_mp3_decode(ctx->ls, &call));
}
