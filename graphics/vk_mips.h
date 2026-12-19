/* Included once after the Vulkan texture allocator. All source handles
 * must name genuine colour targets of successive sizes. No CPU readback,
 * regenerated mip data or attachment sampled in-place. */
u32 mcla_vk_copy_levels(u32 last, const u32* sources, u32 count, u32 remap, u32 format,
                        u32 width, u32 height, u32 base_w, u32 base_h)
{
    if (!s_vk.device || !sources || !count || count > 13 || !width || !height ||
        width > base_w || height > base_h ||
        (count > 1 && (width != base_w || height != base_h))) return 0;
    vk_eng_obj* src[13];
    for (u32 i = 0; i < count; ++i) {
        src[i] = vk_eng_get(sources[i], VK_ENG_COLOR);
        if (!src[i] || src[i]->snapshot || src[i]->fmt != VK_FORMAT_R8G8B8A8_UNORM) return 0;
        if (i) {
            const u32 w = src[i-1]->w, h = src[i-1]->h;
            if ((w == 1 && h == 1) || src[i]->w != (w > 1 ? w / 2 : 1) ||
                src[i]->h != (h > 1 ? h / 2 : 1)) return 0;
        }
    }
    /* RSX row pitch can stay constant across differently sized passes.
     * Preserve the rest of the target, and give the sampler an image whose
     * normalized coordinates span only the requested upper-left rectangle. */
    const u32 copy_w = (u32)(((u64)src[0]->w * width + base_w / 2) / base_w);
    const u32 copy_h = (u32)(((u64)src[0]->h * height + base_h / 2) / base_h);
    if (!copy_w || !copy_h) return 0;
    vk_eng_obj* dst = vk_eng_get(last, VK_ENG_TEXTURE);
    u32 id = last;
    if (!dst || dst->mips != count || dst->remap != remap || dst->rsx_fmt != format ||
        dst->w != copy_w || dst->h != copy_h) {
        id = vk_eng_texture_create(NULL, RSX_BE_FMT_R8G8B8A8, copy_w, copy_h,
                                   count, 1, remap, format);
        if (!id) return 0;
        dst = &s_eobj[id];
        dst->remap = remap;
        dst->rsx_fmt = format;
    }
    const int batch = vk_eb_active();
    if ((!batch || !s_eb_pending) && vk_begin()) goto failed;
    vk_barrier_image(dst->im.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_GENERAL);
    for (u32 i = 0; i < count; ++i) {
        const VkImageCopy copy = {
            .srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
            .dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, i, 0, 1 },
            .extent = { i ? src[i]->w : copy_w, i ? src[i]->h : copy_h, 1 }
        };
        vk_barrier_image(src[i]->im.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_GENERAL);
        pvkCmdCopyImage(s_vk.cmd, src[i]->im.img, VK_IMAGE_LAYOUT_GENERAL,
                        dst->im.img, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
    }
    vk_barrier_image(dst->im.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_GENERAL);
    if (batch) { vk_eb_recorded(); return id; }
    if (!vk_submit_and_wait()) return id;
failed:
    if (id != last) vk_eng_release(NULL, id);
    return 0;
}
