"""Adjust a private draw engine copy for the game's surface and pass usage."""
from pathlib import Path
import re
import sys


def generate(text: str) -> str:
    def replace(anchor, replacement):
        nonlocal text
        if text.count(anchor) != 1:
            raise ValueError(f"Unexpected draw engine at {anchor!r}")
        text = text.replace(anchor, replacement)

    # The title alone has more than 64 distinct targets live. Keep the
    # original least-recently-used policy, including its frame grace period.
    replace('#define ENG_MAX_SURFACES   64', '#define ENG_MAX_SURFACES   256')
    replace('#define ENG_MAX_ZDEPTHS    64', '#define ENG_MAX_ZDEPTHS    128')
    replace('static void dc_fetch(const rsx_vertex_layout_plan* layout, int allow_remap)',
            '#include "vertex.h"\nextern int mcla_gpu_input(void);\nstatic void dc_fetch(rsx_vertex_layout_plan* layout, int allow_remap)')
    replace('    if (dc.n_idx && dc.fetch_ok) {',
            '    int short_indices = 0;\n    if (dc.n_idx && dc.fetch_ok) {')
    replace('        rsx_dsp_get_index_array(&g.rsx, &ia);',
            '        rsx_dsp_get_index_array(&g.rsx, &ia);\n        short_indices = !ia.is_u32 && !dc.n_arr;')
    # A single nonindexed run supplies consecutive IDs, all unique.
    replace('if (allow_remap && dc.n_refs > 1) {',
            'if (allow_remap && dc.n_refs > 1 && (dc.n_idx || dc.n_arr!=1)) {')
    replace('rsx_vertex_remap_build(&dc.ref_remap, dc.refs, dc.n_refs, &unique)',
            'mcla_vertex_remap(&dc.ref_remap, dc.refs, dc.n_refs, &unique, short_indices)')
    replace('rsx_vertex_fetch_many(&dc.fetch_plan,', 'mcla_vertex_fetch(&dc.fetch_plan,')
    # Allocate for the full-width fallback first. Keep the plan unchanged
    # until every vertex is converted so a late reject can restart safely.
    replace('    if (!mcla_vertex_fetch(&dc.fetch_plan,', r'''
    const u32 bytes=mcla_gpu_input() && dc.n_refs && layout->stride
        ? mcla_vertex_compact(&dc.fetch_plan,dc.refs,dc.n_refs,dc.verts) : 0;
    if (bytes) {
        static int trace=-1;
        if (trace<0) trace=getenv("MCLA_RSX_TRACE")!=NULL;
        if (trace) {
            static u64 draws,verts,saved;
            ++draws;
            verts+=dc.n_refs;
            saved+=(u64)(layout->stride-bytes)*dc.n_refs;
            if (!(draws%100000))
                fprintf(stderr,"[gpu-input] draws=%llu vertices=%llu bytes_saved=%llu\n",
                        (unsigned long long)draws,(unsigned long long)verts,(unsigned long long)saved);
        }
        layout->stride=bytes;
    } else if (!mcla_vertex_fetch(&dc.fetch_plan,''')
    # All compact layouts have a packed 11/11/10 normal in input 2.
    # Shader text, stride and layout mask all participate in cache keys.
    replace('        if (vi > 0 && ucp && rsx_vp_apply_user_clip(', r'''
        if (vi>0 && layout->stride < layout->count*16u &&
            !mcla_normal_input(s_vs_hlsl,sizeof s_vs_hlsl)) {
            fprintf(stderr,"[fatal] Unsupported compact vertex declaration\n");
            vi=-1;
        }
        if (vi > 0 && ucp && rsx_vp_apply_user_clip(''')
    replace('static u32 eng_pipeline_get(const rsx_vertex_layout_plan* layout,',
            '#include "normal_input.h"\nstatic u32 eng_pipeline_get(const rsx_vertex_layout_plan* layout,')
    # The 3K-slot working set needs an address index. Preserve the SDK's
    # revalidation and eviction policy after selecting the resident slot.
    replace('static u32 eng_texture_slot(u32 location,',
            '#include "draw_texture.h"\n\nstatic u32 eng_texture_slot(u32 location,')
    # Move the resident lookup ahead of mip layout. Only cache the byte
    # count, which depends solely on the fields matched by the lookup.
    # Every content re-check and upload retains its SDK ordering.
    replace('} eng_texture;', '    u32 mcla_span;\n} eng_texture;')
    begin = text.index('    const u32 span = depth > 1 ? eng_texture_span_3d(')
    old = text.index('    /* A scene binds the same few hundred textures',begin)
    end = text.index('    if (hit) {', old)
    if end - old > 2300 or old - begin > 400:
        raise ValueError("Unexpected texture lookup")
    text = text[:begin] + r'''    eng_texture* hit = mcla_texture_lookup(location, offset, fmt, w, h,
                                                     levels, pitch, cube, remap, depth);
    u32 span;
    if (hit && mcla_bindings.mode==1) span=hit->mcla_span;
    else {
        span=depth>1 ? eng_texture_span_3d(fmt,w,h,depth,levels,pitch)
                     : eng_texture_span(fmt,w,h,levels,pitch,cube);
        if (hit && mcla_bindings.mode==2 && span!=hit->mcla_span) {
            fprintf(stderr,"[fatal] RSX mip extent mismatch\n");
            abort();
        }
        if (!span) return 0;
    }
''' + text[end:]
    replace('    e.last_hash_frame = g.frames;',
            '    e.mcla_span=span;\n    e.last_hash_frame = g.frames;')
    replace('if (e.handle || !evicted) g.textures[index] = e;',
            'if (e.handle || !evicted) mcla_texture_insert(index, &e);')
    replace('static u32 eng_pipeline_get(const rsx_vertex_layout_plan* layout,',
            '#include "draw_program.h"\nstatic u32 eng_pipeline_get(const rsx_vertex_layout_plan* layout,')
    replace('    const u32 sampled_units = fixed ? 0 : rsx_fp_texture_units(fp_uc, fp_size);',
            '''    mcla_fp_info* memo=fixed ? NULL : mcla_fp_lookup(fp_uc,fp_size);
    const u32 sampled_units=memo ? memo->sampled : fixed ? 0 : rsx_fp_texture_units(fp_uc,fp_size);''')
    for kind in ('gamma', 'expand'):
        reference = f'rsx_fp_texture_{kind}_units(fp_uc, fp_size, {kind}_masks)'
        replace(f'    const u32 {kind}_units = fixed ? 0 : {reference};',
                f'''    const u32 {kind}_units = memo ? memo->{kind} & mcla_fp_enabled({kind}_masks) :
        fixed ? 0 : {reference};
    if (memo && mcla_fp_mode==2 && ({kind}_units!={reference} ||
        sampled_units!=rsx_fp_texture_units(fp_uc,fp_size))) {{
        fprintf(stderr,"[display] Fragment sampler mask mismatch\\n");
        abort();
    }}''')
    replace('        key = rsx_fp_structural_hash(fp_uc, fp_size, key);',
            '        key = mcla_fp_key(memo,fp_uc,fp_size,key);')
    replace('    u32 feedback;', '    u32 level_copy[RSX_BE_MAX_TEXTURES];\n    u32 feedback;')
    # The shadow pass uses a depth attachment and leaves pitch 64 and address
    # zero in the disabled colour registers. Never let its dummy attachment
    # evict an actual scanout image stored at guest local address zero.
    replace('const void* seed = eng_surface_seed(location, offset, want_w, want_h,',
            'const void* seed = location == ~0u ? NULL : eng_surface_seed(location, offset, want_w, want_h,')
    replace('    const u32 first = eng_surface_get(sf.color_location[sel], sf.color_offset[sel],',
            '''    const int depth_only = sf.color_target == 0;
    const u32 first = eng_surface_get(depth_only ? ~0u : sf.color_location[sel],
                                      depth_only ? sf.zeta_offset : sf.color_offset[sel],''')
    replace('        if (z->conv) g.be->texture_release(g.be->user, z->conv);',
            '        if (z->conv && z->conv != tex) g.be->texture_release(g.be->user, z->conv);')
    replace('static u32 eng_surface_get(u32 location,',
            '#include "draw_mips.h"\nextern void mcla_vk_depth_extent(u32, u32);\n\nstatic u32 eng_surface_get(u32 location,')
    replace('        const u32 handle = g.zdepths[zslot].handle;',
            '''        const u32 handle = g.zdepths[zslot].handle;
        mcla_vk_depth_extent(handle, g.surfaces[targets[0]].handle);''')
    replace('    s->feedback_pass = 0;', '    mcla_release_levels(s);\n    s->feedback_pass = 0;')
    replace('        if (g.surfaces[i].feedback)',
            '        mcla_release_levels(&g.surfaces[i]);\n        if (g.surfaces[i].feedback)')
    replace('        if (own && zsrc < 0 && g.be->color_snapshot) {',
            '''        if (surface_at >= 0 && zsrc < 0 &&
            (t.mipmaps > 1 || t.width < g.surfaces[surface_at].w ||
             t.height < g.surfaces[surface_at].h)) {
            const u32 combined = mcla_sample_levels(&g.surfaces[surface_at], &t, u);
            if (combined) { textures[u] = combined; continue; }
        }
        if (own && zsrc < 0 && g.be->color_snapshot) {''')

    replace('#include "draw_mips.h"', '#include "draw_bindings.h"\n#include "draw_mips.h"')
    for target in ('s', 'z'):
        marker=f'    {target}->location = location; {target}->offset = offset;'
        replace(marker,marker+'\n    mcla_bindings.targets[mcla_target_bucket(location,offset)]=1;')
    for kind in ('surfaces','zdepths'):
        marker=f'i < g.n_{kind} && !compressed'
        replace(marker,f'i < g.n_{kind} && may_alias')
    marker='                               base_fmt == RSX_TEX_FMT_DXT45;'
    replace(marker,marker+'\n        const int may_alias=!compressed && mcla_target_possible(t.location,t.offset);')
    marker='        g.decoded_textures_valid |= 1u << unit;'
    replace(marker,marker+'''
        if (mcla_bindings.mode) mcla_binding_decode(unit,&g.decoded_textures[unit]);''')
    replace('    const u32 cube_mask = eng_cube_mask();',r'''    const int bindings=mcla_bindings.mode;
    if (bindings) {
        u32 pending=(~g.decoded_textures_valid) & ((1u<<RSX_DSP_NUM_TEXTURES)-1u);
        for (;pending;pending&=pending-1) {
            rsx_dsp_texture decoded;
            eng_get_texture((u32)__builtin_ctz(pending),&decoded);
        }
    }
    const u32 cube_mask=bindings ? mcla_bindings.cube : eng_cube_mask();''')
    replace('    const u32 vol_mask = eng_volume_mask();',r'''    const u32 vol_mask=bindings ?
        (g.be->texture_create_3d && g.be->texture_upload_3d ? mcla_bindings.volume : 0) :
        eng_volume_mask();''')
    for kind in ('gamma','expand'):
        marker=f'    u8 {kind}_masks[RSX_DSP_NUM_TEXTURES] = {{0}};\n    if (!fixed) for'
        replace(marker,f'''    u8 {kind}_masks[RSX_DSP_NUM_TEXTURES] = {{0}};
    if (!fixed && bindings) memcpy({kind}_masks,mcla_bindings.{kind},sizeof {kind}_masks);
    else if (!fixed) for''')
    replace('    const u32 unnorm_mask = eng_unnorm_units(unnorm_dim) &',
            r'''    u32 unnorm_bits;
    if (bindings) {
        unnorm_bits=mcla_bindings.unnorm;
        memcpy(unnorm_dim,mcla_bindings.dimensions,sizeof unnorm_dim);
    } else unnorm_bits=eng_unnorm_units(unnorm_dim);
    if (bindings==2) {
        u32 dims[RSX_DSP_NUM_TEXTURES][3];
        int bad=cube_mask!=eng_cube_mask() || vol_mask!=eng_volume_mask() ||
            unnorm_bits!=eng_unnorm_units(dims) || memcmp(dims,unnorm_dim,sizeof dims);
        for (u32 u=0;u<RSX_DSP_NUM_TEXTURES && !bad;++u) {
            rsx_dsp_texture t;
            rsx_dsp_get_texture(&g.rsx,u,&t);
            bad=(t.enabled ? rsx_texture_gamma_mask(t.format,t.remap,t.filter,t.wrap) : 0)!=mcla_bindings.gamma[u] ||
                (t.enabled ? rsx_texture_expand_mask(t.format,t.remap,t.filter,t.wrap) : 0)!=mcla_bindings.expand[u];
        }
        if (bad) { fprintf(stderr,"[fatal] RSX texture mask mismatch\n"); abort(); }
    }
    const u32 unnorm_mask = unnorm_bits &''')
    replace('    g.decoded_textures_valid = 0;', '    mcla_bindings_init();\n    g.decoded_textures_valid = 0;')

    # A threshold on draw count alone would capture the studio logos.
    replace('static int pd_capturing(void)\n{', '''static u32 mcla_first_capture;
static int pd_capturing(void)
{''')
    replace('s_pd.dir = getenv("RSX_ENGINE_PASS_DUMP");',
            '''s_pd.dir = getenv("RSX_ENGINE_PASS_DUMP");
        const char* first = getenv("RSX_ENGINE_PASS_DUMP_FROM_FRAME");
        mcla_first_capture = first ? (u32)strtoul(first, NULL, 0) : 0;''')
    replace('s_pd.state == 1 && s_pd.after_s &&',
            's_pd.state == 1 && g.frames >= mcla_first_capture && s_pd.after_s &&')
    replace('s_pd.state == 1 && !s_pd.after_s &&',
            's_pd.state == 1 && g.frames + 1 >= mcla_first_capture && !s_pd.after_s &&')
    start = text.index('static void sink_end(void* user,')
    stop = text.index('static void sink_clear(void* user,', start)
    portions = text[start:stop].split('return;')
    if len(portions) != 15:
        raise ValueError("Unexpected draw rejection paths")
    traced = '#include "draw_trace.h"\n\n' + portions[0]
    for i, part in enumerate(portions[1:]):
        traced += f'{{ mcla_trace_drop({i}); return; }}' + part
    text = text[:start] + traced + text[stop:]
    replace('    if (!g.ready || !dc.n_packets || !dc.fetch_ok)',
            '    if (mcla_period) ++mcla_trace.packets;\n    if (!g.ready || !dc.n_packets || !dc.fetch_ok)')
    replace('    const u32 uploaded = indexed ? dc.n_verts : n_draw;',
            '''    const u32 uploaded = indexed ? dc.n_verts : n_draw;
    mcla_trace_draw(pipeline, &rs, &sf, tex_mask, textures, uploaded, indexed ? n_draw : 0);''')
    replace('    pd_present(target);', '    mcla_trace_present();\n    pd_present(target);')
    replace('    sink.begin            = sink_begin;',
            '    mcla_texture_reset();\n    mcla_trace_init();\n    sink.begin            = sink_begin;')
    for stage, anchor in enumerate(('    if (mcla_period) ++mcla_trace.packets;',
                                    '    rsx_vertex_layout_plan layout;\n    eng_vertex_layout(&layout);',
                                    '    int pipeline_is_fixed = 1;',
                                    '    if (fp_hash && eng_debug_fp(fp_hash, pipeline))',
                                    '    if (indexed) {\n        if (!dc_reserve_indices(n_draw))',
                                    '    g.be->draw(g.be->user, topology, dc.verts, uploaded, layout.stride,',
                                    '    if (!pipeline_is_fixed) g.guest_draws++;')):
        at = text.index(anchor, text.index('static void sink_end(void* user,'))
        text = text[:at] + f'    if (mcla_period) mcla_trace_stage({stage});\n' + text[at:]
    # Transfer a complete draw by ownership, including the converted
    # vertices and both uniform blocks. The producer can decode the next
    # draw while the device worker records the preceding one.
    replace('} dc;', '} dc;\n#include "draw_queue.h"')
    replace('    g.ready = 1;', '    g.ready = 1;\n    mcla_draw_open();')
    replace('void rsx_draw_engine_shutdown(void)\n{',
            'void rsx_draw_engine_shutdown(void)\n{\n    mcla_draw_close();')
    start=text.index('    g.be->bind_targets(g.be->user, handles,')
    end=text.index('    /* Dynamic,', start)
    text=text[:start]+'''    mcla_draw_packet* packet=mcla_draw_begin();
    packet->count=n_targets;
    memcpy(packet->colors,handles,n_targets*sizeof(u32));
    packet->pipeline=pipeline;
    packet->depth=depth_handle;
    packet->fp_bytes=fp_bytes;
    packet->mask=tex_mask;
    packet->vs_mask=vtex_mask;
    memcpy(packet->textures,textures,sizeof textures);
    memcpy(packet->samplers,samplers,sizeof samplers);
    memcpy(packet->vs_images,vtextures,sizeof vtextures);
    memcpy(packet->vs_samplers,vsamplers,sizeof vsamplers);
    packet->w=W; packet->h=H;
    eng_scissor_rect(&sf, g.surfaces[target].w, g.surfaces[target].h, packet->sc);
'''+text[end:]
    replace('g.be->set_stencil_ref(g.be->user,\n                          rsx_dsp_reg(&g.rsx, M_STENCIL_FUNC_REF) & 0xFFu);',
            'packet->stencil=rsx_dsp_reg(&g.rsx, M_STENCIL_FUNC_REF)&0xFFu;')
    replace('g.be->set_depth_bounds(g.be->user, fmin, fmax);',
            'packet->lo=fmin; packet->hi=fmax;')
    replace('g.be->set_blend_color(g.be->user, k);',
            'memcpy(packet->blend,k,sizeof k);')
    start=text.index('        g.be->set_depth_bias(g.be->user, slope, units,')
    end=text.index(';', start)+1
    text=text[:start]+'''        packet->slope=slope; packet->units=units;
        packet->bits=sf.depth_format==1u ? 16u : 24u;'''+text[end:]
    replace('''    g.be->draw(g.be->user, topology, dc.verts, uploaded, layout.stride,
               indexed ? g.indices : NULL, indexed ? n_draw : 0);''',
            '''    packet->topology=topology;
    packet->verts=uploaded;
    packet->stride=layout.stride;
    packet->elements=indexed ? n_draw : 0;
    mcla_draw_commit(packet);''')
    # The backend uses RGBA for fixed-point color targets. The clear word
    # still follows the guest surface format. Reading a white 565 mask as
    # ARGB would set red to zero and remove diffuse lighting at night.
    replace('        const float rgba[4] = {', '        float rgba[4] = {')
    start = text.index('        const u32 c = rsx_dsp_clear_color(&g.rsx);')
    end = text.index('        };', start) + len('        };')
    if 'float rgba[4]' not in text[start:end] or end - start > 440:
        raise ValueError("Unexpected surface clear conversion")
    text = text[:end] + r"""
        if (sf.color_format == 3u) {  /* CELL_GCM_SURFACE_R5G6B5 */
            rgba[0] = (float)((c >> 11) & 31u) / 31.0f;
            rgba[1] = (float)((c >> 5) & 63u) / 63.0f;
            rgba[2] = (float)(c & 31u) / 31.0f;
            rgba[3] = 1.0f;
        }""" + text[end:]
    # The second scene clear places opaque-looking grey in the unused
    # margins of the GPS overview. Keep the initial black there. The
    # viewport and subsequent world draws still span the whole display.
    replace('            const int part = eng_clear_rect(&sf, s->w, s->h, rc);', r"""
            int part = eng_clear_rect(&sf, s->w, s->h, rc);
            if (part == 1 && n_targets == 1 && s->offset == 0x00710000u &&
                s->w == 1920 && s->h == 704 && sf.color_format == 16 &&
                sf.zeta_offset == 0x01f80000u && g.be->clear_color_rect) {
                extern u32 mcla_display_scene_inset(void);
                static u64 black_pass;
                if (c == 0 && mask == 0xf3u) black_pass = g.pass_serial;
                else if (c == 0x007f7f7fu && mask == 0xf0u &&
                         black_pass && black_pass == g.pass_serial) {
                    const u32 inset = mcla_display_scene_inset();
                    if (inset) {
                        rc[0] = inset;
                        rc[2] -= 2 * inset;
                        part = 2;
                    }
                    black_pass = 0;
                }
            }""")
    # Target clears, feedback, uploads, pipeline creation and presentation
    # all use the same backend. Acquire it before every direct invocation.
    text=re.sub(r'\bg\.be->(\w+)\(',r'(mcla_draw_sync(),g.be)->\1(',text)
    replace('        mcla_vk_depth_extent(handle,', '        mcla_draw_sync();\n        mcla_vk_depth_extent(handle,')
    view='(mcla_draw_sync(),g.be)->surface_view(g.be->user, '
    if text.count(view)!=3:
        raise ValueError("Unexpected surface view call sites")
    text=text.replace(view,'mcla_surface_view(')
    text=re.sub(r'\(mcla_draw_sync\(\),g\.be\)->((?:texture|color_target|depth_target)_release)\(',
                r'(mcla_draw_sync(),mcla_forget_views(),g.be)->\1(',text)
    # An unreferenced unit does not need a copy of its decoded descriptor.
    replace('    eng_pass_note(target_slots, n_targets);\n    for (u32 u = 0; u < RSX_BE_MAX_TEXTURES; u++) {',
            '    eng_pass_note(target_slots, n_targets);\n    for (u32 u = 0; u < RSX_BE_MAX_TEXTURES; u++) {\n        if (!(tex_used & (1u<<u))) continue;')
    marker='void rsx_draw_engine_set_display_buffer('
    replace(marker, r'''
#include "command.h"
void mcla_draw_packet_words(u32 first,const u8 *words,u32 count,int increment)
{
    if (!g.ready) return;
    if (increment) {
        static int verify=-1;
        static u32 sample;
        if (verify<0) {
            const char *flag=getenv("MCLA_RSX_PACKETS");
            verify=flag && !strcmp(flag,"verify");
        }
        // Sample the entire register file and all state, including write
        // counts and cursor progress, against the scalar implementation.
        if (verify && !(++sample % 1021)) {
            static rsx_dispatch shadow;
            memcpy(&shadow,&g.rsx,sizeof shadow);
            if (mcla_linear_upload(&g.rsx,first,words,count)) {
                for (u32 i=0;i<count;++i)
                    rsx_dispatch_method(&shadow,first+i*4,mcla_read_command(words+i*4));
                if (memcmp(&shadow,&g.rsx,sizeof shadow)) {
                    fprintf(stderr,"[fatal] RSX packet mismatch method=%x count=%u\n",first,count);
                    abort();
                }
                static int announced;
                if (!announced++) fprintf(stderr,"[display] checking bulk RSX state\n");
                return;
            }
        } else if (mcla_linear_upload(&g.rsx,first,words,count) ||
                   mcla_texture_words(&g.rsx, first, words, count, &g.decoded_textures_valid)) return;
    }
    for (u32 i=0;i<count;++i) {
        u32 method=first+(increment ? i*4 : 0);
        u32 value=mcla_read_command(words+i*4);
        eng_texture_decode_invalidate(method,value);
        rsx_dispatch_method(&g.rsx,method,value);
    }
}

'''+marker)
    return text


if __name__ == '__main__':
    src, dest = map(Path, sys.argv[1:3])
    capacity = int(sys.argv[3]) if len(sys.argv) > 3 else 3072
    source = f'#define RSX_DRAW_ENGINE_TEXTURE_CACHE {capacity}\n'
    data = (source + generate(src.read_text(encoding='utf-8'))).encode('utf-8')
    dest.parent.mkdir(parents=True, exist_ok=True)
    if not dest.exists() or dest.read_bytes() != data:
        dest.write_bytes(data)
