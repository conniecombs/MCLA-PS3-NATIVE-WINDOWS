#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "storage.h"
#include "guest.h"
#include "cellSaveData.h"
#include "ps3_psf.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sys/stat.h>
#include <vector>

namespace fs = std::filesystem;
namespace storage {
namespace {

std::atomic<bool> active{false};

// The runtime reserves 0x58000000..0x58ffffff for audio. The next 128 KiB
// sit below sys_vm and outside the title's allocator and thread stacks.
// These are 32-bit, big-endian pointer records even on a 64-bit host.
constexpr u32 scratch = 0x59000000, cb = scratch, get = scratch + 0x20,
              set = scratch + 0x700, list = scratch + 0x800;
constexpr u32 scratch_size = 0x20000;
constexpr u32 max_items = CELL_SAVEDATA_DIRLIST_MAX;
static_assert(list + max_items * 56 <= scratch + scratch_size);
static_assert(sizeof(CellSaveDataSystemFileParam) == 1552);
using Param = CellSaveDataSystemFileParam;
using Secure = std::map<std::string, std::array<uint8_t, 16>>;
constexpr const char* content[] = {"", "", "ICON0.PNG", "ICON1.PAM", "PIC1.PNG", "SND0.AT3"};

struct Error { s32 code; };
void require(bool ok, s32 code = CELL_SAVEDATA_ERROR_PARAM) {
    if (!ok) throw Error{code};
}

uint8_t* memory(u32 addr, size_t size) {
    require(valid(addr, size));
    return vm_base + addr;
}

u32 read32(u32 addr) {
    u32 val;
    std::memcpy(&val, memory(addr, 4), 4);
    return _byteswap_ulong(val);
}

void put32(u32 addr, u32 value) {
    value = _byteswap_ulong(value);
    std::memcpy(memory(addr, 4), &value, 4);
}

void put64(u32 addr, u64 value) {
    value = _byteswap_uint64(value);
    std::memcpy(memory(addr, 8), &value, 8);
}

std::string text(u32 addr, size_t size) {
    auto str = reinterpret_cast<const char*>(memory(addr, size));
    auto len = strnlen(str, size);
    require(len < size);
    return {str, len};
}

bool slot_name(const std::string& name) {
    return name.size() < CELL_SAVEDATA_DIRNAME_SIZE && safe_name(name) &&
           name.front() != '.' && name.find('~') == name.npos;
}

std::string file_key(std::string name) {
    require(name.size() < CELL_SAVEDATA_FILENAME_SIZE && safe_name(name) &&
            name.front() != '.' && name.find('~') == name.npos);
    for (char& c : name)
        if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
    require(name != "PARAM.SFO" && name != "PARAM.PFD");
    return name;
}

void check(const fs::path& path) {
    require(safe_path(path, true), CELL_SAVEDATA_ERROR_ACCESS_ERROR);
}

struct Lock {
    HANDLE handle = INVALID_HANDLE_VALUE;
    explicit Lock(const fs::path& root) {
        check(root);
        fs::create_directories(root);
        auto path = root / ".lock";
        check(path);
        handle = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                             OPEN_ALWAYS, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        require(handle != INVALID_HANDLE_VALUE, CELL_SAVEDATA_ERROR_BUSY);
    }
    Lock(const Lock&) = delete;
    ~Lock() { CloseHandle(handle); }
};

void initialize(u32 userdata) {
    std::memset(memory(cb, 20), 0, 20);
    std::memset(memory(set, 48), 0, 48);
    put32(cb + 16, userdata);
}

// The OPD belongs to the recompiled executable. The SDK calls it synchronously
// through ppu_guest_call. The result and the next userdata are written to cb.
bool callback(u32 opd, u32& userdata) {
    require(g_ps3_guest_caller && valid(opd, 8), CELL_SAVEDATA_ERROR_INTERNAL);
    initialize(userdata);
    g_ps3_guest_caller(opd, cb, get, set, 0, 0, 0, 0, 0);
    userdata = read32(cb + 16);
    switch (static_cast<s32>(read32(cb))) {
    case CELL_SAVEDATA_CBRESULT_OK_NEXT: return true;
    case CELL_SAVEDATA_CBRESULT_OK_LAST:
    case CELL_SAVEDATA_CBRESULT_OK_LAST_NOCONFIRM: return false;
    case CELL_SAVEDATA_CBRESULT_ERR_NODATA: throw Error{CELL_SAVEDATA_ERROR_NODATA};
    default: throw Error{CELL_SAVEDATA_ERROR_CBRESULT};
    }
}

void write_bytes(const fs::path& path, const void* data, size_t bytes) {
    check(path);
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(static_cast<const char*>(data), bytes);
    file.close();
    require(file.good(), CELL_SAVEDATA_ERROR_ACCESS_ERROR);
}

void write_param(const fs::path& path, const std::string& name, Param p) {
    std::array<uint8_t, 8192> data{};
    p.title[sizeof p.title - 1] = p.subTitle[sizeof p.subTitle - 1] = 0;
    p.detail[sizeof p.detail - 1] = p.listParam[sizeof p.listParam - 1] = 0;
    auto bytes = ps3_psf_build(data.data(), data.size(), name.c_str(), p.title, p.subTitle,
                               p.detail, _byteswap_ulong(p.attribute), p.listParam);
    require(bytes > 0, CELL_SAVEDATA_ERROR_INTERNAL);
    write_bytes(path / "PARAM.SFO", data.data(), bytes);
}

Param read_param(const fs::path& dir) {
    const auto path = dir / "PARAM.SFO";
    check(path);
    require(fs::is_regular_file(path) && fs::file_size(path) <= 65536, CELL_SAVEDATA_ERROR_BROKEN);
    std::vector<uint8_t> data(fs::file_size(path));
    std::ifstream file(path, std::ios::binary);
    Param param{};
    require(file.read(reinterpret_cast<char*>(data.data()), data.size()) &&
            ps3_psf_parse(data.data(), data.size(), param.title, sizeof param.title,
                          param.subTitle, sizeof param.subTitle, param.detail, sizeof param.detail,
                          &param.attribute, param.listParam, sizeof param.listParam),
            CELL_SAVEDATA_ERROR_BROKEN);
    param.attribute = _byteswap_ulong(param.attribute);
    return param;
}

// Local manifest, private to this port. Retain the secure-file ID for later
// callback validation. No console encryption, signing or account credentials.
constexpr char marker[] = "MCLA-PC1";
void write_secure(const fs::path& path, const Secure& ids) {
    std::string bytes(marker);
    for (const auto& [filename, id] : ids) {
        bytes += filename;
        bytes.resize(bytes.size() + 13 - filename.size(), 0);
        bytes.append(reinterpret_cast<const char*>(id.data()), id.size());
    }
    write_bytes(path / "PARAM.PFD", bytes.data(), bytes.size());
}

Secure read_secure(const fs::path& dir) {
    const auto path = dir / "PARAM.PFD";
    check(path);
    require(fs::is_regular_file(path), CELL_SAVEDATA_ERROR_BROKEN);
    const auto size = fs::file_size(path);
    require(size >= 8 && size <= 8 + 29 * max_items && (size - 8) % 29 == 0,
            CELL_SAVEDATA_ERROR_BROKEN);
    std::ifstream file(path, std::ios::binary);
    char signature[8];
    require(file.read(signature, 8) && !std::memcmp(signature, marker, 8), CELL_SAVEDATA_ERROR_BROKEN);
    Secure ids;
    for (size_t pos = 8; pos < size; pos += 29) {
        char name[13];
        std::array<uint8_t, 16> id;
        require(file.read(name, 13) && name[12] == 0 &&
                file.read(reinterpret_cast<char*>(id.data()), 16), CELL_SAVEDATA_ERROR_BROKEN);
        require(ids.emplace(file_key(name), id).second, CELL_SAVEDATA_ERROR_BROKEN);
    }
    return ids;
}

struct File {
    std::string name;
    u32 type;
    struct _stat64 info;
};

std::vector<File> files(const fs::path& dir, const Secure& ids) {
    std::vector<File> result;
    for (const auto& entry : fs::directory_iterator(dir)) {
        check(entry.path());
        require(entry.is_regular_file(), CELL_SAVEDATA_ERROR_BROKEN);
        auto name = entry.path().filename().string();
        if (name == "PARAM.PFD" || name == "PARAM.SFO") continue;
        name = file_key(name);
        File f{name, ids.contains(name) ? 0u : 1u};
        for (u32 i = 2; i < std::size(content); ++i)
            if (name == content[i]) f.type = i;
        require(!_wstat64(entry.path().c_str(), &f.info), CELL_SAVEDATA_ERROR_ACCESS_ERROR);
        result.push_back(f);
        require(result.size() <= max_items, CELL_SAVEDATA_ERROR_SIZEOVER);
    }
    std::sort(result.begin(), result.end(), [](const File& a, const File& b) {
        return a.type != b.type ? a.type < b.type : a.name < b.name;
    });
    return result;
}

void timestamps(u32 addr, const struct _stat64& st) {
    put64(addr, st.st_atime);
    put64(addr + 8, st.st_mtime);
    put64(addr + 16, st.st_ctime);
}

void stat_get(const fs::path& dir, const std::string& name, bool exists, u32 maximum,
              const std::vector<File>& entries) {
    const auto kb = fs::space(dir.parent_path()).available / 1024;
    put32(get, static_cast<u32>(std::min<uintmax_t>(INT32_MAX, kb)));
    put32(get + 4, !exists);
    std::memcpy(memory(get + 32, 32), name.data(), name.size());
    if (exists) {
        struct _stat64 info;
        require(!_wstat64(dir.c_str(), &info), CELL_SAVEDATA_ERROR_ACCESS_ERROR);
        timestamps(get + 8, info);
        const Param param = read_param(dir);
        std::memcpy(memory(get + 64, sizeof param), &param, sizeof param);
    }
    const auto count = static_cast<u32>(entries.size());
    // The title's metadata-only load looks at both first entries even when
    // only one exists. A fresh zeroed list provides safe sentinel records.
    put32(get + 1628, count);
    put32(get + 1632, std::min(maximum, count));
    put32(get + 1636, list);
    u64 size_kb = 0;
    for (u32 i = 0; i < count; ++i) {
        const auto& f = entries[i];
        size_kb += (f.info.st_size + 1023) / 1024;
        if (i >= maximum) continue;
        const auto dest = list + 56 * i;
        put32(dest, f.type);
        put64(dest + 8, f.info.st_size);
        timestamps(dest + 16, f.info);
        std::memcpy(memory(dest + 40, 13), f.name.data(), f.name.size());
    }
    put32(get + 1620, static_cast<u32>(std::min<u64>(size_kb, INT32_MAX)));
}

fs::path unique(const fs::path& root, const std::string& tag) {
    static unsigned next;
    auto now = std::chrono::system_clock::now().time_since_epoch().count();
    return root / ("." + tag + "-" + std::to_string(now) + "-" + std::to_string(++next));
}

void move_directory(const fs::path& from, const fs::path& to) {
    check(from);
    check(to);
    require(MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_WRITE_THROUGH),
            CELL_SAVEDATA_ERROR_ACCESS_ERROR);
}

fs::path previous(const fs::path& dir) {
    return dir.parent_path() / (".previous-" + dir.filename().string());
}

void restore(const fs::path& root) {
    for (const auto& entry : fs::directory_iterator(root)) {
        auto name = entry.path().filename().string();
        if (!name.starts_with(".previous-")) continue;
        name.erase(0, 10);
        if (!slot_name(name) || fs::exists(root / name)) continue;
        check(entry.path());
        read_param(entry.path());
        read_secure(entry.path());
        move_directory(entry.path(), root / name);
    }
}

void discard_private(const fs::path& path) noexcept {
    // Callers supply either their own fresh staging tree or an old local
    // backup already checked for unrecognised entries. Never follow links.
    try {
        check(path);
        for (const auto& item : fs::directory_iterator(path)) {
            check(item.path());
            if (!item.is_regular_file()) return;
            fs::remove(item.path());
        }
        fs::remove(path);
    } catch (...) {
        std::fprintf(stderr, "[storage] Retained stale private directory\n");
    }
}

struct Transaction {
    fs::path stage;
    explicit Transaction(const fs::path& root) : stage(unique(root, "staging")) {
        check(stage);
        require(fs::create_directory(stage), CELL_SAVEDATA_ERROR_ACCESS_ERROR);
    }
    Transaction(const Transaction&) = delete;
    ~Transaction() { if (!stage.empty()) discard_private(stage); }

    void commit(const fs::path& dest, bool exists) {
        const auto backup = previous(dest);
        if (exists) {
            if (fs::exists(backup)) {
                check(backup);
                read_param(backup);
                files(backup, read_secure(backup));
                discard_private(backup);
                require(!fs::exists(backup), CELL_SAVEDATA_ERROR_ACCESS_ERROR);
            }
            move_directory(dest, backup);
        }
        try {
            move_directory(stage, dest);
            stage.clear();
        } catch (...) {
            if (exists) move_directory(backup, dest);
            throw;
        }
    }
};

u32 transfer(const fs::path& dir, Secure& ids, bool saving) {
    const u32 op = read32(set), type = read32(set + 8);
    require(op <= CELL_SAVEDATA_FILEOP_WRITE_NOTRUNC && type < std::size(content));
    require(saving || op == CELL_SAVEDATA_FILEOP_READ, CELL_SAVEDATA_ERROR_ACCESS_ERROR);
    const std::string name = type >= 2 ? content[type] :
        file_key(text(read32(set + 28), CELL_SAVEDATA_FILENAME_SIZE));
    if (type < 2)
        for (u32 i = 2; i < std::size(content); ++i) require(name != content[i]);
    auto path = dir / name;
    check(path);
    const bool exists = fs::is_regular_file(path);
    if (type == CELL_SAVEDATA_FILETYPE_SECUREFILE) {
        std::array<uint8_t, 16> id;
        std::memcpy(id.data(), memory(set + 12, 16), 16);
        if (exists)
            require(ids.contains(name) && ids.at(name) == id, CELL_SAVEDATA_ERROR_BROKEN);
        else ids[name] = id;
    } else {
        require(!ids.contains(name), CELL_SAVEDATA_ERROR_BROKEN);
    }
    if (op == CELL_SAVEDATA_FILEOP_DELETE) {
        require(exists && fs::remove(path), CELL_SAVEDATA_ERROR_NODATA);
        ids.erase(name);
        return 0;
    }
    const auto offset = read32(set + 32);
    const auto bytes = std::min(read32(set + 36), read32(set + 40));
    auto* buffer = bytes ? reinterpret_cast<char*>(memory(read32(set + 44), bytes)) : nullptr;
    if (op == CELL_SAVEDATA_FILEOP_READ) {
        require(exists, CELL_SAVEDATA_ERROR_NODATA);
        std::ifstream file(path, std::ios::binary);
        require(static_cast<bool>(file.seekg(offset)), CELL_SAVEDATA_ERROR_ACCESS_ERROR);
        if (bytes) file.read(buffer, bytes);
        require(!file.bad(), CELL_SAVEDATA_ERROR_ACCESS_ERROR);
        return static_cast<u32>(file.gcount());
    }
    if (!exists) write_bytes(path, "", 0);
    std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
    file.seekp(offset);
    if (bytes) file.write(buffer, bytes);
    file.close();
    require(file.good(), CELL_SAVEDATA_ERROR_ACCESS_ERROR);
    if (op == CELL_SAVEDATA_FILEOP_WRITE) fs::resize_file(path, u64(offset) + bytes);
    return bytes;
}

void execute(const fs::path& root, const std::string& name, bool saving, u32 set_buf,
             u32 stat_opd, u32 file_opd, u32 userdata) {
    require(slot_name(name) && valid(set_buf, 8));
    const auto maximum = read32(set_buf + 4);
    require(maximum <= max_items);
    const auto dir = root / name;
    check(dir);
    const bool exists = fs::is_directory(dir);
    require(saving || exists, CELL_SAVEDATA_ERROR_NODATA);
    Secure ids;
    std::vector<File> entries;
    if (exists) {
        ids = read_secure(dir);
        entries = files(dir, ids);
    }
    std::memset(memory(scratch, scratch_size), 0, scratch_size);
    stat_get(dir, name, exists, maximum, entries);
    const bool more = callback(stat_opd, userdata);
    const u32 param = read32(set);
    if (!more && (!saving || !param)) {
        std::fprintf(stderr, "[storage] %s %s\n", saving ? "Space check" : "Inspected", name.c_str());
        return;
    }
    u64 transferred = 0;
    auto operations = [&](const fs::path& path) {
        if (!more) return;
        u32 completed = 0;
        for (u32 i = 0; i < 4096; ++i) {
            std::memset(memory(get, 68), 0, 68);
            put32(get, completed);
            if (!callback(file_opd, userdata)) return;
            completed = transfer(path, ids, saving);
            transferred += completed;
        }
        throw Error{CELL_SAVEDATA_ERROR_CBRESULT};
    };
    if (saving) {
        const auto recreate = read32(set + 4) & 0xfffeffffu;
        require(recreate <= 3);
        Transaction tx(root);
        if (exists && recreate < 2) {
            for (const auto& f : entries) fs::copy_file(dir / f.name, tx.stage / f.name);
        } else {
            ids.clear();
        }
        if (param) {
            Param p;
            std::memcpy(&p, memory(param, sizeof p), sizeof p);
            write_param(tx.stage, name, p);
        } else if (exists) {
            fs::copy_file(dir / "PARAM.SFO", tx.stage / "PARAM.SFO");
        } else {
            throw Error{CELL_SAVEDATA_ERROR_PARAM};
        }
        operations(tx.stage);
        write_secure(tx.stage, ids);
        tx.commit(dir, exists);
    } else {
        operations(dir);
    }
    std::fprintf(stderr, "[storage] %s %s (%llu bytes transferred)\n", saving ? "Saved" : "Loaded",
                 name.c_str(), static_cast<unsigned long long>(transferred));
}

struct Slot {
    std::string name;
    Param param;
    fs::file_time_type time;
};

std::vector<Slot> enumerate(const fs::path& root, const std::string& prefix) {
    std::vector<Slot> slots;
    for (const auto& item : fs::directory_iterator(root)) {
        const auto name = item.path().filename().string();
        if (!slot_name(name) || !name.starts_with(prefix) || !safe_path(item.path(), true) ||
            !item.is_directory()) continue;
        try {
            read_secure(item.path());
            slots.push_back({name, read_param(item.path()), item.last_write_time()});
        } catch (const Error&) {
            std::fprintf(stderr, "[storage] Skipping unsupported save directory %s\n", name.c_str());
        }
    }
    return slots;
}

void auto_list(const fs::path& root, ppu_context* ctx) {
    const auto list_arg = static_cast<u32>(ctx->gpr[5]);
    const auto buf = static_cast<u32>(ctx->gpr[6]);
    const auto stack = static_cast<u32>(ctx->gpr[1]);
    require(valid(list_arg, 12) && valid(buf, 8) && valid(stack, 0x78));
    const auto prefix = read32(list_arg + 8);
    const auto limit = read32(buf);
    require(limit <= max_items);
    auto slots = enumerate(root, prefix ? text(prefix, CELL_SAVEDATA_PREFIX_SIZE) : "");
    const bool subtitle = read32(list_arg) == CELL_SAVEDATA_SORTTYPE_SUBTITLE;
    const bool asc = read32(list_arg + 4) == CELL_SAVEDATA_SORTORDER_ASCENT;
    std::sort(slots.begin(), slots.end(), [=](const Slot& a, const Slot& b) {
        auto order = subtitle ? std::strcmp(a.param.subTitle, b.param.subTitle) :
                     (a.time > b.time) - (a.time < b.time);
        return order == 0 ? a.name < b.name : (asc ? order < 0 : order > 0);
    });
    const auto count = static_cast<u32>(std::min<size_t>(slots.size(), limit));
    std::memset(memory(scratch, scratch_size), 0, scratch_size);
    put32(get, static_cast<u32>(slots.size()));
    put32(get + 4, count);
    put32(get + 8, count ? list : 0);
    for (u32 i = 0; i < count; ++i) {
        const auto addr = list + i * 48;
        std::memcpy(memory(addr, 32), slots[i].name.data(), slots[i].name.size());
        std::memcpy(memory(addr + 32, 8), slots[i].param.listParam, 8);
    }
    std::fprintf(stderr, "[storage] ListAutoLoad returned %u/%zu local slots\n", count, slots.size());
    // Ninth parameter = low word of a BE64 at sp+0x70.
    auto userdata = read32(stack + 0x74);
    if (!callback(static_cast<u32>(ctx->gpr[7]), userdata)) return;
    const auto selected = text(read32(set), CELL_SAVEDATA_DIRNAME_SIZE);
    execute(root, selected, false, buf, static_cast<u32>(ctx->gpr[8]),
            static_cast<u32>(ctx->gpr[9]), userdata);
}

s32 delete_dialog(const fs::path& root) {
    auto slots = enumerate(root, "");
    if (slots.empty()) return CELL_SAVEDATA_ERROR_NODATA;
    constexpr s32 cancelled = 1;
    if (std::getenv("MCLA_HEADLESS")) return cancelled;
    for (const auto& slot : slots) {
        const auto dir = root / slot.name;
        auto message = L"Remove " + dir.filename().wstring() +
                       L" from your saves?\n\nA recovery copy will remain in the saves folder.";
        auto choice = MessageBoxW(nullptr, message.c_str(), L"Midnight Club - Saved data",
                                  MB_YESNOCANCEL | MB_ICONWARNING | MB_DEFBUTTON2);
        if (choice == IDNO) continue;
        if (choice != IDYES) return cancelled;
        const auto older = previous(dir);
        if (fs::exists(older))
            move_directory(older, unique(root, "deleted-previous-" + slot.name));
        move_directory(dir, unique(root, "deleted-" + slot.name));
        return CELL_OK;
    }
    return cancelled;
}

enum class Request { save, load, list_load, remove };

template<Request request>
void dispatch(ppu_context* ctx) {
    if (active.exchange(true)) return result(ctx, CELL_SAVEDATA_ERROR_BUSY);
    struct Unlock { ~Unlock() { active.store(false); } } release;
    try {
        const auto root = save_root();
        require(!root.empty(), CELL_SAVEDATA_ERROR_ACCESS_ERROR);
        Lock lock(root);
        restore(root);
        if constexpr (request == Request::remove) {
            return result(ctx, delete_dialog(root));
        } else if constexpr (request == Request::list_load) {
            auto_list(root, ctx);
        } else {
            const auto name = text(static_cast<u32>(ctx->gpr[4]), CELL_SAVEDATA_DIRNAME_SIZE);
            execute(root, name, request == Request::save, static_cast<u32>(ctx->gpr[6]),
                    static_cast<u32>(ctx->gpr[7]), static_cast<u32>(ctx->gpr[8]),
                    static_cast<u32>(ctx->gpr[10]));
        }
        result(ctx, CELL_OK);
    } catch (const Error& e) {
        std::fprintf(stderr, "[storage] Callback request %d returned 0x%08x\n",
                     static_cast<int>(request), static_cast<u32>(e.code));
        result(ctx, e.code);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "[storage] Saved data I/O failed (%s)\n", e.what());
        result(ctx, CELL_SAVEDATA_ERROR_ACCESS_ERROR);
    }
}

}  // namespace

void install_saves() {
    ps3_hle_register_ctx(0x21425307u, "cellSaveDataListAutoLoad", dispatch<Request::list_load>);
    ps3_hle_register_ctx(0x8b7ed64bu, "cellSaveDataAutoSave2", dispatch<Request::save>);
    ps3_hle_register_ctx(0xfbd5c856u, "cellSaveDataAutoLoad2", dispatch<Request::load>);
    ps3_hle_register_ctx(0xedadd797u, "cellSaveDataDelete2", dispatch<Request::remove>);
}

}  // namespace storage

extern "C" int mcla_saving() { return storage::active.load(); }
