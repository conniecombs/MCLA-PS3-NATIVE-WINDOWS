/* Offscreen transfer test for the same present hook compiled into the title.
 * Only the Vulkan loader DLL and headers are needed. No window or shaders. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "Vulkan check failed at %d (%s)\n", \
                                              __LINE__, #x); exit(2); } } while (0)
#define OK(x) CHECK((x) == VK_SUCCESS)
#define VULKAN_CORE(X) \
    X(CreateInstance) X(EnumeratePhysicalDevices) X(GetPhysicalDeviceQueueFamilyProperties) \
    X(GetPhysicalDeviceMemoryProperties) X(CreateDevice) X(GetDeviceQueue) \
    X(CreateCommandPool) X(AllocateCommandBuffers) X(BeginCommandBuffer) \
    X(CreateBuffer) X(GetBufferMemoryRequirements) X(BindBufferMemory) \
    X(AllocateMemory) X(MapMemory) X(CreateImage) X(GetImageMemoryRequirements) \
    X(BindImageMemory) X(CmdPipelineBarrier) X(CmdCopyBufferToImage) \
    X(CmdCopyImageToBuffer) X(EndCommandBuffer) X(QueueSubmit) X(QueueWaitIdle) \
    X(UnmapMemory) X(DestroyBuffer) X(FreeMemory) X(DestroyImage) \
    X(DestroyCommandPool) X(DestroyDevice) X(DestroyInstance)
#define DECLARE(name) static PFN_vk##name pvk##name;
VULKAN_CORE(DECLARE)

typedef uint32_t u32;
typedef struct {
    VkBuffer buf;
    VkDeviceMemory memory;
    void* ptr;
    int coherent;
} vk_buffer;
static struct {
    u32 width, height, present_slot;
    struct { VkImage img; } color;
} s_vk;
#define VK_PRESENT_SLOTS 3
static VkDevice device;
static VkPhysicalDeviceMemoryProperties memory;

static VkDeviceMemory allocate(VkMemoryRequirements req, VkMemoryPropertyFlags flags)
{
    for (u32 i = 0; i < memory.memoryTypeCount; ++i) {
        if (!(req.memoryTypeBits & (1u << i)) ||
            (memory.memoryTypes[i].propertyFlags & flags) != flags) continue;
        VkMemoryAllocateInfo info = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                      .allocationSize = req.size, .memoryTypeIndex = i };
        VkDeviceMemory result;
        OK(pvkAllocateMemory(device, &info, NULL, &result));
        return result;
    }
    CHECK(0);
    return VK_NULL_HANDLE;
}

static vk_buffer* vk_stage_get(vk_buffer* buf, VkDeviceSize size, VkBufferUsageFlags usage)
{
    CHECK(!buf->buf);
    VkBufferCreateInfo info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = usage };
    OK(pvkCreateBuffer(device, &info, NULL, &buf->buf));
    VkMemoryRequirements req;
    pvkGetBufferMemoryRequirements(device, buf->buf, &req);
    buf->memory = allocate(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    OK(pvkBindBufferMemory(device, buf->buf, buf->memory, 0));
    OK(pvkMapMemory(device, buf->memory, 0, size, 0, &buf->ptr));
    buf->coherent = 1;
    return buf;
}

static void vk_destroy_buffer(vk_buffer* buf)
{
    if (!buf->buf) return;
    pvkUnmapMemory(device, buf->memory);
    pvkDestroyBuffer(device, buf->buf, NULL);
    pvkFreeMemory(device, buf->memory, NULL);
}

static void vk_barrier_image_on(VkCommandBuffer command, VkImage image, VkImageAspectFlags aspect, VkImageLayout layout)
{
    CHECK(image == s_vk.color.img && aspect == VK_IMAGE_ASPECT_COLOR_BIT && layout == VK_IMAGE_LAYOUT_GENERAL);
    VkImageMemoryBarrier barrier = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = layout,
        .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image, .subresourceRange = { aspect, 0, 1, 0, 1 }
    };
    pvkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                          0, 0, NULL, 0, NULL, 1, &barrier);
}

#include "movie_vk.h"

int test_vulkan(const u32* reference)
{
    HMODULE dll = LoadLibraryExW(L"vulkan-1.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    CHECK(dll);
#define RESOLVE(name) pvk##name = (PFN_vk##name)GetProcAddress(dll, "vk" #name); CHECK(pvk##name);
    VULKAN_CORE(RESOLVE)
    VkInstance instance;
    VkInstanceCreateInfo create = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    OK(pvkCreateInstance(&create, NULL, &instance));
    VkPhysicalDevice physical[32];
    u32 count = 32;
    OK(pvkEnumeratePhysicalDevices(instance, &count, physical));
    CHECK(count);
    VkQueueFamilyProperties families[64];
    count = 64;
    pvkGetPhysicalDeviceQueueFamilyProperties(physical[0], &count, families);
    u32 family = 0;
    while (family < count && !(families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) ++family;
    CHECK(family < count);
    pvkGetPhysicalDeviceMemoryProperties(physical[0], &memory);
    float priority = 1.0f;
    VkDeviceQueueCreateInfo qi = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                  .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &priority };
    VkDeviceCreateInfo di = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                              .queueCreateInfoCount = 1, .pQueueCreateInfos = &qi };
    OK(pvkCreateDevice(physical[0], &di, NULL, &device));
    VkQueue queue;
    pvkGetDeviceQueue(device, family, 0, &queue);
    VkCommandPool pool;
    VkCommandPoolCreateInfo pi = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = family };
    OK(pvkCreateCommandPool(device, &pi, NULL, &pool));
    VkCommandBufferAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    VkCommandBuffer cmd;
    OK(pvkAllocateCommandBuffers(device, &alloc, &cmd));
    s_vk.width = 4;
    s_vk.height = 2;
    s_vk.present_slot = 2;
    VkImageCreateInfo image = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM,
        .extent = { 4, 2, 1 }, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
        .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT };
    OK(pvkCreateImage(device, &image, NULL, &s_vk.color.img));
    VkMemoryRequirements req;
    pvkGetImageMemoryRequirements(device, s_vk.color.img, &req);
    VkDeviceMemory image_memory = allocate(req, 0);
    OK(pvkBindImageMemory(device, s_vk.color.img, image_memory, 0));
    vk_buffer readback = {0};
    vk_stage_get(&readback, 32, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    OK(pvkBeginCommandBuffer(cmd, &begin));
    mcla_movie_upload(cmd);
    CHECK(!s_movie_buffer[0].buf && !s_movie_buffer[1].buf && s_movie_buffer[2].buf);
    VkMemoryBarrier barrier = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT };
    pvkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                          0, 1, &barrier, 0, NULL, 0, NULL);
    VkBufferImageCopy copy = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                               .imageExtent = { 4, 2, 1 } };
    pvkCmdCopyImageToBuffer(cmd, s_vk.color.img, VK_IMAGE_LAYOUT_GENERAL, readback.buf, 1, &copy);
    barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    pvkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                          0, 1, &barrier, 0, NULL, 0, NULL);
    OK(pvkEndCommandBuffer(cmd));
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                            .commandBufferCount = 1, .pCommandBuffers = &cmd };
    OK(pvkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
    OK(pvkQueueWaitIdle(queue));
    CHECK(!memcmp(readback.ptr, reference, 32));
    mcla_movie_release();
    vk_destroy_buffer(&readback);
    pvkDestroyImage(device, s_vk.color.img, NULL);
    pvkFreeMemory(device, image_memory, NULL);
    pvkDestroyCommandPool(device, pool, NULL);
    pvkDestroyDevice(device, NULL);
    pvkDestroyInstance(instance, NULL);
    FreeLibrary(dll);
    puts("Vulkan offscreen movie upload and readback matched every byte.");
    return 1;
}
