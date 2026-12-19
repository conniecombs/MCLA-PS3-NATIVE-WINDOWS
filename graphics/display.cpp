#include "display.h"
#include "display_filter.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>

namespace {
enum class Mode { Windowed, Borderless, Exclusive };
enum class Anchor { Stretch, Left, Center, Right };
enum class Filter { Linear, Nearest, Lanczos };

struct Options {
    Mode mode{};
    Anchor hud{};
    Filter filter{};
    unsigned width{}, height{}, guest_w{}, guest_h{}, scale{}, af{}, sharpen{}, monitor{};
    unsigned scene_samples{};
    bool hidden{}, vsync{}, wide{}, scale_targets{}, scene_targets{}, exclusive_supported{};
} options;
mcla_display_counts counts{};

struct Ini {
    wchar_t path[32768]{};
    Ini() {
        if (GetEnvironmentVariableW(L"MCLA_CONFIG", path, std::size(path)) >= std::size(path))
            path[0] = 0;
    }
    unsigned number(const wchar_t* name, unsigned fallback, unsigned lo, unsigned hi) const {
        if (!path[0]) return fallback;
        wchar_t value[32]{};
        if (!GetPrivateProfileStringW(L"display", name, nullptr, value, std::size(value), path))
            return fallback;
        wchar_t* end{};
        const long result = std::wcstol(value, &end, 10);
        return *end || result < static_cast<long>(lo) || result > static_cast<long>(hi)
            ? fallback : static_cast<unsigned>(result);
    }
    bool is(const wchar_t* name, const wchar_t* choice) const {
        wchar_t out[32]{};
        return path[0] && GetPrivateProfileStringW(L"display", name, nullptr, out, std::size(out), path)
            && !_wcsicmp(choice, out);
    }
};

struct Monitors {
    std::array<MONITORINFO, 32> entries{};
    unsigned size{};
};
BOOL CALLBACK enumerate(HMONITOR handle, HDC, LPRECT, LPARAM context) {
    auto& list = *reinterpret_cast<Monitors*>(context);
    if (list.size == list.entries.size()) return FALSE;
    MONITORINFO info{sizeof(MONITORINFO)};
    if (GetMonitorInfoW(handle, &info)) list.entries[list.size++] = info;
    return TRUE;
}
MONITORINFO monitor() {
    Monitors list;
    EnumDisplayMonitors(nullptr, nullptr, enumerate, reinterpret_cast<LPARAM>(&list));
    if (!list.size) {
        MONITORINFO fallback{sizeof(MONITORINFO)};
        GetMonitorInfoW(MonitorFromPoint({0,0}, MONITOR_DEFAULTTOPRIMARY), &fallback);
        return fallback;
    }
    std::sort(list.entries.begin(), list.entries.begin() + list.size,
              [](const MONITORINFO& a, const MONITORINFO& b) {
        if (a.dwFlags != b.dwFlags) return a.dwFlags > b.dwFlags;
        if (a.rcMonitor.left != b.rcMonitor.left) return a.rcMonitor.left < b.rcMonitor.left;
        return a.rcMonitor.top < b.rcMonitor.top;
    });
    if (options.monitor >= list.size) {
        std::fprintf(stderr, "[display] monitor %u unavailable, using primary\n", options.monitor);
        return list.entries[0];
    }
    return list.entries[options.monitor];
}

VkPresentModeKHR present_mode(PFN_vkGetInstanceProcAddr proc, VkInstance instance,
                              VkPhysicalDevice gpu, VkSurfaceKHR surface,
                              const VkPhysicalDeviceSurfaceInfo2KHR* exclusive) {
    if (options.vsync) return VK_PRESENT_MODE_FIFO_KHR;
    VkPresentModeKHR modes[32]{};
    uint32_t n = std::size(modes);
    VkResult status = VK_ERROR_EXTENSION_NOT_PRESENT;
    if (exclusive) {
        auto query = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfacePresentModes2EXT>(
            proc(instance, "vkGetPhysicalDeviceSurfacePresentModes2EXT"));
        if (query) status = query(gpu, exclusive, &n, modes);
    } else {
        auto query = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfacePresentModesKHR>(
            proc(instance, "vkGetPhysicalDeviceSurfacePresentModesKHR"));
        if (query) status = query(gpu, surface, &n, modes);
    }
    if (status == VK_SUCCESS || status == VK_INCOMPLETE) {
        for (auto priority : {VK_PRESENT_MODE_MAILBOX_KHR, VK_PRESENT_MODE_IMMEDIATE_KHR})
            for (unsigned i = 0; i < n; ++i)
                if (priority == modes[i]) return priority;
    }
    return VK_PRESENT_MODE_FIFO_KHR;
}

unsigned edge(unsigned pos, unsigned from, unsigned to) {
    return static_cast<unsigned>((uint64_t(pos) * to + from / 2u) / from);
}

VkRect2D active_area() {
    unsigned w = options.width, h = options.height;
    if (!options.wide) {
        w = std::clamp(edge(h, options.guest_h, options.guest_w), 1u, options.width);
        h = std::clamp(edge(w, options.guest_w, options.guest_h), 1u, options.height);
    }
    return {{int((options.width - w) / 2), int((options.height - h) / 2)}, {w, h}};
}

void resample(void* dst, unsigned pitch, unsigned w, unsigned h, const void* src,
              unsigned src_pitch, unsigned src_w, unsigned src_h, unsigned bpp) {
    if (!dst || !src || !w || !h || !src_w || !src_h || !bpp ||
        uint64_t(w) * bpp > pitch || uint64_t(src_w) * bpp > src_pitch) return;
    auto pixels = static_cast<const unsigned char*>(src);
    auto output = static_cast<unsigned char*>(dst);
    // This conversion applies only to CPU transfers. Draws rasterize into
    // the native Vulkan attachments and never pass through this resampler.
    for (unsigned y = 0; y < h; ++y) {
        const auto sy = ((uint64_t(y) * 2 + 1) * src_h) / (2 * h);
        const auto* row = pixels + sy * src_pitch;
        auto* dest = output + size_t(y) * pitch;
        if (src_w == w) {
            std::memcpy(dest, row, size_t(w) * bpp);
        } else {
            for (unsigned x = 0; x < w; ++x) {
                const auto sx = ((uint64_t(x) * 2 + 1) * src_w) / (2 * w);
                std::memcpy(dest + size_t(x) * bpp, row + sx * bpp, bpp);
            }
        }
    }
}
} // namespace

extern "C" void mcla_display_init(unsigned width, unsigned height) {
    options = {};
    counts = {};
    Ini ini;
    options.width = width;
    options.height = height;
    options.hidden = GetEnvironmentVariableW(L"MCLA_HEADLESS", nullptr, 0) != 0;
    options.monitor = ini.number(L"monitor", 0, 0, 31);
    if (ini.is(L"mode", L"exclusive")) options.mode = Mode::Exclusive;
    else if (ini.is(L"mode", L"borderless") || (!ini.is(L"mode", L"windowed") &&
             ini.number(L"fullscreen", 0, 0, 1))) options.mode = Mode::Borderless;
    options.vsync = ini.number(L"vsync", 1, 0, 1);
    options.wide = ini.number(L"wide", 0, 0, 1);
    options.guest_w = ini.number(L"guest_width", 1280, 32, 4096);
    options.guest_h = ini.number(L"guest_height", 720, 32, 4096);
    options.scale_targets = ini.number(L"scale_targets", 1, 0, 1);
    options.scale = ini.number(L"render_scale", 100, 25, 200);
    const auto area = active_area().extent;
    const bool resize = area.width != options.guest_w || area.height != options.guest_h ||
                        options.scale != 100;
    options.scene_targets = ini.number(L"scene_targets", resize, 0, 1) != 0;
    options.scene_samples = ini.number(L"scene_samples", 2, 1, 2);
    options.af = ini.number(L"af", 0, 0, 16);
    if (ini.is(L"hud", L"center")) options.hud = Anchor::Center;
    else if (ini.is(L"hud", L"left")) options.hud = Anchor::Left;
    else if (ini.is(L"hud", L"right")) options.hud = Anchor::Right;
    if (ini.is(L"filter", L"nearest")) options.filter = Filter::Nearest;
    else if (ini.is(L"filter", L"lanczos")) options.filter = Filter::Lanczos;
    options.sharpen = ini.number(L"sharpen", 0, 0, 100);
    std::fprintf(stderr, "[display] output=%ux%u guest=%ux%u scale=%u%% scale_targets=%d "
                 "wide=%d scene=%d samples=%u\n",
                 width, height, options.guest_w, options.guest_h,
                 options.scale, options.scale_targets, options.wide, options.scene_targets, options.scene_samples);
}

extern "C" unsigned mcla_display_scene_inset() {
    return options.wide && options.guest_w == 1280 && options.guest_h == 720
        ? mcla_scene_inset(options.width, options.height) : 0;
}

extern "C" unsigned mcla_display_guest_width() { return options.guest_w; }
extern "C" unsigned mcla_display_guest_height() { return options.guest_h; }

extern "C" HWND mcla_display_window(const char* cls, const char* title) {
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const auto info = monitor();
    const auto& area = info.rcWork;
    const int max_w = area.right - area.left, max_h = area.bottom - area.top;
    const auto style = WS_OVERLAPPEDWINDOW;
    HWND hwnd = CreateWindowExA(0, cls, title ? title : "MCLA", style,
                                 area.left, area.top, 320, 180,
                                 nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!hwnd) return nullptr;
    RECT frame{};
    AdjustWindowRectExForDpi(&frame, style, FALSE, 0, GetDpiForWindow(hwnd));
    const int extra_w = frame.right - frame.left, extra_h = frame.bottom - frame.top;
    const double fit = std::max(0.01, std::min({1.0, double(max_w - extra_w) / options.width,
                                                double(max_h - extra_h) / options.height}));
    const int w = static_cast<int>(options.width * fit) + extra_w;
    const int h = static_cast<int>(options.height * fit) + extra_h;
    SetWindowPos(hwnd, nullptr, area.left + (max_w - w) / 2, area.top + (max_h - h) / 2,
                 w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    if (!options.hidden) {
        SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED);
        ShowWindow(hwnd, SW_SHOWNORMAL);
    }
    return hwnd;
}

extern "C" int mcla_display_fullscreen() {
    return !options.hidden && options.mode != Mode::Windowed;
}
extern "C" int mcla_display_exclusive() {
    return !options.hidden && options.mode == Mode::Exclusive && options.exclusive_supported;
}
extern "C" int mcla_display_outdated(VkResult result) {
    if (result == VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT) {
        std::fprintf(stderr, "[display] exclusive ownership lost, rebuilding the swapchain\n");
        return 1;
    }
    return result == VK_ERROR_OUT_OF_DATE_KHR;
}

extern "C" unsigned mcla_display_extensions(PFN_vkGetInstanceProcAddr proc, const char** out) {
    if (options.mode != Mode::Exclusive || options.hidden) return 0;
    auto enumerate = reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(
        proc(VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties"));
    VkExtensionProperties extensions[128]{};
    uint32_t n = std::size(extensions);
    if (!enumerate || enumerate(nullptr, &n, extensions) != VK_SUCCESS) return 0;
    auto found = [&](const char* name) {
        for (unsigned i = 0; i < n; ++i)
            if (!std::strcmp(name, extensions[i].extensionName)) return true;
        return false;
    };
    if (!found(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME) ||
        !found(VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME)) return 0;
    out[0] = VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME;
    out[1] = VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME;
    options.exclusive_supported = true;
    return 2;
}

extern "C" void mcla_display_features(VkPhysicalDevice gpu, PFN_vkGetPhysicalDeviceProperties properties,
                                      const VkPhysicalDeviceFeatures* have, VkPhysicalDeviceFeatures* want) {
    if (options.af < 2 || !have->samplerAnisotropy) return;
    VkPhysicalDeviceProperties info{};
    properties(gpu, &info);
    counts.anisotropy = std::min(float(options.af), info.limits.maxSamplerAnisotropy);
    want->samplerAnisotropy = VK_TRUE;
}

extern "C" void mcla_display_sampler(VkSamplerCreateInfo* sampler) {
    if (counts.anisotropy <= 1 || sampler->minFilter != VK_FILTER_LINEAR ||
        sampler->magFilter != VK_FILTER_LINEAR || sampler->unnormalizedCoordinates ||
        sampler->compareEnable || sampler->maxLod <= sampler->minLod) return;
    sampler->anisotropyEnable = VK_TRUE;
    sampler->maxAnisotropy = counts.anisotropy;
    ++counts.samplers;
}

extern "C" VkResult mcla_display_swapchain(VkInstance instance, PFN_vkGetInstanceProcAddr get_instance,
                                           VkPhysicalDevice gpu, VkDevice device, PFN_vkGetDeviceProcAddr get_device,
                                           HWND hwnd, int fullscreen, VkSwapchainCreateInfoKHR* info,
                                           VkSwapchainKHR* out) {
    auto create = reinterpret_cast<PFN_vkCreateSwapchainKHR>(get_device(device, "vkCreateSwapchainKHR"));
    if (!create) return VK_ERROR_EXTENSION_NOT_PRESENT;
    if (fullscreen && mcla_display_exclusive() && GetForegroundWindow() == hwnd) {
        auto caps_fn = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR>(
            get_instance(instance, "vkGetPhysicalDeviceSurfaceCapabilities2KHR"));
        auto acquire = reinterpret_cast<PFN_vkAcquireFullScreenExclusiveModeEXT>(
            get_device(device, "vkAcquireFullScreenExclusiveModeEXT"));
        auto destroy = reinterpret_cast<PFN_vkDestroySwapchainKHR>(get_device(device, "vkDestroySwapchainKHR"));
        VkSurfaceFullScreenExclusiveWin32InfoEXT display{
            VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_WIN32_INFO_EXT};
        display.hmonitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        VkSurfaceFullScreenExclusiveInfoEXT request{VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_INFO_EXT};
        request.pNext = &display;
        request.fullScreenExclusive = VK_FULL_SCREEN_EXCLUSIVE_APPLICATION_CONTROLLED_EXT;
        VkPhysicalDeviceSurfaceInfo2KHR query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SURFACE_INFO_2_KHR};
        query.surface = info->surface;
        query.pNext = &request;
        VkSurfaceCapabilitiesFullScreenExclusiveEXT exclusive_caps{
            VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_FULL_SCREEN_EXCLUSIVE_EXT};
        VkSurfaceCapabilities2KHR caps{VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_2_KHR};
        caps.pNext = &exclusive_caps;
        if (caps_fn && acquire && destroy && display.hmonitor &&
            caps_fn(gpu, &query, &caps) == VK_SUCCESS && exclusive_caps.fullScreenExclusiveSupported) {
            auto exclusive = *info;
            exclusive.pNext = &request;
            exclusive.presentMode = present_mode(get_instance, instance, gpu, info->surface, &query);
            VkSwapchainKHR candidate{};
            if (create(device, &exclusive, nullptr, &candidate) == VK_SUCCESS) {
                if (acquire(device, candidate) == VK_SUCCESS) {
                    *out = candidate;
                    ++counts.swapchains;
                    std::fprintf(stderr, "[display] exclusive fullscreen acquired\n");
                    return VK_SUCCESS;
                }
                destroy(device, candidate, nullptr);
            }
            // The first create retired the previous swapchain even on failure.
            info->oldSwapchain = VK_NULL_HANDLE;
        }
    }
    if (fullscreen && options.mode == Mode::Exclusive)
        std::fprintf(stderr, "[display] exclusive fullscreen unavailable, using borderless\n");
    info->presentMode = present_mode(get_instance, instance, gpu, info->surface, nullptr);
    const auto result = create(device, info, nullptr, out);
    if (result == VK_SUCCESS) ++counts.swapchains;
    return result;
}

extern "C" mcla_surface mcla_display_surface(unsigned* w, unsigned* h, int depth) {
    mcla_surface size{*w, *h, *w, *h};
    if (!*w || !*h || !options.scale_targets) return size;
    // Only known resolutions in the scene chain qualify. Shadow maps, probes
    // and arbitrary image-sized scratch surfaces retain their own dimensions.
    for (const auto div : {1u, 2u, 4u}) {
        const bool flip = *w == options.guest_w / div && *h == options.guest_h / div;
        const bool scene = options.scene_targets && *w == 960 / div && *h == 704 / div;
        // The main pass stores horizontal sample pairs. Its paired zeta is
        // padded to the guest canvas by the draw engine.
        const bool samples = options.scene_targets && div == 1 && *w == 1920 &&
                             (*h == 704 || (depth && *h == 720));
        // The map and mission panel reuse a padded 1280-square zeta. If
        // it cannot cover the scaled flip surface, the backend draws into
        // scratch depth while the guest clears a different attachment.
        const bool padded = depth && div == 1 && *w == 1280 && *h == 1280;
        if (!flip && !scene && !samples && !padded) continue;
        const auto [out_w, out_h] = active_area().extent;
        const float factor = std::min({options.scale / 100.f, 8192.f / std::max(out_w, 1u),
                                         8192.f / std::max(out_h, 1u)});
        *w = size.width = std::max(1u, static_cast<unsigned>(out_w * factor / div + .5f));
        *h = size.height = std::max(1u, static_cast<unsigned>(out_h * factor / div + .5f));
        if (samples) *w = size.width = std::min(8192u, *w * options.scene_samples);
        if (padded) {
            *w = size.width = std::max(*w, size.guest_w);
            *h = size.height = std::max(*h, size.guest_h);
        }
        if (div == 1 && depth) {
            counts.depth_width = *w;
            counts.depth_height = *h;
        } else if (div == 1) {
            counts.color_width = *w;
            counts.color_height = *h;
        }
        break;
    }
    return size;
}

extern "C" int mcla_display_region(mcla_surface size, unsigned* x, unsigned* y,
                                   unsigned* w, unsigned* h) {
    if (!*w || !*h || !size.width || !size.height || *x >= size.guest_w || *y >= size.guest_h ||
        *w > size.guest_w - *x || *h > size.guest_h - *y) return 0;
    const unsigned right = edge(*x + *w, size.guest_w, size.width);
    const unsigned bottom = edge(*y + *h, size.guest_h, size.height);
    *x = std::min(edge(*x, size.guest_w, size.width), size.width - 1);
    *y = std::min(edge(*y, size.guest_h, size.height), size.height - 1);
    *w = std::max(1u, right - *x);
    *h = std::max(1u, bottom - *y);
    return 1;
}

extern "C" const void* mcla_display_upload(const void* src, unsigned* pitch, unsigned bpp,
                                          unsigned from_w, unsigned from_h, unsigned w, unsigned h) try {
    if (!src || !bpp || !from_w || !from_h || !w || !h || uint64_t(from_w) * bpp > *pitch)
        return nullptr;
    if (from_w == w && from_h == h) return src;
    if (w > 8192 || h > 8192 || bpp > 16) return nullptr;
    thread_local std::vector<unsigned char> transfer;
    transfer.resize(size_t(w) * h * bpp);
    resample(transfer.data(), w * bpp, w, h, src, *pitch, from_w, from_h, bpp);
    *pitch = w * bpp;
    return transfer.data();
} catch (...) { return nullptr; }

extern "C" void mcla_display_read(void* dst, unsigned pitch, const void* src, unsigned bpp,
                                  mcla_surface size, unsigned x, unsigned y, unsigned w, unsigned h) {
    unsigned sx = x, sy = y, sw = w, sh = h;
    if (!dst || !src || !bpp || uint64_t(w) * bpp > pitch ||
        !mcla_display_region(size, &sx, &sy, &sw, &sh)) return;
    if ((sw == w && sh == h) || (w == size.guest_w && h == size.guest_h)) {
        resample(dst, pitch, w, h, src, sw * bpp, sw, sh, bpp);
        return;
    }
    // A fractional scale gives adjacent guest pixels different footprints.
    // Calculate centers in the original surface before cropping to the copy.
    auto sample = [](unsigned p, unsigned guest, unsigned host, unsigned origin, unsigned length) {
        const uint64_t middle = ((2ull * p + 1) * host) / (2ull * guest);
        return std::clamp<unsigned>(unsigned(middle), origin, origin + length - 1) - origin;
    };
    for (unsigned row = 0; row < h; ++row) {
        const auto src_y = sample(y + row, size.guest_h, size.height, sy, sh);
        auto* line = static_cast<unsigned char*>(dst) + size_t(row) * pitch;
        const auto* raw = static_cast<const unsigned char*>(src) + size_t(src_y) * sw * bpp;
        for (unsigned col = 0; col < w; ++col) {
            const auto src_x = sample(x + col, size.guest_w, size.width, sx, sw);
            std::memcpy(line + size_t(col) * bpp, raw + size_t(src_x) * bpp, bpp);
        }
    }
}

extern "C" void mcla_display_view(mcla_surface size, const float* viewport, const unsigned* scissor,
                                  const rsx_be_render_state* state, unsigned targets,
                                  VkViewport* vp, VkRect2D* sc, float* logical_position) {
    if (!size.guest_w || !size.guest_h) return;
    if (size.width != size.guest_w || size.height != size.guest_h) ++counts.scaled_draws;
    float w = float(size.width), h = float(size.height);
    float x = 0, y = 0;
    // The gauges and map composite also draw with depth enabled. Restrict
    // that exception to their alpha-tested source-over state.
    const bool gauge = state->depth_write && state->alpha_test_enable && state->alpha_func == 0x205 &&
                       state->blend_enable && state->sf_rgb == 0x302 && state->df_rgb == 0x303 &&
                       (state->depth_func == 0x203 || state->depth_func == 0x206);
    // GPS icons already use the widened camera's screen coordinates. A
    // second aspect correction moves the player arrow away from its road.
    const bool projected = !state->depth_test && !state->depth_write && state->stencil_enable &&
                           state->s_func == 0x207 && state->blend_enable &&
                           state->sf_rgb == 0x302 && state->df_rgb == 0x303 &&
                           (!state->alpha_test_enable || state->alpha_func == 0x204);
    if (options.wide && options.hud != Anchor::Stretch && targets == 1 && !projected &&
        (!state->depth_test || gauge) && (state->blend_enable || state->alpha_test_enable) && !state->cull_enable &&
        size.guest_w == options.guest_w && size.guest_h == options.guest_h) {
        const auto width = std::min(w, h * size.guest_w / size.guest_h);
        if (options.hud == Anchor::Right) x = w - width;
        if (options.hud == Anchor::Center) x = (w - width) * .5f;
        w = width;
        ++counts.hud_draws;
    }
    const float sx = w / size.guest_w, sy = h / size.guest_h;
    if (logical_position) {
        logical_position[0] = 1 / sx;
        logical_position[1] = 1 / sy;
        logical_position[2] = -x / sx;
        logical_position[3] = -y / sy;
    }
    *vp = {x, y, w, h, 0, 1};
    if (viewport && viewport[2] > 0 && viewport[3] > 0) {
        vp->x = x + viewport[0] * sx;
        vp->y = y + viewport[1] * sy;
        vp->width = viewport[2] * sx;
        vp->height = viewport[3] * sy;
    }
    auto pixel = [](float start, float length, uint64_t p, unsigned bound) {
        return static_cast<int>(std::lround(start + length * std::min<uint64_t>(p, bound) / bound));
    };
    const auto left = pixel(x, w, scissor ? scissor[0] : 0, size.guest_w);
    const auto top = pixel(y, h, scissor ? scissor[1] : 0, size.guest_h);
    const auto right = pixel(x, w, scissor ? uint64_t(scissor[0]) + scissor[2] : size.guest_w, size.guest_w);
    const auto bottom = pixel(y, h, scissor ? uint64_t(scissor[1]) + scissor[3] : size.guest_h, size.guest_h);
    *sc = {{left, top}, {unsigned(right - left), unsigned(bottom - top)}};
}

extern "C" int mcla_display_vertex_bindings(const char** shader) try {
    if (!shader || !*shader || !std::strstr(*shader, "rsx_vsamp")) return 0;
    thread_local std::string text;
    text = *shader;
    unsigned used = 0;
    for (unsigned unit = 0; unit < 4; ++unit) {
        const auto index = std::to_string(unit);
        const auto key = "rsx_vsamp" + index + " : register(s" + index + ")";
        const auto at = text.find(key);
        if (at == std::string::npos) continue;
        text.replace(at + key.size() - 2, 1, std::to_string(16 + unit));
        if (text.find("rsx_vtex" + index + ".SampleLevel") != std::string::npos) used |= 1u << unit;
    }
    if (used) {
        static unsigned reports;
        if (++reports <= 5)
            std::fprintf(stderr, "[display] vertex texture program uses mask %x\n", used);
    }
    *shader = text.c_str();
    return static_cast<int>(used);
} catch (...) { return -1; }

extern "C" int mcla_display_adjust_position(const char** shader) try {
    // The RSX window-position input uses the logical pixel grid. Leave
    // ordinary texture loads, including depth bounds, in physical pixels.
    constexpr auto token = "_rsx_wpos(input.position)";
    if (!shader || !*shader || !std::strstr(*shader, token)) return 0;
    thread_local std::string text;
    text = R"(
[[vk::push_constant]] cbuffer MclaDisplay { float4 mcla_transform; };
float4 mcla_pixel(float4 p) {
    return float4(p.xy * mcla_transform.xy + mcla_transform.zw, p.zw);
}
)";
    text += *shader;
    auto grid = text.find("floor(input.position.xy /");
    if (grid != std::string::npos) {
        text.replace(grid, std::strlen("floor(input.position.xy /"), "floor(mcla_pixel(input.position).xy /");
    } else {
        size_t at = 0;
        while ((at = text.find(token, at)) != std::string::npos)
            text.replace(at, std::strlen(token), "_rsx_wpos(mcla_pixel(input.position))");
    }
    *shader = text.c_str();
    return 1;
} catch (...) { return 0; }

extern "C" VkFilter mcla_display_filter() {
    return options.filter == Filter::Nearest ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
}

extern "C" void mcla_display_prepare(VkDevice device, PFN_vkGetDeviceProcAddr get_device,
                                     VkImageView target, uint32_t slots) {
    mcla::filter::open(device, get_device, target, {options.width, options.height}, slots,
                       options.filter == Filter::Lanczos, options.filter == Filter::Nearest, options.sharpen);
}

extern "C" int mcla_display_present(VkCommandBuffer cb, uint32_t slot, VkImageView source,
                                    VkImage target, VkImageBlit* blit) {
    const auto area = active_area();
    if (mcla::filter::draw(cb, slot, source, target, area)) {
        ++counts.filtered;
        return 1;
    }
    blit->dstOffsets[0] = {area.offset.x, area.offset.y, 0};
    blit->dstOffsets[1] = {area.offset.x + int(area.extent.width),
                           area.offset.y + int(area.extent.height), 1};
    return 0;
}

extern "C" void mcla_display_release() { mcla::filter::close(); }

extern "C" mcla_display_counts mcla_display_stats() { return counts; }
