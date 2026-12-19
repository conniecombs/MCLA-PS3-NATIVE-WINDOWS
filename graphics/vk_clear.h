/* Vulkan 1.0 render-area clears. Each attachment caches one framebuffer.
 * The three depth/stencil load-op combinations use compatible render passes. */
static VkRenderPass mcla_clear_passes[VK_ENG_RT_FORMATS + 3];

static void mcla_clear_passes_release(void)
{
    for (unsigned i = 0; i < VK_ENG_RT_FORMATS + 3; ++i) {
        if (!mcla_clear_passes[i]) continue;
        pvkDestroyRenderPass(s_vk.device, mcla_clear_passes[i], NULL);
        mcla_clear_passes[i] = VK_NULL_HANDLE;
    }
}

static void mcla_clear_framebuffer_release(vk_eng_obj* obj)
{
    if (!obj->clear_fb) return;
    if (s_eb_pending) vk_eng_flush();
    pvkDestroyFramebuffer(s_vk.device, obj->clear_fb, NULL);
    obj->clear_fb = VK_NULL_HANDLE;
}

static VkRenderPass mcla_clear_pass(VkFormat fmt, int depth, int stencil)
{
    const int color = !(depth || stencil);
    const int index = color ? vk_eng_rt_index(fmt) : VK_ENG_RT_FORMATS + depth + 2 * stencil - 1;
    if (index < 0 || index >= VK_ENG_RT_FORMATS + 3) return VK_NULL_HANDLE;
    VkRenderPass* pass = &mcla_clear_passes[index];
    if (*pass) return *pass;
    const VkAttachmentDescription attachment = {
        .format = fmt, .samples = VK_SAMPLE_COUNT_1_BIT,
        .loadOp = color || depth ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .stencilLoadOp = stencil ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD,
        .stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE,
        .initialLayout = VK_IMAGE_LAYOUT_GENERAL, .finalLayout = VK_IMAGE_LAYOUT_GENERAL,
    };
    const VkAttachmentReference ref = {0, VK_IMAGE_LAYOUT_GENERAL};
    const VkSubpassDescription subpass = {
        .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
        .colorAttachmentCount = (u32)color,
        .pColorAttachments = color ? &ref : NULL,
        .pDepthStencilAttachment = color ? NULL : &ref
    };
    const VkRenderPassCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
        .attachmentCount = 1, .pAttachments = &attachment,
        .subpassCount = 1, .pSubpasses = &subpass
    };
    VkRenderPass result = VK_NULL_HANDLE;
    if (pvkCreateRenderPass(s_vk.device, &info, NULL, &result) != VK_SUCCESS) return VK_NULL_HANDLE;
    return *pass = result;
}

static mcla_surface mcla_depth_region(const vk_eng_obj* z, u32 x, u32 y, u32 w, u32 h)
{
    if (!z) return (mcla_surface){0};
    const mcla_surface used = z->active_depth;
    return used.guest_w && (u64)x + w <= used.guest_w && (u64)y + h <= used.guest_h
        ? used : z->logical;
}

void mcla_vk_depth_extent(u32 depth_id, u32 color_id)
{
    vk_eng_obj* z = vk_eng_get(depth_id, VK_ENG_DEPTH);
    const vk_eng_obj* color = vk_eng_get(color_id, VK_ENG_COLOR);
    if (z && color && z->w >= color->w && z->h >= color->h) z->active_depth = color->logical;
}

static void mcla_clear_region(vk_eng_obj* obj, const VkClearValue* value,
                              int depth, int stencil, u32 x, u32 y, u32 w, u32 h)
{
    if (!obj) return;
    const mcla_surface size = depth || stencil ? mcla_depth_region(obj, x, y, w, h) : obj->logical;
    if (!mcla_display_region(size, &x, &y, &w, &h)) return;
    const VkRenderPass pass = mcla_clear_pass(obj->fmt, depth, stencil);
    if (!pass) return;
    if (!obj->clear_fb) {
        const VkFramebufferCreateInfo info = {
            .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = pass,
            .attachmentCount = 1, .pAttachments = &obj->im.view,
            .width = obj->w, .height = obj->h, .layers = 1
        };
        VkFramebuffer fb = VK_NULL_HANDLE;
        if (pvkCreateFramebuffer(s_vk.device, &info, NULL, &fb) != VK_SUCCESS) return;
        obj->clear_fb = fb;
    }
    const int batch = vk_eb_active();
    if ((!batch || !s_eb_pending) && vk_begin()) return;
    const VkImageAspectFlags aspect = depth || stencil ? s_vk.depth_aspect : VK_IMAGE_ASPECT_COLOR_BIT;
    vk_barrier_image(obj->im.img, aspect, VK_IMAGE_LAYOUT_GENERAL);
    const VkRenderPassBeginInfo begin = {
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
        .renderPass = pass, .framebuffer = obj->clear_fb,
        .renderArea = {{(int)x, (int)y}, {w, h}},
        .clearValueCount = 1, .pClearValues = value
    };
    pvkCmdBeginRenderPass(s_vk.cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
    pvkCmdEndRenderPass(s_vk.cmd);
    vk_barrier_image(obj->im.img, aspect, VK_IMAGE_LAYOUT_GENERAL);
    if (batch) vk_eb_recorded();
    else vk_submit_and_wait();
}

static void mcla_color_clear_rect(void* user, u32 surface, const float rgba[4],
                                  u32 x, u32 y, u32 w, u32 h)
{
    (void)user;
    VkClearValue clear;
    memcpy(clear.color.float32, rgba, sizeof clear.color.float32);
    mcla_clear_region(vk_eng_get(surface, VK_ENG_COLOR), &clear, 0, 0, x, y, w, h);
}

static void mcla_depth_clear_rect(void* user, u32 surface, u32 flags, float depth, u8 stencil,
                                  u32 x, u32 y, u32 w, u32 h)
{
    (void)user;
    const int z = (flags & RSX_BE_CLEAR_DEPTH) != 0;
    const int st = (flags & RSX_BE_CLEAR_STENCIL) && (s_vk.depth_aspect & VK_IMAGE_ASPECT_STENCIL_BIT);
    if (!z && !st) return;
    const VkClearValue clear = { .depthStencil = {depth, stencil} };
    mcla_clear_region(vk_eng_get(surface, VK_ENG_DEPTH), &clear, z, st, x, y, w, h);
}
