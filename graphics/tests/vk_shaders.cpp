// Synthetic NV4097 register stream, no executable image, disc or game data.
#include "vk_shaders.h"
#include "rsx_shader_spirv.h"
#include "rsx_test_programs.h"
#include "rsx_vertex_formats.h"
#include "rsx_vulkan_backend.h"
#if MCLA_WITH_DISPLAY
#include "display.h"
#include "command.h"
#include "staged_flip.h"
#include "vertex.h"
#include "vk_input.h"
#include "normal_input.h"
#endif

#include <windows.h>
#include <array>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <future>
#include <set>
#include <stdexcept>
#include <string_view>
#include <vector>

static std::array<unsigned char, 20> center{};
static std::array<unsigned char, 4> before_center{};
static std::array<unsigned char, 3> border{};
static u32 capture_width, capture_height;
extern "C" {
u8* vm_base{};
u32 ppu_vm_size{};
void mcla_capture(const unsigned char* rgba, u32 width, u32 height, u32 frame) {
    if (!rgba || width < 10 || !height) std::abort();
    capture_width = width;
    capture_height = height;
    std::memcpy(center.data(), rgba + 4 * (size_t(width) * (height / 2) + width / 2), center.size());
    std::memcpy(before_center.data(), rgba + 4 * (size_t(width) * (height / 2) + width / 2 - 1), 4);
    if (width == 2560) {
        auto row = rgba + 4 * size_t(width) * (height / 2);
        border = {row[1], row[4 * 319 + 1], row[4 * 320 + 1]};
    }
}
void cellGcm_replay_display_buffers_to_engine() {}
u32 cellGcmResolveLocated(int, u32) { return 0xffffffffu; }
u32 cellGcmResolveIO(u32) { return 0; }
static rsx_backend* fallback;
void rsx_set_backend(rsx_backend* next) { fallback = next; }
rsx_backend* rsx_get_backend() { return fallback; }
}

namespace {
void check(bool ok, const char* label) {
    if (!ok) throw std::runtime_error(label);
}
constexpr u32 edge = 64, color = 0x20000, programs = 0x10000, vertices = 0x8000;
std::array<u8, 16 * 1024 * 1024> memory{};
const u8* read(void*, u32 location, u32 address, u32 size) {
    if (location != RSX_LOCATION_LOCAL || size > memory.size() || address > memory.size() - size)
        return nullptr;
    return memory.data() + address;
}
void draw(bool native = false, bool position = false, unsigned scene_samples = 0, unsigned attribute = 0) {
    // Full-screen triangle with a constant non-symmetric color. Vertex
    // attributes in guest memory are big-endian, FIFO arguments are native.
    float data[][8] = {
        {-1,-1,0.5f,1, 1,0.25f,0.5f,1},
        { 3,-1,0.5f,1, 1,0.25f,0.5f,1},
        {-1, 3,0.5f,1, 1,0.25f,0.5f,1}
    };
    const u32 width = scene_samples ? 960 : native ? 1280 : edge;
    const u32 height = scene_samples ? 704 : native ? 720 : edge;
    const u32 samples = scene_samples == 2 ? 2 : 1;
    if (native && !position) {
        // A vertical edge two host pixels past the center, less than one
        // guest pixel. A 720p image enlarged 3x cannot put the edge here.
        data[0][0] = -3;
        data[1][0] = data[2][0] = (scene_samples ? 6.f : 4.f) / 3840;
    }
    auto dest = memory.data() + vertices;
    for (auto& row : data) for (float f : row) {
        auto big = _byteswap_ulong(std::bit_cast<u32>(f));
        std::memcpy(dest, &big, 4);
        dest += 4;
    }
    auto set = rsx_draw_engine_method;
    rsx_draw_engine_set_display_buffer(0, RSX_LOCATION_LOCAL, color, width * 4 * samples, width * samples, height);
    set(NV4097_SET_CONTEXT_DMA_COLOR_A, CELL_GCM_CONTEXT_DMA_MEMORY_FRAME_BUFFER);
    set(NV4097_SET_SURFACE_COLOR_AOFFSET, color);
    set(NV4097_SET_SURFACE_PITCH_A, width * 4 * samples);
    set(NV4097_SET_SURFACE_COLOR_TARGET, CELL_GCM_SURFACE_TARGET_0);
    set(NV4097_SET_SURFACE_FORMAT, samples == 2 ? 0x3148 : native ? 0x48 : 8);
    if (native) {
        set(NV4097_SET_CONTEXT_DMA_ZETA, CELL_GCM_CONTEXT_DMA_MEMORY_FRAME_BUFFER);
        set(NV4097_SET_SURFACE_ZETA_OFFSET, 0x800000);
        set(NV4097_SET_SURFACE_PITCH_Z, width * 4 * samples);
        set(NV4097_SET_DEPTH_TEST_ENABLE, 1);
        set(NV4097_SET_DEPTH_FUNC, 0x0207);
        set(NV4097_SET_DEPTH_MASK, 1);
    }
    for (const auto reg : {NV4097_SET_SURFACE_CLIP_HORIZONTAL, NV4097_SET_VIEWPORT_HORIZONTAL,
                           NV4097_SET_SCISSOR_HORIZONTAL}) set(reg, width << 16);
    for (const auto reg : {NV4097_SET_SURFACE_CLIP_VERTICAL, NV4097_SET_VIEWPORT_VERTICAL,
                           NV4097_SET_SCISSOR_VERTICAL}) set(reg, height << 16);
    set(NV4097_SET_COLOR_MASK, 0x01010101);
    set(NV4097_SET_COLOR_CLEAR_VALUE, 0xff101010);
    set(NV4097_CLEAR_SURFACE, 0xf0);
    for (auto slot : {0, 3}) {
        set(NV4097_SET_VERTEX_DATA_ARRAY_OFFSET + 4 * slot, vertices + (slot ? 16 : 0));
        set(NV4097_SET_VERTEX_DATA_ARRAY_FORMAT + 4 * slot,
            (sizeof data[0] << 8) | (4 << 4) | RSX_VERTEX_TYPE_F);
    }
    set(NV4097_SET_VERTEX_ATTRIB_INPUT_MASK, 9);
    set(NV4097_SET_VERTEX_ATTRIB_OUTPUT_MASK, 1);
    u32 vp[8]{};
    rsx_test_vp_mov_out(reinterpret_cast<u8*>(vp), 0, RSX_TEST_VP_SWZ_IDENT, 0, 0);
    rsx_test_vp_mov_out(reinterpret_cast<u8*>(vp + 4), 3, RSX_TEST_VP_SWZ_IDENT, 1, 1);
    u32 compact[16]{};
    if (attribute) {
        // Render the packed normal, the byte color and the half UV using
        // the same guest program structure. The capture sees the GPU output.
        for (unsigned i=0;i<3;++i) {
            auto* row=memory.data()+vertices+i*32;
            const u32 normal=_byteswap_ulong(1023u | (256u<<11) | (256u<<22));
            std::memcpy(row+12,&normal,4);
            const u8 fields[]={255,64,128,255,0x3c,0,0x34,0};
            std::memcpy(row+16,fields,sizeof fields);
        }
        auto field=[&](unsigned id,unsigned offset,unsigned size,unsigned type) {
            set(NV4097_SET_VERTEX_DATA_ARRAY_OFFSET+4*id,vertices+offset);
            set(NV4097_SET_VERTEX_DATA_ARRAY_FORMAT+4*id,(32u<<8)|(size<<4)|type);
        };
        field(0,0,3,RSX_VERTEX_TYPE_F);
        field(2,12,1,RSX_VERTEX_TYPE_CMP);
        field(3,16,4,RSX_VERTEX_TYPE_UB);
        field(8,20,2,RSX_VERTEX_TYPE_SF);
        set(NV4097_SET_VERTEX_ATTRIB_INPUT_MASK,0x10d);
        unsigned i=0;
        for (unsigned id : {0u,2u,3u,8u}) {
            rsx_test_vp_mov_out(reinterpret_cast<u8*>(compact+4*i),id,RSX_TEST_VP_SWZ_IDENT,
                                !id ? 0 : id==attribute ? 1 : i+2,i==3);
            ++i;
        }
    }
    set(NV4097_SET_TRANSFORM_PROGRAM_LOAD, 0);
    for (u32 i=0;i<(attribute ? 16u : 8u);++i)
        set(NV4097_SET_TRANSFORM_PROGRAM + 4*i,attribute ? compact[i] : vp[i]);
    set(NV4097_SET_TRANSFORM_PROGRAM_START, 0);
    const auto fp = programs + (position ? 256u : 0u);
    if (position) {
        // FRC r0, WPOS. The red channel measures the horizontal subpixel position.
        rsx_test_fp_instr(memory.data() + fp, RSX_TEST_FP_OPC(0x10) | RSX_TEST_FP_MASK_XYZW |
                          RSX_TEST_FP_INSRC(0) | RSX_TEST_FP_END,
                          RSX_TEST_FP_SRC_INPUT | RSX_TEST_FP_SWZ_IDENT);
    } else rsx_test_fp_mov_r0_col0(memory.data() + fp, RSX_TEST_FP_SWZ(2, 0, 1, 3));
    set(NV4097_SET_SHADER_PROGRAM, fp | 1);
    set(NV4097_SET_SHADER_CONTROL, CELL_GCM_SHADER_CONTROL_32_BITS_EXPORTS);
    set(NV4097_SET_BEGIN_END, RSX_PRIMITIVE_TRIANGLES);
    set(NV4097_DRAW_ARRAYS, 2u << 24);
    set(NV4097_SET_BEGIN_END, 0);
    rsx_draw_engine_note_flip(0);
    rsx_vulkan_backend_present();
    auto pixel = rsx_vulkan_backend_readback_center();
    auto draws = rsx_vulkan_backend_guest_draws();
    std::printf("Vulkan ARGB=%08X translated draws=%u\n", pixel, draws);
    check(draws == 1, "guest programs were bypassed");
    if (position) {
        std::printf("WPOS red=%u,%u,%u\n", center[0], center[4], center[8]);
        check(std::abs(int(center[0]) - 43) < 2 && std::abs(int(center[4]) - 128) < 2 &&
              std::abs(int(center[8]) - 213) < 2, "fragment window coordinates");
        return;
    }
    // UNORM conversion can round half values either way.
    check((pixel & 0xff00ff00u) == 0xff00ff00u &&
          std::abs(int((pixel >> 16) & 255) - (attribute==8 ? 0 : 128)) <= 1 &&
          std::abs(int(pixel & 255) - 64) <= 1, "wrong pixel from translated shaders");
}
#if MCLA_WITH_DISPLAY
void verify_draw_batch() {
    // More draws than a descriptor ring can hold. The middle submission
    // must not invalidate earlier draws or leave a render pass open.
    constexpr unsigned n = 1031;
    rsx_draw_engine_method(NV4097_SET_TEXTURE_CONTROL0, 0);
    draw();
    const auto begin = std::chrono::steady_clock::now();
    for (unsigned i = 0; i < n; ++i) {
        rsx_draw_engine_method(NV4097_SET_BEGIN_END, RSX_PRIMITIVE_TRIANGLES);
        rsx_draw_engine_method(NV4097_DRAW_ARRAYS, 2u << 24);
        rsx_draw_engine_method(NV4097_SET_BEGIN_END, 0);
    }
    rsx_draw_engine_note_flip(0);
    rsx_vulkan_backend_present();
    const auto pixel = rsx_vulkan_backend_readback_center();
    const auto elapsed = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - begin).count();
    std::printf("batch %u draws in %.2fms, color=%08X\n", n, elapsed, pixel);
    check(rsx_vulkan_backend_guest_draws() == n && (pixel & 0xff00ff00u) == 0xff00ff00u,
          "submitted draw batch");
}

void verify_texture_stream() {
    // Use -DMCLA_TEXTURE_CACHE=256 to force eviction while both command
    // buffers still reference the first group of sampled images.
    auto set = rsx_draw_engine_method;
    draw();
    rsx_test_fp_instr(memory.data() + programs + 512,
        RSX_TEST_FP_OPC(RSX_TEST_FP_OP_TEX) | RSX_TEST_FP_MASK_XYZW | RSX_TEST_FP_INSRC_COL0 |
        RSX_TEST_FP_END, RSX_TEST_FP_SRC_INPUT | RSX_TEST_FP_SWZ_IDENT);
    set(NV4097_SET_SHADER_PROGRAM, (programs + 512) | 1);
    set(NV4097_SET_TEXTURE_FORMAT, 0x0001a521);
    set(NV4097_SET_TEXTURE_FILTER, 0x01010000);
    set(NV4097_SET_TEXTURE_ADDRESS, 0x030303);
    set(NV4097_SET_TEXTURE_CONTROL0, 0x80000000u);
    set(NV4097_SET_TEXTURE_CONTROL1, 0xaae4);
    set(NV4097_SET_TEXTURE_CONTROL3, (1 << 20) | 8);
    set(NV4097_SET_TEXTURE_IMAGE_RECT, 2 << 16 | 2);
    for (u32 group = 0; group < 2; ++group) {
        for (u32 i = 0; i < 224; ++i) {
            const u32 address = 0x300000 + (224 * group + i) * 128;
            const u8 texel[] = {255, u8(i), u8(group + 35), 88};
            for (int j = 0; j < 4; ++j) std::memcpy(memory.data() + address + j * 4, texel, 4);
            set(NV4097_SET_TEXTURE_OFFSET, address);
            set(NV4097_SET_BEGIN_END, RSX_PRIMITIVE_TRIANGLES);
            set(NV4097_DRAW_ARRAYS, 2u << 24);
            set(NV4097_SET_BEGIN_END, 0);
        }
        rsx_draw_engine_note_flip(0);
        rsx_vulkan_backend_present();
        const auto pixel = rsx_vulkan_backend_readback_center();
        std::printf("texture stream %u = %08X\n", group, pixel);
        check(rsx_vulkan_backend_guest_draws() == 224 &&
              pixel == (0xffdf2358u + group * 256), "texture lifetime or descriptor reuse");
    }
    set(NV4097_SET_TEXTURE_CONTROL0, 0);
}

void verify_packets() {
    static rsx_dispatch before{}, expected{}, actual{};
    rsx_dispatch_init(&before,nullptr);
    std::array<u8, 1+4*1024> data{};
    for (unsigned i=0;i<data.size();++i) data[i]=u8(i*0x75+(i>>2));
    for (auto& n : before.seen) n=0xffffffff;
    auto test=[&](unsigned first, unsigned count, unsigned cursor, bool accept) {
        before.regs[0x1e9c/4]=before.regs[0x1efc/4]=cursor;
        if (first==0x1efc) {
            const u32 load=__builtin_bswap32(cursor);
            std::memcpy(data.data()+1,&load,4);
        }
        std::memcpy(&expected,&before,sizeof before);
        std::memcpy(&actual,&before,sizeof before);
        int result=mcla_linear_upload(&actual,first,data.data()+1,count);
        check(bool(result)==accept,"unexpected bulk dispatch eligibility");
        if (accept) {
            for (unsigned i=0;i<count;++i) {
                u32 w;
                std::memcpy(&w,data.data()+1+4*i,4);
                rsx_dispatch_method(&expected,first+4*i,__builtin_bswap32(w));
            }
        }
        check(!std::memcmp(&expected,&actual,sizeof actual),"different NV4097 state after packet");
    };
    for (auto first : {0x200u,0xc00u,0xb80u,0x1f00u}) {
        for (unsigned i=0;i<32;++i) {
            test(first+i*4,32-i,67,true);
            test(first+i*4,1,13,true);
        }
    }
    for (unsigned n=1;n<=33;++n) test(0x1efc,n,503,true);
    for (auto first : {0x1600u,0x1d00u,0x1d78u,0x1d98u,0x1e80u,0x1f80u}) test(first,4,0,true);
    for (auto first : {0x17fcu,0x1d68u,0x1d90u,0x1e3cu,0x1ffcu}) test(first,2,0,false);
    for (unsigned base : {0x1840u,0x1a00u}) {
        unsigned stride = base==0x1840 ? 1 : 8;
        for (unsigned i=0;i<16*stride;++i) {
            unsigned first=base+i*4;
            for (unsigned n : {1u, 16*stride-i}) {
                u32 expected_valid=0xffff,valid=0xffff;
                std::memcpy(&expected,&before,sizeof before);
                std::memcpy(&actual,&before,sizeof before);
                check(mcla_texture_words(&actual,first,data.data()+1,n,&valid),
                      "eligible descriptor packet rejected");
                for (unsigned j=0;j<n;++j) {
                    u32 arg=mcla_read_command(data.data()+1+4*j);
                    const u32 method=first+j*4;
                    if (expected.regs[method/4]!=arg) expected_valid&=~(1u<<((i+j)/stride));
                    rsx_dispatch_method(&expected,method,arg);
                }
                check(expected_valid==valid && !std::memcmp(&expected,&actual,sizeof actual),
                      "descriptor shadow or invalidation mismatch");
                valid=0xffff;
                check(mcla_texture_words(&actual,first,data.data()+1,n,&valid) && valid==0xffff,
                      "identical descriptor invalidated cache");
            }
        }
    }
    test(0x200,0x880/4,0,true);
    test(0xc00,0x900/4,0,true);
    test(0x1f00,4,511,true);
    test(0x1f00,5,511,false);
    test(0x1efc,2,512,false);
    test(0xb84,3,543,true);
    test(0xb84,4,543,false);
    test(0xb80,33,0,false);
    test(0xa7c,2,0,false);
    test(0x14fc,2,0,false);
    for (auto first : {0x1808u,0x1824u,0x1d94u,0x1a00u,0x1d70u}) test(first,1,0,false);
}

void verify_staged_flips() {
    check(mcla_scene_inset(3440, 1440) == 245 && mcla_scene_inset(3840, 1080) == 480 &&
          !mcla_scene_inset(1920, 1080) && !mcla_scene_inset(1280, 1024) &&
          !mcla_scene_inset(0, 0), "wide scene margins");
    constexpr u32 context = 0xddc2b0, callback = 0xb7a590, base = 0xd5c100;
    for (u32 slot = 0; slot < 64; ++slot) {
        const u32 begin = base + 0x2000 * slot, end = begin + 0x1fe0;
        check(mcla_flip_slot(context, callback, begin, end, begin) &&
              mcla_flip_slot(context, callback, begin, end, end - 76), "valid flip staging slot");
        check(!mcla_flip_slot(context, callback, begin, end, end - 72) &&
              !mcla_flip_slot(context, callback, begin, end, begin + 2) &&
              !mcla_flip_slot(context, callback, begin, end, begin - 4) &&
              !mcla_flip_slot(context, callback, begin, end + 4, begin), "staging slot bounds");
    }
    for (u32 begin : {base - 8192, base + 4, base + 64 * 8192})
        check(!mcla_flip_slot(context, callback, begin, begin + 0x1fe0, begin), "unrelated ring");
    check(!mcla_flip_slot(context, 0, base, base + 0x1fe0, base) &&
          !mcla_flip_slot(0, callback, base, base + 0x1fe0, base), "unrelated flip context");
    for (u32 id = 0; id < 8; ++id) {
        const u32 tag = mcla_flip_tag(id);
        check(!(tag & ~0xfcu) && (tag & 0x80) && mcla_flip_buffer(0xfead0100 | tag) == id &&
              mcla_flip_buffer(0xfead0100 | id) == id, "staged and ordinary flip IDs");
    }
}

void verify_geometry() {
    constexpr unsigned count = 512;
    rsx_vertex_fetch_plan plan{};
    std::array<rsx_vertex_ref, count> refs{};
    std::array<u8, count * 32 + 1> bytes{};
    unsigned random = 71;
    for (auto& b : bytes) {
        random = random * 1664525u + 1013904223u;
        b = u8(random >> 24);
    }
    for (unsigned i = 0; i < count; ++i) refs[i] = {(i * 13u + 5) % count, 0x100000};
    auto configure = [&](unsigned slot, unsigned type, unsigned width, unsigned offset = 0) {
        auto& a = plan.attr[slot];
        a.desc.type = type;
        a.desc.size = width;
        a.elem_size = rsx_vertex_attrib_size(type, width);
        a.stable_base = bytes.data() + 1 + offset;
        a.stable_first = 0;
        a.stable_last = count - 1;
        a.stride = 32;
        a.default_value[3] = 1.0f;
    };
    std::array<u8, count * 5 * 16> reference{}, fast{};
    rsx_vertex_layout_plan_init(&plan.layout, 1);
    for (unsigned type = 0; type <= RSX_VERTEX_TYPE_UB256; ++type) {
        for (unsigned width = 1; width <= 4; ++width) {
            configure(0, type, width);
            std::memset(fast.data(), 0x01, count * 16);
            check(rsx_vertex_fetch_many(&plan, refs.data(), count, reference.data()) &&
                  mcla_vertex_fetch(&plan, refs.data(), count, fast.data()) &&
                  !std::memcmp(reference.data(), fast.data(), count * 16), "SSE attribute bytes");
        }
    }
    rsx_vertex_layout_plan_init(&plan.layout, 31);
    configure(0, RSX_VERTEX_TYPE_F, 3);
    configure(1, RSX_VERTEX_TYPE_CMP, 1, 12);
    configure(2, RSX_VERTEX_TYPE_S1, 4, 16);
    configure(3, RSX_VERTEX_TYPE_UB, 4, 24);
    configure(4, RSX_VERTEX_TYPE_SF, 2, 28);
    for (unsigned freq : {0, 1, 3, 4, 8, 16, 127}) for (u32 divider : {0, 2, 9, 31}) {
        for (unsigned i=0; i<5; ++i) plan.attr[i].desc.frequency = freq;
        plan.divider_mask = divider;
        check(rsx_vertex_fetch_many(&plan, refs.data(), count, reference.data()) &&
              mcla_vertex_fetch(&plan, refs.data(), count, fast.data()) &&
              reference == fast, "multi-attribute conversion or instance frequency");
    }
    for (unsigned i=0; i<5; ++i) plan.attr[i].desc.frequency = 0;
    plan.divider_mask = 0;
    auto bench = [&](auto operation) {
        auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < 1024; ++i) operation();
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    };
    double a = bench([&]{ rsx_vertex_fetch_many(&plan, refs.data(), count, reference.data()); });
    double b = bench([&]{ mcla_vertex_fetch(&plan, refs.data(), count, fast.data()); });
    std::printf("geometry mixed attributes 524288 vertices legacy=%.2fms fast=%.2fms\n", a, b);
    rsx_vertex_remap original{}, direct{};
    u32 n = 0, m = 0;
    std::vector<rsx_vertex_ref> stream(131072), compact;
    for (u32 i = 0; i < stream.size(); ++i) stream[i] = {u16(i * 77u), 72};
    compact = stream;
    check(rsx_vertex_remap_build(&original, stream.data(), u32(stream.size()), &n) &&
          mcla_vertex_remap(&direct, compact.data(), u32(compact.size()), &m, 1) &&
          m == 65536 && n == m && !std::memcmp(stream.data(), compact.data(), n * sizeof(stream[0])) &&
          !std::memcmp(original.occurrence_to_unique, direct.occurrence_to_unique, stream.size() * 4),
          "all short indices and duplicate references");
    for (unsigned i = 0; i < 65537; ++i) {
        rsx_vertex_ref reordered[3] = {{i & 1u, 0}, {1u - (i & 1u), 0}, {i & 1u, 0}};
        check(mcla_vertex_remap(&direct, reordered, 3, &m, 1) && m == 2 &&
              direct.occurrence_to_unique[2] == 0, "index generation rollover");
    }
    for (u32 i = 0; i < count; ++i) refs[i] = {(i * 7u) % 231, 27};
    auto group = refs;
    a = bench([&]{ group = refs; rsx_vertex_remap_build(&original, group.data(), count, &n); });
    b = bench([&]{ group = refs; mcla_vertex_remap(&direct, group.data(), count, &m, 1); });
    std::printf("geometry short index compaction 524288 refs legacy=%.2fms fast=%.2fms\n", a, b);
    // The common scene layouts share a span only when every attribute
    // uses the same element index. Exercise the fused and fallback paths.
    std::array<u8, count * 6 * 16> sceneRef{}, sceneFast{};
    for (auto mask : {0x105u, 0x10du, 0x115u, 0x4115u, 0x411du}) {
        plan = {};
        rsx_vertex_layout_plan_init(&plan.layout, mask);
        configure(0, RSX_VERTEX_TYPE_F, 3);
        configure(2, RSX_VERTEX_TYPE_CMP, 1, 12);
        configure(3, RSX_VERTEX_TYPE_UB, 4, 16);
        configure(4, RSX_VERTEX_TYPE_UB, 4, 20);
        configure(8, RSX_VERTEX_TYPE_SF, mask == 0x411d ? 4 : 2, 24);
        configure(14, RSX_VERTEX_TYPE_SF, 4, 4);
        for (unsigned i = 0; i < count; ++i) refs[i] = {(i * 37u + 5) % count, 0x10000f};
        for (auto& a : plan.attr) {
            a.stable_first = 15;
            a.stable_last = count + 14;
        }
        plan.attr[0].stride = 12;
        plan.attr[2].stride = 8;
        auto verify = [&] {
            sceneFast.fill(0xcc);
            const auto len = count * plan.layout.stride;
            check(rsx_vertex_fetch_many(&plan, refs.data(), count, sceneRef.data()) &&
                  mcla_vertex_fetch(&plan, refs.data(), count, sceneFast.data()) &&
                  !std::memcmp(sceneRef.data(), sceneFast.data(), len), "scene vertex bytes");
        };
        verify();
        // Explicitly exercise all GPU stream strides, including a final
        // negative subnormal, without relying on the random half values.
        auto gpu = plan;
        u8 uv[] = {0x3c,0x00, 0xbc,0x00, 0x04,0x00, 0xfc,0x00,
                   0x03,0xff, 0x80,0x01, 0x7b,0xff, 0x83,0xff};
        constexpr u16 expected[2][4] = {{0x3c00,0xbc00,0x0400,0xfc00}, {0,0x8000,0x7bff,0x8000}};
        for (auto& a : gpu.attr) a.stable_last = 16;
        for (auto id : {8, 14}) {
            gpu.attr[id].stable_base = uv;
            gpu.attr[id].stride = 8;
        }
        rsx_vertex_ref pair[] = {{1,0x10000f}, {0,0x10000f}};
        auto pack = [&] { return mcla_vertex_compact(&gpu, pair, 2, sceneFast.data()); };
        constexpr u32 strides[] = {20, 24, 32, 40};
        const auto stride = strides[gpu.layout.count - 3];
        sceneFast.fill(0xcc);
        VkVertexInputAttributeDescription inputs[6]{};
        check(mcla_compact_input(gpu.layout.count,stride,inputs) &&
              !mcla_compact_input(gpu.layout.count,stride+4,nullptr) &&
              inputs[0].format==VK_FORMAT_R32G32B32_SFLOAT &&
              inputs[1].format==VK_FORMAT_R32_UINT && inputs[1].offset==12, "Vulkan compact layout");
        check(pack() == stride && sceneFast[2 * stride] == 0xcc &&
              rsx_vertex_fetch_many(&gpu, pair, 2, sceneRef.data()), "packed stream bounds");
        for (u32 i = 0; i < 2; ++i) {
            const u8* p = sceneFast.data() + i * stride;
            const u8* full = sceneRef.data() + i * gpu.layout.stride;
            float w;
            std::memcpy(&w, full + 12, 4);
            u32 normal;
            std::memcpy(&normal,p+12,4);
            normal=_byteswap_ulong(normal);
            check(w==1.0f && !std::memcmp(p,full,12) &&
                  !std::memcmp(&normal,gpu.attr[2].stable_base+(1-i)*gpu.attr[2].stride,4),
                  "packed position and normal bits");
            p += 16;
            for (u32 slot = 2; slot < gpu.layout.count; ++slot) {
                const auto& a = gpu.attr[gpu.layout.attrs[slot]];
                const void* source = a.desc.type == RSX_VERTEX_TYPE_UB
                    ? static_cast<const void*>(a.stable_base + (1-i) * a.stride)
                    : static_cast<const void*>(expected[1-i]);
                check(inputs[slot].location==slot && inputs[slot].offset==u32(p-sceneFast.data())-i*stride &&
                      inputs[slot].format==(a.desc.type==RSX_VERTEX_TYPE_UB ? VK_FORMAT_R8G8B8A8_UNORM :
                                a.elem_size==4 ? VK_FORMAT_R16G16_SFLOAT : VK_FORMAT_R16G16B16A16_SFLOAT),
                      "packed field format");
                check(!std::memcmp(p, source, a.elem_size), "packed color or signed half");
                p += a.elem_size;
            }
            check(p == sceneFast.data() + (i + 1) * stride, "packed element offsets");
        }
        uv[0] = 0x7e;
        check(!pack(), "packed NaN fallback");
        uv[0] = 0x3c;
        pair[1].vertex_id = 2;
        check(!pack(), "packed index fallback");
        pair[1].vertex_id = 0;
        gpu.attr[8].desc.frequency = 2;
        check(!pack(), "packed instancing fallback");
        gpu.attr[8].desc.frequency = 0;
        gpu.attr[2].stable_base = nullptr;
        check(!pack(), "packed unmapped attribute fallback");
        plan.attr[2].desc.frequency = 3;
        plan.divider_mask = 4;
        verify();
        plan.attr[2].desc.frequency = 1;
        plan.divider_mask = 0;
        --plan.attr[8].stable_last;
        verify();
        ++plan.attr[8].stable_last;
        plan.attr[2].stable_base = nullptr;
        verify();
        --plan.attr[0].stable_last;
        check(!mcla_vertex_fetch(&plan, refs.data(), count, sceneFast.data()), "invalid scene position");
    }
    for (u32 draw = 0; draw < 256; ++draw) {
        const u32 len = draw < 128 ? draw + 1 : count;
        u32 highest = 0;
        for (auto& r : refs) {
            random = random * 1664525u + 1013904223u;
            const bool fresh = !highest || (random >> 24) < ((draw * 37) & 255);
            r = {fresh ? highest++ : random % highest, draw};
        }
        if (draw == 129)
            for (u32 i = 0; i < 32; ++i) refs[i] = {i / 2, draw};
        if (draw == 130)
            for (u32 i = 0; i < 32; ++i) refs[i] = {i / 3 + i % 3, draw};
        auto input = refs;
        check(rsx_vertex_remap_build(&original, refs.data(), len, &n) &&
              mcla_vertex_remap(&direct, input.data(), len, &m, 1) &&
              n == m && !std::memcmp(refs.data(), input.data(), n * sizeof(input[0])) &&
              !std::memcmp(original.occurrence_to_unique, direct.occurrence_to_unique, len * 4),
              "mixed duplicate indices");
    }
    rsx_vertex_remap_destroy(&original);
    rsx_vertex_remap_destroy(&direct);
}

void verify_depth_only() {
    auto set = rsx_draw_engine_method;
    set(NV4097_SET_COLOR_CLEAR_VALUE, 0xff336699);
    set(NV4097_CLEAR_SURFACE, 0xf0);
    set(NV4097_SET_SURFACE_COLOR_TARGET, 0);
    set(NV4097_SET_SURFACE_ZETA_OFFSET, 0x01880000);
    set(NV4097_SET_SURFACE_PITCH_A, 64);
    set(NV4097_SET_SURFACE_CLIP_VERTICAL, 1280 << 16);
    set(NV4097_SET_ZSTENCIL_CLEAR_VALUE, 0x55000000);
    set(NV4097_SET_COLOR_CLEAR_VALUE, 0xffff0000);
    set(NV4097_CLEAR_SURFACE, 0xf3);
    set(NV4097_SET_SURFACE_CLIP_VERTICAL, 720 << 16);
    set(NV4097_SET_SURFACE_ZETA_OFFSET, 0x800000);
    set(NV4097_SET_SURFACE_PITCH_A, 1280 * 4);
    set(NV4097_SET_SURFACE_COLOR_TARGET, CELL_GCM_SURFACE_TARGET_0);
    rsx_draw_engine_note_flip(0);
    rsx_vulkan_backend_present();
    const auto pixel = rsx_vulkan_backend_readback_center();
    std::printf("color after disabled target = %08X\n", pixel);
    check(pixel == 0xff336699, "depth-only render pass overwrote scanout");
}

void verify_rgb565_clear() {
    // A packed white clear must leave red at one when sampled as a mask.
    // Read the full target back through Vulkan, including opaque alpha.
    auto set = rsx_draw_engine_method;
    set(NV4097_SET_SURFACE_FORMAT, 0x43);
    constexpr u32 cases[][2] = {
        {0xffff, 0xffffffff}, {0xf800, 0xffff0000}, {0x07e0, 0xff00ff00},
        {0x001f, 0xff0000ff}, {0, 0xff000000}, {0x7bef, 0xff7b7d7b}
    };
    for (auto [packed, expected] : cases) {
        set(NV4097_SET_COLOR_CLEAR_VALUE, packed);
        set(NV4097_CLEAR_SURFACE, 0x70);
        rsx_draw_engine_note_flip(0);
        rsx_vulkan_backend_present();
        const auto pixel = rsx_vulkan_backend_readback_center();
        std::printf("RGB565 clear %04X -> %08X\n", packed, pixel);
        check(pixel == expected, "RGB565 surface clear");
    }
    set(NV4097_SET_SURFACE_FORMAT, 0x48);
}

void verify_clear_rect() {
    auto set = rsx_draw_engine_method;
    set(NV4097_SET_SHADER_PROGRAM, programs | 1);
    set(NV4097_SET_ZSTENCIL_CLEAR_VALUE, 0);
    set(NV4097_SET_COLOR_CLEAR_VALUE, 0xff000000);
    set(NV4097_CLEAR_SURFACE, 0xf3);
    set(NV4097_SET_SCISSOR_HORIZONTAL, 640 << 16 | 640);
    set(NV4097_SET_ZSTENCIL_CLEAR_VALUE, 0xffffff00u);
    set(NV4097_SET_COLOR_CLEAR_VALUE, 0xffff0000u);
    set(NV4097_CLEAR_SURFACE, 0xf3);
    set(NV4097_SET_SCISSOR_HORIZONTAL, 1280 << 16);
    rsx_draw_engine_note_flip(0);
    rsx_vulkan_backend_present();
    std::printf("clear color edge R=%u,%u\n", before_center[0], center[0]);
    check(before_center[0] == 0 && center[0] == 255, "scissored color clear");
    set(NV4097_SET_DEPTH_FUNC, 0x0201);
    set(NV4097_SET_BEGIN_END, RSX_PRIMITIVE_TRIANGLES);
    set(NV4097_DRAW_ARRAYS, 2u << 24);
    set(NV4097_SET_BEGIN_END, 0);
    rsx_draw_engine_note_flip(0);
    rsx_vulkan_backend_present();
    std::printf("clear depth edge G=%u,%u\n", before_center[1], center[1]);
    check(before_center[1] == 0 && center[1] == 255, "scissored depth clear");
    set(NV4097_SET_DEPTH_TEST_ENABLE, 0);
    set(NV4097_SET_DEPTH_MASK, 0);
}

void verify_depth_alias() {
    // Read a Z24S8 clear through the same linear A8R8G8B8 crossbar used
    // for the guest postprocessing pass. Stencil defaults to zero.
    auto set = rsx_draw_engine_method;
    set(NV4097_SET_TEXTURE_OFFSET, 0x800000);
    set(NV4097_SET_TEXTURE_FORMAT, 0x0001a521);
    set(NV4097_SET_TEXTURE_FILTER, 0x01010000);
    set(NV4097_SET_TEXTURE_ADDRESS, 0x030303);
    set(NV4097_SET_TEXTURE_CONTROL0, 0x80000000);
    set(NV4097_SET_TEXTURE_CONTROL1, 0xaae4);
    set(NV4097_SET_TEXTURE_CONTROL3, (1 << 20) | 5120);
    set(NV4097_SET_TEXTURE_IMAGE_RECT, 1280 << 16 | 720);
    rsx_test_fp_instr(memory.data() + programs + 768,
        RSX_TEST_FP_OPC(RSX_TEST_FP_OP_TEX) | RSX_TEST_FP_MASK_XYZW | RSX_TEST_FP_INSRC_COL0 |
        RSX_TEST_FP_END, RSX_TEST_FP_SRC_INPUT | RSX_TEST_FP_SWZ_IDENT);
    set(NV4097_SET_SHADER_PROGRAM, (programs + 768) | 1);
    for (u32 z : {0u, 1u, 0x123456u, 0x7fffffu, 0x800000u, 0xddeeffu, 0xfffffeu, 0xffffffu}) {
        set(NV4097_SET_ZSTENCIL_CLEAR_VALUE, z << 8);
        set(NV4097_CLEAR_SURFACE, 1);
        set(NV4097_SET_BEGIN_END, RSX_PRIMITIVE_TRIANGLES);
        set(NV4097_DRAW_ARRAYS, 2u << 24);
        set(NV4097_SET_BEGIN_END, 0);
        rsx_draw_engine_note_flip(0);
        rsx_vulkan_backend_present();
        const auto pixel = rsx_vulkan_backend_readback_center();
        std::printf("Z24 %06X = %08X\n", z, pixel);
        check(rsx_vulkan_backend_guest_draws() == 1 && pixel == (z << 8), "Z24 packed color sample");
    }
    set(NV4097_SET_TEXTURE_CONTROL0, 0);
}

void verify_vertex_textures() {
    auto set = rsx_draw_engine_method;
    constexpr u32 addr = 0x14000;
    rsx_test_fp_mov_r0_col0(memory.data() + programs + 1024, RSX_TEST_FP_SWZ_IDENT);
    set(NV4097_SET_SHADER_PROGRAM, (programs + 1024) | 1);
    for (u32 unit = 0; unit < 4; ++unit) {
        const auto source = addr + 256 * unit;
        for (u32 i = 0; i < 4; ++i) {
            const u8 texel[] = {255, static_cast<u8>(51 + unit), 102, 153};
            std::memcpy(memory.data() + source + 4 * i, texel, 4);
        }
        const auto r = unit * 32;
        set(NV4097_SET_VERTEX_TEXTURE_OFFSET + r, source);
        set(NV4097_SET_VERTEX_TEXTURE_FORMAT + r, 0x0001a521);
        set(NV4097_SET_VERTEX_TEXTURE_ADDRESS + r, 0x030303);
        set(NV4097_SET_VERTEX_TEXTURE_CONTROL0 + r, 0x80000000u);
        set(NV4097_SET_VERTEX_TEXTURE_CONTROL3 + r, 1 << 20 | 8);
        set(NV4097_SET_VERTEX_TEXTURE_FILTER + r, 0x01010000);
        set(NV4097_SET_VERTEX_TEXTURE_IMAGE_RECT + r, 2 << 16 | 2);
        u32 vp[8]{};
        rsx_test_vp_mov_out(reinterpret_cast<u8*>(vp), 0, RSX_TEST_VP_SWZ_IDENT, 0, 0);
        rsx_test_vp_txl_out(reinterpret_cast<u8*>(vp + 4), 3, RSX_TEST_VP_SWZ_IDENT, unit, 1, 1);
        set(NV4097_SET_TRANSFORM_PROGRAM_LOAD, 0);
        for (u32 i = 0; i < 8; ++i) set(NV4097_SET_TRANSFORM_PROGRAM + 4 * i, vp[i]);
        set(NV4097_SET_TRANSFORM_PROGRAM_START, 0);
        set(NV4097_SET_BEGIN_END, RSX_PRIMITIVE_TRIANGLES);
        set(NV4097_DRAW_ARRAYS, 2u << 24);
        set(NV4097_SET_BEGIN_END, 0);
        rsx_draw_engine_note_flip(0);
        rsx_vulkan_backend_present();
        const auto pixel = rsx_vulkan_backend_readback_center();
        std::printf("TXL unit %u = %08X\n", unit, pixel);
        check(rsx_vulkan_backend_guest_draws() == 1 && pixel == 0xff336699u + (unit << 16),
              "vertex texture read");
        set(NV4097_SET_VERTEX_TEXTURE_CONTROL0 + r, 0);
    }
}

void verify_mip_feedback() {
    // Four linear colour targets occupy consecutive guest rows. The sampler
    // reads the entire chain while the draw writes back to level zero.
    constexpr u32 base = 0x500000, pitch = 2048;
    constexpr u32 expected[] = {0xff1256abu, 0xff731495u, 0xff34ab54u, 0xffc661acu};
    auto set = rsx_draw_engine_method;
    auto select = [=](u32 address, u32 width, u32 height) {
        set(NV4097_SET_SURFACE_COLOR_AOFFSET, address);
        set(NV4097_SET_SURFACE_PITCH_A, pitch);
        for (auto reg : {NV4097_SET_SURFACE_CLIP_HORIZONTAL, NV4097_SET_VIEWPORT_HORIZONTAL,
                         NV4097_SET_SCISSOR_HORIZONTAL}) set(reg, width << 16);
        for (auto reg : {NV4097_SET_SURFACE_CLIP_VERTICAL, NV4097_SET_VIEWPORT_VERTICAL,
                         NV4097_SET_SCISSOR_VERTICAL}) set(reg, height << 16);
    };
    set(NV4097_SET_SURFACE_FORMAT, 0x150);
    set(NV4097_SET_DEPTH_TEST_ENABLE, 0);
    set(NV4097_SET_DEPTH_MASK, 0);
    set(NV4097_SET_SURFACE_ZETA_OFFSET, 0x680000);
    u32 ptr = base;
    for (unsigned i = 0; i < 4; i++) {
        select(ptr, 512 >> i, 256 >> i);
        set(NV4097_SET_COLOR_CLEAR_VALUE, expected[i]);
        set(NV4097_CLEAR_SURFACE, 0xf0);
        ptr += pitch * (256 >> i);
    }
    select(base, 512, 256);
    rsx_draw_engine_set_display_buffer(0, RSX_LOCATION_LOCAL, base, pitch, 512, 256);
    set(NV4097_SET_TEXTURE_OFFSET, base);
    set(NV4097_SET_TEXTURE_FORMAT, 0x0004a521);
    set(NV4097_SET_TEXTURE_FILTER, 0x01030000);
    set(NV4097_SET_TEXTURE_ADDRESS, 0x030303);
    set(NV4097_SET_TEXTURE_CONTROL1, 0xaae4);
    set(NV4097_SET_TEXTURE_CONTROL3, (1 << 20) | pitch);
    set(NV4097_SET_TEXTURE_IMAGE_RECT, 512 << 16 | 256);
    rsx_test_fp_instr(memory.data() + programs + 512,
        RSX_TEST_FP_OPC(RSX_TEST_FP_OP_TEX) | RSX_TEST_FP_MASK_XYZW | RSX_TEST_FP_INSRC_COL0 |
        RSX_TEST_FP_END, RSX_TEST_FP_SRC_INPUT | RSX_TEST_FP_SWZ_IDENT);
    set(NV4097_SET_SHADER_PROGRAM, (programs + 512) | 1);
    for (u32 i = 0; i < 4; i++) {
        set(NV4097_SET_TEXTURE_CONTROL0, 0x80000000u | i << 27 | i << 15);
        set(NV4097_SET_BEGIN_END, RSX_PRIMITIVE_TRIANGLES);
        set(NV4097_DRAW_ARRAYS, 2u << 24);
        set(NV4097_SET_BEGIN_END, 0);
        rsx_draw_engine_note_flip(0);
        rsx_vulkan_backend_present();
        const auto pixel = rsx_vulkan_backend_readback_center();
        std::printf("in-place colour mip %u = %08X\n", i, pixel);
        check(rsx_vulkan_backend_guest_draws() == 1, "mip feedback draw lost");
        check(pixel == expected[i], "incorrect live mip contents");
    }
}
#endif
void verify_counts(std::string_view pass) {
    if (pass.empty()) return;
    const auto counts = mcla_vk_stats();
    RsxSpirvCacheStats sdk{};
    rsx_hlsl_to_spirv_cache_stats(&sdk);
    const bool disk = pass != "disabled";
    const bool compile = !disk || pass == "cold" || pass == "repair-spvbin";
    const bool prewarm = pass == "warm" || pass == "repair-vkpc";
    const bool driver = disk && pass != "cold" && pass != "repair-vkpc";
    check(sdk.translations == (compile ? 2 : 0), "unexpected shader compilation count");
    check(sdk.disk_hits == (compile ? 0 : 2), "wrong SDK disk hit count");
    check(counts.stored == (compile && disk ? 2 : 0), "unexpected module write");
    check(counts.loaded == (compile ? 0 : 2), "unexpected module read");
    check(counts.precompiled == prewarm && counts.reused == prewarm, "variant prewarm or reuse");
    check(counts.recorded == (disk && !prewarm && pass != "no-prewarm"), "recipe output");
    check(counts.driver_loaded == driver && counts.driver_stored == disk, "driver cache persistence");
    check((counts.invalid != 0) == pass.starts_with("repair-"), "corrupt record handling");
    check(!counts.errors, "cache I/O");
}

#if MCLA_WITH_DISPLAY
void verify_display(std::string_view mode) {
    auto stats = mcla_display_stats();
    std::printf("color=%ux%u depth=%ux%u AF=%.1f edge G=%d,%d,%d,%d\n", stats.color_width,
                stats.color_height, stats.depth_width, stats.depth_height, stats.anisotropy,
                center[1], center[5], center[9], center[13]);
    if (mode == "filtered") {
        check(stats.color_width == 1920 && stats.color_height == 1080 &&
              stats.depth_width == 1920 && stats.depth_height == 1080 &&
              capture_width == 3840 && capture_height == 2160 && stats.filtered == 1,
              "Lanczos source and output");
        check(center[1] == 255 && center[5] < 255 && center[5] > center[9] &&
              center[9] > 16 && center[13] == 16, "Lanczos edge");
        return;
    }
    if (mode == "aspect") {
        check(stats.color_width == 1920 && stats.color_height == 1080 &&
              capture_width == 2560 && capture_height == 1080 &&
              border == std::array<unsigned char, 3>{0, 0, 255}, "pillarbox bounds");
        return;
    }
    check(stats.scaled_draws && stats.color_width == 3840 && stats.color_height == 2160 &&
          stats.depth_width == 3840 && stats.depth_height == 2160, "4K attachments");
    check(capture_width == 3840 && capture_height == 2160, "4K capture");
    check(center[1] == 255 && center[5] == 255 && center[9] == 16 && center[13] == 16,
          "sub-guest-pixel edge is not at the native pixel boundary");

    u32 zw = 1280, zh = 1280;
    auto padded = mcla_display_surface(&zw, &zh, 1);
    check(zw == 3840 && zh == 2160 && padded.guest_w == 1280 && padded.guest_h == 1280,
          "padded menu depth must cover scaled scanout");
    zw = zh = 1280;
    mcla_display_surface(&zw, &zh, 0);
    check(zw == 1280 && zh == 1280, "square color target scaled as depth");
    zw = zh = 1024;
    mcla_display_surface(&zw, &zh, 1);
    check(zw == 1024 && zh == 1024, "unrelated shadow target resized");
    mcla_surface size{1280, 720, 3840, 1080};
    VkViewport vp{};
    VkRect2D sc{};
    rsx_be_render_state state{};
    state.blend_enable = 1;
    u32 clip[] = {640, 360, 640, 360};
    mcla_display_view(size, nullptr, clip, &state, 1, &vp, &sc, nullptr);
    check(vp.x == 960 && vp.width == 1920 && sc.offset.x == 1920 &&
          sc.offset.y == 540 && sc.extent.width == 960, "HUD anchor");
    state.depth_test = 1;
    mcla_display_view(size, nullptr, nullptr, &state, 1, &vp, &sc, nullptr);
    check(vp.x == 0 && vp.width == 3840, "3D viewport narrowed by HUD anchor");
    state.depth_write = state.alpha_test_enable = 1;
    state.alpha_func = 0x205;
    state.sf_rgb = 0x302;
    state.df_rgb = 0x303;
    for (u32 func : {0x203u, 0x206u}) {
        state.depth_func = func;
        mcla_display_view(size, nullptr, nullptr, &state, 1, &vp, &sc, nullptr);
        check(vp.x == 960 && vp.width == 1920 && sc.extent.width == 1920, "depth-tested gauges");
    }
    state.depth_write = 0;
    mcla_display_view(size, nullptr, nullptr, &state, 1, &vp, &sc, nullptr);
    check(vp.x == 0 && vp.width == 3840, "transparent world narrowed by HUD anchor");
    state.depth_test = 0;
    state.stencil_enable = 1;
    state.s_func = 0x207;
    state.alpha_func = 0x204;
    for (u32 alpha : {0u, 1u}) {
        state.alpha_test_enable = alpha;
        float pos[4]{};
        mcla_display_view(size, nullptr, clip, &state, 1, &vp, &sc, pos);
        check(vp.x == 0 && vp.width == 3840 && sc.offset.x == 1920 && sc.extent.width == 1920 &&
              pos[0] == 1.f / 3.f && pos[2] == 0, "GPS icons received a second aspect correction");
    }
    state.stencil_enable = 0;
    mcla_display_view(size, nullptr, nullptr, &state, 1, &vp, &sc, nullptr);
    check(vp.x == 960 && vp.width == 1920, "ordinary UI escaped the HUD anchor");
    u32 x = 1280, y = 0, w = 1, h = 1;
    check(!mcla_display_region(size, &x, &y, &w, &h), "out-of-bounds transfer");
    x = 640; y = 360; w = 640; h = 360;
    check(mcla_display_region(size, &x, &y, &w, &h) && x == 1920 && y == 540 &&
          w == 1920 && h == 540, "scaled transfer rectangle");
    std::array<u32, 6> pixels{10,11,0xdead,20,21,0xbeef}, back{};
    u32 pitch = 12;
    auto data = mcla_display_upload(pixels.data(), &pitch, 4, 2, 2, 6, 4);
    check(data && pitch == 24, "upload stride");
    mcla_display_read(back.data(), 12, data, 4, {2,2,6,4}, 0, 0, 2, 2);
    check(back == std::array<u32, 6>{10,11,0,20,21,0}, "guest row padding");
    VkSamplerCreateInfo sampler{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sampler.maxLod = 12;
    mcla_display_sampler(&sampler);
    check(!sampler.anisotropyEnable, "point sampler changed");
    sampler.minFilter = sampler.magFilter = VK_FILTER_LINEAR;
    mcla_display_sampler(&sampler);
    check(stats.anisotropy <= 1 || (sampler.anisotropyEnable && sampler.maxAnisotropy == stats.anisotropy),
          "anisotropic sampler override");
    check(!mcla_display_fullscreen() && !mcla_display_exclusive(), "headless exclusive override");
    WNDCLASSA cls{};
    cls.lpfnWndProc = DefWindowProcA;
    cls.hInstance = GetModuleHandleA(nullptr);
    cls.lpszClassName = "MclaHiddenDisplayTest";
    check(RegisterClassA(&cls) != 0, "test window class");
    HWND hwnd = mcla_display_window(cls.lpszClassName, "Display test");
    check(hwnd && !IsWindowVisible(hwnd), "hidden window");
    check(SetWindowPos(hwnd, nullptr, 0, 0, 640, 360, SWP_NOMOVE | SWP_NOACTIVATE | SWP_NOZORDER),
          "hidden window resize");
    RECT r{};
    check(GetWindowRect(hwnd, &r) && r.right - r.left == 640 && r.bottom - r.top == 360, "window bounds");
    DestroyWindow(hwnd);
    UnregisterClassA(cls.lpszClassName, cls.hInstance);
}
#endif

// glslang keeps b, t and s registers in disjoint parts of descriptor set 0.
// Check actual OpDecorate instructions, including the split cube layout.
void bindings() {
    constexpr const char* hlsl = R"(
        cbuffer Params : register(b1) { float4 uv; };
        Texture2D diffuse : register(t0);
        TextureCube reflection : register(t3);
        SamplerState states[16] : register(s0);
        float4 main() : SV_Target {
            return diffuse.Sample(states[0], uv.xy) + reflection.Sample(states[3], uv.xyz);
        })";
    auto translate = [=] {
        std::vector<u32> words(8192);
        char log[2048]{};
        u32 count{};
        if (rsx_hlsl_to_spirv(hlsl, RSX_SHADER_STAGE_FRAGMENT, words.data(),
                              static_cast<u32>(words.size()), &count, log, sizeof log))
            throw std::runtime_error(log);
        words.resize(count);
        return words;
    };
    // A hit in the memory cache must not require another compiler invocation.
    std::array<std::future<std::vector<u32>>, 6> tasks;
    for (auto& task : tasks) task = std::async(std::launch::async, translate);
    const auto result = tasks.front().get();
    for (size_t k = 1; k < tasks.size(); ++k) check(tasks[k].get() == result, "concurrent bytecode");
    RsxSpirvCacheStats stats{};
    rsx_hlsl_to_spirv_cache_stats(&stats);
    check(stats.memory_hits >= 5, "same shader compiled more than once");
    std::set<u32> layout;
    for (size_t i = 5; i < result.size();) {
        const unsigned len = result[i] >> 16;
        check(len && len <= result.size() - i, "instruction size");
        if ((result[i] & 65535u) == 71 && len == 4) { // OpDecorate
            if (result[i + 2] == 33) layout.insert(result[i + 3]);
            if (result[i + 2] == 34) check(result[i + 3] == 0, "unexpected descriptor set");
        }
        i += len;
    }
    check(layout == std::set<u32>{1,16,19,48}, "register mapping");
    char message[512]{};
    u32 tiny[1]{}, n = 1;
    check(rsx_hlsl_to_spirv(hlsl, RSX_SHADER_STAGE_FRAGMENT, tiny, 1, &n, message,
                             sizeof message) != 0 && !n && message[0], "small output handling");
    check(!mcla_spirv_accept("0", result, message, sizeof message), "wrong stage accepted");
    check(!mcla_spirv_accept("1", {0x07230203,0x10000,0,1,0}, message, sizeof message),
          "malformed module accepted");
}
} // namespace

int main(int argc, char** argv) try {
    const std::string_view pass = argc == 2 ? argv[1] : "";
    const bool display = pass == "display" || pass == "filtered" || pass == "aspect";
    char* input_option=nullptr;
    size_t length=0;
    _dupenv_s(&input_option,&length,"MCLA_GPU_VERTEX");
    if (pass=="display" && !input_option) _putenv_s("MCLA_GPU_VERTEX","1");
    std::free(input_option);
    _putenv_s("VK_DRAW_BATCH", display ? "1" : "0");
    _putenv_s("VK_DRAW_BATCH_MAX", "512");
    if (pass.empty()) _putenv_s("MCLA_SHADER_CACHE", "off");
    if (pass == "audit") _putenv_s("MCLA_VK_READONLY", "1");
    _putenv_s("MCLA_HEADLESS", "1");
    _putenv_s("PS3RECOMP_VK_WINDOW", "0");
    _putenv_s("PS3RECOMP_VK_DUMP", display ? "memory" : "");
    _putenv_s("PS3RECOMP_VK_DUMP_EVERY", "1");
    _putenv_s("PS3RECOMP_VK_DIRECT_PRESENT", "0");
    _putenv_s("PS3RECOMP_VK_GUEST_PROGRAMS", "1");
    _putenv_s("PS3RECOMP_RSX_ENGINE", "dispatch");
    _putenv_s("PS3RECOMP_RSX_PRESENT_THREAD", "0");
    const auto start = std::chrono::steady_clock::now();
    const auto width = pass == "aspect" ? 2560 : display ? 3840 : edge;
    const auto height = pass == "aspect" ? 1080 : display ? 2160 : edge;
    check(rsx_vulkan_backend_init(width, height, "Vulkan test") == 0,
          "Vulkan init");
    rsx_draw_engine_set_guest_memory(read, nullptr);
    const auto ready = std::chrono::steady_clock::now();
    if (pass == "audit") {
        rsx_vulkan_backend_shutdown();
        using Ms = std::chrono::duration<double, std::milli>;
        std::printf("Cache audit init=%.3fms\n", Ms(ready - start).count());
        const auto c = mcla_vk_stats();
        check(!c.stored && !c.recorded && !c.driver_stored, "audit wrote to disk");
        check(c.driver_loaded && c.precompiled && !c.invalid && !c.errors,
              "an existing device cache and matching pipeline recipes are required");
        return 0;
    }
    draw(display);
    const auto end = std::chrono::steady_clock::now();
#if MCLA_WITH_DISPLAY
    if (display) verify_display(pass);
    if (pass == "display") {
        verify_packets();
        verify_staged_flips();
        verify_geometry();
        for (unsigned attr : {2u,3u,8u}) draw(false,false,0,attr);
        for (unsigned samples : {1, 2}) {
            draw(true, false, samples);
            const auto result = mcla_display_stats();
            std::printf("scene samples=%u color=%ux%u depth=%ux%u edge G=%d,%d,%d,%d\n",
                        samples, result.color_width, result.color_height, result.depth_width,
                        result.depth_height, center[1], center[5], center[9], center[13]);
            check(result.color_width == 3840u * samples && result.color_height == 2160 &&
                  result.depth_width == result.color_width && result.depth_height == result.color_height,
                  "native scene and depth dimensions");
            check(center[1] == 255 && center[5] == 255 && center[9] == 255 && center[13] == 16,
                  "native scene edge");
        }
        draw(true, true);
        verify_depth_only();
        verify_rgb565_clear();
        verify_clear_rect();
        verify_depth_alias();
        verify_vertex_textures();
        verify_mip_feedback();
        verify_draw_batch();
        verify_texture_stream();
    }
#endif
    rsx_vulkan_backend_shutdown();
    using Ms = std::chrono::duration<double, std::milli>;
    std::printf("%s init=%.3fms draw/readback=%.3fms\n", pass.empty() ? "test" : argv[1],
                Ms(ready - start).count(), Ms(end - ready).count());
    if (!display) verify_counts(pass);
    if (pass.empty() || pass == "disabled") bindings();
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "Test failure: %s\n", e.what());
    return 1;
}
