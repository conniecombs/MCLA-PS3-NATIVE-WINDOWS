#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "storage.h"
#include <cstdlib>
#include <cstring>
#include <string>

namespace fs = std::filesystem;
namespace storage {
namespace {

struct Roots {
    fs::path disc, flash, mods, hdd0, hdd1, saves;
};

Roots roots;

fs::path environment(const char* key) {
    const char* value = std::getenv(key);
    if (!value || !*value) return {};
    return fs::absolute(fs::path(value)).lexically_normal();
}

// Compare component by component so that e.g. "cache2" is not inside "cache".
bool contains(const fs::path& root, const fs::path& other) {
    if (root.empty() || other.empty()) return false;
    auto child = other.begin();
    for (const auto& part : root) {
        if (part.empty()) continue;
        if (child == other.end() ||
            CompareStringOrdinal(part.c_str(), -1, child->c_str(), -1, TRUE) != CSTR_EQUAL)
            return false;
        ++child;
    }
    return true;
}

bool disjoint(const fs::path& a, const fs::path& b) {
    if (a.empty() || b.empty()) return true;
    auto left = fs::weakly_canonical(a), right = fs::weakly_canonical(b);
    return !contains(left, right) && !contains(right, left);
}

bool writable_root(const fs::path& root) {
    return !root.empty() && root != root.root_path() && !roots.disc.empty() &&
           disjoint(root, roots.disc) && disjoint(root, roots.flash) &&
           disjoint(root, roots.mods) && safe_path(root, true);
}

bool resource(const fs::path& file) {
    const auto ext = file.extension().string();
    for (const auto* code : {".bin", ".elf", ".sprx", ".prx", ".self", ".exe", ".dll"})
        if (_stricmp(ext.c_str(), code) == 0) return false;
    return !file.empty();
}

fs::path resolve(std::string_view guest, bool writing) {
    if (guest.empty() || guest.starts_with("//")) return {};
    if (guest.front() == '/') guest.remove_prefix(1);
    auto end = guest.find('/');
    auto mount = guest.substr(0, end);
    bool hdd = mount == "dev_hdd0" || mount == "dev_hdd1";
    bool app = mount == "app_home";
    bool dvd = mount == "dev_bdvd";
    bool flash = mount == "dev_flash";
    if (writing && !hdd) return {};
    if (hdd || app || dvd || flash) {
        guest = end == guest.npos ? std::string_view{} : guest.substr(end + 1);
    } else if (mount != "PS3_GAME" && mount != "USRDIR") {
        // Relative resource names are resolved in USRDIR. No host absolute
        // paths or unrecognised virtual mounts can address writable storage.
        if (mount.starts_with("dev_") || mount == "host_root") return {};
        app = true;
    }
    fs::path relative;
    while (!guest.empty()) {
        end = guest.find('/');
        auto part = guest.substr(0, end);
        if (!part.empty() && part != ".") {
            if (!safe_name(part)) return {};
            relative /= std::string(part);
        }
        if (end == guest.npos) break;
        guest.remove_prefix(end + 1);
    }
    const fs::path& base = flash ? roots.flash :
                           hdd ? (mount == "dev_hdd0" ? roots.hdd0 : roots.hdd1) : roots.disc;
    if (base.empty() || (writing && relative.empty())) return {};
    if (!hdd && !flash) {
        const fs::path usr = fs::path("PS3_GAME") / "USRDIR";
        if (contains("USRDIR", relative)) relative = fs::path("PS3_GAME") / relative;
        if (app && !contains("PS3_GAME", relative)) relative = usr / relative;
        if (!roots.mods.empty() && contains(usr, relative)) {
            // PS3_GAME and USRDIR can be spelled with different case by the
            // guest. Preserve Windows' case-insensitive resource lookup.
            fs::path asset;
            auto first = relative.begin();
            ++first;
            ++first;
            for (; first != relative.end(); ++first) asset /= *first;
            if (resource(asset)) {
                for (const auto& candidate : {roots.mods / relative, roots.mods / asset}) {
                    if (safe_path(candidate, false) && fs::is_regular_file(candidate))
                        return candidate;
                }
            }
        }
    }
    auto host = relative.empty() ? base : base / relative;
    return safe_path(host, writing) ? host : fs::path{};
}

}  // namespace

bool safe_name(std::string_view name) {
    if (name.empty() || name.size() > 255 || name.back() == '.' || name.back() == ' ' ||
        name.find_first_of("\\/:*?\"<>|") != name.npos) return false;
    // Guest resource and save names are ASCII. Exclude controls and DBCS
    // lead bytes so a host code page cannot introduce a path separator.
    for (unsigned char c : name)
        if (c < 32 || c >= 127) return false;
    auto stem = name.substr(0, name.find('.'));
    while (!stem.empty() && stem.back() == ' ') stem.remove_suffix(1);
    std::string upper(stem);
    for (auto& c : upper)
        if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
    if (upper == "CON" || upper == "AUX" || upper == "PRN" ||
        upper == "NUL" || upper == "CONIN$" || upper == "CONOUT$") return false;
    return !(upper.size() == 4 && (upper.starts_with("COM") || upper.starts_with("LPT")) &&
             upper.back() >= '0' && upper.back() <= '9');
}

bool safe_path(const fs::path& path, bool writing) {
    if (!path.is_absolute() || path.root_name().native().starts_with(L"\\\\")) return false;
    fs::path cursor = path.root_path();
    for (const auto& part : path.relative_path()) {
        if (part.empty()) continue;
        cursor /= part;
        DWORD flags = GetFileAttributesW(cursor.c_str());
        if (flags == INVALID_FILE_ATTRIBUTES) {
            DWORD reason = GetLastError();
            return reason == ERROR_FILE_NOT_FOUND || reason == ERROR_PATH_NOT_FOUND;
        }
        if (flags & FILE_ATTRIBUTE_REPARSE_POINT) return false;
        if (!(flags & FILE_ATTRIBUTE_DIRECTORY)) {
            if (cursor != path) return false;
            if (writing && fs::hard_link_count(cursor) != 1) return false;
        }
    }
    return true;
}

void configure_paths() {
    auto home = environment("MCLA_USER");
    if (home.empty()) home = environment("PS3_GAMEDATA_ROOT");
    roots = {environment("PS3_VFS_ROOT"), environment("PS3_DEV_FLASH"),
             environment("MCLA_MODS"), environment("PS3_HDD0_ROOT"),
             environment("PS3_HDD1_ROOT"), home.empty() ? fs::path{} : home / "saves"};
    if (const char* mods = std::getenv("MCLA_MODS")) {
        if (!std::strcmp(mods, "0")) roots.mods.clear();
        if (!std::strcmp(mods, "1") && !home.empty()) roots.mods = home / "mods";
    }
    for (auto* root : {&roots.hdd0, &roots.hdd1, &roots.saves}) {
        if (!writable_root(*root) || (root != &roots.saves && !disjoint(*root, roots.saves)))
            root->clear();
    }
}

fs::path save_root() { return roots.saves; }

}  // namespace storage

extern "C" int mcla_resolve(const char* guest, char* host, size_t capacity, int writing) {
    if (!host || !capacity) return -1;
    *host = 0;
    if (!guest || strnlen(guest, 1024) == 1024) return -1;
    try {
        auto resolved = storage::resolve(guest, writing != 0);
        if (resolved.empty()) return -1;
        auto text = resolved.generic_string();
        if (text.size() >= capacity || fs::path(text) != resolved) return -1;
        std::memcpy(host, text.c_str(), text.size() + 1);
        return 0;
    } catch (...) {
        return -1;
    }
}
