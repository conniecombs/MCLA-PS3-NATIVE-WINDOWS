#pragma once

#include "display.h"

namespace mcla::filter {
void open(VkDevice device, PFN_vkGetDeviceProcAddr proc, VkImageView output,
          VkExtent2D extent, unsigned slots, bool lanczos, bool nearest, unsigned sharpen);
bool draw(VkCommandBuffer cb, unsigned slot, VkImageView source, VkImage output, VkRect2D area);
void close();
}
