// Synthetic SDK callback and Windows VFS tests. This does not launch a game.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "guest.h"
#include "storage.h"
#include "cellSaveData.h"
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <stdexcept>
#include <vector>

namespace fs = std::filesystem;
#define CHECK(test) do { if (!(test)) { std::fprintf(stderr, "line %d failed: %s\n", \
                               __LINE__, #test); std::exit(1); } } while (0)

using Handler = void (*)(ppu_context*);
std::map<std::string, Handler> handlers;
std::map<std::string, u32> nids;

extern "C" {
uint8_t* vm_base;
u32 ppu_vm_size;
ps3_guest_caller_fn g_ps3_guest_caller;
void ppu_fs_register();
void ps3_hle_register_ctx(u32 nid, const char* name, Handler handler) {
    handlers.emplace(name, handler);
    nids.emplace(name, nid);
}
void vm_write32(u64 addr, u32 val) {
    val = _byteswap_ulong(val);
    std::memcpy(vm_base + addr, &val, sizeof val);
}
void vm_write64(u64 addr, u64 val) {
    val = _byteswap_uint64(val);
    std::memcpy(vm_base + addr, &val, sizeof val);
}
const char* cellGame_get_hdd_title_id() { return "TEST00001"; }
void ppu_guest_caller(char* out, size_t) { *out = 0; }
void ydkj_host_bt(const char*) {}
int g_resv_store_active;
u32 g_ww_lo, g_ww_hi;
void ppu_resv_break_store(u64) {}
void spu_coh_notify_write(u32) {}
void spu_lockline_lock() {}
void spu_lockline_unlock() {}
void ps3_ww_report_inline(u32, u64, int) {}
void* ppu_prof_resolve_host(u32) { return nullptr; }
int64_t sys_fs_open(ppu_context*);
int64_t sys_fs_rename(ppu_context*);
int64_t sys_fs_unlink(ppu_context*);
s32 cellFsRename(const char*, const char*);
s32 cellFsTruncate(const char*, u64);
s32 cellFsChmod(const char*, s32);
s32 cellFsOpen(const char*, s32, int*, const void*, u64);
int ps3_savedata_busy();
}

u32 word(u32 addr) {
    u32 val;
    std::memcpy(&val, vm_base + addr, sizeof val);
    return _byteswap_ulong(val);
}

void put(u32 addr, const std::string& value) {
    std::memcpy(vm_base + addr, value.c_str(), value.size() + 1);
}

const char* text(u32 addr) { return reinterpret_cast<const char*>(vm_base + addr); }

s32 call(const char* name, ppu_context& ctx) {
    handlers.at(name)(&ctx);
    return static_cast<s32>(ctx.gpr[3]);
}

constexpr u32 dir = 0x1000, buf = 0x1100, data = 0x1200, fname = 0x1300, icon = 0x1400,
              list_param = 0x1500, prefix = 0x1600, sp = 0x1800, stat_opd = 0x2000,
              file_opd = 0x2010, list_opd = 0x2020;
const std::string slot = "TEST00001-SLOT01";
const char* save = "cellSaveDataAutoSave2";
const char* load = "cellSaveDataAutoLoad2";
const char* listing = "cellSaveDataListAutoLoad";
const char* remove_slot = "cellSaveDataDelete2";
enum class Test { probe, write, load, abort, bad_name, wrong_id, partial, forbidden, list, select };
Test mode;
u32 operation, expected_slots;

s32 invoke(Test test) {
    mode = test;
    operation = 0;
    ppu_context ctx{};
    ctx.gpr[1] = sp;
    ctx.gpr[4] = dir;
    ctx.gpr[6] = buf;
    if (test == Test::list || test == Test::select) {
        ctx.gpr[5] = list_param;
        ctx.gpr[7] = list_opd;
        ctx.gpr[8] = stat_opd;
        ctx.gpr[9] = file_opd;
        vm_write64(sp + 0x70, 0x1234);
        return call(listing, ctx);
    }
    ctx.gpr[7] = stat_opd;
    ctx.gpr[8] = file_opd;
    ctx.gpr[10] = 0x1234;
    return call(test == Test::load || test == Test::wrong_id || test == Test::forbidden ? load : save, ctx);
}

void guest(u32 opd, u64 callback, u64 in, u64 out, u64, u64, u64, u64, u64) {
    CHECK(ps3_savedata_busy());
    u32 cb = static_cast<u32>(callback), get = static_cast<u32>(in), set = static_cast<u32>(out);
    if (opd == list_opd) {
        CHECK(word(cb + 16) == 0x1234);
        CHECK(word(get) == expected_slots && word(get + 4) == expected_slots);
        if (expected_slots) {
            CHECK(slot == text(word(get + 8)));
            CHECK(std::string(text(word(get + 8) + 32)) == "META");
        }
        if (mode == Test::select) {
            vm_write32(set, word(get + 8));
            vm_write32(cb + 16, 0x5678);
        } else vm_write32(cb, 1);
        return;
    }
    const bool reading = mode == Test::load || mode == Test::select || mode == Test::wrong_id;
    if (opd == stat_opd) {
        ppu_context nested{};
        CHECK(call(remove_slot, nested) == CELL_SAVEDATA_ERROR_BUSY);
        CHECK(word(cb + 16) == (mode == Test::select ? 0x5678 : 0x1234));
        CHECK(word(get) > 0 && word(get + 4) == !expected_slots);
        CHECK(slot == text(get + 32));
        if (expected_slots) {
            CHECK(std::string(text(get + 192)) == "Synthetic slot");
            CHECK(word(get + 1628) == 2 && word(get + 1632) == 2);
            const auto ptr = word(get + 1636);
            CHECK(word(ptr) == 0 && word(ptr + 12) == 8);
            CHECK(word(ptr + 56) == 2 && word(ptr + 68) == 4);
            CHECK(word(ptr + 28) != 0);
        }
        if (mode == Test::probe) {
            vm_write32(cb, 1);
            return;
        }
        if (!reading) {
            put(get + 64, "Test Data");
            put(get + 192, "Synthetic slot");
            put(get + 64 + 1288, "META");
            vm_write32(set, get + 64);
            vm_write32(set + 4, mode == Test::partial ? 0 : 2);
        }
        vm_write32(cb + 16, 0x8765);
        return;
    }
    CHECK(opd == file_opd && word(cb + 16) == 0x8765);
    if (operation == 0) {
        CHECK(word(get) == 0);
        vm_write32(set, reading ? 0 : mode == Test::partial ? 3 : 1);
        std::memset(vm_base + set + 12, mode == Test::wrong_id ? 5 : 3, 16);
        vm_write32(set + 28, fname);
        if (mode == Test::partial) vm_write32(set + 32, 2);
        vm_write32(set + 36, mode == Test::partial ? 2 : 8);
        vm_write32(set + 40, 8);
        vm_write32(set + 44, data);
    } else if (operation == 1) {
        CHECK(word(get) == (mode == Test::partial ? 2 : 8));
        if (mode == Test::abort) vm_write32(cb, static_cast<u32>(-2));
        else if (reading || mode == Test::partial) vm_write32(cb, 1);
        else {
            vm_write32(set, 1);
            vm_write32(set + 8, 2);
            vm_write32(set + 36, 4);
            vm_write32(set + 40, 4);
            vm_write32(set + 44, icon);
        }
    } else {
        CHECK(word(get) == 4);
        vm_write32(cb, 2);
    }
    ++operation;
}

void env(const char* key, const fs::path& path) {
    CHECK(_putenv_s(key, path.string().c_str()) == 0);
}

void write(const fs::path& path, const char* bytes) {
    fs::create_directories(path.parent_path());
    std::ofstream file(path, std::ios::binary);
    file << bytes;
    file.close();
    CHECK(file.good());
}

std::string read(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(file), {});
}

void saves(const fs::path& home) {
    CHECK(nids.at(save) == 0x8b7ed64b && nids.at(load) == 0xfbd5c856 &&
          nids.at(listing) == 0x21425307 && nids.at(remove_slot) == 0xedadd797);
    put(dir, slot);
    put(prefix, "TEST00001");
    put(fname, "FILE.DAT");
    put(icon, "ICON");
    vm_write32(buf, 3);
    vm_write32(buf + 4, 2);
    vm_write32(list_param + 8, prefix);
    const auto root = home / "saves";
    const auto location = root / slot;
    const auto secure = location / "FILE.DAT";
    CHECK(invoke(Test::list) == CELL_OK);
    CHECK(invoke(Test::probe) == CELL_OK && !fs::exists(location));
    CHECK(invoke(Test::load) == CELL_SAVEDATA_ERROR_NODATA);
    put(data, "ABCDEFGH");
    CHECK(invoke(Test::write) == CELL_OK && operation == 3);
    expected_slots = 1;
    CHECK(read(secure) == "ABCDEFGH");
    CHECK(read(location / "ICON0.PNG") == "ICON");
    CHECK(invoke(Test::list) == CELL_OK);
    put(prefix, "FILTER");
    expected_slots = 0;
    CHECK(invoke(Test::list) == CELL_OK);
    expected_slots = 1;
    put(prefix, "TEST00001");
    put(data, "--------");
    CHECK(invoke(Test::select) == CELL_OK && !std::memcmp(text(data), "ABCDEFGH", 8));
    put(data, "--------");
    CHECK(invoke(Test::load) == CELL_OK && !std::memcmp(text(data), "ABCDEFGH", 8));
    CHECK(invoke(Test::wrong_id) == CELL_SAVEDATA_ERROR_BROKEN);
    put(data, "CHANGED!");
    CHECK(invoke(Test::forbidden) == CELL_SAVEDATA_ERROR_ACCESS_ERROR);
    CHECK(invoke(Test::abort) == CELL_SAVEDATA_ERROR_CBRESULT);
    CHECK(read(secure) == "ABCDEFGH");
    put(fname, "../dead");
    CHECK(invoke(Test::bad_name) == CELL_SAVEDATA_ERROR_PARAM);
    put(fname, "PARAM.SFO");
    CHECK(invoke(Test::bad_name) == CELL_SAVEDATA_ERROR_PARAM);
    put(fname, "FILE.DAT");
    put(dir, "..");
    CHECK(invoke(Test::load) == CELL_SAVEDATA_ERROR_PARAM);
    put(dir, slot);
    put(data, "12");
    CHECK(invoke(Test::partial) == CELL_OK);
    CHECK(read(secure) == "AB12EFGH");
    const auto old = root / (".previous-" + slot);
    CHECK(read(old / "FILE.DAT") == "ABCDEFGH");
    fs::rename(location, root / ".uncommitted");
    CHECK(invoke(Test::load) == CELL_OK && read(secure) == "ABCDEFGH");
    ppu_context ctx{};
    CHECK(call(remove_slot, ctx) == 1 && fs::exists(location));
    CHECK(!ps3_savedata_busy());
    const auto source = root.parent_path() / "source.bin";
    fs::rename(secure, source);
    fs::create_hard_link(source, secure);
    CHECK(invoke(Test::write) == CELL_SAVEDATA_ERROR_ACCESS_ERROR);
    CHECK(read(source) == "ABCDEFGH");
    fs::remove(secure);
    fs::rename(source, secure);
    const auto protected_slot = root / "FOREIGN";
    fs::create_directory(protected_slot);
    std::ofstream(protected_slot / "PARAM.PFD") << "unknown";
    put(dir, "FOREIGN");
    CHECK(invoke(Test::write) == CELL_SAVEDATA_ERROR_BROKEN);
    CHECK(read(protected_slot / "PARAM.PFD") == "unknown");
    put(dir, slot);
    CHECK(invoke(Test::list) == CELL_OK);
    auto old_caller = g_ps3_guest_caller;
    g_ps3_guest_caller = nullptr;
    CHECK(invoke(Test::load) == CELL_SAVEDATA_ERROR_INTERNAL);
    g_ps3_guest_caller = old_caller;
    CHECK(!ps3_savedata_busy());
}

void vfs(const fs::path& root) {
    const auto disc = root / "disc" / "PS3_GAME" / "USRDIR";
    const auto cache = root / "user" / "cache";
    const auto mods = root / "mods";
    const std::string asset = "/dev_bdvd/PS3_GAME/USRDIR/a.rpf";
    auto mapped = [](const std::string& path, bool writing) {
        char host[1100]{};
        const int rc = mcla_resolve(path.c_str(), host, sizeof host, writing);
        CHECK((rc != 0) == (host[0] == 0));
        return fs::path(host);
    };
    write(disc / "a.rpf", "DISC");
    write(mods / "a.rpf", "MOD1");
    write(mods / "PS3_GAME" / "USRDIR" / "a.rpf", "MOD2");
    write(disc / "EBOOT.BIN", "DATA");
    write(mods / "EBOOT.BIN", "OTHER");
    CHECK(read(mapped(asset, false)) == "DISC");
    env("MCLA_MODS", mods);
    storage::configure_paths();
    CHECK(read(mapped(asset, false)) == "MOD2");
    CHECK(read(mapped("/dev_bdvd/USRDIR/a.rpf", false)) == "MOD2");
    CHECK(read(mapped("/dev_bdvd/ps3_game/usrdir/a.rpf", false)) == "MOD2");
    fs::remove(mods / "PS3_GAME" / "USRDIR" / "a.rpf");
    CHECK(read(mapped("/app_home/a.rpf", false)) == "MOD1");
    CHECK(read(mapped("/app_home/EBOOT.BIN", false)) == "DATA");
    CHECK(mapped(asset, true).empty());
    CHECK(mapped("/dev_hdd1", true).empty());
    CHECK(mapped("/dev_hdd1/cache/a", true) == cache / "cache" / "a");
    CHECK(mapped("/dev_hdd0/game/a", true) == root / "user" / "hdd" / "game" / "a");
    for (auto path : {"../sibling", "folder/../file", "NUL", "con.txt", "aux .txt", "LPT1",
                      "COM5.log", "file:stream", "\\\\server\\x", "E:/x", "name.", "name "}) {
        CHECK(mapped(std::string("/dev_hdd1/") + path, true).empty());
    }
    fs::create_directories(cache);
    fs::create_hard_link(disc / "a.rpf", cache / "link");
    CHECK(mapped("/dev_hdd1/link", true).empty());
    std::error_code ec;
    fs::create_directory_symlink(disc, cache / "alias", ec);
    if (!ec) CHECK(mapped("/dev_hdd1/alias/a.rpf", true).empty());
    else std::printf("Directory symlink test skipped (%s)\n", ec.message().c_str());
    env("PS3_HDD1_ROOT", disc);
    storage::configure_paths();
    CHECK(mapped("/dev_hdd1/a.rpf", true).empty());
    env("MCLA_USER", disc);
    storage::configure_paths();
    CHECK(storage::save_root().empty());
    env("MCLA_USER", "");
    env("PS3_HDD1_ROOT", cache);
    storage::configure_paths();

    constexpr u32 path = 0x3000, other = 0x4000, fd = 0x5000;
    put(path, asset);
    put(other, "/dev_hdd1/moved");
    ppu_context c{};
    for (u32 flags : {1, 2, 0x40, 0x200, 0x400}) {
        c.gpr[3] = path; c.gpr[4] = flags; c.gpr[5] = fd;
        CHECK(sys_fs_open(&c) < 0);
        CHECK(cellFsOpen(reinterpret_cast<char*>(path), flags, reinterpret_cast<int*>(fd), nullptr, 0) < 0);
        CHECK(call("cellFsOpen", c) < 0);
    }
    c.gpr[3] = path; c.gpr[4] = other;
    CHECK(sys_fs_rename(&c) < 0 && sys_fs_unlink(&c) < 0);
    CHECK(cellFsRename(reinterpret_cast<char*>(path), reinterpret_cast<char*>(other)) < 0);
    CHECK(cellFsRename(reinterpret_cast<char*>(other), reinterpret_cast<char*>(path)) < 0);
    CHECK(cellFsTruncate(reinterpret_cast<char*>(path), 0) < 0);
    CHECK(cellFsChmod(reinterpret_cast<char*>(path), 0) < 0);
    for (auto op : {"cellFsMkdir", "cellFsUnlink", "cellFsRmdir", "cellFsUtime",
                    "cellFsAllocateFileAreaWithoutZeroFill"}) {
        c.gpr[3] = path; c.gpr[4] = 100;
        CHECK(call(op, c) < 0);
    }
    c.gpr[3] = path; c.gpr[4] = 0; c.gpr[5] = fd;
    CHECK(call("cellFsOpen", c) == CELL_OK);
    c.gpr[3] = word(fd); c.gpr[4] = data; c.gpr[5] = 4; c.gpr[6] = fd + 8;
    CHECK(call("cellFsRead", c) == CELL_OK && !std::memcmp(text(data), "MOD1", 4));
    c.gpr[3] = word(fd);
    CHECK(call("cellFsClose", c) == CELL_OK);
    CHECK(read(disc / "a.rpf") == "DISC" && read(mods / "a.rpf") == "MOD1");
    put(path, "/dev_hdd0/game/file.tmp");
    put(other, "/dev_hdd0/game/new.tmp");
    fs::create_directories(root / "user" / "hdd" / "game");
    c.gpr[3] = path; c.gpr[4] = 0x241; c.gpr[5] = fd;
    CHECK(call("cellFsOpen", c) == CELL_OK);
    put(data, "LOCAL");
    c.gpr[3] = word(fd); c.gpr[4] = data; c.gpr[5] = 5; c.gpr[6] = fd + 8;
    CHECK(call("cellFsWrite", c) == CELL_OK);
    c.gpr[3] = word(fd);
    CHECK(call("cellFsClose", c) == CELL_OK);
    CHECK(cellFsRename(reinterpret_cast<char*>(path), reinterpret_cast<char*>(other)) == CELL_OK);
    CHECK(read(root / "user" / "hdd" / "game" / "new.tmp") == "LOCAL");
    c.gpr[3] = other;
    CHECK(sys_fs_unlink(&c) == CELL_OK);
    CHECK(!fs::exists(root / "user" / "hdd" / "game" / "new.tmp"));
}

void cache_test(const fs::path& root) {
    constexpr u32 param = 0x3000;
    ppu_context ctx{};
    auto mount = [&](const char* id) {
        put(param, id);
        ctx.gpr[3] = param;
        return call("cellSysCacheMount", ctx);
    };
    CHECK(mount("../escape") < 0);
    CHECK(mount("TEST00001") == 0);
    CHECK(std::string(text(param + 32)) == "/dev_hdd1/cache/TEST00001");
    const auto archive = root / "disc" / "PS3_GAME" / "USRDIR" / "carchive_cache.rpf";
    const auto segment = root / "user" / "cache" / "cache" / "TEST00001" / "carchive_cache.rpf.0";
    write(archive, "ORIGINAL");
    fs::last_write_time(archive, fs::last_write_time(archive) - std::chrono::hours(1));
    write(segment, "MISMATCH");
    auto before = fs::last_write_time(segment);
    CHECK(mount("TEST00001") == 1 && fs::last_write_time(segment) == before);
    write(segment, "ORIGINAL");
    CHECK(mount("TEST00001") == 1 && fs::last_write_time(segment) == fs::last_write_time(archive));
    put(param, "/dev_hdd1/cache/TEST00001/carchive_cache.rpf.0");
    vm_write64(0x6000, 1700000000);
    vm_write64(0x6008, 1700000000);
    ctx.gpr[3] = param; ctx.gpr[4] = 0x6000;
    CHECK(call("cellFsUtime", ctx) == CELL_OK);
    ctx.gpr[3] = param; ctx.gpr[4] = 0x7000;
    CHECK(call("cellFsStat", ctx) == CELL_OK && word(0x7018) == 1700000000 && word(0x7028) == 8);
}

int main() {
    const auto root = fs::current_path() / ("storage-test-" + std::to_string(GetCurrentProcessId()));
    CHECK(fs::create_directory(root));
    const auto user = root / "user";
    env("PS3_VFS_ROOT", root / "disc");
    env("PS3_GAMEDATA_ROOT", user);
    env("PS3_HDD0_ROOT", user / "hdd");
    env("PS3_HDD1_ROOT", user / "cache");
    env("PS3_DEV_FLASH", root / "flash");
    env("MCLA_USER", "");
    env("MCLA_MODS", "");
    env("MCLA_HEADLESS", "1");
    vm_base = static_cast<uint8_t*>(VirtualAlloc(nullptr, 1ULL << 32, MEM_RESERVE, PAGE_READWRITE));
    CHECK(vm_base && VirtualAlloc(vm_base, 65536, MEM_COMMIT, PAGE_READWRITE));
    CHECK(VirtualAlloc(vm_base + 0x59000000, 0x20000, MEM_COMMIT, PAGE_READWRITE));
    g_ps3_guest_caller = guest;
    ppu_fs_register();
    install_storage();
    saves(user);
    vfs(root);
    cache_test(root);
    env("MCLA_USER", root / "override");
    storage::configure_paths();
    CHECK(storage::save_root() == root / "override" / "saves");
    CHECK(VirtualFree(vm_base, 0, MEM_RELEASE));
    CHECK(root.parent_path() == fs::current_path() && !fs::is_symlink(root));
    fs::remove_all(root);
    std::puts("Storage checks passed.");
}
