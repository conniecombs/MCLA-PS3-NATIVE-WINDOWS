#pragma once

#include <cstdint>
#include <span>

namespace mcla::audio {

struct Layer3 {
    unsigned length{}, samples{}, rate{}, channels{}, kbps{};
    explicit operator bool() const { return length != 0; }
};

// Validate one complete MPEG audio frame, including its padding byte.
// Free-format streams have no self-contained frame length.
inline Layer3 frame_header(std::span<const uint8_t> data) {
    if (data.size() < 4 || data[0] != 0xff || (data[1] & 0xe6) != 0xe2)
        return {};
    unsigned version = data[1] >> 3 & 3, rate_index = data[2] >> 2 & 3;
    unsigned bitrate_index = data[2] >> 4;
    if (version == 1 || rate_index == 3 || !bitrate_index || bitrate_index == 15)
        return {};
    constexpr unsigned full[] = {0,32,40,48,56,64,80,96,112,128,160,192,224,256,320};
    constexpr unsigned low[] = {0,8,16,24,32,40,48,56,64,80,96,112,128,144,160};
    constexpr unsigned hz[] = {44100,48000,32000};
    Layer3 h;
    h.kbps = (version == 3 ? full : low)[bitrate_index];
    h.rate = hz[rate_index] / (version == 3 ? 1 : version == 2 ? 2 : 4);
    h.samples = version == 3 ? 1152 : 576;
    h.channels = (data[3] >> 6) == 3 ? 1 : 2;
    h.length = h.samples * 125 * h.kbps / h.rate + ((data[2] >> 1) & 1);
    return h.length <= data.size() ? h : Layer3{};
}

} // namespace mcla::audio
