/* The RSX owner converts guest memory into draw-local storage. Pass
 * ownership of these buffers to one Vulkan recorder in FIFO order. No
 * pointers into guest RAM or into the mutable register file cross the
 * queue. All other operations on the backend drain the recorder first. */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <intrin.h>

enum { MCLA_DRAW_RING = 32 };
typedef struct mcla_draw_packet {
    u32 colors[RSX_BE_MAX_COLOR_TARGETS], count, depth, pipeline;
    u32 textures[RSX_BE_MAX_TEXTURES], vs_images[RSX_BE_MAX_VERTEX_TEXTURES];
    rsx_be_sampler_desc samplers[RSX_BE_MAX_TEXTURES], vs_samplers[RSX_BE_MAX_VERTEX_TEXTURES];
    u32 mask, vs_mask, sc[4], stencil, bits;
    float w,h,lo,hi,blend[4],slope,units;
    rsx_topology topology;
    u32 verts, stride, elements, fp_bytes;
    u8 *vb, *vp, *fp;
    u32 *ib;
    u64 vb_cap;
    u32 ib_cap, fp_cap;
} mcla_draw_packet;

typedef struct __declspec(align(64)) mcla_cursor {
    volatile long serial, waiting;
    HANDLE event;
} mcla_cursor;

static struct {
    mcla_cursor submitted, completed;
    HANDLE thread;
    volatile long stop;
    mcla_draw_packet draws[MCLA_DRAW_RING];
} mcla_recorder;

static void mcla_draw_execute(const mcla_draw_packet *p)
{
    const rsx_draw_backend *be=g.be;
    void *user=be->user;
    be->bind_targets(user,p->colors,p->count,p->depth);
    be->bind_pipeline(user,p->pipeline);
    be->bind_vs_constants(user,p->vp,ENG_VP_CB_BYTES);
    be->bind_ps_constants(user,p->fp,p->fp_bytes);
    be->bind_textures(user,p->textures,p->samplers,p->mask);
    be->bind_vertex_textures(user,p->vs_images,p->vs_samplers,p->vs_mask);
    be->set_viewport(user,0,0,p->w,p->h);
    be->set_scissor(user,p->sc[0],p->sc[1],p->sc[2],p->sc[3]);
    be->set_stencil_ref(user,p->stencil);
    if (be->set_depth_bounds) be->set_depth_bounds(user,p->lo,p->hi);
    if (be->set_blend_color) be->set_blend_color(user,p->blend);
    if (be->set_depth_bias) be->set_depth_bias(user,p->slope,p->units,p->bits);
    be->draw(user,p->topology,p->vb,p->verts,p->stride,p->elements ? p->ib : NULL,p->elements);
}

static u32 mcla_serial(mcla_cursor* c)
{
    return (u32)__atomic_load_n(&c->serial,__ATOMIC_ACQUIRE);
}

static void mcla_advance(mcla_cursor *c,u32 value)
{
    _InterlockedExchange(&c->serial,(long)value);
    if (__atomic_load_n(&c->waiting,__ATOMIC_ACQUIRE)) SetEvent(c->event);
}

static void mcla_cursor_wait(mcla_cursor *c,u32 previous)
{
    for (unsigned i=0;i<1400;++i) {
        if (mcla_serial(c)!=previous) return;
        _mm_pause();
    }
    _InterlockedExchange(&c->waiting,1);
    // Recheck the serial after arming. The event is a hint and a late
    // wake from the preceding iteration may still be pending.
    if (mcla_serial(c)==previous && !__atomic_load_n(&mcla_recorder.stop,__ATOMIC_ACQUIRE)) {
        if (WaitForSingleObject(c->event,INFINITE)!=WAIT_OBJECT_0) abort();
    }
    _InterlockedExchange(&c->waiting,0);
}

static DWORD WINAPI mcla_record_thread(void* unused)
{
    (void)unused;
    SetThreadDescription(GetCurrentThread(),L"MCLA Vulkan recorder");
    u32 current=0;
    for (;;) {
        if (current==mcla_serial(&mcla_recorder.submitted)) {
            if (__atomic_load_n(&mcla_recorder.stop,__ATOMIC_ACQUIRE)) return 0;
            mcla_cursor_wait(&mcla_recorder.submitted,current);
            continue;
        }
        mcla_draw_execute(&mcla_recorder.draws[current % MCLA_DRAW_RING]);
        mcla_advance(&mcla_recorder.completed,++current);
    }
}

void mcla_draw_sync(void)
{
    if (!mcla_recorder.thread) return;
    const u32 goal=mcla_serial(&mcla_recorder.submitted);
    for (;;) {
        u32 done=mcla_serial(&mcla_recorder.completed);
        if (done==goal) return;
        mcla_cursor_wait(&mcla_recorder.completed,done);
    }
}

static void mcla_draw_close(void)
{
    if (mcla_recorder.thread) {
        mcla_draw_sync();
        _InterlockedExchange(&mcla_recorder.stop,1);
        SetEvent(mcla_recorder.submitted.event);
        if (WaitForSingleObject(mcla_recorder.thread,INFINITE)!=WAIT_OBJECT_0) abort();
        CloseHandle(mcla_recorder.thread);
    }
    if (mcla_recorder.submitted.event) CloseHandle(mcla_recorder.submitted.event);
    if (mcla_recorder.completed.event) CloseHandle(mcla_recorder.completed.event);
    for (unsigned i=0;i<MCLA_DRAW_RING;++i) {
        mcla_draw_packet *p=&mcla_recorder.draws[i];
        free(p->vb); free(p->ib); free(p->vp); free(p->fp);
    }
    memset(&mcla_recorder,0,sizeof mcla_recorder);
}

static void mcla_draw_open(void)
{
    const char* flag=getenv("MCLA_VK_RECORD");
    if (!flag || strcmp(flag,"1")) return;
    for (unsigned i=0;i<MCLA_DRAW_RING;++i) {
        mcla_recorder.draws[i].vp=(u8*)calloc(1,ENG_VP_CB_BYTES);
        if (!mcla_recorder.draws[i].vp) { mcla_draw_close(); return; }
    }
    mcla_recorder.submitted.event=CreateEventW(NULL,FALSE,FALSE,NULL);
    mcla_recorder.completed.event=CreateEventW(NULL,FALSE,FALSE,NULL);
    if (mcla_recorder.submitted.event && mcla_recorder.completed.event)
        mcla_recorder.thread=CreateThread(NULL,4u<<20,mcla_record_thread,NULL,
                                        STACK_SIZE_PARAM_IS_A_RESERVATION,NULL);
    if (!mcla_recorder.thread) mcla_draw_close();
    else fprintf(stderr,"[display] dedicated Vulkan recorder, %u draw slots\n",MCLA_DRAW_RING);
}

static mcla_draw_packet* mcla_draw_begin(void)
{
    const u32 next=mcla_serial(&mcla_recorder.submitted);
    for (;;) {
        u32 done=mcla_serial(&mcla_recorder.completed);
        if (next-done<MCLA_DRAW_RING) return &mcla_recorder.draws[next % MCLA_DRAW_RING];
        mcla_cursor_wait(&mcla_recorder.completed,done);
    }
}

static void mcla_draw_commit(mcla_draw_packet* p)
{
    if (!mcla_recorder.thread) {
        p->vb=dc.verts; p->ib=g.indices; p->vp=g.vp_cb; p->fp=g.fp_cb;
        mcla_draw_execute(p);
        p->vb=p->vp=p->fp=NULL;
        p->ib=NULL;
        return;
    }
    // Recycle only storage that has been retired by the Vulkan worker.
#define MCLA_EXCHANGE(type,a,b) do { type temp=(a); (a)=(b); (b)=temp; } while (0)
    MCLA_EXCHANGE(u8*,p->vb,dc.verts);
    MCLA_EXCHANGE(u64,p->vb_cap,dc.verts_cap);
    MCLA_EXCHANGE(u32*,p->ib,g.indices);
    MCLA_EXCHANGE(u32,p->ib_cap,g.index_cap);
    MCLA_EXCHANGE(u8*,p->vp,g.vp_cb);
    MCLA_EXCHANGE(u8*,p->fp,g.fp_cb);
    MCLA_EXCHANGE(u32,p->fp_cap,g.fp_cb_cap);
#undef MCLA_EXCHANGE
    mcla_advance(&mcla_recorder.submitted,mcla_serial(&mcla_recorder.submitted)+1);
}
