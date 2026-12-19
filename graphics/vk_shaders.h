#pragma once

#include <vulkan/vulkan.h>
#include "rsx_draw_engine.h"

#ifdef __cplusplus
#include <string>
#include <vector>

// Called under the SDK translator's lock. The key is stage plus full HLSL.
bool mcla_spirv_load(const std::string& key, std::vector<unsigned>& words) noexcept;
bool mcla_spirv_accept(const std::string& key, const std::vector<unsigned>& words,
                       char* log, unsigned capacity) noexcept;
extern "C" {
#endif

// Only values. Shader modules, render passes and layouts belong to one device.
typedef struct mcla_vk_recipe {
    unsigned char shader[2][32];
    rsx_be_render_state state;
    uint32_t count, stride, targets, format, cubes, topology;
} mcla_vk_recipe;

typedef VkPipeline (*mcla_vk_build_fn)(const mcla_vk_recipe*, VkShaderModule, VkShaderModule);

void mcla_vk_open(VkDevice, VkPhysicalDevice, PFN_vkGetPhysicalDeviceProperties,
                  PFN_vkGetDeviceProcAddr);
void mcla_vk_close(void);
VkPipelineCache mcla_vk_driver_cache(void);
void mcla_vk_prewarm(mcla_vk_build_fn);
void mcla_vk_identify(mcla_vk_recipe*, const char* vs, const char* ps);
VkPipeline mcla_vk_take(mcla_vk_recipe*, uint32_t topology);
void mcla_vk_record(const mcla_vk_recipe*);

typedef struct mcla_vk_counts {
    uint64_t loaded, stored, invalid, errors;
    uint64_t driver_loaded, driver_stored, recorded, precompiled, reused;
} mcla_vk_counts;
mcla_vk_counts mcla_vk_stats(void);

#ifdef __cplusplus
}
#endif
