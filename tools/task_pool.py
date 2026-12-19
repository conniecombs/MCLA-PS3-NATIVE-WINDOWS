"""Bound six-way anonymous SPU batches without pooling long-lived tasksets."""

WINDOWS_POOL = r'''
static INIT_ONCE mcla_tasks_once = INIT_ONCE_STATIC_INIT;
static TP_CALLBACK_ENVIRON mcla_tasks_env;
static PTP_POOL mcla_tasks_pool;

static BOOL CALLBACK mcla_init_tasks(PINIT_ONCE once, void *arg, void **out) {
    (void)once; (void)arg; (void)out;
    TP_POOL_STACK_INFORMATION stack = { 256u << 20, 64u << 10 };
    PTP_POOL pool = CreateThreadpool(NULL);
    if (!pool) return TRUE;
    SetThreadpoolThreadMaximum(pool,12);
    if (!SetThreadpoolStackInformation(pool,&stack) ||
        !SetThreadpoolThreadMinimum(pool,6)) {
        CloseThreadpool(pool);
        return TRUE;
    }
    InitializeThreadpoolEnvironment(&mcla_tasks_env);
    SetThreadpoolCallbackPool(&mcla_tasks_env,pool);
    mcla_tasks_pool = pool;
    return TRUE;
}
static void CALLBACK mcla_run_anonymous(PTP_CALLBACK_INSTANCE instance, void *arg) {
    (void)instance;
    spu_async_thread(arg);
}
static int mcla_submit_task(spu_async_job *j) {
    /* Only this finite workload is launched in groups of six. Streaming
     * and audio tasksets can wait indefinitely and get dedicated threads. */
    if (j->image_id != 468565298 || j->args_ea || ps3_env_once("MCLA_NO_TASK_POOL")) return 0;
    InitOnceExecuteOnce(&mcla_tasks_once,mcla_init_tasks,NULL,NULL);
    return mcla_tasks_pool && TrySubmitThreadpoolCallback(mcla_run_anonymous,j,&mcla_tasks_env);
}
'''


JOB_CACHE = r'''
// A raw program can be replaced at the same EA. Compare its entire byte
// sequence before reusing the fingerprint. Keep one private mirror for
// each of the two frequent render images and each resident chain.
static uint64_t mcla_program_id(const uint8_t *data, size_t bytes) {
    extern __declspec(thread) unsigned mcla_worker_index;
    static struct mirror {
        const uint8_t *address;
        size_t length;
        uint64_t signature;
        __declspec(align(64)) uint8_t bytes[0x16000];
    } local[32 * 6][2];
    unsigned worker=mcla_worker_index;
    uint32_t ea=(uint32_t)(uintptr_t)data;
    // Guest base is always a multiple of 4 GiB.
    if (worker>=32*6 || bytes>sizeof(local[0][0].bytes) ||
        (ea!=0xa58880 && ea!=0xa44a00))
        return spu_workload_fingerprint_cached(data,bytes);
    struct mirror *slot=&local[worker][ea==0xa44a00];
    if (slot->address==data && slot->length==bytes &&
        !memcmp(slot->bytes,data,bytes)) return slot->signature;
    memcpy(slot->bytes,data,bytes);
    slot->address=data;
    slot->length=bytes;
    slot->signature=spu_workload_fingerprint(slot->bytes,bytes);
    return slot->signature;
}
'''

JOB_TIMER = r'''
    const char *profile=ps3_env_once("SPU_JOBPROF");
    LARGE_INTEGER begin={0},ready={0},end={0};
    if (profile) QueryPerformanceCounter(&begin);
    uint64_t fp=mcla_program_id(image,image_size);
'''

JOB_REPORT = r'''
    if (profile) QueryPerformanceCounter(&ready);
    int rc=spu_run_spurs_job(fn,image_id,job_ea,job_desc_size);
    if (profile) {
        QueryPerformanceCounter(&end);
        static __declspec(thread) struct record {
            unsigned image, count;
            long long first, total, prepare, peak;
        } records[16];
        extern __declspec(thread) unsigned mcla_worker_index;
        struct record *r=records;
        while (r<records+15 && r->image && r->image!=(unsigned)image_id) ++r;
        if (!r->count) {
            r->image=image_id;
            r->first=begin.QuadPart;
        }
        ++r->count;
        long long ticks=end.QuadPart-begin.QuadPart;
        r->total+=ticks;
        r->prepare+=ready.QuadPart-begin.QuadPart;
        if (ticks>r->peak) r->peak=ticks;
        static __declspec(thread) double us_per_tick;
        static __declspec(thread) long long period;
        if (!period) {
            LARGE_INTEGER freq;
            QueryPerformanceFrequency(&freq);
            us_per_tick=1e6/freq.QuadPart;
            int seconds=atoi(profile);
            period=(seconds>0 ? seconds : 3)*freq.QuadPart;
        }
        if (end.QuadPart-r->first>=period) {
            fprintf(stderr,"[jobprof] chain=%u image=%06x n=%u total=%.3fs avg=%.2fus verify=%.2fus peak=%.2fus\n",
                    mcla_worker_index,r->image,r->count,r->total*us_per_tick*1e-6,
                    r->total*us_per_tick/r->count,r->prepare*us_per_tick/r->count,
                    r->peak*us_per_tick);
            memset(r,0,sizeof(*r));
        }
    }
'''


def adapt(text):
    from workers import one
    # These SDK trace points otherwise flush the shared stream on every
    # task and signal, even with their diagnostic counters exhausted.
    for tail in ('"first load");', 'taskId, taskset_ea);', 'taskset_ea, secs);'):
        text=text.replace(tail+' fflush(stderr); }',tail+' }')
    text=one(text,'                    fprintf(stderr, "[taskset] built',
             '                    if (ps3_log_verbose()) fprintf(stderr, "[taskset] built')
    text=one(text,'j->taskset_ea, j->taskid); fflush(stderr);','j->taskset_ea, j->taskid);')
    text=one(text,'if (_n++ < 200 || (_n % 500) == 0)',
             'if (ps3_log_verbose() && (_n++ < 200 || (_n % 500) == 0))')
    pos=text.index('int spu_workload_dispatch_job(')
    text=text[:pos]+JOB_CACHE+text[pos:]
    pos=text.index('    uint64_t fp = spu_workload_fingerprint_cached(',pos)
    text=text[:pos]+JOB_TIMER+text[text.index('\n',pos):]
    pos=text.index('    /* SPU_JOBPROF=',pos)
    text=text[:pos]+JOB_REPORT+text[text.index('    if (verbose) {',pos):]
    pos = text.index('static DWORD WINAPI spu_async_thread(')
    end = text.index('\n}',pos)+2
    text = text[:end] + '\n' + WINDOWS_POOL + text[end:]
    target='    HANDLE th = CreateThread(NULL, 256u << 20, spu_async_thread, j,'
    text=one(text,target,'    if (mcla_submit_task(j)) return 1;\n'+target)
    text=one(text,'    fprintf(stderr,\n        "[spu_workload] dispatch HIT (async)',
             '    if (ps3_log_verbose()) fprintf(stderr,\n        "[spu_workload] dispatch HIT (async)')
    return one(text,'            fprintf(stderr, "[spu_workload] async image=%d RETURNED',
               '            if (rc || ps3_log_verbose()) fprintf(stderr, "[spu_workload] async image=%d RETURNED')
