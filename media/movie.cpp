// A native presentation path for the title's own software-decoded Bink planes.
#include "movie.h"
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

extern "C" {
extern uint8_t* vm_base;
extern uint32_t ppu_vm_size;
}

namespace {
using u8 = uint8_t;
using u32 = uint32_t;
using u64 = uint64_t;

struct Image {
    u32 w = 0, h = 0, owner = 0, number = 0;
    std::vector<u32> pixels;
};
struct Plane {
    const u8* data = nullptr;
    u32 stride = 0;
    const u8* row(u32 y) const { return data + size_t(y) * stride; }
};

std::atomic<bool> playing{false};
std::mutex frame_lock;
Image ready;
u32 submitted, presented;

bool valid(u32 address, u64 length) {
    const u64 limit = ppu_vm_size ? ppu_vm_size : (1ull << 32);
    return vm_base && address && address < limit && length <= limit - address;
}

u32 word(u32 address) {
    u32 value;
    std::memcpy(&value, vm_base + address, sizeof value);
    return _byteswap_ulong(value);
}

bool read_plane(u32 descriptor, u32 width, u32 height, Plane& out) {
    u32 address = word(descriptor + 4), stride = word(descriptor + 8);
    if (!word(descriptor) || stride < width || stride > 16384 ||
        !valid(address, u64(height - 1) * stride + width)) return false;
    out = {vm_base + address, stride};
    return true;
}

u32 channel(int fixed) {
    return static_cast<u32>(std::clamp((fixed + 128) >> 8, 0, 255));
}

void convert(Image& frame, Plane y, Plane cr, Plane cb) {
    frame.pixels.resize(size_t(frame.w) * frame.h);
    // BT.601 limited-range 4:2:0, one Cb/Cr pair per 2x2 luma block.
    for (u32 row = 0; row < frame.h; ++row) {
        auto* dest = frame.pixels.data() + size_t(row) * frame.w;
        const auto* luma = y.row(row);
        const auto* red = cr.row(row / 2);
        const auto* blue = cb.row(row / 2);
        for (u32 x = 0; x < frame.w; ++x) {
            const int c = 298 * (int(luma[x]) - 16);
            const int v = int(red[x / 2]) - 128;
            const int u = int(blue[x / 2]) - 128;
            const auto r = channel(c + 409 * v);
            const auto g = channel(c - 100 * u - 208 * v);
            const auto b = channel(c + 516 * u);
            dest[x] = 0xff000000u | (b << 16) | (g << 8) | r;
        }
    }
}

bool snapshot(u32 player, Image& image) {
    if (!valid(player, 8)) return false;
    const auto stream = word(player), buffers = word(player + 4);
    if (!valid(stream, 16) || !valid(buffers, 24)) return false;
    const auto w = word(stream), h = word(stream + 4);
    const auto count = word(buffers), slot = word(buffers + 20);
    if (w < 2 || h < 2 || w > 4096 || h > 2160 || count > 4 || slot >= count ||
        !valid(buffers, 24 + 48 * count)) return false;
    // The PPU sets up four (allocated, EA, stride) records per decode slot
    // at 0x9046e0 and selects the current slot at 0x903e28.
    const u32 base = buffers + 24 + 48 * slot;
    Plane y, cr, cb;
    if (!read_plane(base, w, h, y) ||
        !read_plane(base + 12, (w + 1) / 2, (h + 1) / 2, cr) ||
        !read_plane(base + 24, (w + 1) / 2, (h + 1) / 2, cb)) return false;
    image.w = w;
    image.h = h;
    image.owner = player;
    image.number = word(stream + 12);
    convert(image, y, cr, cb);
    if (image.number < 3 || image.number % 300 == 0) {
        auto [dark, bright] = std::minmax_element(image.pixels.begin(), image.pixels.end());
        std::fprintf(stderr, "[movie] frame=%u slot=%u size=%ux%u pitches=%u/%u/%u range=%08x..%08x\n",
                     image.number, slot, w, h, y.stride, cr.stride, cb.stride, *dark, *bright);
    }
    return true;
}

void invalid(u32 player) {
    static std::atomic<unsigned> warnings{0};
    if (warnings.fetch_add(1) >= 3 || !valid(player, 8)) return;
    const u32 stream = word(player), buffers = word(player + 4);
    std::fprintf(stderr, "[movie] Invalid frame player=%08x stream=%08x buffers=%08x\n",
                 player, stream, buffers);
    if (valid(stream, 16))
        std::fprintf(stderr, "[movie] stream %u x %u frame %u/%u\n",
                     word(stream), word(stream + 4), word(stream + 12), word(stream + 8));
    if (valid(buffers, 72)) {
        std::fprintf(stderr, "[movie] buffer layout");
        for (u32 i = 0; i < 18; ++i) std::fprintf(stderr, " %08x", word(buffers + i * 4));
        std::fputc('\n', stderr);
    }
}

}  // namespace

extern "C" void mcla_movie_frame(u32 player) try {
    static const bool bypass = std::getenv("MCLA_MOVIE_DISABLE") != nullptr;
    if (bypass) return;
    // Finish reading the guest's current planes before the translated player
    // can reuse this slot. Never hand pointers into guest memory to Vulkan.
    thread_local Image decoded;
    if (!snapshot(player, decoded)) {
        invalid(player);
        mcla_movie_end(player);
        return;
    }
    std::lock_guard lock(frame_lock);
    if (ready.owner != player) {
        submitted = presented = 0;
        std::fprintf(stderr, "[movie] Using native %ux%u Bink frame buffers\n", decoded.w, decoded.h);
    }
    std::swap(ready, decoded);
    ++submitted;
    playing.store(true, std::memory_order_release);
} catch (...) {
    mcla_movie_end(player);
}

extern "C" void mcla_movie_end(u32 player) {
    std::lock_guard lock(frame_lock);
    if (!ready.owner || player != ready.owner) return;
    playing.store(false, std::memory_order_release);
    ready.owner = 0;
    std::fprintf(stderr, "[movie] Ended after %u decoded frames and %u uploads\n", submitted, presented);
}

extern "C" int mcla_movie_active() { return playing.load(std::memory_order_acquire); }

extern "C" int mcla_movie_rgba(void* destination, u32 width, u32 height) {
    if (!destination || !width || !height || width > 8192 || height > 8192 || !mcla_movie_active())
        return 0;
    std::lock_guard lock(frame_lock);
    if (!ready.owner) return 0;
    auto* out = static_cast<u32*>(destination);
    if (width == ready.w && height == ready.h) {
        std::memcpy(out, ready.pixels.data(), ready.pixels.size() * sizeof(u32));
    } else {
        // Preserve the source aspect ratio in the logical presentation target.
        const u32 w = std::max(1u, std::min(width, height * ready.w / ready.h));
        const u32 h = std::max(1u, std::min(height, width * ready.h / ready.w));
        if (w != width || h != height) std::fill_n(out, size_t(width) * height, 0xff000000u);
        out += size_t((height - h) / 2) * width + (width - w) / 2;
        for (u32 y = 0; y < h; ++y) {
            auto* src = ready.pixels.data() + size_t(y * ready.h / h) * ready.w;
            for (u32 x = 0; x < w; ++x) out[x] = src[x * ready.w / w];
            out += width;
        }
    }
    if (!presented++) std::fprintf(stderr, "[movie] First Vulkan upload %ux%u\n", width, height);
    return 1;
}
