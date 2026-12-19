#include "vk_shaders.h"
#include "rsx_shader_spirv.h"

#include <windows.h>
#include <bcrypt.h>
#include <spirv-tools/libspirv.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <string_view>
#include <type_traits>

namespace {
namespace fs = std::filesystem;
using Digest = std::array<unsigned char, 32>;
using Words = std::vector<unsigned>;
using Bytes = std::vector<unsigned char>;
constexpr unsigned max_shader = 4u << 20, max_driver = 128u << 20;
constexpr unsigned vertex = RSX_SHADER_STAGE_VERTEX, fragment = RSX_SHADER_STAGE_FRAGMENT;
static_assert(vertex == 0 && fragment == 1 && sizeof(unsigned) == 4);
static_assert(std::is_trivially_copyable_v<mcla_vk_recipe>);
static_assert(sizeof(mcla_vk_recipe) == 64 + (35 + 6) * 4);

struct {
    std::atomic_uint64_t loaded{}, stored{}, invalid{}, errors{};
    std::atomic_uint64_t driver_loaded{}, driver_stored{}, recorded{}, precompiled{}, reused{};
} counts;

struct File {
    HANDLE handle;
    explicit File(HANDLE h) : handle(h) {}
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    void close() {
        if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
        handle = INVALID_HANDLE_VALUE;
    }
    ~File() { close(); }
};

std::wstring env(const wchar_t* key) {
    const auto n = GetEnvironmentVariableW(key, nullptr, 0);
    if (!n) return {};
    std::wstring s(n, L'\0');
    const auto read = GetEnvironmentVariableW(key, s.data(), n);
    if (read >= n) return {};
    s.resize(read);
    return s;
}

bool read_only() {
    static const bool enabled = env(L"MCLA_VK_READONLY") == L"1";
    return enabled;
}

const fs::path& root() {
    static const auto directory = []() -> fs::path {
        auto path = fs::path(env(L"MCLA_SHADER_CACHE"));
        if (!path.is_absolute()) return {};
        auto value = path.lexically_normal().make_preferred().wstring();
        if (!value.starts_with(L"\\\\?\\")) {
            value = value.starts_with(L"\\\\") ? L"\\\\?\\UNC\\" + value.substr(2)
                                              : L"\\\\?\\" + value;
        }
        auto base = fs::path(value) / "vk1";
        std::error_code ec;
        if (!read_only()) fs::create_directories(base / "variants" / MCLA_VK_ENGINE_ID, ec);
        if (ec) {
            ++counts.errors;
            std::fprintf(stderr, "[vk-cache] cannot create cache directory, memory only\n");
            return {};
        }
        return base;
    }();
    return directory;
}

unsigned limit() {
    static const unsigned value = [] {
        const auto setting = env(L"MCLA_PSO_PREWARM");
        if (setting.empty()) return 128u;
        wchar_t* end{};
        const long n = std::wcstol(setting.c_str(), &end, 10);
        return *end ? 128u : static_cast<unsigned>(std::clamp(n, 0L, 8192L));
    }();
    return value;
}

Digest hash(const void* data, size_t size) {
    Digest out{};
    if (size > MAXDWORD || BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
        static_cast<PUCHAR>(const_cast<void*>(data)), static_cast<ULONG>(size),
        out.data(), static_cast<ULONG>(out.size())) < 0) {
        ++counts.errors;
        return {};
    }
    return out;
}

Digest shader_id(std::string_view key) {
    std::string s = "SPV1" MCLA_VK_COMPILER_ID;
    s += key;
    return hash(s.data(), s.size());
}

Digest variant_id(const mcla_vk_recipe& r) {
    std::string bytes = "PSO1" MCLA_VK_ENGINE_ID;
    bytes.append(reinterpret_cast<const char*>(&r), sizeof r);
    return hash(bytes.data(), bytes.size());
}

std::string hex(const Digest& key) {
    std::string out;
    out.reserve(64);
    constexpr char digits[] = "0123456789abcdef";
    for (auto ch : key) {
        out += digits[ch >> 4];
        out += digits[ch & 15];
    }
    return out;
}

enum class Type : uint32_t { code = 1, variant, driver };
struct Header {
    unsigned magic, size;
    Type type;
    Digest key, hash;
};
static_assert(sizeof(Header) == 76);
constexpr unsigned magic = 0x314B564D; // MVK1

bool invalid() { ++counts.invalid; return false; }

template<class T>
bool load(const fs::path& path, Type type, const Digest* key, unsigned cap, std::vector<T>& data,
          Digest* found = nullptr) {
    File f(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                       nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (f.handle == INVALID_HANDLE_VALUE) return false;
    Header header{};
    LARGE_INTEGER length{};
    DWORD n{};
    if (!GetFileSizeEx(f.handle, &length) ||
        !ReadFile(f.handle, &header, sizeof header, &n, nullptr) || n != sizeof header ||
        header.magic != magic || header.type != type || (key && header.key != *key) ||
        !header.size || header.size > cap || header.size % sizeof(T) ||
        length.QuadPart != sizeof header + header.size) return invalid();
    std::vector<T> block(header.size / sizeof(T));
    if (!ReadFile(f.handle, block.data(), header.size, &n, nullptr) || n != header.size ||
        hash(block.data(), n) != header.hash) return invalid();
    if (found) *found = header.key;
    data.swap(block);
    return true;
}

bool save(const fs::path& path, Type type, const Digest& key, const void* bytes, unsigned size) {
    if (read_only() || key == Digest{} || !size) return false;
    Header header{magic, size, type, key, hash(bytes, size)};
    if (header.hash == Digest{}) return false;
    static std::atomic_uint64_t next{};
    auto tmp = path;
    tmp += L"." + std::to_wstring(GetCurrentProcessId()) + L"." +
           std::to_wstring(GetTickCount64()) + L"." + std::to_wstring(++next) + L".tmp";
    File file(CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                          FILE_ATTRIBUTE_NORMAL, nullptr));
    if (file.handle == INVALID_HANDLE_VALUE) { ++counts.errors; return false; }
    DWORD n{};
    const bool ok = WriteFile(file.handle, &header, sizeof header, &n, nullptr) && n == sizeof header &&
                    WriteFile(file.handle, bytes, size, &n, nullptr) && n == size;
    file.close();
    if (ok && MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
    DeleteFileW(tmp.c_str());
    ++counts.errors;
    return false;
}

// Validate both fresh and cached code before vkCreateShaderModule. The SDK
// emits Vulkan 1.0 modules with a single graphics entry point named main.
bool validate(const Words& words, unsigned stage, char* log = nullptr, unsigned capacity = 0) {
    if (words.size() < 5 || words.size() > max_shader / 4 || words[0] != 0x07230203 ||
        words[1] != 0x00010000 || stage > fragment) return false;
    auto ctx = spvContextCreate(SPV_ENV_VULKAN_1_0);
    if (!ctx) return false;
    spv_diagnostic diag = nullptr;
    const auto rc = spvValidateBinary(ctx, words.data(), words.size(), &diag);
    spvContextDestroy(ctx);
    if (rc != SPV_SUCCESS && diag && log && capacity)
        std::snprintf(log, capacity, "SPIR-V validation: %s", diag->error);
    spvDiagnosticDestroy(diag);
    if (rc != SPV_SUCCESS) return false;
    for (size_t i = 5; i < words.size();) {
        const unsigned len = words[i] >> 16;
        if (!len || i + len > words.size()) return false;
        if ((words[i] & 65535u) == 15u) { // OpEntryPoint, Vertex=0, Fragment=4
            return len >= 5 && words[i + 1] == (stage == vertex ? 0u : 4u) &&
                   !std::memcmp(&words[i + 3], "main", 5);
        }
        i += len;
    }
    return false;
}

// A prewarmed module may be used in many render states. Validate it once
// and transfer its words to the SDK map on the first matching HLSL request.
struct Staged {
    std::mutex lock;
    std::map<std::pair<Digest, unsigned>, Words> code;
    size_t bytes{};
} staged;

bool load_code(const Digest& key, unsigned stage, Words& words, bool retain = false) {
    if (root().empty() || key == Digest{}) return false;
    {
        std::lock_guard guard(staged.lock);
        auto it = staged.code.find({key, stage});
        if (it != staged.code.end()) {
            if (retain) words = it->second;
            else {
                staged.bytes -= it->second.size() * 4;
                words = std::move(it->second);
                staged.code.erase(it);
            }
            return true;
        }
    }
    Words candidate;
    if (!load(root() / (hex(key) + ".spvbin"), Type::code, &key, max_shader, candidate))
        return false;
    if (!validate(candidate, stage)) return invalid();
    if (retain) {
        std::lock_guard guard(staged.lock);
        if (staged.bytes + candidate.size() * 4 <= (32u << 20) &&
            staged.code.emplace(std::make_pair(key, stage), candidate).second)
            staged.bytes += candidate.size() * 4;
    }
    words.swap(candidate);
    ++counts.loaded;
    return true;
}

// The SDK owns one Vulkan backend and creates/recycles variants on its draw
// thread. Shutdown joins the presenter and drains the device before close.
struct Device {
    VkDevice handle{};
    VkPhysicalDeviceProperties props{};
    PFN_vkCreatePipelineCache create{};
    PFN_vkDestroyPipelineCache destroy{};
    PFN_vkGetPipelineCacheData read{};
    PFN_vkCreateShaderModule make_module{};
    PFN_vkDestroyShaderModule free_module{};
    PFN_vkDestroyPipeline free_pipeline{};
    VkPipelineCache cache{};
    Digest key{};
    std::map<Digest, VkPipeline> pending;
} gpu;

bool compatible(const Bytes& record) {
    VkPipelineCacheHeaderVersionOne header{};
    if (record.size() < sizeof header) return false;
    std::memcpy(&header, record.data(), sizeof header);
    return header.headerSize == sizeof header &&
           header.headerVersion == VK_PIPELINE_CACHE_HEADER_VERSION_ONE &&
           header.vendorID == gpu.props.vendorID && header.deviceID == gpu.props.deviceID &&
           !std::memcmp(header.pipelineCacheUUID, gpu.props.pipelineCacheUUID, VK_UUID_SIZE);
}

void start_cache() {
    if (!gpu.create || !gpu.destroy || !gpu.read) return;
    const auto& p = gpu.props;
    unsigned id[7]{p.vendorID, p.deviceID, p.driverVersion};
    std::memcpy(id + 3, p.pipelineCacheUUID, VK_UUID_SIZE);
    gpu.key = hash(id, sizeof id);
    VkPipelineCacheCreateInfo desc{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    Bytes prior;
    if (!root().empty() && gpu.key != Digest{} &&
        load(root() / (hex(gpu.key) + ".vkpc"), Type::driver, &gpu.key, max_driver, prior)) {
        if (compatible(prior)) {
            desc.initialDataSize = prior.size();
            desc.pInitialData = prior.data();
            if (gpu.create(gpu.handle, &desc, nullptr, &gpu.cache) == VK_SUCCESS) {
                ++counts.driver_loaded;
                return;
            }
            desc.initialDataSize = 0;
            desc.pInitialData = nullptr;
        }
        invalid();
    }
    if (gpu.create(gpu.handle, &desc, nullptr, &gpu.cache) != VK_SUCCESS) {
        ++counts.errors;
        gpu.cache = VK_NULL_HANDLE;
    }
}

void save_driver_cache() {
    if (read_only() || !gpu.cache || root().empty()) return;
    size_t bytes{};
    // The serialized driver data has no word-alignment guarantee.
    if (gpu.read(gpu.handle, gpu.cache, &bytes, nullptr) != VK_SUCCESS ||
        !bytes || bytes > max_driver) return;
    Bytes data(bytes);
    if (gpu.read(gpu.handle, gpu.cache, &bytes, data.data()) != VK_SUCCESS ||
        bytes != data.size() || !compatible(data)) return;
    if (save(root() / (hex(gpu.key) + ".vkpc"), Type::driver, gpu.key,
             data.data(), static_cast<unsigned>(bytes))) ++counts.driver_stored;
}

struct Module {
    VkShaderModule handle{};
    ~Module() { if (handle) gpu.free_module(gpu.handle, handle, nullptr); }
    bool make(const unsigned char* shader, unsigned stage) {
        Digest key{};
        std::memcpy(key.data(), shader, sizeof key);
        Words code;
        if (!load_code(key, stage, code, true)) return false;
        VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        ci.codeSize = code.size() * 4;
        ci.pCode = code.data();
        return gpu.make_module(gpu.handle, &ci, nullptr, &handle) == VK_SUCCESS;
    }
};

bool active(const mcla_vk_recipe& r) {
    static constexpr unsigned char empty[32]{};
    return std::memcmp(r.shader[vertex], empty, 32) && std::memcmp(r.shader[fragment], empty, 32);
}
} // namespace

bool mcla_spirv_load(const std::string& key, Words& words) noexcept try {
    return !key.empty() && load_code(shader_id(key), key[0] - '0', words);
} catch (...) { ++counts.errors; return false; }

bool mcla_spirv_accept(const std::string& key, const Words& words,
                      char* log, unsigned capacity) noexcept try {
    if (key.empty() || !validate(words, key[0] - '0', log, capacity)) return invalid();
    if (!root().empty()) {
        const auto id = shader_id(key);
        if (save(root() / (hex(id) + ".spvbin"), Type::code, id, words.data(),
                 static_cast<unsigned>(words.size() * 4))) ++counts.stored;
    }
    return true;
} catch (...) { ++counts.errors; return true; } // A cache failure never drops a valid draw.

extern "C" void mcla_vk_open(VkDevice device, VkPhysicalDevice physical,
                             PFN_vkGetPhysicalDeviceProperties properties,
                             PFN_vkGetDeviceProcAddr proc) try {
    gpu.handle = device;
    properties(physical, &gpu.props);
#define VK_FN(name) reinterpret_cast<PFN_##name>(proc(device, #name))
    gpu.create = VK_FN(vkCreatePipelineCache);
    gpu.destroy = VK_FN(vkDestroyPipelineCache);
    gpu.read = VK_FN(vkGetPipelineCacheData);
    gpu.make_module = VK_FN(vkCreateShaderModule);
    gpu.free_module = VK_FN(vkDestroyShaderModule);
    gpu.free_pipeline = VK_FN(vkDestroyPipeline);
#undef VK_FN
    start_cache();
    std::fprintf(stderr, "[vk-cache] disk=%s driver=%s prewarm=%u\n",
                 root().empty() ? "off" : read_only() ? "read-only" : "on",
                 gpu.cache ? counts.driver_loaded ? "restored" : "new" : "off", limit());
} catch (...) { ++counts.errors; }

extern "C" void mcla_vk_close() {
    try { save_driver_cache(); } catch (...) { ++counts.errors; }
    for (auto [id, pipeline] : gpu.pending)
        gpu.free_pipeline(gpu.handle, pipeline, nullptr);
    if (gpu.cache) gpu.destroy(gpu.handle, gpu.cache, nullptr);
    gpu = {};
    {
        std::lock_guard guard(staged.lock);
        staged.code.clear();
        staged.bytes = 0;
    }
    const auto c = mcla_vk_stats();
    std::fprintf(stderr, "[vk-cache] modules loaded=%llu saved=%llu precompiled=%llu reused=%llu "
                 "driver loads=%llu saves=%llu invalid=%llu errors=%llu\n", c.loaded, c.stored,
                 c.precompiled, c.reused, c.driver_loaded, c.driver_stored, c.invalid, c.errors);
}

extern "C" VkPipelineCache mcla_vk_driver_cache() { return gpu.cache; }

extern "C" void mcla_vk_prewarm(mcla_vk_build_fn build) try {
    if (!build || !gpu.free_pipeline || !gpu.make_module || !gpu.free_module ||
        !limit() || root().empty()) return;
    std::error_code ec;
    unsigned scanned = 0;
    for (const auto& file : fs::directory_iterator(root() / "variants" / MCLA_VK_ENGINE_ID, ec)) {
        if (gpu.pending.size() >= limit() || ++scanned > 8192) break;
        if (file.path().extension() != ".vkp" || !file.is_regular_file(ec)) continue;
        mcla_vk_recipe recipe{};
        Words data;
        Digest stored{};
        if (!load(file.path(), Type::variant, nullptr, sizeof recipe, data, &stored) ||
            data.size() * 4 != sizeof recipe) continue;
        std::memcpy(&recipe, data.data(), sizeof recipe);
        const auto id = variant_id(recipe);
        if (stored != id || !active(recipe) || file.path().stem() != hex(id)) {
            invalid();
            continue;
        }
        if (gpu.pending.contains(id)) continue;
        Module vs, ps;
        if (!vs.make(recipe.shader[vertex], vertex) || !ps.make(recipe.shader[fragment], fragment))
            continue;
        auto result = build(&recipe, vs.handle, ps.handle);
        if (!result) { invalid(); continue; }
        try { gpu.pending.emplace(id, result); }
        catch (...) { gpu.free_pipeline(gpu.handle, result, nullptr); throw; }
        ++counts.precompiled;
    }
    std::fprintf(stderr, "[vk-cache] %zu pipelines ready, %u examined\n", gpu.pending.size(), scanned);
} catch (...) { ++counts.errors; }

extern "C" void mcla_vk_identify(mcla_vk_recipe* r, const char* vs, const char* ps) try {
    *r = {};
    if (!limit() || root().empty()) return;
    const auto v = shader_id(std::string("0") + vs);
    const auto f = shader_id(std::string("1") + ps);
    std::memcpy(r->shader[vertex], v.data(), v.size());
    std::memcpy(r->shader[fragment], f.data(), f.size());
} catch (...) { ++counts.errors; }

extern "C" VkPipeline mcla_vk_take(mcla_vk_recipe* r, uint32_t topology) try {
    r->topology = topology;
    if (!active(*r) || gpu.pending.empty()) return VK_NULL_HANDLE;
    auto slot = gpu.pending.extract(variant_id(*r));
    if (slot.empty()) return VK_NULL_HANDLE;
    ++counts.reused;
    return slot.mapped(); // Ownership moves to the SDK's live variant table.
} catch (...) { ++counts.errors; return VK_NULL_HANDLE; }

extern "C" void mcla_vk_record(const mcla_vk_recipe* r) try {
    if (!active(*r) || root().empty()) return;
    const auto key = variant_id(*r);
    if (save(root() / "variants" / MCLA_VK_ENGINE_ID / (hex(key) + ".vkp"),
             Type::variant, key, r, sizeof *r))
        ++counts.recorded;
} catch (...) { ++counts.errors; }

extern "C" mcla_vk_counts mcla_vk_stats() {
    return {counts.loaded, counts.stored, counts.invalid, counts.errors, counts.driver_loaded,
            counts.driver_stored, counts.recorded, counts.precompiled, counts.reused};
}
