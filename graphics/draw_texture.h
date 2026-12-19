/* An intrusive table of resident texture slots. A bucket holds slot+1,
 * reserving zero as the end marker. Check every field even on a hash hit. */
#define MCLA_BUCKETS 8192u
static u16 mcla_head[MCLA_BUCKETS];
static u16 mcla_link[ENG_MAX_TEXTURES];

static u32 mcla_tex_bucket(u32 location, u32 address)
{
    u32 mix = address ^ (0x9e3779b9u * location);
    mix ^= mix >> 16;
    mix *= 0x85ebca6bu;
    mix ^= mix >> 13;
    return mix & (MCLA_BUCKETS - 1u);
}

static eng_texture* mcla_texture_lookup(u32 location, u32 address, u32 fmt, u32 w, u32 h,
                                        u32 levels, u32 pitch, int cube, u32 remap, u32 depth)
{
    u16 entry = mcla_head[mcla_tex_bucket(location, address)];
    for (; entry; entry = mcla_link[entry - 1]) {
        eng_texture* t = &g.textures[entry - 1];
        if (t->location == location && t->offset == address && t->format == fmt &&
            t->width == w && t->height == h && t->pitch == pitch && t->levels == levels &&
            t->cubemap == (u32)(cube != 0) && t->remap == remap && t->depth == depth)
            return t;
    }
    return NULL;
}

static void mcla_texture_insert(u32 slot, const eng_texture* replacement)
{
    eng_texture* old = &g.textures[slot];
    const u16 id = (u16)(slot + 1);
    u16* cursor = &mcla_head[mcla_tex_bucket(old->location, old->offset)];
    while (*cursor && *cursor != id) cursor = &mcla_link[*cursor - 1];
    if (*cursor) *cursor = mcla_link[slot];
    u16* head = &mcla_head[mcla_tex_bucket(replacement->location, replacement->offset)];
    mcla_link[slot] = *head;
    *old = *replacement;
    *head = id;
}

static void mcla_texture_reset(void)
{
    memset(mcla_head, 0, sizeof mcla_head);
    memset(mcla_link, 0, sizeof mcla_link);
}
