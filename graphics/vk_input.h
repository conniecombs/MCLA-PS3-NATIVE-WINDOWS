#pragma once
// Each compact stride is unique for its slot count. Recipe replay and
// live creation must agree on every offset. All other streams use float4.
static inline int mcla_compact_input(uint32_t count, uint32_t stride,
                                     VkVertexInputAttributeDescription* attrs)
{
    static const uint32_t bytes[] = {20, 24, 32, 40};
    if (count<3 || count>6 || stride!=bytes[count-3]) return 0;
    if (!attrs) return 1;
    uint32_t offset=0;
    for (uint32_t i=0; i<count; ++i) {
        VkFormat format;
        uint32_t width;
        if (i==0) {
            format=VK_FORMAT_R32G32B32_SFLOAT;
            width=12;
        } else if (i==1) {
            format=VK_FORMAT_R32_UINT;
            width=4;
        } else if ((count>=4 && i==2) || (count==6 && i==3)) {
            format=VK_FORMAT_R8G8B8A8_UNORM;
            width=4;
        } else if (count==6 || (count==5 && i==4)) {
            format=VK_FORMAT_R16G16B16A16_SFLOAT;
            width=8;
        } else {
            format=VK_FORMAT_R16G16_SFLOAT;
            width=4;
        }
        attrs[i].location=i;
        attrs[i].binding=0;
        attrs[i].format=format;
        attrs[i].offset=offset;
        offset+=width;
    }
    return offset==stride;
}
