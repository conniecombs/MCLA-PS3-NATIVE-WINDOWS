/* Included in the SDK Vulkan backend after present ring setup. */
#include "movie.h"

static vk_buffer s_movie_buffer[VK_PRESENT_SLOTS];
static vk_buffer* vk_stage_get(vk_buffer*, VkDeviceSize, VkBufferUsageFlags);

static void mcla_movie_upload(VkCommandBuffer cb)
{
    if (!mcla_movie_active() || !s_vk.width || !s_vk.height) return;
    /* The present slot's previous fence was waited in vk_present_record_begin.
       Choose the matching host-visible allocation to avoid overwriting bytes
       still being read by the transfer queue. */
    vk_buffer* stage = vk_stage_get(&s_movie_buffer[s_vk.present_slot],
        (VkDeviceSize)s_vk.width * s_vk.height * 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    if (!stage || !stage->coherent ||
        !mcla_movie_rgba(stage->ptr, s_vk.width, s_vk.height)) return;
    VkBufferImageCopy region = {
        .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
        .imageExtent = { s_vk.width, s_vk.height, 1 }
    };
    vk_barrier_image_on(cb, s_vk.color.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_GENERAL);
    pvkCmdCopyBufferToImage(cb, stage->buf, s_vk.color.img, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
}

static void mcla_movie_release(void)
{
    for (u32 i = 0; i < VK_PRESENT_SLOTS; ++i) vk_destroy_buffer(&s_movie_buffer[i]);
}
