#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "storage.h"
#include "guest.h"
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <vector>

namespace fs = std::filesystem;

namespace storage {
namespace {

fs::path mapped(const std::string& guest, bool writing) {
    char host[1100];
    return mcla_resolve(guest.c_str(), host, sizeof host, writing) ? fs::path{} : fs::path(host);
}

// Early builds stored the correct segment bytes but ignored cellFsUtime.
// RAGE compares each timestamp to the original with a three-second tolerance.
// Fix only a byte-identical segment, and never patch the mounted disc file.
unsigned recover_times(const std::string& guest) {
    const auto archive = mapped("/dev_bdvd/PS3_GAME/USRDIR/carchive_cache.rpf", false);
    if (archive.empty() || !fs::is_regular_file(archive)) return 0;
    const auto source_time = fs::last_write_time(archive);
    const auto total = fs::file_size(archive);
    constexpr uintmax_t segment = 64ULL << 20;
    unsigned repaired = 0;
    std::ifstream input;
    std::vector<char> a, b;
    for (uintmax_t offset = 0; offset < total; offset += segment) {
        const auto file = mapped(guest + "/carchive_cache.rpf." + std::to_string(offset / segment), true);
        const auto count = std::min(segment, total - offset);
        if (file.empty() || !fs::is_regular_file(file) || fs::file_size(file) != count) continue;
        if (std::chrono::abs(fs::last_write_time(file) - source_time) < std::chrono::seconds{2}) continue;
        if (!input.is_open()) {
            input.open(archive, std::ios::binary);
            if (!input) return repaired;
            a.resize(1 << 20);
            b.resize(1 << 20);
        }
        input.seekg(offset);
        std::ifstream cached(file, std::ios::binary);
        uintmax_t pos = 0;
        while (pos < count) {
            const auto n = std::min<uintmax_t>(a.size(), count - pos);
            if (!input.read(a.data(), n) || !cached.read(b.data(), n) ||
                std::memcmp(a.data(), b.data(), n)) break;
            pos += n;
        }
        cached.close();
        if (pos == count && safe_path(file, true)) {
            fs::last_write_time(file, source_time);
            ++repaired;
        }
    }
    return repaired;
}

}  // namespace

void cache_mount(ppu_context* ctx) {
    const auto param = static_cast<uint32_t>(ctx->gpr[3]);
    if (!valid(param, 0xac)) return result(ctx, CELL_EINVAL);
    const char* id = reinterpret_cast<const char*>(vm_base + param);
    const size_t len = strnlen(id, 32);
    if (len == 32 || !safe_name({id, len})) return result(ctx, CELL_EINVAL);
    try {
        auto guest = "/dev_hdd1/cache/" + std::string(id, len);
        const auto path = mapped(guest, true);
        if (path.empty()) return result(ctx, CELL_EACCES);
        fs::create_directories(path);
        if (!safe_path(path, true)) return result(ctx, CELL_EACCES);
        std::memcpy(vm_base + param + 32, guest.c_str(), guest.size() + 1);
        const bool reused = !fs::is_empty(path);
        if (reused) {
            try {
                auto count = recover_times(guest);
                if (count) std::fprintf(stderr, "[storage] Restored %u verified cache timestamps\n", count);
            } catch (const std::exception& e) {
                std::fprintf(stderr, "[storage] Cache timestamp check failed (%s)\n", e.what());
            }
        }
        // CELL_SYSCACHE_RET_OK_RELAYED = 1, CELL_SYSCACHE_RET_OK_CLEARED = 0.
        result(ctx, reused ? 1 : 0);
    } catch (...) {
        result(ctx, CELL_EIO);
    }
}

}  // namespace storage

void install_storage() {
    storage::configure_paths();
    ps3_hle_register_ctx(0x1e7bff94u, "cellSysCacheMount", storage::cache_mount);
    storage::install_saves();
}
