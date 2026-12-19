/* Reinterpret a live Z24S8 image as the guest's A8R8G8B8 texture.
 * Source and output remain resident on the graphics queue. No implicit
 * readback, endian swap on the CPU or re-upload of the guest rows. */
static VkPipeline mcla_depth_pipe;

static void mcla_depth_close(void)
{
    if (mcla_depth_pipe) pvkDestroyPipeline(s_vk.device, mcla_depth_pipe, NULL);
    mcla_depth_pipe = VK_NULL_HANDLE;
}

static VkPipeline mcla_depth_pipeline(VkRenderPass pass)
{
    if (mcla_depth_pipe) return mcla_depth_pipe;
    static const char vs[] =
        "float4 main(uint i : SV_VertexID) : SV_Position {\n"
        "  return float4(i == 1 ? 3 : -1, i == 2 ? 3 : -1, 0, 1);\n"
        "}\n";
    static const char fs[] =
        "Texture2D<float> source : register(t0);\n"
        "float4 main(float4 pos : SV_Position) : SV_Target {\n"
        "  float z = saturate(source.Load(int3(int2(pos.xy), 0)));\n"
        /* Round z * (2^24 - 1) without the large intermediate losing
         * the 0.5 needed for rounding, including at the far plane. */
        "  float units = z * 16777216.0;\n"
        "  float rem = frac(units) - z;\n"
        "  uint d = uint(int(units) + int(rem >= 0.5) - int(rem < -0.5));\n"
        "  d = min(d, 0x00ffffffu);\n"
        "  return float4((d >> 8) & 255, d & 255, 0, d >> 16) / 255.0;\n"
        "}\n";
    VkShaderModule vert = VK_NULL_HANDLE, frag = VK_NULL_HANDLE;
    if (vk_eng_translate(vs, RSX_SHADER_STAGE_VERTEX, &vert)) return VK_NULL_HANDLE;
    if (vk_eng_translate(fs, RSX_SHADER_STAGE_FRAGMENT, &frag)) {
        pvkDestroyShaderModule(s_vk.device, vert, NULL);
        return VK_NULL_HANDLE;
    }
    const VkPipelineShaderStageCreateInfo programs[2] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vert, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = frag, .pName = "main" }
    };
    const VkPipelineVertexInputStateCreateInfo vertex = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    const VkPipelineInputAssemblyStateCreateInfo assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    const VkPipelineViewportStateCreateInfo viewport = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1, .scissorCount = 1 };
    const VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .polygonMode = VK_POLYGON_MODE_FILL, .lineWidth = 1.0f };
    const VkPipelineMultisampleStateCreateInfo sampling = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
    const VkPipelineColorBlendAttachmentState write = { .colorWriteMask = 15 };
    const VkPipelineColorBlendStateCreateInfo blend = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = 1, .pAttachments = &write };
    const VkDynamicState states[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    const VkPipelineDynamicStateCreateInfo dynamic = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = 2, .pDynamicStates = states };
    const VkGraphicsPipelineCreateInfo pipeline = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .stageCount = 2, .pStages = programs, .pVertexInputState = &vertex,
        .pInputAssemblyState = &assembly, .pViewportState = &viewport,
        .pRasterizationState = &raster, .pMultisampleState = &sampling,
        .pColorBlendState = &blend, .pDynamicState = &dynamic,
        .layout = s_g.pipe_layout, .renderPass = pass };
    VkPipeline created = VK_NULL_HANDLE;
    const VkResult result = pvkCreateGraphicsPipelines(s_vk.device, VK_NULL_HANDLE, 1, &pipeline, NULL, &created);
    pvkDestroyShaderModule(s_vk.device, vert, NULL);
    pvkDestroyShaderModule(s_vk.device, frag, NULL);
    if (result != VK_SUCCESS) return VK_NULL_HANDLE;
    return mcla_depth_pipe = created;
}

static u32 mcla_depth_as_color(void* user, u32 depth, u32 w, u32 h, u32 format)
{
    vk_eng_obj* z = vk_eng_get(depth, VK_ENG_DEPTH);
    if (!z || !w || !h || format != 0x85 || !z->depth_sampled) return 0;
    const mcla_surface size = mcla_depth_region(z, 0, 0, w, h);
    u32 x = 0, y = 0, physical_w = w, physical_h = h;
    if (!mcla_display_region(size, &x, &y, &physical_w, &physical_h)) return 0;
    if (!z->depth_view) {
        const VkImageViewCreateInfo view = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image = z->im.img, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = z->fmt,
            .subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1}
        };
        VkImageView sampling = VK_NULL_HANDLE;
        if (pvkCreateImageView(s_vk.device, &view, NULL, &sampling)) return 0;
        z->depth_view = sampling;
    }
    const VkRenderPass pass = mcla_clear_pass(VK_FORMAT_R8G8B8A8_UNORM, 0, 0);
    if (!pass) return 0;
    const VkPipeline pipeline = mcla_depth_pipeline(pass);
    if (!pipeline) return 0;
    u32 id = z->depth_color;
    vk_eng_obj* dst = vk_eng_get(id, VK_ENG_COLOR);
    if (!dst || dst->snapshot != 2 || dst->w != physical_w || dst->h != physical_h) {
        id = vk_eng_color_target_create(user, RSX_BE_FMT_R8G8B8A8, w, h, NULL, 0);
        if (!id) return 0;
        dst = &s_eobj[id];
        dst->snapshot = 2;
        if (dst->w != physical_w || dst->h != physical_h) goto fail;
    }
    if (!dst->clear_fb) {
        const VkFramebufferCreateInfo info = {
            .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = pass,
            .attachmentCount = 1, .pAttachments = &dst->im.view,
            .width = dst->w, .height = dst->h, .layers = 1
        };
        VkFramebuffer fb = VK_NULL_HANDLE;
        if (pvkCreateFramebuffer(s_vk.device, &info, NULL, &fb) != VK_SUCCESS) goto fail;
        dst->clear_fb = fb;
    }
    const int batch = vk_eb_active();
    VkDescriptorSet set = s_g.set;
    if (batch) {
        if (s_eb.sets == VK_EB_MAX_SETS) vk_eng_flush();
        const VkDescriptorSetAllocateInfo alloc = {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = s_eb.pool,
            .descriptorSetCount = 1, .pSetLayouts = &s_g.set_layout };
        if (pvkAllocateDescriptorSets(s_vk.device, &alloc, &set) != VK_SUCCESS) goto fail;
        ++s_eb.sets;
    }
    if ((!batch || !s_eb_pending) && vk_begin()) goto fail;
    VkDescriptorImageInfo source[RSX_MAX_TEXTURES];
    for (u32 i = 0; i < RSX_MAX_TEXTURES; ++i)
        source[i] = (VkDescriptorImageInfo){ VK_NULL_HANDLE, z->depth_view, VK_IMAGE_LAYOUT_GENERAL };
    const VkWriteDescriptorSet binding = {
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set,
        .dstBinding = RSX_SPIRV_TEXTURE_BINDING, .descriptorCount = RSX_MAX_TEXTURES,
        .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, .pImageInfo = source };
    pvkUpdateDescriptorSets(s_vk.device, 1, &binding, 0, NULL);
    vk_cmd_after_everything(s_vk.cmd);
    const VkRect2D area = {{0, 0}, {dst->w, dst->h}};
    const VkViewport vp = {0, 0, (float)dst->w, (float)dst->h, 0, 1};
    const VkClearValue clear = {0};
    const VkRenderPassBeginInfo begin = {
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = pass,
        .framebuffer = dst->clear_fb, .renderArea = area, .clearValueCount = 1, .pClearValues = &clear };
    pvkCmdBeginRenderPass(s_vk.cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
    pvkCmdBindPipeline(s_vk.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    pvkCmdBindDescriptorSets(s_vk.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s_g.pipe_layout,
                             0, 1, &set, 0, NULL);
    pvkCmdSetViewport(s_vk.cmd, 0, 1, &vp);
    pvkCmdSetScissor(s_vk.cmd, 0, 1, &area);
    pvkCmdDraw(s_vk.cmd, 3, 1, 0, 0);
    pvkCmdEndRenderPass(s_vk.cmd);
    vk_barrier_image(dst->im.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_GENERAL);
    if (batch) vk_eb_recorded();
    else if (vk_submit_and_wait()) goto fail;
    ++mcla_perf.interval.packed;
    z->depth_color = id;
    return id;
fail:
    if (id != z->depth_color) vk_eng_release(user, id);
    return 0;
}
