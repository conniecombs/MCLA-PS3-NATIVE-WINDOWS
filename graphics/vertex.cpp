// Fast paths for the ordinary indexed geometry used in the scene and shadow passes.
// The draw engine validates each guest range before calling this module.
#include "vertex.h"
#include "rsx_vertex_formats.h"
#include <immintrin.h>
#include <bit>
#include <cstdlib>
#include <cstring>

namespace {
bool enabled() {
    static const bool use = [] {
        char* value = nullptr;
        size_t size = 0;
        _dupenv_s(&value, &size, "MCLA_RSX_VERTEX");
        const bool enabled = !value || *value != '0';
        std::free(value);
        return enabled;
    }();
    return use;
}

// SSE4.1 is the same baseline used by the x64 SDK. Exact-width loads matter
// for a position at the very end of a guest page and for tightly packed UVs.
template<unsigned size>
inline __m128i load(const u8* p) {
    if constexpr (size == 16) return _mm_loadu_si128(reinterpret_cast<const __m128i*>(p));
    if constexpr (size == 8) return _mm_loadl_epi64(reinterpret_cast<const __m128i*>(p));
    if constexpr (size == 4) return _mm_loadu_si32(p);
    if constexpr (size == 2) return _mm_loadu_si16(p);
    __m128i value = _mm_setzero_si128();
    std::memcpy(&value, p, size);
    return value;
}

inline __m128 half(__m128i bits) {
    // Preserve signed zero, half infinities and NaN payloads. The RSX
    // translator flushes subnormals to zero, unlike an F16C conversion.
    auto abs = _mm_and_si128(bits, _mm_set1_epi32(0x7fff));
    auto sign = _mm_slli_epi32(_mm_and_si128(bits, _mm_set1_epi32(0x8000)), 16);
    auto normal = _mm_cmpgt_epi32(abs, _mm_set1_epi32(0x03ff));
    auto special = _mm_cmpgt_epi32(abs, _mm_set1_epi32(0x7bff));
    auto bias = _mm_set1_epi32(112 << 23);
    auto value = _mm_add_epi32(_mm_slli_epi32(abs, 13), bias);
    value = _mm_add_epi32(value, _mm_and_si128(special, bias));
    return _mm_castsi128_ps(_mm_or_si128(sign, _mm_and_si128(normal, value)));
}

template<unsigned type, unsigned width>
inline __m128 unpack(const u8* p) {
    __m128 result;
    if constexpr (type == RSX_VERTEX_TYPE_F) {
        constexpr unsigned n = 4 * width;
        result = _mm_castsi128_ps(_mm_shuffle_epi8(load<n>(p),
                  _mm_setr_epi8(3,2,1,0,7,6,5,4,11,10,9,8,15,14,13,12)));
    } else if constexpr (type == RSX_VERTEX_TYPE_UB || type == RSX_VERTEX_TYPE_UB256) {
        result = _mm_cvtepi32_ps(_mm_cvtepu8_epi32(load<width>(p)));
        if constexpr (type == RSX_VERTEX_TYPE_UB) result = _mm_div_ps(result, _mm_set1_ps(255));
    } else if constexpr (type == RSX_VERTEX_TYPE_CMP) {
        auto word = _mm_shuffle_epi8(load<4>(p), _mm_setr_epi8(3,2,1,0,3,2,1,0,3,2,1,0,3,2,1,0));
        auto x = _mm_srai_epi32(_mm_slli_epi32(word, 21), 21);
        auto y = _mm_srai_epi32(_mm_slli_epi32(word, 10), 21);
        auto z = _mm_srai_epi32(word, 22);
        auto xyz = _mm_blend_epi16(_mm_blend_epi16(x, y, 0x0c), z, 0x30);
        return _mm_div_ps(_mm_cvtepi32_ps(_mm_insert_epi32(xyz, 1, 3)), _mm_setr_ps(1023,1023,511,1));
    } else {
        auto words = _mm_shuffle_epi8(load<2 * width>(p),
                     _mm_setr_epi8(1,0,3,2,5,4,7,6,-1,-1,-1,-1,-1,-1,-1,-1));
        if constexpr (type == RSX_VERTEX_TYPE_SF) result = half(_mm_cvtepu16_epi32(words));
        else {
            result = _mm_cvtepi32_ps(_mm_cvtepi16_epi32(words));
            if constexpr (type == RSX_VERTEX_TYPE_S1) result = _mm_div_ps(result, _mm_set1_ps(32767));
        }
    }
    if constexpr (width < 4) result = _mm_blend_ps(result, _mm_set1_ps(1), 8);
    return result;
}

struct Column {
    const rsx_vertex_fetch_attr& input;
    const rsx_vertex_ref* refs;
    u32 n;
    u8* dst;
    u32 stride;
    bool modulo;

    template<unsigned type, unsigned width>
    bool write() const {
        const auto span = input.stable_last - input.stable_first;
        const u32 frequency = input.desc.frequency;
        if (!rsx_vertex_freq_plain(frequency, modulo)) {
            // Instanced effects use a small repeating template, with the
            // other attributes advancing once per group. These two forms
            // ignore the base vertex. Keep the range check on each read.
            const bool power = std::has_single_bit(frequency);
            const int shift = std::countr_zero(frequency);
            for (u32 i = 0; i != n; ++i) {
                const auto id = refs[i].vertex_id;
                const u32 index = power ? (modulo ? id & (frequency-1) : id >> shift)
                                        : (modulo ? id % frequency : id / frequency);
                const u32 rel = index - input.stable_first;
                if (rel > span) return false;
                auto* src = input.stable_base + size_t(rel) * input.stride;
                _mm_storeu_ps(reinterpret_cast<float*>(dst + size_t(i) * stride), unpack<type, width>(src));
            }
            return true;
        }
        for (u32 i = 0; i != n; ++i) {
            const u32 index = rsx_vertex_element_index(refs[i].vertex_id, refs[i].base_index, 0, 0);
            const u32 rel = index - input.stable_first;
            if (rel > span) return false;
            auto* src = input.stable_base + size_t(rel) * input.stride;
            _mm_storeu_ps(reinterpret_cast<float*>(dst + size_t(i) * stride), unpack<type, width>(src));
        }
        return true;
    }

    template<unsigned type>
    bool select() const {
        switch (input.desc.size) {
        case 1: return write<type, 1>();
        case 2: return write<type, 2>();
        case 3: return write<type, 3>();
        case 4: return write<type, 4>();
        default: return false;
        }
    }

    bool run() const {
        if (!input.desc.type || !input.desc.size) {
            const auto value = _mm_loadu_ps(input.default_value);
            for (u32 i = 0; i != n; ++i)
                _mm_storeu_ps(reinterpret_cast<float*>(dst + size_t(i) * stride), value);
            return true;
        }
        if (!input.stable_base || input.stable_first > input.stable_last ||
            input.elem_size < rsx_vertex_attrib_size(input.desc.type, input.desc.size)) return false;
        switch (input.desc.type) {
        case RSX_VERTEX_TYPE_F: return select<RSX_VERTEX_TYPE_F>();
        case RSX_VERTEX_TYPE_SF: return select<RSX_VERTEX_TYPE_SF>();
        case RSX_VERTEX_TYPE_S1: return select<RSX_VERTEX_TYPE_S1>();
        case RSX_VERTEX_TYPE_S32K: return select<RSX_VERTEX_TYPE_S32K>();
        case RSX_VERTEX_TYPE_UB: return select<RSX_VERTEX_TYPE_UB>();
        case RSX_VERTEX_TYPE_UB256: return select<RSX_VERTEX_TYPE_UB256>();
        case RSX_VERTEX_TYPE_CMP: return write<RSX_VERTEX_TYPE_CMP, 4>();
        default: return false;
        }
    }
};

// Common scene layouts share one element index across every attribute.
// Fetch them together while the guest cache lines and output vertex are hot.
template<u32 id, u32 type, u32 width>
struct Field {
    static bool matches(const rsx_vertex_fetch_plan& p, u32 slot) {
        const auto& a = p.attr[id];
        const auto& position = p.attr[0];
        return p.layout.attrs[slot] == id && a.desc.type == type && a.desc.size == width &&
               a.stable_base && a.stable_first == position.stable_first &&
               a.stable_last == position.stable_last && a.elem_size >= rsx_vertex_attrib_size(type, width) &&
               rsx_vertex_freq_plain(a.desc.frequency, (p.divider_mask >> id) & 1u);
    }
    // The GPU consumes these in slot order as RGB32F, R32_UINT, zero to
    // two RGBA8_UNORM colors, then RG16F/RGBA16F texture coordinates.
    static constexpr u32 bytes = type == RSX_VERTEX_TYPE_F ? 12 :
                                 type == RSX_VERTEX_TYPE_CMP ? 4 :
                                 type == RSX_VERTEX_TYPE_UB ? 4 : 2 * width;

    static bool emit(const rsx_vertex_fetch_plan& p, u32 i, u8*& dst) {
        const auto& a = p.attr[id];
        const auto* src = a.stable_base + size_t(i) * a.stride;
        if constexpr (type == RSX_VERTEX_TYPE_CMP) {
            u32 word;
            std::memcpy(&word,src,4);
            word=_byteswap_ulong(word);
            std::memcpy(dst,&word,4);
        } else if constexpr (type == RSX_VERTEX_TYPE_UB) {
            std::memcpy(dst, src, bytes);
        } else if constexpr (type == RSX_VERTEX_TYPE_SF) {
            auto bits = _mm_shuffle_epi8(load<bytes>(src),
                         _mm_setr_epi8(1,0,3,2,5,4,7,6,-1,-1,-1,-1,-1,-1,-1,-1));
            auto mag = _mm_and_si128(bits, _mm_set1_epi16(0x7fff));
            // Preserve NaN payloads via the full-width path. Flush half
            // subnormals to signed zero before Vulkan expands the input.
            if (_mm_movemask_epi8(_mm_cmpgt_epi16(mag, _mm_set1_epi16(0x7c00)))) return false;
            auto tiny = _mm_cmplt_epi16(mag, _mm_set1_epi16(0x0400));
            bits = _mm_andnot_si128(_mm_and_si128(tiny, mag), bits);
            std::memcpy(dst, &bits, bytes);
        } else {
            const auto value = unpack<type, width>(src);
            std::memcpy(dst, &value, bytes);
        }
        dst += bytes;
        return true;
    }

    static void store(const rsx_vertex_fetch_plan& p, u32 i, u8* dst) {
        const auto& a = p.attr[id];
        _mm_storeu_ps(reinterpret_cast<float*>(dst),
                      unpack<type, width>(a.stable_base + size_t(i) * a.stride));
    }
};

template<bool compact, class... Fields>
u32 packed(const rsx_vertex_fetch_plan& p, const rsx_vertex_ref* refs, u32 count, u8* dst) {
    constexpr u32 stride = compact ? (Fields::bytes + ...) : sizeof...(Fields) * 16;
    const auto first = p.attr[0].stable_first, last = p.attr[0].stable_last;
    u32 slot = 0;
    if (p.layout.count != sizeof...(Fields) || p.layout.stride != sizeof...(Fields) * 16 || first > last ||
        !(Fields::matches(p, slot++) && ...)) return 0;
    for (u32 i = 0; i < count; ++i) {
        const u32 rel = rsx_vertex_element_index(refs[i].vertex_id, refs[i].base_index, 0, 0) - first;
        if (rel > last - first) return 0;
        if constexpr (compact) {
            if (!(Fields::emit(p, rel, dst) && ...)) return 0;
        } else {
            slot = 0;
            (Fields::store(p, rel, dst + 16 * slot++), ...);
            dst += stride;
        }
    }
    return stride;
}

template<bool compact>
u32 scene(const rsx_vertex_fetch_plan& p, const rsx_vertex_ref* refs, u32 n, u8* dst) {
    using Position = Field<0, RSX_VERTEX_TYPE_F, 3>;
    using Normal = Field<2, RSX_VERTEX_TYPE_CMP, 1>;
    using Color = Field<3, RSX_VERTEX_TYPE_UB, 4>;
    using Color2 = Field<4, RSX_VERTEX_TYPE_UB, 4>;
    using UV = Field<8, RSX_VERTEX_TYPE_SF, 2>;
    using UV4 = Field<8, RSX_VERTEX_TYPE_SF, 4>;
    using Extra = Field<14, RSX_VERTEX_TYPE_SF, 4>;
    switch (p.layout.mask) {
        case 0x0105: return packed<compact, Position, Normal, UV>(p, refs, n, dst);
        case 0x010d: return packed<compact, Position, Normal, Color, UV>(p, refs, n, dst);
        case 0x0115: return packed<compact, Position, Normal, Color2, UV>(p, refs, n, dst);
        case 0x4115: return packed<compact, Position, Normal, Color2, UV, Extra>(p, refs, n, dst);
        case 0x411d: return packed<compact, Position, Normal, Color, Color2, UV4, Extra>(p, refs, n, dst);
        default: return 0;
    }
}

bool convert(const rsx_vertex_fetch_plan& plan, const rsx_vertex_ref* refs, u32 count, u8* dst) {
    if (scene<false>(plan, refs, count, dst)) return true;
    const auto& layout = plan.layout;
    if (layout.stride < layout.count * 16u) return false;
    for (u32 slot = 0; slot < layout.count; ++slot) {
        const u32 id = layout.attrs[slot];
        const auto& a = plan.attr[id];
        const bool modulo = (plan.divider_mask >> id) & 1u;
        if (!Column{a, refs, count, dst + slot * 16u, layout.stride, modulo}.run()) return false;
    }
    return true;
}
}

extern "C" u32 mcla_vertex_compact(const rsx_vertex_fetch_plan* plan, const rsx_vertex_ref* refs,
                                    u32 count, u8* dst) {
    if (!plan || !refs || !count || !dst || !enabled()) return 0;
    return scene<true>(*plan, refs, count, dst);
}

extern "C" int mcla_vertex_fetch(const rsx_vertex_fetch_plan* plan, const rsx_vertex_ref* refs,
                                  u32 count, u8* out) {
    if (plan && refs && out && count && enabled() && convert(*plan, refs, count, out)) return 1;
    return rsx_vertex_fetch_many(plan, refs, count, out);
}

extern "C" int mcla_vertex_remap(rsx_vertex_remap* map, rsx_vertex_ref* refs, u32 count,
                                  u32* unique, int shorts) {
    if (!shorts || !count || !map || !refs || !unique || !enabled())
        return rsx_vertex_remap_build(map, refs, count, unique);
    if (map->occurrence_capacity < count) {
        auto* data = static_cast<u32*>(std::realloc(map->occurrence_to_unique, size_t(count) * sizeof(u32)));
        if (!data) return 0;
        map->occurrence_to_unique = data;
        map->occurrence_capacity = count;
    }
    // One FIFO consumer owns this table. Each 16-bit index names one slot.
    // The upper half is a draw stamp and the lower half is its compact index.
    static u32 entries[65536], stamp;
    stamp += 0x10000;
    if (stamp == 0) {
        std::memset(entries, 0, sizeof entries);
        stamp = 0x10000;
    }
    u32 size = 0;
    auto compact = [&](u32 i) {
        u32& value = entries[static_cast<u16>(refs[i].vertex_id)];
        // Previous generations are strictly smaller, including on rollover
        // when the table is cleared. The high bits of a live entry match stamp.
        const bool fresh = value < stamp;
        value = fresh ? stamp | size : value;
        // size <= i, so writing a candidate never touches an unread ref.
        // A duplicate leaves the candidate outside the compacted prefix.
        refs[size] = refs[i];
        size += fresh;
        map->occurrence_to_unique[i] = value & 0xffffu;
        return fresh;
    };

    // Mixed reuse benefits from branchless compaction. Regular strips,
    // pairs and runs of new indices have predictable branches and benefit
    // from skipping duplicate stores. Sample only long draws. A change
    // in the pattern after this sample affects performance alone.
    const u32 sample = count > 64 ? 32 : 0;
    u32 history = 0;
    for (u32 i = 0; i < sample; ++i) history = (history << 1) | compact(i);
    auto repeats = [&](unsigned period) {
        return ((history ^ (history >> period)) & 0x00ffffffu) == 0;
    };
    if (sample && (repeats(2) || repeats(3))) {
        for (u32 i = sample; i < count; ++i) {
            u32& value = entries[static_cast<u16>(refs[i].vertex_id)];
            if (value < stamp) {
                value = stamp | size;
                refs[size++] = refs[i];
            }
            map->occurrence_to_unique[i] = value & 0xffffu;
        }
    } else {
        for (u32 i = sample; i < count; ++i) compact(i);
    }
    *unique = size;
    return 1;
}
