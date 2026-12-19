"""Private SDK edits for fixed Windows workers and chain-specific local storage."""


def one(src, old, new):
    if src.count(old) != 1:
        raise RuntimeError('Unexpected SDK around ' + old[:60])
    return src.replace(old,new)


def channels(src):
    src=one(src, """        if (channel == MFC_Cmd && spu_mfc_atomic(ctx, v))
            return;""", """        if (channel == MFC_Cmd) {
            extern void mcla_edge_before_dma(void), mcla_edge_reserved(void);
            int edge=ctx->image_id==0xa58880;
            if (edge) {
                extern void mcla_job_transfer(uint32_t,uint32_t,uint32_t);
                mcla_job_transfer(v,ctx->mfc_lsa,ctx->mfc_size);
                mcla_edge_before_dma();
            }
            if (spu_mfc_atomic(ctx, v)) {
                // The geometry allocator advances its output cursor with
                // an unconditional atomic store (status 2). Consecutive
                // reservations must be ordered even on faster host cores.
                if (edge && v==MFC_PUTLLUC_CMD && ctx->atomic_stat==2 && ctx->mfc_lsa==0x11280)
                    mcla_edge_reserved();
                return;
            }
        }""")
    # A chain job runs to completion on a single thread. Keep its DMA
    # queue off the shared registry. Background tasks and nested contexts
    # still use the SDK registry, including its lifetime rules.
    anchor = "static mfc_engine* mfc_for(spu_context* ctx)\n{"
    src = one(src, anchor, """static SPU_TLS struct {
    spu_context *owner;
    mfc_engine queue;
} mcla_job_mfc;
void mcla_private_mfc(spu_context *ctx) {
    if (mcla_job_mfc.owner) return;
    mfc_engine_init(&mcla_job_mfc.queue);
    mcla_job_mfc.owner=ctx;
}

""" + anchor + """
    if (ctx && ctx==mcla_job_mfc.owner) return &mcla_job_mfc.queue;""")
    release = "void spu_mfc_release(spu_context* ctx)\n{"
    return one(src, release, release + """
    if (ctx==mcla_job_mfc.owner) {
        mcla_job_mfc.owner=NULL;
        return;
    }""")


def jobs(src):
    # Each worker builds the DMA lists directly in its own aligned LS.
    src=one(src,'    spu_context ctx;\n    spu_context_init(&ctx, 0);','')
    src=one(src,'    uint8_t* ls = (uint8_t*)calloc(1, SPU_LS_SIZE);\n    if (!ls) return -1;',
        '''    spu_context ctx;
    // The stack-resident default array is unused by chain jobs. Write to
    // the inactive page directly and publish only after the job completes.
    memset(&ctx,0,offsetof(spu_context,ls_store));
    memset(&ctx.ls,0,sizeof(ctx)-offsetof(spu_context,ls));
    ctx.status=SPU_STATUS_STOPPED;
    unsigned iworker=mcla_worker_index;
    unsigned page=1-(snapshots[iworker]&1);
    uint8_t* ls=ctx.ls=completed[iworker][page];
    mcla_prepare_store(iworker,page,ls,image_id,ea_bin,size_bin);''')
    src=one(src,'    memcpy(ls, vm_base + ea_bin, size_bin);','')
    for offset in ('io_cur','p'):
        copy=f'        memcpy(ls + {offset}, vm_base + eal, sz);'
        src=one(src,copy,copy+f'\n        mcla_mark_bytes({offset},sz);')
    src=one(src,'    memcpy(ctx.ls, ls, SPU_LS_SIZE);','')
    src=one(src,'    free(ls);','')
    # Retain the last completed LS per chain for sys_spu_thread_read_ls.
    begin=src.index("static uint8_t  s_job_ls[")
    end=src.index("\n}",src.index("const uint8_t* spurs_job_ls_for_handle(",begin))+2
    src=src[:begin]+r'''
#define MCLA_CHAINS (32 * 6)
#include "job_store.h"
static __declspec(align(64)) uint8_t completed[MCLA_CHAINS][2][SPU_LS_SIZE];
static volatile long snapshots[MCLA_CHAINS];
static volatile long handles[MCLA_CHAINS];
__declspec(thread) unsigned mcla_worker_index;
void mcla_bind_worker(unsigned i, uint32_t chain) {
    mcla_worker_index=i;
    _InterlockedExchange(handles+i,(long)chain);
}
const uint8_t* spurs_job_ls_for_handle(uint32_t handle) {
    if (!handle) return NULL;
    for (int i=0; i<MCLA_CHAINS; ++i) {
        if ((uint32_t)handles[i]!=handle) continue;
        long current=_InterlockedCompareExchange(snapshots+i,0,0);
        return current ? completed[i][current&1] : NULL;
    }
    return NULL;
}
static void mcla_publish_ls(void) {
    unsigned i=mcla_worker_index;
    long next=(snapshots[i]&1)+1;
    mcla_pages[i][next&1]=mcla_written_pages;
    _InterlockedExchange(snapshots+i,next);
}
''' +src[end:]
    src=one(src,'    memcpy(s_job_ls, ctx.ls, SPU_LS_SIZE);','    mcla_publish_ls();')
    src=one(src,'    s_job_ls_valid = 1;','')
    src=one(src,'    { extern void spu_mfc_release(spu_context*); spu_mfc_release(&ctx); }','')
    return '#include <intrin.h>\n#include <stddef.h>\n'+src


def pool(src):
    src=one(src,'static void jc_execute(int slot)',
            '#if MAX_JOBCHAINS != 32\n#error Update the per-chain storage limits.\n#endif\n'
            '#include "edge.h"\nstatic void jc_execute(int slot)')
    src=one(src,'            int idx = jobs++;','''            int span=mcla_edge_jobs(slot,pc,(u32)cmd,jobs);
            if (span) {
                jobs+=span;
                pc+=8u*(u32)span;
                idle_pc=pc;
                idle=0;
                continue;
            }
            int idx = jobs++;''')
    # A coalesced SDK kick schedules a chain only when it transitions from
    # idle to running. Each auto-reset event has a single resident consumer.
    start=src.index('            HANDLE th = CreateThread(',src.index('static s32 jc_start('))
    end=src.index('            else s_jobchains[i].running = 0;',start)
    src=src[:start]+r'''
            if (!mcla_schedule(i)) {
                _InterlockedExchange(&s_jobchains[i].running,0);
                fprintf(stderr,"[fatal] Failed to schedule SPURS chain %u\n",i);
                return (s32)0x80410a01;
            }
''' +src[end+len('            else s_jobchains[i].running = 0;'):]
    marker='static s32 jc_start('
    src=one(src,marker,r'''
static HANDLE chain_ready[MAX_JOBCHAINS];
static DWORD WINAPI mcla_worker(LPVOID arg)
{
    int i=(int)(intptr_t)arg;
    extern void mcla_bind_worker(unsigned,uint32_t);
    ps3_thread_name("SPURS chain %d",i);
    for (;;) {
        if (WaitForSingleObject(chain_ready[i],INFINITE) != WAIT_OBJECT_0) return 1;
        mcla_bind_worker(i,s_jobchains[i].jc_ea);
        jc_thread(arg);
    }
}

static int mcla_schedule(int i) {
    if (!chain_ready[i]) {
        HANDLE wake=CreateEventW(NULL,FALSE,FALSE,NULL);
        if (!wake) return 0;
        chain_ready[i]=wake;
        HANDLE thread=CreateThread(NULL,4u<<20,mcla_worker,(LPVOID)(intptr_t)i,
                                   STACK_SIZE_PARAM_IS_A_RESERVATION,NULL);
        if (!thread) { CloseHandle(wake); chain_ready[i]=NULL; return 0; }
        CloseHandle(thread);
    }
    return SetEvent(chain_ready[i])!=0;
}

'''+marker)
    src=one(src,'    ps3_thread_name("spurs jc %d", slot);','')
    src=one(src,'            { extern u32 g_spurs_job_ls_handle; g_spurs_job_ls_handle = jc_ea; }','')
    src=one(src,'            printf("[cellSpurs] CreateTask(id=', '            if (ps3_log_verbose()) printf("[cellSpurs] CreateTask(id=')
    src=one(src,'    printf("[cellSpurs] _SendSignal(', '    if (ps3_log_verbose()) printf("[cellSpurs] _SendSignal(')
    return src
