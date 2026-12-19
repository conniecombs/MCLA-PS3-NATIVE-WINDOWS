#include "display_filter.h"
#include "rsx_shader_spirv.h"
#if MCLA_FILTER_CACHE
#include "vk_shaders.h"
#endif

#include <array>
#include <cstdio>
#include <string>
#include <vector>

namespace mcla::filter {
namespace {
// Direct texel fetches keep the kernel independent of guest sampler state.
constexpr auto vertex = R"(
struct Screen { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
Screen main(uint i : SV_VertexID) {
    Screen v;
    v.uv = float2((i << 1) & 2, i & 2);
    v.pos = float4(v.uv.x * 2 - 1, 1 - v.uv.y * 2, 0, 1);
    return v;
})";

constexpr auto fragment = R"(
Texture2D<float4> source : register(t0);

float4 tap(int2 p, int2 last) {
    return source.Load(int3(clamp(p, int2(0, 0), last), 0));
}
float kernel(float x) {
    float t = abs(x) * 3.14159265359;
    if (t < 0.0001) return 1;
    return 2 * sin(t) * sin(0.5 * t) / (t * t);
}
float4 weights(float f) {
    float4 w = float4(kernel(1 + f), kernel(f), kernel(1 - f), kernel(2 - f));
    return w / dot(w, float4(1, 1, 1, 1));
}
float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    uint w, h;
    source.GetDimensions(w, h);
    int2 last = int2(w, h) - 1;
    float2 p = uv * float2(w, h) - 0.5;
    int2 base = int2(floor(p));
    int2 nearest = int2(floor(p + 0.5));
    float2 f = frac(p);
    float4 c;
#if LANCZOS
    float4 wx = weights(f.x);
    float4 wy = weights(f.y);
    c = 0;
    [unroll] for (int j = 0; j < 4; ++j) {
        float4 row = 0;
        [unroll] for (int i = 0; i < 4; ++i)
            row += tap(base + int2(i-1, j-1), last) * wx[i];
        c += row * wy[j];
    }
    // Keep ringing within the local range of the four nearest texels.
    float4 a = tap(base, last);
    float4 b = tap(base + int2(1,0), last);
    float4 d = tap(base + int2(0,1), last);
    float4 e = tap(base + int2(1,1), last);
    c = clamp(c, min(min(a,b), min(d,e)), max(max(a,b), max(d,e)));
#elif NEAREST
    c = tap(nearest, last);
#else
    c = lerp(lerp(tap(base, last), tap(base + int2(1,0), last), f.x),
             lerp(tap(base + int2(0,1), last), tap(base + int2(1,1), last), f.x), f.y);
#endif
#if STRENGTH
    float3 left = tap(nearest - int2(1,0), last).rgb;
    float3 right = tap(nearest + int2(1,0), last).rgb;
    float3 up = tap(nearest - int2(0,1), last).rgb;
    float3 down = tap(nearest + int2(0,1), last).rgb;
    float3 avg = (left + right + up + down) * 0.25;
    float3 lo = min(c.rgb, min(min(left,right),min(up,down)));
    float3 hi = max(c.rgb, max(max(left,right),max(up,down)));
    c.rgb = clamp(c.rgb + (c.rgb - avg) * (STRENGTH / 100.0), lo, hi);
#endif
    return c;
})";

struct State {
    VkDevice device{};
    VkExtent2D extent{};
    VkDescriptorSetLayout set_layout{};
    VkDescriptorPool pool{};
    std::array<VkDescriptorSet, 8> sets{};
    VkPipelineLayout layout{};
    VkRenderPass render_pass{};
    VkFramebuffer framebuffer{};
    VkPipeline pipeline{};
    PFN_vkGetDeviceProcAddr get{};
    PFN_vkCmdClearColorImage clear{};
    PFN_vkCmdPipelineBarrier barrier{};
    PFN_vkUpdateDescriptorSets update{};
    PFN_vkCmdBeginRenderPass begin{};
    PFN_vkCmdEndRenderPass end{};
    PFN_vkCmdBindPipeline bind{};
    PFN_vkCmdBindDescriptorSets bind_sets{};
    PFN_vkCmdSetViewport viewport{};
    PFN_vkCmdSetScissor scissor{};
    PFN_vkCmdDraw triangle{};
} state;

#define DEVICE_FN(name) reinterpret_cast<PFN_##name>(state.get(state.device, #name))

struct Module {
    VkShaderModule module{};
    ~Module() {
        if (module) DEVICE_FN(vkDestroyShaderModule)(state.device, module, nullptr);
    }
    bool make(const char* source, int stage) {
        std::vector<uint32_t> words(65536);
        unsigned count{};
        char error[2048]{};
        if (rsx_hlsl_to_spirv(source, stage, words.data(), static_cast<unsigned>(words.size()),
                               &count, error, sizeof error) || !count) {
            std::fprintf(stderr, "[display] filter shader failed: %s\n", error);
            return false;
        }
        VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        info.codeSize = count * 4;
        info.pCode = words.data();
        return DEVICE_FN(vkCreateShaderModule)(state.device, &info, nullptr, &module) == VK_SUCCESS;
    }
};

bool prepare(VkImageView target, unsigned slots, bool lanczos, bool nearest, unsigned sharpen) {
    if (slots == 0 || slots > state.sets.size()) return false;
    const auto device = state.device;
    const VkDescriptorSetLayoutBinding texture{RSX_SPIRV_TEXTURE_BINDING,
        VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo set{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    set.bindingCount = 1;
    set.pBindings = &texture;
    if (DEVICE_FN(vkCreateDescriptorSetLayout)(device, &set, nullptr, &state.set_layout)) return false;
    VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout.setLayoutCount = 1;
    layout.pSetLayouts = &state.set_layout;
    if (DEVICE_FN(vkCreatePipelineLayout)(device, &layout, nullptr, &state.layout)) return false;

    VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, slots};
    VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool.maxSets = slots;
    pool.poolSizeCount = 1;
    pool.pPoolSizes = &size;
    if (DEVICE_FN(vkCreateDescriptorPool)(device, &pool, nullptr, &state.pool)) return false;
    std::array<VkDescriptorSetLayout, 8> layouts;
    layouts.fill(state.set_layout);
    VkDescriptorSetAllocateInfo alloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    alloc.descriptorPool = state.pool;
    alloc.descriptorSetCount = slots;
    alloc.pSetLayouts = layouts.data();
    if (DEVICE_FN(vkAllocateDescriptorSets)(device, &alloc, state.sets.data())) return false;

    VkAttachmentDescription attachment{};
    attachment.format = VK_FORMAT_R8G8B8A8_UNORM;
    attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.initialLayout = attachment.finalLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkAttachmentReference color{0, VK_IMAGE_LAYOUT_GENERAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &color;
    VkRenderPassCreateInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    pass.attachmentCount = 1;
    pass.pAttachments = &attachment;
    pass.subpassCount = 1;
    pass.pSubpasses = &subpass;
    if (DEVICE_FN(vkCreateRenderPass)(device, &pass, nullptr, &state.render_pass)) return false;
    VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fb.renderPass = state.render_pass;
    fb.attachmentCount = 1;
    fb.pAttachments = &target;
    fb.width = state.extent.width;
    fb.height = state.extent.height;
    fb.layers = 1;
    if (DEVICE_FN(vkCreateFramebuffer)(device, &fb, nullptr, &state.framebuffer)) return false;

    Module vs, ps;
    const auto shader = "#define LANCZOS " + std::to_string(lanczos) +
                        "\n#define NEAREST " + std::to_string(nearest) +
                        "\n#define STRENGTH " + std::to_string(sharpen) + "\n" + fragment;
    if (!vs.make(vertex, RSX_SHADER_STAGE_VERTEX) ||
        !ps.make(shader.c_str(), RSX_SHADER_STAGE_FRAGMENT)) return false;
    VkPipelineShaderStageCreateInfo stages[2]{};
    for (unsigned i = 0; i < 2; ++i) {
        stages[i].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[i].stage = i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
        stages[i].module = i ? ps.module : vs.module;
        stages[i].pName = "main";
    }
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.lineWidth = 1;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState write{};
    write.colorWriteMask = 15;
    VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = 1;
    blend.pAttachments = &write;
    VkDynamicState dynamics[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dyn{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dyn.dynamicStateCount = 2;
    dyn.pDynamicStates = dynamics;
    VkGraphicsPipelineCreateInfo create{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    create.stageCount = 2;
    create.pStages = stages;
    create.pVertexInputState = &vi;
    create.pInputAssemblyState = &ia;
    create.pViewportState = &vp;
    create.pRasterizationState = &raster;
    create.pMultisampleState = &ms;
    create.pColorBlendState = &blend;
    create.pDynamicState = &dyn;
    create.renderPass = state.render_pass;
    create.layout = state.layout;
    VkPipelineCache cache{};
#if MCLA_FILTER_CACHE
    cache = mcla_vk_driver_cache();
#endif
    return DEVICE_FN(vkCreateGraphicsPipelines)(device, cache, 1, &create, nullptr, &state.pipeline)
        == VK_SUCCESS;
}
} // namespace

void open(VkDevice device, PFN_vkGetDeviceProcAddr proc, VkImageView output,
          VkExtent2D extent, unsigned slots, bool lanczos, bool nearest, unsigned sharpen) {
    state.device = device;
    state.get = proc;
    state.extent = extent;
    state.clear = DEVICE_FN(vkCmdClearColorImage);
    state.barrier = DEVICE_FN(vkCmdPipelineBarrier);
    if (!lanczos && !sharpen) return;
    state.update = DEVICE_FN(vkUpdateDescriptorSets);
    state.begin = DEVICE_FN(vkCmdBeginRenderPass);
    state.end = DEVICE_FN(vkCmdEndRenderPass);
    state.bind = DEVICE_FN(vkCmdBindPipeline);
    state.bind_sets = DEVICE_FN(vkCmdBindDescriptorSets);
    state.viewport = DEVICE_FN(vkCmdSetViewport);
    state.scissor = DEVICE_FN(vkCmdSetScissor);
    state.triangle = DEVICE_FN(vkCmdDraw);
    try {
        if (prepare(output, slots, lanczos, nearest, sharpen)) {
            std::fprintf(stderr, "[display] Vulkan filter=%s sharpen=%u%%\n",
                         lanczos ? "lanczos2" : nearest ? "nearest" : "linear", sharpen);
            return;
        }
    } catch (...) {}
    std::fprintf(stderr, "[display] filter unavailable, using Vulkan image blit\n");
}

bool draw(VkCommandBuffer cb, unsigned slot, VkImageView source, VkImage output, VkRect2D area) {
    if (!state.pipeline || !source || slot >= state.sets.size() || !state.sets[slot]) {
        if (area.extent.width != state.extent.width || area.extent.height != state.extent.height) {
            VkImageSubresourceRange sub{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            VkClearColorValue black{};
            black.float32[3] = 1;
            state.clear(cb, output, VK_IMAGE_LAYOUT_GENERAL, &black, 1, &sub);
            VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            barrier.srcAccessMask = barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            state.barrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                          1, &barrier, 0, nullptr, 0, nullptr);
        }
        return false;
    }

    // The SDK waits on this presentation slot's fence before reusing it.
    VkDescriptorImageInfo image{VK_NULL_HANDLE, source, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet update{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    update.dstSet = state.sets[slot];
    update.dstBinding = RSX_SPIRV_TEXTURE_BINDING;
    update.descriptorCount = 1;
    update.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    update.pImageInfo = &image;
    state.update(state.device, 1, &update, 0, nullptr);

    VkClearValue black{};
    black.color.float32[3] = 1;
    VkRenderPassBeginInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    info.renderPass = state.render_pass;
    info.framebuffer = state.framebuffer;
    info.renderArea.extent = state.extent;
    info.clearValueCount = 1;
    info.pClearValues = &black;
    VkViewport vp{float(area.offset.x), float(area.offset.y), float(area.extent.width),
                  float(area.extent.height), 0, 1};
    state.begin(cb, &info, VK_SUBPASS_CONTENTS_INLINE);
    state.bind(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, state.pipeline);
    state.bind_sets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, state.layout, 0, 1, &state.sets[slot], 0, nullptr);
    state.viewport(cb, 0, 1, &vp);
    state.scissor(cb, 0, 1, &area);
    state.triangle(cb, 3, 1, 0, 0);
    state.end(cb);
    return true;
}

void close() {
    if (state.pipeline) DEVICE_FN(vkDestroyPipeline)(state.device, state.pipeline, nullptr);
    if (state.framebuffer) DEVICE_FN(vkDestroyFramebuffer)(state.device, state.framebuffer, nullptr);
    if (state.render_pass) DEVICE_FN(vkDestroyRenderPass)(state.device, state.render_pass, nullptr);
    if (state.pool) DEVICE_FN(vkDestroyDescriptorPool)(state.device, state.pool, nullptr);
    if (state.layout) DEVICE_FN(vkDestroyPipelineLayout)(state.device, state.layout, nullptr);
    if (state.set_layout) DEVICE_FN(vkDestroyDescriptorSetLayout)(state.device, state.set_layout, nullptr);
    state = {};
}
#undef DEVICE_FN
} // namespace mcla::filter
