// Included by the private SPURS adapter after the job/guard primitives.
// A guarded geometry list owns at most 128 distinct 256-byte descriptors.
// The title allocates a separate output ring and GPU label for each of
// SPUs 2 and 3. Each consumer writes its own ring in command order.
// Rejoin before NEXT, SYNC, a different image or the chain's guard release.
#pragma once

extern int mcla_parallel_edge;
extern int mcla_geometry_workers;
extern void mcla_bind_worker(unsigned, uint32_t);
extern void spurs_job_set_spu_num(uint32_t);

typedef struct mcla_edge_assistant {
    HANDLE ready, finished;
    unsigned worker;
} mcla_edge_assistant;

typedef struct mcla_edge_batch {
    mcla_edge_assistant assistants[5];
    u32 owner, chain, address;
    int base_index, count, active;
    volatile long claim;
    volatile long turn[2];
    int disabled;
} mcla_edge_batch;

static mcla_edge_batch mcla_batches[MAX_JOBCHAINS];
static __declspec(thread) volatile long *mcla_ring;
static __declspec(thread) long mcla_ticket;
static __declspec(thread) int mcla_holding;

// The only work allowed ahead of a ring's preceding descriptor is
// staging the read-only input and computing in a private local store.
// Keep ring reservations ordered. The job owns its output range as soon
// as the atomic cursor store completes. Other transfers then target disjoint
// buffers, and all jobs still finish before the list is released.
void mcla_edge_before_dma(void) {
    if (!mcla_ring || mcla_holding) return;
    for (unsigned spins=0; __atomic_load_n(mcla_ring,__ATOMIC_ACQUIRE)!=mcla_ticket; ++spins) {
        if (spins<500) _mm_pause();
        else SwitchToThread();
    }
    mcla_holding=1;
}

void mcla_edge_reserved(void) {
    if (!mcla_ring) return;
    __atomic_store_n(mcla_ring,mcla_ticket+2,__ATOMIC_RELEASE);
    mcla_ring=NULL;
    mcla_holding=0;
}

static void mcla_edge_consume(mcla_edge_batch *b) {
    for (;;) {
        long i=_InterlockedIncrement(&b->claim)-1;
        if (i>=b->count) break;
        int index=b->base_index+i;
        if (b->active>2) {
            spurs_job_set_spu_num(2+(i&1));
            mcla_ticket=i;
            mcla_ring=&b->turn[i&1];
        }
        jc_run_one_job(b->address+(u32)i*256u,index,256);
        if (b->active>2) {
            mcla_edge_before_dma(); // A culled job can return with no transfer.
            mcla_edge_reserved();
        }
        jc_signal_done(b->chain,index);
    }
}

static DWORD WINAPI mcla_edge_assist(void *arg) {
    mcla_edge_assistant *a=(mcla_edge_assistant*)arg;
    mcla_edge_batch *b=mcla_batches+(a->worker%MAX_JOBCHAINS);
    mcla_bind_worker(a->worker,0);
    ps3_thread_name("SPURS geometry %u",a->worker);
    while (WaitForSingleObject(a->ready,INFINITE)==WAIT_OBJECT_0) {
        spurs_job_set_spu_num(3);
        mcla_job_owner=b->owner;
        mcla_edge_consume(b);
        SetEvent(a->finished);
    }
    return 1;
}

static int mcla_edge_start(mcla_edge_batch *b,int rank) {
    mcla_edge_assistant *a=b->assistants+rank-1;
    if (a->ready) return 1;
    if (b->disabled) return 0;
    a->worker=(unsigned)(b-mcla_batches)+MAX_JOBCHAINS*rank;
    a->ready=CreateEventW(NULL,FALSE,FALSE,NULL);
    a->finished=CreateEventW(NULL,FALSE,FALSE,NULL);
    HANDLE h=NULL;
    if (a->ready && a->finished)
        h=CreateThread(NULL,4u<<20,mcla_edge_assist,a,STACK_SIZE_PARAM_IS_A_RESERVATION,NULL);
    if (!h) {
        if (a->ready) CloseHandle(a->ready);
        if (a->finished) CloseHandle(a->finished);
        a->ready=a->finished=NULL;
        b->disabled=1;
        fprintf(stderr,"[edge] using only %d geometry worker(s)\n",rank);
        return 0;
    }
    CloseHandle(h);
    fprintf(stderr,"[edge] added worker %d on chain %u\n",rank,(unsigned)(b-mcla_batches));
    return 1;
}

static int mcla_edge_jobs(int slot, u32 pc, u32 first, int index) {
    if (!mcla_parallel_edge || s_jobchains[slot].spu_mask!=0x0c ||
        s_jobchains[slot].size_desc!=256 || !chain_notify[slot].active ||
        first<0x10000 || first>0xefff0000 || (first&127)) return 0;
    int n=0;
    for (; n<128; ++n) {
        const u32 addr=first+(u32)n*256;
        if (vm_read64(pc+(u32)n*8)!=addr ||
            (vm_read64(addr)&~7ull)!=0xa58880ull ||
            (vm_read32(addr+8)>>16)!=0x1130u) break;
    }
    static int profile=-1;
    if (profile<0) profile=ps3_env_once("MCLA_EDGE_TRACE")!=NULL;
    static __declspec(thread) struct {
        unsigned visits[5],ends[5],count,items;
        LARGE_INTEGER start;
        long long duration,join,submit;
    } trace;
    LARGE_INTEGER begin,signal,consumed,finish;
    if (profile) {
        trace.visits[n<=2?0:n<=12?1:n<=32?2:n<=80?3:4]++;
        u64 terminal=n==128 ? 0 : vm_read64(pc+(u32)n*8);
        ++trace.ends[!n?0:terminal==0x7f?1:(terminal&7)?2:terminal==first+n*256?3:4];
        if (!trace.start.QuadPart) QueryPerformanceCounter(&trace.start);
        QueryPerformanceCounter(&begin);
    }
    if (n<3) return 0;
    mcla_edge_batch *b=&mcla_batches[slot];
    int workers=1;
    while (workers<mcla_geometry_workers && workers*3<=n && mcla_edge_start(b,workers))
        ++workers;
    if (workers<2) return 0;
    b->active=workers;
    b->turn[0]=0;
    b->turn[1]=1;
    b->address=first;
    b->owner=s_jobchains[slot].owner;
    b->chain=s_jobchains[slot].jc_ea;
    b->base_index=index;
    b->count=n;
    _InterlockedExchange(&b->claim,0);
    HANDLE finished[5];
    for (int i=0;i<workers-1;++i) {
        finished[i]=b->assistants[i].finished;
        if (!SetEvent(b->assistants[i].ready)) {
            fprintf(stderr,"[fatal] geometry worker release failed\n");
            abort();
        }
    }
    if (profile) QueryPerformanceCounter(&signal);
    mcla_edge_consume(b);
    if (profile) QueryPerformanceCounter(&consumed);
    spurs_job_set_spu_num(2);
    if (WaitForMultipleObjects(workers-1,finished,TRUE,INFINITE)!=WAIT_OBJECT_0) {
        fprintf(stderr,"[fatal] geometry worker wait failed\n");
        abort();
    }
    if (profile) {
        QueryPerformanceCounter(&finish);
        ++trace.count;
        trace.items+=n;
        trace.duration+=finish.QuadPart-begin.QuadPart;
        trace.submit+=signal.QuadPart-begin.QuadPart;
        trace.join+=finish.QuadPart-consumed.QuadPart;
        if (trace.count==4000) {
            LARGE_INTEGER freq;
            QueryPerformanceFrequency(&freq);
            const double tick=1000.0/freq.QuadPart;
            fprintf(stderr,"[edge-time] batches=%u items=%u bins=%u/%u/%u/%u/%u wall=%.2f work=%.2f submit=%.2f join=%.2f ms\n",
                trace.count,trace.items,trace.visits[0],trace.visits[1],trace.visits[2],trace.visits[3],
                trace.visits[4],(finish.QuadPart-trace.start.QuadPart)*tick,trace.duration*tick,
                trace.submit*tick,trace.join*tick);
            fprintf(stderr,"[edge-stop] other=%u end=%u sync=%u image=%u scattered=%u\n",
                trace.ends[0],trace.ends[1],trace.ends[2],trace.ends[3],trace.ends[4]);
            memset(&trace,0,sizeof trace);
        }
    }
    return n;
}
