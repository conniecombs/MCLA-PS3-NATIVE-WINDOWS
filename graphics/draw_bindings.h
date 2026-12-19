/* Only the RSX owner accesses this state. No guest texture contents, Vulkan
 * handles or shadow decisions are cached in these masks. Each decode updates
 * this unit's contribution to the masks used by the pipeline key. */
static struct {
    u32 cube, volume, unnorm;
    u32 dimensions[RSX_DSP_NUM_TEXTURES][3];
    u8 gamma[RSX_DSP_NUM_TEXTURES], expand[RSX_DSP_NUM_TEXTURES];
    u8 targets[4096];
    // Handles are scoped to this backend and forgotten before any release.
    struct { u32 surface, remap, format, view; } views[64];
    int mode;
} mcla_bindings;

static void mcla_bindings_init(void)
{
    const char *mode=getenv("MCLA_RSX_BINDINGS");
    memset(&mcla_bindings,0,sizeof mcla_bindings);
    mcla_bindings.mode=!mode ? 1 : !strcmp(mode,"verify") ? 2 : strcmp(mode,"0")!=0;
#ifdef RSX_DRAW_ENGINE_TEXTURE_DECODE_TEST
    mcla_bindings.mode=0;
#endif
}

/* A negative test eliminates two linear scans when neither a render
 * target nor a depth attachment can exist here. Never clear a bit on
 * eviction. A collision or a retired surface merely takes the SDK path. */
static u32 mcla_target_bucket(u32 location,u32 offset)
{
    return ((offset ^ (location * 0x85ebca6bu)) * 0x9e3779b9u) >> 20;
}

static int mcla_target_possible(u32 location,u32 offset)
{
    if (!mcla_bindings.mode || mcla_bindings.targets[mcla_target_bucket(location,offset)]) return 1;
    if (mcla_bindings.mode==2) {
        for (u32 i=0;i<g.n_surfaces;++i)
            if (g.surfaces[i].location==location && g.surfaces[i].offset==offset) goto mismatch;
        for (u32 i=0;i<g.n_zdepths;++i)
            if (g.zdepths[i].location==location && g.zdepths[i].offset==offset) goto mismatch;
    }
    return 0;
mismatch:
    fprintf(stderr,"[fatal] RSX target lookup mismatch\n");
    abort();
}

static void mcla_binding_decode(u32 unit,const rsx_dsp_texture *t)
{
    const u32 bit=1u<<unit;
    const int sized=t->enabled && t->width && t->height;
    const int cube=sized && t->cubemap && t->width==t->height;
    const int volume=sized && !t->cubemap && t->dimension==3 && t->depth>1;
    const int unnorm=sized && (t->format & RSX_TEX_FMT_UNNORM);
    mcla_bindings.cube=(mcla_bindings.cube & ~bit) | (cube ? bit : 0);
    mcla_bindings.volume=(mcla_bindings.volume & ~bit) | (volume ? bit : 0);
    mcla_bindings.unnorm=(mcla_bindings.unnorm & ~bit) | (unnorm ? bit : 0);
    u32 *dim=mcla_bindings.dimensions[unit];
    dim[0]=unnorm ? t->width : 0;
    dim[1]=unnorm ? t->height : 0;
    dim[2]=unnorm ? t->depth : 0;
    mcla_bindings.gamma[unit]=t->enabled
        ? rsx_texture_gamma_mask(t->format,t->remap,t->filter,t->wrap) : 0;
    mcla_bindings.expand[unit]=t->enabled
        ? rsx_texture_expand_mask(t->format,t->remap,t->filter,t->wrap) : 0;
}

/* Vulkan creates one immutable view per (surface, remap, format). Resolve
 * it on the RSX owner, then reuse just the opaque id. The recorder never
 * accesses this table. A miss still joins it before calling the backend.
 * Texture releases include feedback snapshots and depth conversions. */
static void mcla_forget_views(void)
{
    memset(mcla_bindings.views,0,sizeof mcla_bindings.views);
}

static u32 mcla_surface_view(u32 surface,u32 remap,u32 format)
{
    const u32 slot=((surface*0x9e3779b9u) ^ (remap*0x85ebca6bu) ^
                    (format*0xc2b2ae35u)) >> 26;
    const u32 cached=mcla_bindings.views[slot].view;
    const int hit=cached && mcla_bindings.views[slot].surface==surface &&
                  mcla_bindings.views[slot].remap==remap &&
                  mcla_bindings.views[slot].format==format;
    if (hit && mcla_bindings.mode==1) return cached;
    mcla_draw_sync();
    const u32 view=g.be->surface_view(g.be->user,surface,remap,format);
    if (hit && mcla_bindings.mode==2 && cached!=view) {
        fprintf(stderr,"[fatal] RSX view id mismatch\n");
        abort();
    }
    mcla_bindings.views[slot].surface=surface;
    mcla_bindings.views[slot].remap=remap;
    mcla_bindings.views[slot].format=format;
    mcla_bindings.views[slot].view=view;
    return view;
}
