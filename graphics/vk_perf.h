#include <stdlib.h>
#include <stdio.h>
#include <string.h>

/* The command recorder is single-writer. These counters are read on its
 * own presentation boundary, before handing any work to a present thread. */
static struct {
    unsigned period, frame;
    LARGE_INTEGER frequency;
    struct {
        u32 queue, flush, new_tex, new_rt, upload, release, retired, feedback, read, writes, depth, draws, passes, packed, async;
        u64 wait_ticks, texture_bytes, draw_ticks, descriptor_ticks;
    } interval;
} mcla_perf;

static void mcla_vk_perf_init(void)
{
    const char* period = getenv("MCLA_RSX_TRACE");
    memset(&mcla_perf, 0, sizeof mcla_perf);
    if (period && QueryPerformanceFrequency(&mcla_perf.frequency))
        mcla_perf.period = (unsigned)strtoul(period, NULL, 10);
}

static u64 mcla_vk_stamp(void)
{
    LARGE_INTEGER t;
    if (!mcla_perf.period) return 0;
    QueryPerformanceCounter(&t);
    return (u64)t.QuadPart;
}

static void mcla_vk_perf_frame(void)
{
    if (!mcla_perf.period) return;
    const unsigned frame = mcla_perf.frame++;
    if (frame % mcla_perf.period == 0) {
        const double ms = 1000. / (double)mcla_perf.frequency.QuadPart;
        fprintf(stderr, "[vk-time] frame=%u draws=%u passes=%u queue=%u async=%u batch_flush=%u newTex=%u newRT=%u "
                "upload=%u/%.1fMiB release=%u retired=%u feedback=%u read=%u depth=%u packed=%u guest_flush=%u "
                "wait=%.2fms draw=%.2fms descriptors=%.2fms\n",
                frame, mcla_perf.interval.draws, mcla_perf.interval.passes, mcla_perf.interval.queue,
                mcla_perf.interval.async, mcla_perf.interval.flush,
                mcla_perf.interval.new_tex, mcla_perf.interval.new_rt, mcla_perf.interval.upload,
                mcla_perf.interval.texture_bytes / 1048576., mcla_perf.interval.release,
                mcla_perf.interval.retired, mcla_perf.interval.feedback, mcla_perf.interval.read, mcla_perf.interval.depth,
                mcla_perf.interval.packed, mcla_perf.interval.writes, ms * mcla_perf.interval.wait_ticks,
                ms * mcla_perf.interval.draw_ticks, ms * mcla_perf.interval.descriptor_ticks);
    }
    memset(&mcla_perf.interval, 0, sizeof mcla_perf.interval);
}
