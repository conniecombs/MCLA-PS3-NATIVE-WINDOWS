/* A sequence of draws writing the same attachments can share a Vulkan
 * subpass. Uploads, snapshots, clears, target changes and submission close
 * the pass. The next pass orders all preceding writes before its reads. */
static struct {
    VkRenderPass pass;
    VkFramebuffer framebuffer;
    VkPipeline pipeline;
    u32 width, height;
    int join, reuse, state_valid;
    VkViewport viewport;
    VkRect2D scissor;
    VkBuffer index;
    u32 stencil;
    float blend[4], bounds[2], bias[2];
} mcla_batch;

static void mcla_vk_batch_init(void)
{
    const char* setting = getenv("MCLA_VK_MERGE_PASSES");
    memset(&mcla_batch, 0, sizeof mcla_batch);
    const char* reuse = getenv("MCLA_VK_STATE");
    mcla_batch.reuse = !reuse || strcmp(reuse, "0");
    mcla_batch.join = !setting || strcmp(setting, "0") != 0;
}

static void mcla_vk_end_pass(void)
{
    if (!mcla_batch.pass) return;
    pvkCmdEndRenderPass(s_vk.cmd);
    mcla_batch.pass = VK_NULL_HANDLE;
    mcla_batch.pipeline = VK_NULL_HANDLE;
}

static void mcla_vk_pass(VkRenderPass pass, VkFramebuffer fb, VkPipeline pipeline, u32 w, u32 h)
{
    if (!mcla_batch.join || mcla_batch.pass != pass || mcla_batch.framebuffer != fb ||
        mcla_batch.width != w || mcla_batch.height != h) {
        mcla_vk_end_pass();
        vk_cmd_after_everything(s_vk.cmd);
        const VkRenderPassBeginInfo begin = {
            .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
            .renderPass = pass, .framebuffer = fb, .renderArea = {{0, 0}, {w, h}}
        };
        pvkCmdBeginRenderPass(s_vk.cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
        mcla_batch.pass = pass;
        mcla_batch.framebuffer = fb;
        mcla_batch.width = w;
        mcla_batch.height = h;
        ++mcla_perf.interval.passes;
    }
    if (pipeline != mcla_batch.pipeline) {
        pvkCmdBindPipeline(s_vk.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        mcla_batch.pipeline = pipeline;
        mcla_batch.state_valid = 0;
        mcla_batch.index = VK_NULL_HANDLE;
    }
}

/* Only consecutive draws on the same pipeline and pass share state.
 * Starting another pass resets the pipeline handle, and the first bind
 * invalidates all dynamic values. Compare float bits including signed zero. */
static void mcla_vk_dynamic(const VkViewport* vp, const VkRect2D* sc, u32 stencil,
                            const float* blend, const float* bounds, const float* bias)
{
    const int reset = !mcla_batch.state_valid;
    if (reset || memcmp(vp, &mcla_batch.viewport, sizeof *vp)) {
        pvkCmdSetViewport(s_vk.cmd, 0, 1, vp);
        mcla_batch.viewport = *vp;
    }
    if (reset || memcmp(sc, &mcla_batch.scissor, sizeof *sc)) {
        pvkCmdSetScissor(s_vk.cmd, 0, 1, sc);
        mcla_batch.scissor = *sc;
    }
    if (reset || stencil != mcla_batch.stencil) {
        pvkCmdSetStencilReference(s_vk.cmd, VK_STENCIL_FACE_FRONT_AND_BACK, stencil);
        mcla_batch.stencil = stencil;
    }
    if (reset || memcmp(blend, mcla_batch.blend, sizeof mcla_batch.blend)) {
        pvkCmdSetBlendConstants(s_vk.cmd, blend);
        memcpy(mcla_batch.blend, blend, sizeof mcla_batch.blend);
    }
    if (s_vk.depth_bounds_ok && (reset || memcmp(bounds, mcla_batch.bounds, sizeof mcla_batch.bounds))) {
        pvkCmdSetDepthBounds(s_vk.cmd, bounds[0], bounds[1]);
        memcpy(mcla_batch.bounds, bounds, sizeof mcla_batch.bounds);
    }
    if (reset || memcmp(bias, mcla_batch.bias, sizeof mcla_batch.bias)) {
        pvkCmdSetDepthBias(s_vk.cmd, bias[0], 0.0f, bias[1]);
        memcpy(mcla_batch.bias, bias, sizeof mcla_batch.bias);
    }
    mcla_batch.state_valid = mcla_batch.reuse;
}

static void mcla_vk_indexed(VkBuffer ibuf, VkDeviceSize ioff, u32 count)
{
    /* The upload ring reserves aligned uint32 indices. Changing firstIndex
     * preserves the index value and vertex ID seen by the shader. */
    if (!mcla_batch.reuse || (ioff & 3) || ioff / 4 > 0xffffffffull) {
        pvkCmdBindIndexBuffer(s_vk.cmd, ibuf, ioff, VK_INDEX_TYPE_UINT32);
        mcla_batch.index = VK_NULL_HANDLE;
        pvkCmdDrawIndexed(s_vk.cmd, count, 1, 0, 0, 0);
        return;
    }
    if (mcla_batch.index != ibuf) {
        pvkCmdBindIndexBuffer(s_vk.cmd, ibuf, 0, VK_INDEX_TYPE_UINT32);
        mcla_batch.index = ibuf;
    }
    pvkCmdDrawIndexed(s_vk.cmd, count, 1, (u32)(ioff / 4), 0, 0);
}
