/* The fragment stage owns t0..15 and s0..15. Keep the four vertex
 * textures in separate registers, visible only to the vertex stage. */
enum {
    MCLA_VERTEX_SLOTS = 4,
    MCLA_VERTEX_DESCRIPTORS = MCLA_VERTEX_SLOTS * 2,
    MCLA_VERTEX_IMAGES = RSX_SPIRV_TEXTURE_BINDING + 16,
    MCLA_VERTEX_SAMPLERS = RSX_SPIRV_SAMPLER_BINDING + 16
};

static u32 mcla_vertex_textures[MCLA_VERTEX_SLOTS];
static rsx_be_sampler_desc mcla_vertex_samplers[MCLA_VERTEX_SLOTS];

static void mcla_vertex_layout(VkDescriptorSetLayoutBinding* bindings)
{
    for (u32 i = 0; i < MCLA_VERTEX_SLOTS; ++i) {
        bindings[i * 2] = (VkDescriptorSetLayoutBinding){
            MCLA_VERTEX_IMAGES + i, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1,
            VK_SHADER_STAGE_VERTEX_BIT, NULL
        };
        bindings[i * 2 + 1] = (VkDescriptorSetLayoutBinding){
            MCLA_VERTEX_SAMPLERS + i, VK_DESCRIPTOR_TYPE_SAMPLER, 1,
            VK_SHADER_STAGE_VERTEX_BIT, NULL
        };
    }
}

static void mcla_vertex_bind(const u32* textures, const rsx_be_sampler_desc* samplers, u32 mask)
{
    for (u32 i = 0; i < MCLA_VERTEX_SLOTS; ++i) {
        mcla_vertex_textures[i] = (mask & (1u << i)) ? textures[i] : 0;
        if (mcla_vertex_textures[i] && samplers) mcla_vertex_samplers[i] = samplers[i];
    }
}
