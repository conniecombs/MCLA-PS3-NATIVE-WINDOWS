#pragma once
#include <windows.h>
#include <vulkan/vulkan.h>
#include "rsx_draw_engine.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct mcla_surface {
    uint32_t guest_w, guest_h;
    uint32_t width, height;
} mcla_surface;

typedef struct mcla_display_counts {
    uint32_t color_width, color_height, depth_width, depth_height;
    uint32_t scaled_draws, hud_draws, filtered, samplers, swapchains;
    float anisotropy;
} mcla_display_counts;

void mcla_display_init(uint32_t width, uint32_t height);
// Retain the full guest canvas when the wide camera exposes the empty
// space beyond the map. Round the inset down to protect both inner edges.
static inline uint32_t mcla_scene_inset(uint32_t width, uint32_t height) {
    const uint64_t w = (uint64_t)width * 9, h = (uint64_t)height * 16;
    return w > h && h ? (uint32_t)(960 * (w - h) / w) : 0;
}
uint32_t mcla_display_scene_inset(void);
uint32_t mcla_display_guest_width(void);
uint32_t mcla_display_guest_height(void);
HWND mcla_display_window(const char* class_name, const char* title);
int mcla_display_fullscreen(void);
int mcla_display_exclusive(void);
int mcla_display_outdated(VkResult result);
uint32_t mcla_display_extensions(PFN_vkGetInstanceProcAddr proc, const char** extensions);
void mcla_display_features(VkPhysicalDevice gpu, PFN_vkGetPhysicalDeviceProperties properties,
                           const VkPhysicalDeviceFeatures* available, VkPhysicalDeviceFeatures* enabled);
void mcla_display_sampler(VkSamplerCreateInfo* sampler);
VkResult mcla_display_swapchain(VkInstance instance, PFN_vkGetInstanceProcAddr get_instance,
                                VkPhysicalDevice gpu, VkDevice device, PFN_vkGetDeviceProcAddr get_device,
                                HWND hwnd, int fullscreen, VkSwapchainCreateInfoKHR* info, VkSwapchainKHR* out);
mcla_surface mcla_display_surface(uint32_t* w, uint32_t* h, int depth);
int mcla_display_region(mcla_surface size, uint32_t* x, uint32_t* y, uint32_t* w, uint32_t* h);
const void* mcla_display_upload(const void* src, uint32_t* pitch, uint32_t bpp,
                                uint32_t from_w, uint32_t from_h, uint32_t to_w, uint32_t to_h);
void mcla_display_read(void* dst, uint32_t pitch, const void* src, uint32_t bpp,
                       mcla_surface size, uint32_t x, uint32_t y, uint32_t w, uint32_t h);
void mcla_display_view(mcla_surface size, const float* viewport, const uint32_t* scissor,
                       const rsx_be_render_state* state, uint32_t targets, VkViewport* vp, VkRect2D* sc,
                       float* logical_position);
int mcla_display_adjust_position(const char** shader);
int mcla_display_vertex_bindings(const char** shader);
VkFilter mcla_display_filter(void);
void mcla_display_prepare(VkDevice, PFN_vkGetDeviceProcAddr, VkImageView target, uint32_t slots);
int mcla_display_present(VkCommandBuffer, uint32_t slot, VkImageView source, VkImage target,
                         VkImageBlit* blit);
void mcla_display_release(void);
mcla_display_counts mcla_display_stats(void);

#ifdef __cplusplus
}
#endif
