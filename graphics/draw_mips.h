/* Included once inside the draw engine overlay. The render targets making
 * up a linear RSX mip chain are separate VkImages. A mipmapped sampler needs
 * all of them in a single view, including a pre-draw copy of the active level. */
extern u32 mcla_vk_copy_levels(u32 last, const u32* sources, u32 count, u32 remap, u32 format,
                               u32 width, u32 height, u32 base_w, u32 base_h);

static void mcla_release_levels(eng_surface* s)
{
    for (u32 i = 0; i < RSX_BE_MAX_TEXTURES; ++i) {
        if (!s->level_copy[i]) continue;
        mcla_draw_sync();
        g.be->texture_release(g.be->user, s->level_copy[i]);
        s->level_copy[i] = 0;
    }
}

static u32 mcla_sample_levels(eng_surface* base, const rsx_dsp_texture* t, u32 unit)
{
    static int enabled = -1;
    if (enabled < 0) {
        const char* var = getenv("MCLA_RSX_MIP_VIEWS");
        enabled = !var || strcmp(var, "0") != 0;
    }
    if (!enabled || t->mipmaps > 13 || t->dimension != 2 ||
        t->cubemap || t->depth > 1 || (t->format & 0xbfu) != 0xa5u ||
        !t->pitch || t->width > t->pitch / 4 || t->pitch != base->pitch ||
        !t->width || !t->height || t->width > base->w || t->height > base->h ||
        base->fmt != RSX_BE_FMT_R8G8B8A8)
        return 0;
    const int cropped = t->width != base->w || t->height != base->h;
    if (cropped ? t->mipmaps > 1 : t->mipmaps < 2) return 0;

    u32 src[13] = { base->handle };
    u32 w = base->w, h = base->h;
    u64 offset = base->offset;
    u32 levels = 1;
    for (u32 level = 1; level < t->mipmaps; ++level) {
        if (w == 1 && h == 1) return 0;
        offset += (u64)t->pitch * h;
        if (offset > 0x7fffffffu) return 0;
        if (w > 1) w >>= 1;
        if (h > 1) h >>= 1;
        for (u32 i = 0; i < g.n_surfaces; ++i) {
            eng_surface* s = &g.surfaces[i];
            if (!s->handle || s->location != base->location || s->offset != offset ||
                s->fmt != base->fmt || s->w != w || s->h != h || s->pitch != t->pitch)
                continue;
            s->last_use = g.frames;
            src[level] = s->handle;
            break;
        }
        // The downsample passes build this chain in order. A descriptor can
        // already name four levels while only its highest-resolution prefix
        // exists. Vulkan clamps sampling to the last resident level.
        if (!src[level]) break;
        ++levels;
    }

    u32* previous = &base->level_copy[unit];
    mcla_draw_sync();
    const u32 next = mcla_vk_copy_levels(*previous, src, levels, t->remap & 0xffffu, t->format,
                                         t->width, t->height, base->w, base->h);
    if (!next) return 0;
    if (*previous && next != *previous) g.be->texture_release(g.be->user, *previous);
    *previous = next;
    static unsigned reports, crops;
    if (cropped && crops++ < 4)
        fprintf(stderr, "[display] sampled %ux%u region of %ux%u at %08x\n",
                t->width, t->height, base->w, base->h, base->offset);
    if (!cropped && reports++ < 6)
        fprintf(stderr, "[display] sampled %u/%u live RSX mip levels at %08x (%ux%u)\n",
                levels, t->mipmaps, base->offset, base->w, base->h);
    return next;
}
