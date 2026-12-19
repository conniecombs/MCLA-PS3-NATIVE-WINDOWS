#pragma once
#include "rsx_vertex_compact.h"

#ifdef __cplusplus
extern "C" {
#endif

// Short indices from a single array share one base index for the whole draw.
int mcla_vertex_remap(rsx_vertex_remap*, rsx_vertex_ref*, u32 count, u32* unique, int shorts);
// Requires full-width output capacity. Return packed stride or zero to
// retry with mcla_vertex_fetch, overwriting any partially filled output.
u32 mcla_vertex_compact(const rsx_vertex_fetch_plan*, const rsx_vertex_ref*, u32 count, u8* dst);
int mcla_vertex_fetch(const rsx_vertex_fetch_plan*, const rsx_vertex_ref*, u32 count, u8* out);

#ifdef __cplusplus
}
#endif
