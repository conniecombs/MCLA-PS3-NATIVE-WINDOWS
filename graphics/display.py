"""Apply the host's display calls to a private SDK source in the build tree."""
from pathlib import Path
import sys


def generate(text: str) -> str:
    def replace(before, after, count=1):
        nonlocal text
        if text.count(before) != count:
            raise ValueError(f"Unexpected Vulkan backend at {before!r}")
        text = text.replace(before, after)

    def section(start, stop, body, after=''):
        nonlocal text
        first = text.index(start, text.index(after))
        last = text.index(stop, first + len(start))
        if last - first > 3000:
            raise ValueError(f"Unexpected Vulkan backend section at {start!r}")
        text = text[:first] + body + text[last:]

    def following(anchor, body):
        replace(anchor, anchor + '\n' + body)

    following('#include "rsx_draw_engine.h"', '#include "display.h"\n#include "vk_perf.h"')
    replace('#define VK_ENG_MAX_OBJ 2048', '#define VK_ENG_MAX_OBJ (RSX_DRAW_ENGINE_TEXTURE_CACHE + 1536)')
    following('s_vk.width  = width  ? width  : 1280;', '    mcla_vk_perf_init();\n    mcla_vk_batch_init();')
    replace('static void vk_cmd_after_everything(VkCommandBuffer cb)\n{',
            '''static void mcla_vk_end_pass(void);
static void vk_cmd_after_everything(VkCommandBuffer cb)
{
    if (cb == s_vk.cmd) mcla_vk_end_pass();''')
    replace('static int vk_begin(void)',
            '#include "vk_batch.h"\n#include "vk_retire.h"\n\nstatic int vk_begin(void)')
    following('    mcla_vk_batch_init();', '    mcla_retire_init();')
    following('static void vk_barrier_image(VkImage img, VkImageAspectFlags aspect, VkImageLayout old_layout)\n{',
              '    mcla_vk_end_pass();')
    following('static int vk_submit_and_wait(void)\n{', '    mcla_vk_end_pass();')
    section('        /* Earlier draws of this batch', '    } else {', '', 'static void vk_eng_draw(')
    section('    /* Everything submitted before is complete', '    VkViewport vp = ',
            '    mcla_vk_pass(rp, fb, pipe, w, h);\n', 'static void vk_eng_draw(')
    replace('    pvkCmdEndRenderPass(s_vk.cmd);\n    if (!batched)',
            '    if (!batched)')
    following('static void vk_eng_present(void* user, u32 surface)\n{', '    mcla_vk_perf_frame();')
    following('static int vk_submit_and_wait(void)\n{', '    const u64 before_submit = mcla_vk_stamp();')
    following('VK_CHECK(pvkWaitForFences(s_vk.device, 1, &s_vk.fence, VK_TRUE, UINT64_MAX), "vkWaitForFences");',
              '''    ++mcla_perf.interval.queue;
    mcla_perf.interval.wait_ticks += mcla_vk_stamp() - before_submit;
    mcla_retire_complete();''')
    for function, category in (('vk_eng_release', 'release'), ('vk_eng_color_target_create', 'new_rt'),
                               ('vk_eng_depth_target_create', 'new_rt'), ('vk_eng_color_snapshot', 'feedback'),
                               ('vk_eng_depth_readback', 'read'), ('vk_eng_readback', 'read'),
                               ('vk_eng_depth_snapshot', 'depth'), ('vk_eng_texture_create', 'new_tex'),
                               ('vk_eng_submit_and_wait', 'writes')):
        at = text.index(' ' + function + '(void* user,')
        signature = text[at:text.index('\n{', at) + 2]
        following(signature, f'    ++mcla_perf.interval.{category};')
    following('    if (tight > row_bytes) tight = row_bytes;',
              '''    ++mcla_perf.interval.upload;
    mcla_perf.interval.texture_bytes += tight * rows;''')
    following('static void vk_eng_flush(void)\n{\n    if (!s_eb_pending) return;',
              '    ++mcla_perf.interval.flush;')
    following('    vk_eng_pipe* P = &s_epipe[s_e2.pipeline - 1];',
              '    const u64 before_draw = mcla_vk_stamp();')
    following('    const int split = P->cube_mask != 0;', '    const u64 before_descriptors = mcla_vk_stamp();')
    following('    pvkUpdateDescriptorSets(s_vk.device, n, w, 0, NULL);',
              '    mcla_perf.interval.descriptor_ticks += mcla_vk_stamp() - before_descriptors;')
    replace('    if (!batched) { vk_submit_and_wait(); return; }',
            '''    ++mcla_perf.interval.draws;
    mcla_perf.interval.draw_ticks += mcla_vk_stamp() - before_draw;
    if (!batched) { vk_submit_and_wait(); return; }''')
    # Do the initial UNDEFINED -> GENERAL transition in the upload batch.
    # The following image upload is ordered by the engine's image barrier.
    replace('    if (vk_begin()) goto fail;\n    vk_barrier_image(o->im.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED);',
            '''    const int combine = vk_eb_active();
    if ((!combine || !s_eb_pending) && vk_begin()) goto fail;
    vk_barrier_image(o->im.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED);''')
    replace('    if (vk_submit_and_wait()) goto fail;',
            '''    if (combine) vk_eb_recorded();
    else if (vk_submit_and_wait()) goto fail;''')
    replace('static void vk_eng_flush(void);',
            'static void vk_eng_flush(void);\nstatic void mcla_vk_join(void);\nstatic void mcla_vk_rotate(void);')
    replace('static int vk_eb_on(void)\n{', '#include "vk_async.h"\n\nstatic int vk_eb_on(void)\n{')
    following('static void vk_eng_texture_release(void* user, u32 handle)\n{',
              '''    vk_eng_obj* texture = vk_eng_get(handle, VK_ENG_TEXTURE);
    if (texture && !texture->snapshot && (s_eb_pending || mcla_vk_busy()) &&
        mcla_retire_image(&texture->im, texture->allocation_bytes)) {
        memset(texture, 0, sizeof *texture);
        return;
    }''')
    replace('static void mcla_vk_join(void);', 'static void mcla_vk_join(void);\nstatic int mcla_vk_busy(void);')
    following('#include "vk_async.h"', 'static int mcla_vk_busy(void) { return mcla_async.busy; }')
    following('typedef struct vk_eng_obj {', '    u64 allocation_bytes;')
    following('    o->bpp = bc ? 0 : bpp; o->block = bc ? bpp : 0;',
              '    o->allocation_bytes = req.size;')
    following('    s_eb.on = 1;', '    mcla_async_open(&pci);')
    following('static void vk_eb_release(void)\n{\n    if (s_eb_pending) vk_eng_flush();',
              '    mcla_async_close();')
    replace('if (++s_eb_pending >= s_eb.max_draws) vk_eng_flush();',
            'if (++s_eb_pending >= s_eb.max_draws) mcla_vk_rotate();', 3)
    replace('if (++s_eb_pending >= vk_eb_max()) vk_eng_flush();',
            'if (++s_eb_pending >= vk_eb_max()) mcla_vk_rotate();')
    for name in ('vk_destroy_image', 'vk_destroy_buffer', 'vk_eng_drop_framebuffers',
                 'vk_eng_submit_and_wait', 'vk_eng_pipeline_release', 'vk_eng_shutdown',
                 'vk_eng_release', 'vk_eng_present'):
        at = text.index('static void ' + name + '(')
        if text[at:text.index('\n', at)].endswith(';'):
            at = text.index('static void ' + name + '(', at + 1)
        signature = text[at:text.index('\n{', at) + 2]
        following(signature, '    mcla_vk_join();')
    following('s_vk.height = height ? height : 720;',
              '    mcla_display_init(s_vk.width, s_vk.height);')
    # The launcher's CPU-side dimensions stay in guest pixels. Only the
    # native backend sees scaled allocations.
    replace('rsx_draw_engine_init(s_vk.width, s_vk.height)',
            'rsx_draw_engine_init(mcla_display_guest_width(), mcla_display_guest_height())')
    replace('#define VK_ENG_FB_CACHE   64', '#define VK_ENG_FB_CACHE   256')
    following('typedef struct vk_eng_obj {', '''    mcla_surface logical;
    mcla_surface active_depth;
    VkFramebuffer clear_fb;
    VkImageView depth_view;
    u32 depth_color, depth_sampled;''')
    replace('static const rsx_draw_backend s_vk_engine_backend = {',
            '#include "vk_depth.h"\n\nstatic const rsx_draw_backend s_vk_engine_backend = {')
    following('    .depth_snapshot       = vk_eng_depth_snapshot,',
              '    .depth_as_color       = mcla_depth_as_color,')
    replace('static void vk_eng_snapshot_pool_drain(void);',
            'static void mcla_depth_close(void);\nstatic void vk_eng_snapshot_pool_drain(void);')
    following('    vk_eng_snapshot_pool_drain();', '    mcla_depth_close();')
    replace('if (s_eobj[handle].kind == VK_ENG_COLOR && s_eobj[handle].snapshot) {',
            '''if (s_eobj[handle].depth_view) {
        if (s_eb_pending) vk_eng_flush();
        pvkDestroyImageView(s_vk.device, s_eobj[handle].depth_view, NULL);
    }
    if (s_eobj[handle].kind == VK_ENG_COLOR && s_eobj[handle].snapshot == 1) {''')
    replace('if (vk_create_image(&o->im, s_vk.depth_format, w, h,',
            '''VkFormatProperties props;
    pvkGetPhysicalDeviceFormatProperties(s_vk.phys, s_vk.depth_format, &props);
    o->depth_sampled = (props.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) != 0;
    if (vk_create_image(&o->im, s_vk.depth_format, w, h,
                        (o->depth_sampled ? VK_IMAGE_USAGE_SAMPLED_BIT : 0) |''')
    replace('static void vk_eng_release(void* user,',
            '#include "vk_clear.h"\n\nstatic void vk_eng_release(void* user,')
    following('if (s_eobj[handle].kind == VK_ENG_COLOR || s_eobj[handle].kind == VK_ENG_DEPTH)\n        vk_eng_drop_framebuffers();',
              '    mcla_clear_framebuffer_release(&s_eobj[handle]);')
    following('    vk_eng_snapshot_pool_drain();', '    mcla_clear_passes_release();')
    following('    .clear_depth_stencil  = vk_eng_clear_depth_stencil,',
              '''    .clear_color_rect = mcla_color_clear_rect,
    .clear_depth_stencil_rect = mcla_depth_clear_rect,''')
    following('const u32 dkey = (zo && dview == zo->im.view) ? s_eng_bound.depth : 0xFFFFFFFFu;',
              '    if (zo && dview == zo->im.view && P->rs.depth_test && P->rs.depth_write) zo->active_depth = rt0->logical;')
    following('o->kind = VK_ENG_COLOR; o->snapshot = 1;', '    o->logical = t->logical;')
    replace('static void vk_eng_texture_upload(void* user,',
            '#include "vk_mips.h"\n\nstatic void vk_eng_texture_upload(void* user,')
    for function, depth in (('vk_eng_color_target_create', 0), ('vk_eng_depth_target_create', 1)):
        at = text.index('static u32 ' + function + '(')
        start = text.index('    (void)user;', at)
        end = text.index('    vk_eng_obj* o = &s_eobj[hd];', start)
        if end - start > 650:
            raise ValueError(f"Unexpected allocation at {function}")
        before = text[at:end]
        replace(before, before.replace('    (void)user;', f'''    (void)user;
    const mcla_surface logical = mcla_display_surface(&w, &h, {depth});'''))
    for anchor in ('o->kind = VK_ENG_COLOR; o->fmt = vf;', 'o->kind = VK_ENG_DEPTH; o->fmt = s_vk.depth_format;'):
        replace(anchor, 'o->logical = logical;\n    ' + anchor)
    replace('if (seed && seed_row_bytes)', '''if (seed && seed_row_bytes)
        seed = mcla_display_upload(seed, &seed_row_bytes, bpp, logical.guest_w, logical.guest_h, w, h);
    if (seed && seed_row_bytes)''')

    # Transfer rectangle bounds and original row strides are validated before
    # any staging allocation. Preserve the caller's original pitch on readback.
    replace('if (!rows || !w || !h || x + w > o->w || y + h > o->h) return;',
            '''const u32 gw = w, gh = h;
    if (!mcla_display_region(o->logical, &x, &y, &w, &h)) return;
    rows = mcla_display_upload(rows, &row_bytes, o->bpp, gw, gh, w, h);
    if (!rows) return;''')
    replace('if (!o || !out || !out_pitch || !w || !h || x + w > o->w || y + h > o->h) return;',
            '''const u32 gx = x, gy = y, gw = w, gh = h;
    if (!o || !out || !out_pitch || !mcla_display_region(o->logical, &x, &y, &w, &h)) return;''')
    replace('if (!z || !out || !w || !h || x + w > z->w || y + h > z->h ||',
            '''const u32 gx = x, gy = y, gw = w, gh = h;
    const mcla_surface depth_size = mcla_depth_region(z, x, y, w, h);
    if (!z || !out || !mcla_display_region(depth_size, &x, &y, &w, &h) ||''')
    replace('out_pitch < w * 4u || (s_vk.depth_format', 'out_pitch < gw * 4u || (s_vk.depth_format')
    for func, bpp, size in (('vk_eng_readback', 'o->bpp', 'o->logical'), ('vk_eng_depth_readback', '4', 'depth_size')):
        section('for (u32 row = 0; row < h; row++)', '\n        }',
                f'mcla_display_read(out, out_pitch, st->ptr, {bpp}, {size}, gx, gy, gw, gh);',
                func + '(void* user,')
    section('if (w > z->w)', '    u32 snap = z->surface;',
            '''u32 x = 0, y = 0;
    const mcla_surface size = mcla_depth_region(z, 0, 0, w, h);
    if (w > size.guest_w) w = size.guest_w;
    if (h > size.guest_h) h = size.guest_h;
    if (!mcla_display_region(size, &x, &y, &w, &h)) return 0;

''', 'vk_eng_depth_snapshot(void* user,')
    section('    VkViewport vp = ', '    pvkCmdSetViewport(',
            '''    VkViewport vp;
    VkRect2D sc;
    float position[4] = {1, 1, 0, 0};
    mcla_display_view(rt0->logical, s_e2.have_vp ? s_e2.vp : NULL,
                      s_e2.have_sc ? s_e2.sc : NULL, &P->rs, n, &vp, &sc, position);
    if (P->logical_position)
        pvkCmdPushConstants(s_vk.cmd, P->cube_mask ? s_e2.split_pipe_layout : s_g.pipe_layout,
                            VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof position, position);
''', 'static void vk_eng_draw(')
    replace('static int vk_guest_init(void)', r'''
#include "vk_input.h"
#define MCLA_COMPACT_INPUT 1
static int mcla_input_enabled, mcla_input_supported;
int mcla_gpu_input(void) { return mcla_input_enabled; }

static void mcla_probe_vertex_input(void)
{
    static const VkFormat inputs[]={VK_FORMAT_R32G32B32_SFLOAT,
        VK_FORMAT_R32_UINT, VK_FORMAT_R8G8B8A8_UNORM,
        VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT};
    mcla_input_enabled=mcla_input_supported=0;
    const char *option=getenv("MCLA_GPU_VERTEX");
    for (unsigned i=0; i<sizeof inputs/sizeof inputs[0]; ++i) {
        VkFormatProperties caps={0};
        pvkGetPhysicalDeviceFormatProperties(s_vk.phys,inputs[i],&caps);
        if (!(caps.bufferFeatures&VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT)) {
            fprintf(stderr,"[display] no vertex buffer support for format %d, using float4\n",(int)inputs[i]);
            return;
        }
    }
    mcla_input_supported=1;
    if (!option || strcmp(option,"1")) return;
    mcla_input_enabled=1;
    fprintf(stderr,"[display] Vulkan compact vertex input enabled\n");
}

static int vk_guest_init(void)''')
    following('    if (vk_load_device_functions()) return -1;', '    mcla_probe_vertex_input();')
    replace('''    for (u32 s = 0; s < P->nslots; s++)
        va[s] = (VkVertexInputAttributeDescription){ s, 0, VK_FORMAT_R32G32B32A32_SFLOAT, s * 16u };''',
            '''    if (!mcla_compact_input(P->nslots,P->stride,va)) {
        if (P->stride<P->nslots*16u) return VK_NULL_HANDLE;
        for (u32 s=0; s<P->nslots; ++s)
            va[s]=(VkVertexInputAttributeDescription){s,0,VK_FORMAT_R32G32B32A32_SFLOAT,s*16u};
    }''')
    following('typedef struct vk_eng_pipe {', '    int logical_position, vertex_images;')
    # TXL declarations in the vertex compiler start at register t16. Its
    # original s0..3 would collide with the fragment sampler array.
    replace('static int vk_guest_init(void)', '#include "vk_vertex.h"\n\nstatic int vk_guest_init(void)')
    replace('    if (vk_eng_translate(vs_hlsl,', '''    P->vertex_images = mcla_display_vertex_bindings(&vs_hlsl);
    if (P->vertex_images < 0) return 0;
    if (vk_eng_translate(vs_hlsl,''')
    for slots in ('4', '3 + RSX_MAX_TEXTURES'):
        replace(f'VkDescriptorSetLayoutBinding b[{slots}]',
                f'VkDescriptorSetLayoutBinding b[{slots} + MCLA_VERTEX_DESCRIPTORS]')
        replace(f'.bindingCount = {slots}, .pBindings = b',
                f'.bindingCount = {slots} + MCLA_VERTEX_DESCRIPTORS, .pBindings = b')
    replace('    VK_CHECK(pvkCreateDescriptorSetLayout(s_vk.device, &lci, NULL, &s_g.set_layout),',
            '''    mcla_vertex_layout(b + 4);
    VK_CHECK(pvkCreateDescriptorSetLayout(s_vk.device, &lci, NULL, &s_g.set_layout),''')
    replace('    VkDescriptorSetLayoutBinding b[3 + RSX_MAX_TEXTURES + MCLA_VERTEX_DESCRIPTORS];',
            '''    VkDescriptorSetLayoutBinding b[3 + RSX_MAX_TEXTURES + MCLA_VERTEX_DESCRIPTORS];
    mcla_vertex_layout(b + 3 + RSX_MAX_TEXTURES);''')
    for kind in ('SAMPLER', 'SAMPLED_IMAGE'):
        base = '{ VK_DESCRIPTOR_TYPE_' + kind + ', RSX_MAX_TEXTURES'
        replace(base + ' },', base + ' + MCLA_VERTEX_SLOTS },', 2)
        replace(base + ' * VK_EB_MAX_SETS },',
                '{ VK_DESCRIPTOR_TYPE_' + kind + ', (RSX_MAX_TEXTURES + MCLA_VERTEX_SLOTS) * VK_EB_MAX_SETS },')
    section('    (void)user; (void)textures; (void)samplers;', '\n}',
            '    (void)user;\n    mcla_vertex_bind(textures, samplers, mask);',
            'static void vk_eng_bind_vertex_textures(void* user,')
    replace('VkWriteDescriptorSet w[3 + RSX_MAX_TEXTURES];',
            'VkWriteDescriptorSet w[3 + RSX_MAX_TEXTURES + MCLA_VERTEX_DESCRIPTORS];')
    replace('    pvkUpdateDescriptorSets(s_vk.device, n, w, 0, NULL);', '''
    VkDescriptorImageInfo vertex_info[MCLA_VERTEX_DESCRIPTORS];
    for (u32 i = 0; i < MCLA_VERTEX_SLOTS; ++i) {
        if (!(P->vertex_images & (1 << i))) continue;
        const VkImageView image = vk_eng_sample_view(mcla_vertex_textures[i], 0);
        const VkSampler sampler = image ? vk_eng_sampler(&mcla_vertex_samplers[i]) : s_vk.sampler;
        vertex_info[i*2] = (VkDescriptorImageInfo){
            VK_NULL_HANDLE, image ? image : dummy_2d, VK_IMAGE_LAYOUT_GENERAL };
        vertex_info[i*2+1] = (VkDescriptorImageInfo){sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
        w[n++] = (VkWriteDescriptorSet){
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set,
            .dstBinding = MCLA_VERTEX_IMAGES + i, .descriptorCount = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, .pImageInfo = &vertex_info[i*2] };
        w[n++] = (VkWriteDescriptorSet){
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set,
            .dstBinding = MCLA_VERTEX_SAMPLERS + i, .descriptorCount = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER, .pImageInfo = &vertex_info[i*2+1] };
    }
    pvkUpdateDescriptorSets(s_vk.device, n, w, 0, NULL);''')
    replace('    if (vk_eng_translate(ps_hlsl,', '''    P->logical_position = mcla_display_adjust_position(&ps_hlsl);
    if (vk_eng_translate(ps_hlsl,''')
    for layout in ('s_g.set_layout', 's_e2.split_layout'):
        following(f'.setLayoutCount = 1, .pSetLayouts = &{layout} }};',
                  '''    const VkPushConstantRange logical = { VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16 };
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &logical;''')

    # Device negotiation and sampler policy. Preserve the caller's point
    # sampling, shadow comparisons and single-level image parameters.
    following('pvkGetPhysicalDeviceFeatures(s_vk.phys, &have);',
              '    mcla_display_features(s_vk.phys, pvkGetPhysicalDeviceProperties, &have, &want);')
    replace('if (pvkCreateSampler(s_vk.device, &sci, NULL, &smp)',
            'mcla_display_sampler(&sci);\n    if (pvkCreateSampler(s_vk.device, &sci, NULL, &smp)',
            2)
    # Win32. Retain the SDK's live F11/Alt+Enter and swapchain resize handling.
    section('    RECT wr = { 0, 0, (LONG)s_vk.width', '    s_vk.windowed = 1;',
            '''    s_vk.window = mcla_display_window(wc.lpszClassName, title);
''', 'static void vk_window_open(const char* title)')
    replace('if (vk_env_on("PS3RECOMP_FULLSCREEN") || vk_env_on("PS3RECOMP_VK_FULLSCREEN"))\n        vk_window_set_fullscreen(1);',
            'if (mcla_display_fullscreen()) vk_window_set_fullscreen(1);')
    replace('    case WM_SIZE:', '''    case WM_DPICHANGED:
        if (!s_vk.fullscreen && lp) {
            const RECT* r = (const RECT*)lp;
            SetWindowPos(hwnd, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top,
                         SWP_NOACTIVATE | SWP_NOZORDER);
        }
        return 0;
    case WM_ACTIVATEAPP:
        if (s_vk.fullscreen && mcla_display_exclusive()) s_vk_resized = 1;
        break;
    case WM_SIZE:''')
    replace('AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);',
            'AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, GetDpiForWindow(hwnd));')
    # The input subclass consumes bound Esc and closes the controls guide.
    # A held key must not close the game on the next repeat after dismissal.
    replace('if (wp == VK_ESCAPE) { s_vk.window_closed = 1; return 0; }',
            'if (wp == VK_ESCAPE && !(lp & (1 << 30))) { s_vk.window_closed = 1; return 0; }')
    replace('    case WM_SYSKEYDOWN:   /* Alt+Enter */', '''    case WM_SYSKEYDOWN:
        if (wp == VK_F4 && (lp & (1 << 29))) { s_vk.window_closed = 1; return 0; }''')
    replace('ci.enabledExtensionCount   = s_vk.inst_ext_count;',
            '''s_vk.inst_ext_count += mcla_display_extensions(pvkGetInstanceProcAddr,
            s_vk.inst_exts + s_vk.inst_ext_count);
        ci.enabledExtensionCount = s_vk.inst_ext_count;''')
    replace('static const char* dev_exts[] = { VK_KHR_SWAPCHAIN_EXTENSION_NAME };',
            '''static const char* dev_exts[] = { VK_KHR_SWAPCHAIN_EXTENSION_NAME, VK_EXT_FULL_SCREEN_EXCLUSIVE_EXTENSION_NAME };
    const u32 window_extensions = mcla_display_exclusive() &&
        vk_has_device_extension(s_vk.phys, VK_EXT_FULL_SCREEN_EXCLUSIVE_EXTENSION_NAME) ? 2u : 1u;''')
    replace('.enabledExtensionCount = s_vk.windowed ? 1u : 0u,',
            '.enabledExtensionCount = s_vk.windowed ? window_extensions : 0u,')
    replace('pvkCreateSwapchainKHR(s_vk.device, &sci, NULL, &sc)',
            '''mcla_display_swapchain(s_vk.instance, pvkGetInstanceProcAddr, s_vk.phys, s_vk.device,
                            pvkGetDeviceProcAddr, s_vk.window, s_vk.fullscreen, &sci, &sc)''')
    replace('r == VK_ERROR_OUT_OF_DATE_KHR', 'mcla_display_outdated(r)', 6)
    # The swapchain clear covers the entire image, including the blit area.
    # Only the letterboxed path needs this write-after-write dependency.
    section('        /* The bars.', '        static const VkClearColorValue black',
            '', 'static void vk_record_window_blit(VkCommandBuffer cb, u32 idx)\n{')
    following('&b.subresourceRange);', '''        b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        pvkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                              0, 0, NULL, 0, NULL, 1, &b);''')
    replace('1, &blit, VK_FILTER_LINEAR);', '1, &blit, mcla_display_filter());')
    following('if (vk_create_render_pass()) return -1;',
              '    mcla_display_prepare(s_vk.device, pvkGetDeviceProcAddr, s_vk.color.view, VK_PRESENT_SLOTS);')
    replace('        vk_destroy_image(&s_vk.color);',
            '        mcla_display_release();\n        vk_destroy_image(&s_vk.color);')
    replace('            pvkCmdBlitImage(cb, o->im.img, VK_IMAGE_LAYOUT_GENERAL,',
            '''            if (!mcla_display_present(cb, s_vk.present_slot, o->im.view, s_vk.color.img, &blit))
                pvkCmdBlitImage(cb, o->im.img, VK_IMAGE_LAYOUT_GENERAL,''')
    replace('                                                                        : VK_FILTER_LINEAR);',
            '                                                                        : mcla_display_filter());')
    section('    pvkCmdSetViewport(s_vk.cmd, 0, 1, &vp);', '    pvkCmdBindDescriptorSets(',
            '''    mcla_vk_dynamic(&vp, &sc, s_e2.stencil_ref & 0xffu, s_e2.blend_color,
                    s_e2.depth_bounds, s_e2.depth_bias);
''', 'static void vk_eng_draw(')
    replace('''        pvkCmdBindIndexBuffer(s_vk.cmd, ibuf, ioff, VK_INDEX_TYPE_UINT32);
        pvkCmdDrawIndexed(s_vk.cmd, index_count, 1, 0, 0, 0);''',
            '''        mcla_vk_indexed(ibuf, ioff, index_count);''')
    return text


if __name__ == '__main__':
    src, dest = map(Path, sys.argv[1:3])
    capacity = int(sys.argv[3]) if len(sys.argv) > 3 else 3072
    source = f'#define RSX_DRAW_ENGINE_TEXTURE_CACHE {capacity}\n'
    data = (source + generate(src.read_text(encoding='utf-8'))).encode('utf-8')
    dest.parent.mkdir(parents=True, exist_ok=True)
    if not dest.exists() or dest.read_bytes() != data:
        dest.write_bytes(data)
