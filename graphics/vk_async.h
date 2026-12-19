/* The FIFO can fill one upload ring while the graphics queue consumes
 * another. A fence guards the command buffer, descriptor pool, and every
 * mapped byte referenced by a submitted batch. The original synchronous
 * path remains available if any allocation fails. */
static struct {
    VkCommandBuffer cmd;
    VkDescriptorPool pool;
    VkFence complete;
    vk_buffer vb, ib, ub, sb;
    int active, busy;
} mcla_async;

static void mcla_vk_join(void)
{
    if (!mcla_async.busy) return;
    const u64 start = mcla_vk_stamp();
    const VkResult done = pvkWaitForFences(s_vk.device, 1, &mcla_async.complete, VK_TRUE, UINT64_MAX);
    mcla_perf.interval.wait_ticks += mcla_vk_stamp() - start;
    if (done != VK_SUCCESS) {
        VK_LOG("graphics queue fence wait failed (%d)\n", (int)done);
        mcla_async.active = 0;
    }
    mcla_async.busy = 0;
    if (done == VK_SUCCESS && !s_eb_pending) mcla_retire_complete();
}

static void mcla_async_close(void)
{
    mcla_vk_join();
    if (mcla_async.pool) pvkDestroyDescriptorPool(s_vk.device, mcla_async.pool, NULL);
    if (mcla_async.complete) pvkDestroyFence(s_vk.device, mcla_async.complete, NULL);
    vk_destroy_buffer(&mcla_async.vb);
    vk_destroy_buffer(&mcla_async.ib);
    vk_destroy_buffer(&mcla_async.ub);
    vk_destroy_buffer(&mcla_async.sb);
    /* The second primary command buffer shares the SDK command pool and
     * is freed with that pool, whichever handle is current. */
    memset(&mcla_async, 0, sizeof mcla_async);
}

static void mcla_async_open(const VkDescriptorPoolCreateInfo* layout)
{
    const char* flag = getenv("MCLA_VK_ASYNC");
    if (!flag || strcmp(flag, "1") != 0) return;
    const VkFenceCreateInfo fence = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    const VkCommandBufferAllocateInfo alloc = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = s_vk.pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1
    };
    if (vk_create_host_buffer(&mcla_async.vb, s_eb.vb.size, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT) ||
        vk_create_host_buffer(&mcla_async.ib, s_eb.ib.size, VK_BUFFER_USAGE_INDEX_BUFFER_BIT) ||
        vk_create_host_buffer(&mcla_async.ub, s_eb.ub.size, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT) ||
        vk_create_host_buffer(&mcla_async.sb, s_eb.sb.size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT) ||
        !mcla_async.vb.coherent || !mcla_async.ib.coherent ||
        !mcla_async.ub.coherent || !mcla_async.sb.coherent ||
        pvkCreateDescriptorPool(s_vk.device, layout, NULL, &mcla_async.pool) != VK_SUCCESS ||
        pvkCreateFence(s_vk.device, &fence, NULL, &mcla_async.complete) != VK_SUCCESS ||
        pvkAllocateCommandBuffers(s_vk.device, &alloc, &mcla_async.cmd) != VK_SUCCESS) {
        mcla_async_close();
        VK_LOG("second upload ring unavailable, using a single ring\n");
        return;
    }
    mcla_async.active = 1;
    VK_LOG("asynchronous recording on two fence-protected rings\n");
}

/* Called only at a full batch boundary. Partial batches still drain when
 * the host requests a readback or destroys a resource. */
static void mcla_vk_rotate(void)
{
    if (!s_eb_pending) return;
    mcla_vk_join();
    if (!mcla_async.active ||
        pvkResetDescriptorPool(s_vk.device, mcla_async.pool, 0) != VK_SUCCESS ||
        pvkResetFences(s_vk.device, 1, &mcla_async.complete) != VK_SUCCESS) {
        vk_eng_flush();
        return;
    }
    mcla_vk_end_pass();
    const VkSubmitInfo submit = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .commandBufferCount = 1, .pCommandBuffers = &s_vk.cmd
    };
    if (pvkEndCommandBuffer(s_vk.cmd) != VK_SUCCESS ||
        vk_queue_submit(&submit, mcla_async.complete) != VK_SUCCESS) {
        VK_LOG("asynchronous queue submission failed\n");
        mcla_async.active = 0;
        s_eb_pending = 0;
        return;
    }
    mcla_async.busy = 1;
    ++mcla_perf.interval.queue;
    ++mcla_perf.interval.async;
    ++mcla_perf.interval.flush;
    ++s_eb.flushes;
    const VkCommandBuffer recorded = s_vk.cmd;
    s_vk.cmd = mcla_async.cmd;
    mcla_async.cmd = recorded;
    const VkDescriptorPool descriptors = s_eb.pool;
    s_eb.pool = mcla_async.pool;
    mcla_async.pool = descriptors;
#define MCLA_NEXT_BUFFER(field) do { \
        const vk_buffer old = s_eb.field; \
        s_eb.field = mcla_async.field; \
        mcla_async.field = old; \
    } while (0)
    MCLA_NEXT_BUFFER(vb);
    MCLA_NEXT_BUFFER(ib);
    MCLA_NEXT_BUFFER(ub);
    MCLA_NEXT_BUFFER(sb);
#undef MCLA_NEXT_BUFFER
    s_eb.vb_head = s_eb.ib_head = s_eb.ub_head = s_eb.sb_head = 0;
    s_eb.sets = 0;
    s_eb_pending = 0;
    s_vk.present_order = 1;
}
