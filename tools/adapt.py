"""Construct private build-tree source variants of the pinned dependency."""
from pathlib import Path
import sys

def unique(text, key, replacement):
    if text.count(key) != 1:
        raise RuntimeError(f'Incompatible SDK snapshot at {key!r}')
    return text.replace(key, replacement)

def write(dst, contents):
    data = contents.encode('utf-8')
    if not dst.exists() or dst.read_bytes() != data:
        dst.write_bytes(data)

def adapt(sdk, output):
    output.mkdir(exist_ok=True, parents=True)
    def get(p):
        return (sdk / p).read_text(encoding='utf-8')
    loader = get('runtime/ppu/ppu_loader.cpp')
    loader = unique(loader, '        if (!c) continue;\n        fprintf(stderr, "[WATCHDOG]',
              '''        if (!c) continue;
        if ((unsigned)c->thread_id == 5 || (unsigned)c->thread_id == 1) {
            auto ea = (uint32_t)c->gpr[31];
            if (ea < 0x1000000 && ea > 0x10000) {
                fprintf(stderr,"[thread] tid=%u ea=%08x binary=%08x type=%08x flag=%016llx\\n",
                    (unsigned)c->thread_id,ea,vm_read32(ea+4),vm_read32(ea+0x2c),
                    (unsigned long long)vm_read64(ea+0xf8));
            }
        }
        fprintf(stderr, "[WATCHDOG]''')
    # Validate the full host pointer span before adding a stack slot offset.
    # A transient 0xffffffff back-chain value is common while sampling workers.
    loader = unique(loader, 'if (prev <= f || !ppu_dump_readable(',
                    'if (prev <= f || prev > UINT32_MAX-23u || !ppu_dump_readable(')
    loader = unique(loader, 'i<24 && ppu_dump_readable(sp+i*4,4)',
                    'i<24 && sp <= UINT32_MAX-4u*i-3u && ppu_dump_readable(sp+i*4,4)')
    loader = loader.replace('uint32_t a = sp + i*4; if (!ppu_dump_readable(a,4))',
                    'uint32_t a = sp + i*4; if (a < sp || !ppu_dump_readable(a,4))')
    start = loader.index('FILE* f = fopen(', loader.index('uint32_t ppu_load_elf('))
    end = loader.index('if (sz < 64', start)
    write(output / 'ppu_loader.cpp', loader[:start] + '''
    long sz = 0;
    extern unsigned char* mcla_image(long*);
    auto* file = mcla_image(&sz);
    if (!file) return 0;
    ''' + loader[end:])
    spu = get('runtime/spu/spu_channels.c')
    start = spu.index('static int spu_smc_microstep(')
    end = spu.index('void spu_indirect_branch(', start)
    spu = spu[:start] + spu[end:]
    spu = unique(spu, 'if (spu_smc_microstep(ctx))\n        return;',
                 'spu_interp_run_until(ctx, ctx->pc, ctx->drain_ret_pc); return;')
    import workers
    # Keep the SDK's coherence checks and completion hooks on both sides
    # of the copy. Reserved lines use the original locked transfer.
    dma = get('runtime/spu/spu_dma.h')
    dma = unique(dma, """            } else {
                memcpy(ea_ptr, ls_ptr, size);
                for (uint32_t a = a0; ; a += 128u) {""",
                 """            } else {
                if (!mcla_geometry_put(spu->image_id, (uint32_t)ea, ea_ptr, ls_ptr, size))
                    memcpy(ea_ptr, ls_ptr, size);
                for (uint32_t a = a0; ; a += 128u) {""")
    write(output / 'mcla_dma.h', '#include "rsx_publish.h"\n' + dma)
    spu = unique(spu, '#include "spu_dma.h"', '#include "mcla_dma.h"')
    write(output / 'spu_channels.c', workers.channels(spu))
    # Only enable the common draw engine and its Vulkan implementation.
    live = get('libs/video/rsx_live_draw.c').replace('#if !defined(_WIN32)', '#if 1', 1)
    write(output / 'rsx_live_draw.c', live)
    sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
    from analysis.spurs import adapt_spurs, adapt_lv2
    from guards import adapt_guards
    import signals, task_pool
    write(output / 'spu_workload.c', task_pool.adapt(get('runtime/spu/spu_workload.c')))
    spurs = adapt_spurs(adapt_guards(get('libs/spurs/cellSpurs.c')))
    write(output / 'cellSpurs.c',unique(signals.integrate(workers.pool(spurs)),'static __declspec(thread) u32 mcla_job_owner;',
                                         '__declspec(thread) u32 mcla_job_owner;'))
    # The game manages a pool of 1,024 semaphore handles. The SDK defaults
    # to 256, so later worker waits receive null handles and spin. Leave
    # room for services outside that pool. Both users include this local
    # header, keeping the array declaration and its definition identical.
    sem = unique(get('runtime/syscalls/sys_semaphore.h'),
                 '#define SYS_SEMAPHORE_MAX  256', '#define SYS_SEMAPHORE_MAX  2048')
    write(output / 'mcla_semaphore.h', sem)
    def with_semaphores(text):
        return unique(text, '#include "sys_semaphore.h"', '#include "mcla_semaphore.h"')
    sem_src = with_semaphores(get('runtime/syscalls/sys_semaphore.c'))
    sem_src = unique(sem_src, '    if (slot < 0) {', r'''    if (slot < 0) {
        fprintf(stderr, "[sync] Out of semaphore slots (%u)\n", SYS_SEMAPHORE_MAX);''')
    sem_src = unique(sem_src, '    uint32_t sem_id = (uint32_t)(slot + 1);',
                     r'''    uint32_t sem_id = (uint32_t)(slot + 1);
    if (sem_id == 257)
        fprintf(stderr, "[sync] Semaphore 257 allocated, capacity %u\n", SYS_SEMAPHORE_MAX);''')
    write(output / 'sys_semaphore.c', sem_src)
    write(output / 'lv2_register.c', with_semaphores(adapt_lv2(get('runtime/syscalls/lv2_register.c'))))
    jobs = get('runtime/spu/spurs_job.c')
    # RAGE's job CRT uses a null output pointer to distinguish an in-place
    # DMA list from a separate output list. A phantom list shifts every
    # following parameter by one 64-bit slot (notably shapetestspu).
    jobs = unique(jobs, 'if (use_io && !out_ls) out_ls = io_ls;',
                  'if (!size_out) out_ls = 0; (void)use_io;')
    jobs = unique(jobs,'    spu_run_with_halt(entry, &ctx);', r"""
    // All 14 raw job CRTs use an absolute kernel read for worker ID.
    // Code at this LS offset was translated ahead of time and is never
    // fetched from here. Leave the scheduler's data where the job expects it.
    {
        extern __declspec(thread) uint32_t mcla_job_owner;
        ls32(ctx.ls,0x1c0,0);
        ls32(ctx.ls,0x1c4,mcla_job_owner);
        ls32(ctx.ls,0x1c8,g_spurs_job_spu_num);
        ls32(ctx.ls,0x1cc,JOB_DMA_TAG);
    }
    const char* selector = ps3_env_once("MCLA_JOB");
    int selected = selector && strtoul(selector,NULL,0)==(unsigned)image_id;
    int verbose=selected && ps3_env_once("MCLA_JOB_VERBOSE");
    static __declspec(thread) unsigned char* snapshot;
    if (verbose) {
        if (!snapshot) snapshot=(unsigned char*)malloc(SPU_LS_SIZE);
        if (snapshot) memcpy(snapshot,ctx.ls,SPU_LS_SIZE);
        static unsigned number;
        fprintf(stderr,"[job] run=%u image=%x ea=%08x in=%#x out=%#x scratch=%#x sp=%#x ctx=%#x desc=%#x\n",
                ++number,image_id,job_ea,io_ls,out_ls,s_ls,sp,ctx_ls,desc_ls);
        if (number == 1) {
            FILE *f = fopen("job_entry.bin","wb");
            if (f) { fwrite(ctx.ls,1,SPU_LS_SIZE,f); fclose(f); }
            for (uint32_t i=0; i<dsz; i+=16) {
                fprintf(stderr, "[job] +%02x  %08x %08x %08x %08x\n", i,
                        g32(job_ea+i),g32(job_ea+i+4),g32(job_ea+i+8),g32(job_ea+i+12));
            }
        }
    }
#if MCLA_JOB_VECTOR
    extern int mcla_vector_jobs;
    extern void mcla_dsp_enter(void), mcla_dsp_leave(void);
    int vector_job=0;
    switch (image_id) {
        case 0xa58880: case 0xa44a00:
            vector_job=mcla_vector_jobs;
            break;
        case 0xa41800: case 0xa69c00: case 0xa71200: case 0xa85080:
        case 0xa8dd00: case 0xa8ef00: case 0xa94100: case 0xaad880:
        case 0xaae900: case 0xabc400: case 0xae2d00: case 0xae3680:
            vector_job=mcla_vector_jobs && !ps3_env_once("MCLA_SCALAR_BACKGROUND");
            break;
    }
    if (vector_job) mcla_dsp_enter();
#endif
    // The synchronous chain job and its DMA state have identical lifetimes.
    if (!ps3_env_once("SPU_PCSAMPLE") && !ps3_env_once("MCLA_SHARED_MFC")) {
        extern void mcla_private_mfc(spu_context *);
        mcla_private_mfc(&ctx);
    }
    spu_run_with_halt(entry, &ctx);
#if MCLA_JOB_VECTOR
    if (vector_job) mcla_dsp_leave();
#endif
    if (verbose || (selected && ctx.pc != 0x3ff00u)) {
        if (ctx.pc != 0x3ff00u) {
            static unsigned saved;
            fprintf(stderr,"[halt] image=%x ea=%x pc=%x lr=%x r3=%x r4=%x r5=%x r6=%x\n",
                     image_id,job_ea,ctx.pc,ctx.gpr[0]._u32[0],ctx.gpr[3]._u32[0],
                     ctx.gpr[4]._u32[0],ctx.gpr[5]._u32[0],ctx.gpr[6]._u32[0]);
            if (++saved<=3) {
                char name[60]; snprintf(name,sizeof name,"halt-%u.bin",saved);
                FILE *f = fopen(name,"wb");
                if (f) { fwrite(ctx.ls,1,SPU_LS_SIZE,f); fwrite(ctx.gpr,1,sizeof ctx.gpr,f); fclose(f); }
                snprintf(name,sizeof name,"before-%u.bin",saved);
                f = fopen(name,"wb");
                if (f) { if (snapshot) fwrite(snapshot,1,SPU_LS_SIZE,f); fclose(f); }
            }
        }
        static int once;
        if (!once++) {
            FILE *f = fopen("job_exit.bin","wb");
            if (f) { fwrite(ctx.ls,1,SPU_LS_SIZE,f); fclose(f); }
        }
        fprintf(stderr,"[job] pc=%#x stop=%x ea=%08x flag=%016llx\n",
                ctx.pc,ctx.stop_code,job_ea,(unsigned long long)g64(job_ea+0xf8));
    }
    """)
    write(output / 'spurs_job.c',workers.jobs(jobs))
    renderer = get('libs/video/rsx_vulkan_backend.c')
    renderer = unique(renderer, 'static void vk_dump_ppm(const unsigned char* rgba)',
        '''static inline uint64_t rsx_present_thread_now(void) {
    LARGE_INTEGER counter, frequency;
    QueryPerformanceCounter(&counter);
    QueryPerformanceFrequency(&frequency);
    return (uint64_t)(counter.QuadPart / frequency.QuadPart) * 1000000000ull +
           1000000000ull * (counter.QuadPart % frequency.QuadPart) / frequency.QuadPart;
}
static void vk_dump_ppm(const unsigned char* rgba)''')
    start = renderer.index('    FILE* f = fopen(s_vk.dump_path,')
    end = renderer.index('\n}',start)
    renderer = renderer[:start] + '''    extern void mcla_capture(const unsigned char*, u32, u32, u32);
    mcla_capture(rgba,s_vk.width,s_vk.height,s_vk.presented);''' + renderer[end:]
    write(output / 'rsx_vulkan_backend.c', renderer)

if __name__ == '__main__':
    adapt(*map(Path, sys.argv[1:]))
