/* Bounded diagnostics for isolating loss between FIFO submission and draw.
 * Report counts and state only. No vertex bytes or shader dumps. */
typedef struct mcla_draw_stats {
    u32 packets, issued, indexed, vertices, world, world_indices, missing;
    u32 dropped[14];
    u64 stages[6];
} mcla_draw_stats;
static mcla_draw_stats mcla_trace;
static u32 mcla_period;
static u64 mcla_stage_time;

static void mcla_trace_stage(u32 stage)
{
    const u64 now = eng_churn_now_ns();
    if (stage && now >= mcla_stage_time)
        mcla_trace.stages[stage - 1] += now - mcla_stage_time;
    mcla_stage_time = now;
}

static void mcla_trace_init(void)
{
    const char* interval = getenv("MCLA_RSX_TRACE");
    mcla_period = interval ? (u32)strtoul(interval, NULL, 10) : 0;
    memset(&mcla_trace, 0, sizeof mcla_trace);
}

static void mcla_trace_drop(unsigned slot)
{
    if (mcla_period) ++mcla_trace.dropped[slot];
}

static void mcla_trace_draw(u32 pipeline, const rsx_be_render_state* rs, const rsx_dsp_surface* sf,
                            u32 mask, const u32* textures, u32 vertices, u32 indices)
{
    if (!mcla_period) return;
    ++mcla_trace.issued;
    mcla_trace.vertices += vertices;
    mcla_trace.indexed += indices != 0;
    if (rs->depth_test && rs->depth_write && rs->color_mask && sf->clip_w >= 960 && sf->clip_h >= 704) {
        ++mcla_trace.world;
        mcla_trace.world_indices += indices;
    }
    u32 missing = 0;
    for (u32 i = 0; i < RSX_BE_MAX_TEXTURES; ++i)
        if ((mask & (1u << i)) && !textures[i]) missing |= 1u << i;
    mcla_trace.missing += missing != 0;
    if (s_pd.state == 2 && s_pd.draws_log) {
        fprintf(s_pd.draws_log,
            "state p%u vertices=%u indices=%u missing=%04x cull=%u/%x/%x alpha=%u/%x/%x "
            "depth=%u/%u/%x zclamp=%u stencil=%u/%x/%x/%x/%x\n",
            pipeline, vertices, indices, missing, rs->cull_enable, rs->cull_face, rs->front_face,
            rs->alpha_test_enable, rs->alpha_func, rs->alpha_ref_raw, rs->depth_test, rs->depth_write,
            rs->depth_func, rs->depth_clamp, rs->stencil_enable, rs->s_func,
            rsx_dsp_reg(&g.rsx, M_STENCIL_FUNC_REF) & 255, rs->s_func_mask, rs->s_write_mask);
    }
}

static void mcla_trace_present(void)
{
    if (!mcla_period) return;
    if (g.frames % mcla_period == 0) {
        const u32* d = mcla_trace.dropped;
        fprintf(stderr,
            "[display] frame=%u groups=%u issued=%u indexed=%u verts=%u largeZColor=%u/%u "
            "missingTex=%u textures=%u surfaces=%u zetas=%u pipes=%u drops packet=%u mixed=%u topology=%u "
            "target=%u scissor=%u fetch=%u empty=%u shader=%u debug=%u feedback=%u allocation=%u\n",
            g.frames, mcla_trace.packets, mcla_trace.issued, mcla_trace.indexed, mcla_trace.vertices,
            mcla_trace.world, mcla_trace.world_indices, mcla_trace.missing,
            g.n_textures, g.n_surfaces, g.n_zdepths, g.n_pipelines, d[0], d[1], d[2]+d[3]+d[7], d[4], d[5], d[6],
            d[8], d[9], d[10], d[11], d[12]+d[13]);
        const u64* t = mcla_trace.stages;
        fprintf(stderr, "[rsx-time] frame=%u targets=%.2fms vertex=%.2fms pipeline=%.2fms "
                "texture=%.2fms constants=%.2fms backend=%.2fms\n", g.frames,
                t[0] * 1e-6, t[1] * 1e-6, t[2] * 1e-6, t[3] * 1e-6, t[4] * 1e-6, t[5] * 1e-6);
    }
    memset(&mcla_trace, 0, sizeof mcla_trace);
}
