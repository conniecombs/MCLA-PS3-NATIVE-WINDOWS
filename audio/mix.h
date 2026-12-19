#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <intrin.h>

namespace mcla::audio {

inline constexpr unsigned frames = 256;
inline constexpr unsigned rate = 48000;

inline float from_be(const unsigned char* bytes) noexcept {
    uint32_t raw;
    std::memcpy(&raw, bytes, sizeof raw);
    float x = std::bit_cast<float>(static_cast<uint32_t>(_byteswap_ulong(raw)));
    return std::isfinite(x) ? x : 0.0f;
}

inline float bounded(float sample) noexcept {
    return std::isfinite(sample) ? std::clamp(sample, -1.0f, 1.0f) : 0.0f;
}

inline float initial_level(uint64_t attr, uint32_t level_bits) noexcept {
    if (!(attr & 0x1000u)) return 1.0f; // CELL_AUDIO_PORTATTR_INITLEVEL
    const float level = std::bit_cast<float>(level_bits);
    return std::isfinite(level) ? std::clamp(level, 0.0f, 1.0f) : 0.0f;
}

// Guest 7.1 order is FL FR FC LFE SL SR BL BR. Sum ports in that order,
// then apply the endpoint matrix and master gain once before saturation.
class Mix {
    std::array<std::array<float, 8>, frames> pcm{};
public:
    void clear() noexcept { pcm = {}; }

    void add(const void* be_pcm, unsigned channels, float gain) noexcept {
        if (!be_pcm || (channels != 2 && channels != 8) ||
            !std::isfinite(gain) || gain <= 0.0f) return;
        auto* src = static_cast<const unsigned char*>(be_pcm);
        for (auto& frame : pcm) {
            for (unsigned ch = 0; ch < channels; ++ch, src += 4)
                frame[ch] += from_be(src) * gain;
        }
    }

    // Use a 0.707 (-3 dB) center fold. LFE stays on discrete subwoofer
    // layouts only. Windows orders the back pair before the side pair.
    bool render(float* out, unsigned channels, float gain) const noexcept {
        if (!out || (channels != 2 && channels != 6 && channels != 8)) return false;
        constexpr float half_power = 0.70710678f;
        bool audible = false;
        for (const auto& x : pcm) {
            auto push = [&](float sample) {
                const float y = bounded(sample * gain);
                *out++ = y;
                audible |= y != 0;
            };
            if (channels == 2) {
                push(x[0] + half_power * x[2] + 0.5f * (x[4] + x[6]));
                push(x[1] + half_power * x[2] + 0.5f * (x[5] + x[7]));
            } else {
                push(x[0]); push(x[1]); push(x[2]); push(x[3]);
                if (channels == 6) {
                    push(half_power * (x[4] + x[6]));
                    push(half_power * (x[5] + x[7]));
                } else {
                    push(x[6]); push(x[7]); push(x[4]); push(x[5]);
                }
            }
        }
        return audible;
    }
};

} // namespace mcla::audio
