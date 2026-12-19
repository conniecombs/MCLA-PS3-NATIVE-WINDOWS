#pragma once
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

namespace mcla {
// Pool bookkeeping stays on the host. Only the supplied guest range may be
// returned to the guest. A sparse set makes oversized requests cheap to reject.
class Pools {
    using u32 = std::uint32_t;
    using u64 = std::uint64_t;
    struct Range {
        u32 first, step, count, fresh;
        std::unordered_set<u32> recycled;
    };
    std::mutex lock;
    std::unordered_map<u32,Range> pools;
    u32 next = 1;
public:
    static constexpr u32 invalid = 0x80010002, no_entry = 0x80010005, busy = 0x8001000a;
    u32 create(u32 base, u64 bytes, u64 block, u64 align, u32 &id) {
        if (align == 0 || align == 2) align = 4;
        if (!base || (base & 7) || !block || bytes > (1ull << 32) - base ||
            block > bytes || !std::has_single_bit(align) || align > 0x80000000)
            return invalid;
        auto first = (base + align - 1) & ~(align - 1);
        auto step = (block + align - 1) & ~(align - 1);
        auto end = base + bytes;
        if (first + block > end || step > UINT32_MAX) return invalid;
        u32 count = u32(1 + (end-first-block) / step);
        std::scoped_lock guard(lock);
        while (!next || pools.contains(next)) ++next;
        id = next++;
        pools.emplace(id, Range{u32(first),u32(step),count,0,{}});
        return 0;
    }
    u32 take(u32 id) {
        std::scoped_lock guard(lock);
        auto p = pools.find(id);
        if (p == pools.end()) return 0;
        auto &r = p->second;
        if (!r.recycled.empty()) {
            auto it = r.recycled.begin();
            u32 result = *it;
            r.recycled.erase(it);
            return result;
        }
        if (r.fresh == r.count) return 0;
        return r.first + r.step * r.fresh++;
    }
    u32 give(u32 id, u32 ea) {
        std::scoped_lock guard(lock);
        auto p = pools.find(id);
        if (p == pools.end()) return no_entry;
        auto &r = p->second;
        if (ea < r.first || (ea - r.first) % r.step ||
            (ea-r.first)/r.step >= r.fresh || !r.recycled.insert(ea).second) return invalid;
        return 0;
    }
    u32 destroy(u32 id) {
        std::scoped_lock guard(lock);
        auto p = pools.find(id);
        if (p == pools.end()) return no_entry;
        if (p->second.fresh != p->second.recycled.size()) return busy;
        pools.erase(p);
        return 0;
    }
};

inline bool ls_pattern(std::uint32_t offset, std::uint32_t size, std::array<std::uint32_t,4> &words) {
    if (offset >= 0x40000 || size > 0x40000-offset) return false;
    words = {};
    if (size)
        for (auto n = offset >> 11; n <= (offset + size - 1) >> 11; ++n)
            words[n/32] |= 0x80000000u >> (n%32);
    return true;
}
} // namespace mcla
