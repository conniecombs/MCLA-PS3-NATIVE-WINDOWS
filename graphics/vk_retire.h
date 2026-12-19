/* Stand-alone guest textures are never present images or attachments. Keep
 * their Vulkan objects alive until the recording that names them completes.
 * This prevents a texture eviction from forcing its own queue submission.
 * Bounded backlogs use the SDK's synchronous release path when full. */
static struct {
    vk_image images[128];
    u32 count;
    u64 bytes;
    int enabled;
} mcla_retire;

static void mcla_retire_init(void)
{
    const char* flag = getenv("MCLA_VK_RETIRE");
    mcla_retire.enabled = !flag || strcmp(flag, "0") != 0;
}

static int mcla_retire_image(const vk_image* texture, u64 bytes)
{
    if (!mcla_retire.enabled || !texture->img || !texture->mem ||
        mcla_retire.count >= sizeof mcla_retire.images / sizeof mcla_retire.images[0] ||
        bytes > (64ull << 20) - mcla_retire.bytes)
        return 0;
    mcla_retire.images[mcla_retire.count++] = *texture;
    mcla_retire.bytes += bytes;
    ++mcla_perf.interval.release;
    ++mcla_perf.interval.retired;
    return 1;
}

/* All images on this list were referenced by this or an earlier submission
 * on the same graphics queue. Only a successful fence wait can retire them. */
static void mcla_retire_complete(void)
{
    for (u32 i = 0; i < mcla_retire.count; ++i) {
        const vk_image* image = &mcla_retire.images[i];
        if (image->view) pvkDestroyImageView(s_vk.device, image->view, NULL);
        pvkDestroyImage(s_vk.device, image->img, NULL);
        pvkFreeMemory(s_vk.device, image->mem, NULL);
    }
    mcla_retire.count = 0;
    mcla_retire.bytes = 0;
}
