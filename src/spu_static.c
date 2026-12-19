// Only the content-keyed, statically generated SPU table may supply execution.
#include <stdio.h>
#include <stdlib.h>
#include "spu_interp.h"

uint32_t g_spu_pending_evt[3];
int g_spu_pending_evt_valid;
uint32_t g_spu_interp_last_pc;
uint64_t g_spu_interp_steps;
void spu_trace_call(uint32_t from, uint32_t to) { (void)from; (void)to; }
void spu_trace_dump(uint32_t pc) { fprintf(stderr, "[spu] last site %#x\n", pc); }

static _Noreturn void missing(const spu_context *ctx, uint32_t at, uint32_t stop) {
    fprintf(stderr, "[fatal] no AOT SPU block image=%d lsa=%#x stop=%#x\n",
            ctx ? ctx->image_id : -1, at, stop);
    fflush(NULL);
    _Exit(73);
}

uint32_t spu_interp_run(spu_context *ctx, uint32_t at) { missing(ctx, at, 0); }
uint32_t spu_interp_run_until(spu_context *ctx, uint32_t at, uint32_t stop) {
    missing(ctx, at, stop);
}
void spu_dispatch(spu_context *ctx, uint32_t at) {
    ctx->pc = at & 0x3fffcu;
    spu_lifted_fn entry = spu_lifted_lookup(ctx, ctx->pc);
    if (!entry) missing(ctx, ctx->pc, 0);
    entry(ctx);
}
