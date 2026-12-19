// Synthetic BE plane headers and padded 4:2:0 rows. No archive or movie needed.
#include "movie.h"
#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

using u32 = uint32_t;
static std::array<uint8_t, 8192> arena;
extern "C" {
uint8_t* vm_base = arena.data();
u32 ppu_vm_size = static_cast<u32>(arena.size());
#ifdef TEST_VK_UPLOAD
int test_vulkan(const u32* reference);
#endif
}

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "Movie test failed at %d (%s)\n", \
                             __LINE__, #x); std::exit(1); } } while (0)

constexpr u32 player = 0x100, handle = 0x200, buffers = 0x300;
constexpr u32 y = 0x400, cr = 0x500, cb = 0x600;

void put(u32 ea, u32 value) {
    value = _byteswap_ulong(value);
    std::memcpy(vm_base + ea, &value, sizeof value);
}

void plane(u32 desc, u32 address, u32 pitch) {
    put(desc, 1);
    put(desc + 4, address);
    put(desc + 8, pitch);
}

void fixture() {
    arena.fill(0);
    put(player, handle);
    put(player + 4, buffers);
    put(handle, 4);
    put(handle + 4, 2);
    put(handle + 8, 60);
    put(handle + 12, 7);
    put(buffers, 2);
    put(buffers + 20, 1);
    const auto first = buffers + 24;
    // The first slot is neutral white, the second contains several colors.
    plane(first, y + 32, 4);
    plane(first + 12, cr + 32, 2);
    plane(first + 24, cb + 32, 2);
    std::memset(arena.data() + y + 32, 235, 8);
    std::memset(arena.data() + cr + 32, 128, 2);
    std::memset(arena.data() + cb + 32, 128, 2);
    const auto frame = first + 48;
    plane(frame, y, 8);
    plane(frame + 12, cr, 4);
    plane(frame + 24, cb, 4);
    arena[y] = 16;
    arena[y + 1] = 235;
    arena[y + 2] = arena[y + 3] = 81;
    arena[y + 8] = 235;
    arena[y + 9] = 16;
    arena[y + 10] = arena[y + 11] = 81;
    arena[cr] = arena[cb] = 128;
    arena[cr + 1] = 240;
    arena[cb + 1] = 90;
}

int main() {
    _putenv_s("MCLA_MOVIE_DISABLE", "");
    fixture();
    CHECK(!mcla_movie_active());
    mcla_movie_frame(player);
    CHECK(mcla_movie_active());
    arena.fill(0);  // The guest can recycle its buffers immediately.
    std::array<u32, 8> out{};
    CHECK(mcla_movie_rgba(out.data(), 4, 2));
    constexpr u32 black = 0xff000000, white = 0xffffffff, red = 0xff0000ff;
    std::array<u32, 8> expected{black, white, red, red, white, black, red, red};
    CHECK(out == expected);
    CHECK(!mcla_movie_rgba(nullptr, 4, 2));
    CHECK(!mcla_movie_rgba(out.data(), 0, 0));
    std::array<u32, 64> letterbox{};
    CHECK(mcla_movie_rgba(letterbox.data(), 8, 8));
    CHECK(letterbox[0] == black && letterbox[2 * 8 + 2] == white && letterbox[4 * 8] == white);
    CHECK(letterbox[5 * 8 + 7] == red && letterbox.back() == black);
#ifdef TEST_VK_UPLOAD
    CHECK(test_vulkan(expected.data()));
#endif
    mcla_movie_end(player + 1);
    CHECK(mcla_movie_active());
    mcla_movie_end(player);
    CHECK(!mcla_movie_active() && !mcla_movie_rgba(out.data(), 4, 2));
    for (u32 address : {buffers + 20, buffers + 24 + 48 + 4, buffers + 24 + 48 + 8}) {
        fixture();
        put(address, 0xffffffff);
        mcla_movie_frame(player);
        CHECK(!mcla_movie_active());
    }
    mcla_movie_frame(0xfffffffcu);
    CHECK(!mcla_movie_active());
    fixture();
    std::array<u32, 8> alternate{};
    alternate.fill(white);
    put(buffers + 20, 0);
    mcla_movie_frame(player);
    CHECK(mcla_movie_rgba(out.data(), 4, 2) && out == alternate);
    put(buffers + 20, 1);
    mcla_movie_frame(player);
    CHECK(mcla_movie_rgba(out.data(), 4, 2) && out == expected);

    std::atomic<bool> stop{false}, started{false};
    std::thread consumer([&] {
        do {
            CHECK(mcla_movie_rgba(out.data(), 4, 2));
            CHECK(out == expected || out == alternate);
            started.store(true);
        } while (!stop.load());
    });
    while (!started.load()) std::this_thread::yield();
    for (u32 i = 0; i < 500; ++i) {
        put(buffers + 20, i % 2);
        mcla_movie_frame(player);
    }
    stop.store(true);
    consumer.join();
    // Invalidating the active stream must not leave a frozen picture.
    put(handle, 0);
    mcla_movie_frame(player);
    CHECK(!mcla_movie_active());
    mcla_movie_end(player);
    std::puts("Movie checks passed.");
}
