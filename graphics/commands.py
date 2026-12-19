"""Route contiguous graphics packets to the installed draw engine."""
from pathlib import Path
import sys


def guard_flip_request(text: str) -> str:
    # A reset can already have left status WAITING. If the video tick
    # consumes the direct flip before the request sequence advances, the
    # callback rejects that older sequence and the guest waits forever.
    # Publish both under the same lock cellGcmTickFlip already takes.
    begin = text.index('static s32 gcm_flip_request(')
    end = text.index('\n}', begin)
    body = text[begin:end]
    marker = '        s_flip_direct_pending = 1;\n'
    advance = '    s_flip_req_seq++;\n'
    if body.count(marker) != 1 or body.count(advance) != 1 or not (
            body.index('if (!in_fifo)') < body.index(marker) < body.index('FLIP_LOCK();')
            < body.index(advance) < body.index('FLIP_UNLOCK();')):
        raise ValueError("Unexpected direct flip request layout")
    body = body.replace(marker, '').replace(
        advance, advance + '    if (!in_fifo) s_flip_direct_pending = 1;\n')
    return text[:begin] + body + text[end:]


def fifo(text: str) -> str:
    def inject(anchor, code):
        nonlocal text
        if text.count(anchor)!=1:
            raise ValueError(f"Unexpected FIFO source at {anchor}")
        text=text.replace(anchor,code+anchor)
    inject("#define GCM_FLIP_MARKER 0xFEAD0100u", '#include "staged_flip.h"\n')
    inject("static int gcm_word_diag(void)", r"""
#include "rsx_publish.h"
static inline u32 mcla_fifo_read(u32 ea)
{
    return mcla_ring_span(ea, 4) ? mcla_ring_read(vm_base + ea) : vm_read32(ea);
}
""")
    # NOP scanning can also be the first read to observe a published hole.
    for read in ("\n        u32 w = vm_read32(ea);", "budget > 0 && !vm_read32(nea)"):
        if text.count(read) != 1:
            raise ValueError("Unexpected FIFO command read")
        text = text.replace(read, read.replace('vm_read32', 'mcla_fifo_read'))
    inject("    if (!gcm_ctx_room(ctx, 8)) return 0;", r'''
    // A direct request here can publish before the mini-map composite.
    // Queue the marker in the stream that carries the last HUD draws.
    if (ctx == 0x00ddc2b0u) {
        const u32 at = vm_read32(ctx + 8);
        if (mcla_flip_slot(ctx, vm_read32(ctx + 12), vm_read32(ctx), vm_read32(ctx + 4), at)) {
            vm_write32(at, GCM_FLIP_MARKER | mcla_flip_tag(bufferId));
            s_fifo_flips_queued++;
            vm_write32(ctx + 8, at + 4);
            return 1;
        }
    }
''')
    select = "gcm_set_current_display_buffer(w & 7u);"
    if text.count(select) != 1:
        raise ValueError("Unexpected FIFO flip decoder")
    text = text.replace(select, "gcm_set_current_display_buffer(mcla_flip_buffer(w));")
    inject("static int gcm_word_diag(void)",r'''
extern void mcla_draw_packet_words(u32 method, const u8* words, u32 count, int increment);
static int mcla_fifo_bulk_enabled(void)
{
    static int enabled=-1;
    if (enabled<0) {
        const char *flag=getenv("MCLA_RSX_PACKETS");
        enabled=(!flag || strcmp(flag,"0")) && !getenv("RSX_CONST_LOG") &&
                !getenv("GCM_SUBCH7") && !getenv("GCM_OBJDBG") && !getenv("GCM_SUBCH_GATE") &&
                !getenv("GCM_WORD_STATS") && !getenv("GCM_VAL_WATCH") &&
                !getenv("GCM_METHOD_HIST") && !getenv("RSX_LIVE_FEED_DBG") &&
                !rsx_live_draw_enabled();
    }
    return enabled;
}
''')
    inject("    const int wdiag = gcm_word_diag();",
           "    const int mcla_packets=mcla_fifo_bulk_enabled();\n")
    inject("            if (!wdiag && count && (subch == 0", r'''
            // Only NV4097 state without a second consumer. Leave the
            // control registers, reports, labels and page crossings to
            // the normal iterator, including their ordering side effects.
            if (mcla_packets && !legacy_state_live && count &&
                (subch==0 || (subch==1 && !s1_2d)) && method>=0x200u) {
                const u32 last=method+(type==0 ? 4u*(count-1) : 0);
                if (last<0x2000 && (last<0x1800 || method>0x1800) &&
                    (last<0x1d6c || method>0x1d74) &&
                    (s_fifo_getoff+4)/0x100000u==(s_fifo_getoff+count*4)/0x100000u) {
                    const u32 src=gcm_io2ea(s_fifo_getoff+4);
                    if (src) {
                        mcla_draw_packet_words(method,vm_base+src,count,type==0);
                        s_fifo_getoff+=4+count*4;
                        continue;
                    }
                }
            }
''')
    return guard_flip_request(text)


if __name__=="__main__":
    source,output=map(Path,sys.argv[1:])
    data=fifo(source.read_text(encoding="utf-8")).encode("utf-8")
    if not output.exists() or output.read_bytes()!=data:
        output.write_bytes(data)
