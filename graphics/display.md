# Vulkan display and draw engine

Include `graphics/display.cmake` after the SDK runtime and before `graphics/vk_shaders.cmake`. The Python scripts adapt private build copies of two SDK sources. The SDK checkout remains unchanged. Configure with `-DMCLA_DISPLAY=OFF` to bypass these changes.

## Configuration

The launcher selects the output width and height. These additional keys live in the `[display]` section of the INI at `MCLA_CONFIG`.

| Setting | Effect |
| --- | --- |
| `mode` | `windowed`, `borderless`, or `exclusive`. Exclusive requests Vulkan fullscreen ownership. Unsupported or inactive windows can fall back to borderless. |
| `monitor` | 0 selects the primary display. Other numbers select enumerated monitors. |
| `vsync` | 1 requests FIFO presentation. The host checks available presentation modes. |
| `record_thread` | 1 lets a dedicated thread record Vulkan draws. Resource changes, presentation and shutdown wait for outstanding draws. Defaults to 0. |
| `gpu_vertex_fetch` | 1 uses compact vertex streams on devices that support all required formats. Defaults to 0. |
| `wide` | 0 preserves the guest aspect. 1 fills the output and requires the corresponding game camera adjustment. |
| `hud` | `stretch`, `left`, `center`, or `right`. Anchoring uses render state to identify probable interface draws and may affect other blended passes. |
| `render_scale` | 25 through 200 percent of output resolution, default 100. |
| `scale_targets` | 1 scales recognized render targets. 0 retains guest dimensions. |
| `scene_targets` | Handles the 960 by 704 scene, its smaller passes and double-width sample surfaces. Enabled automatically when resizing. |
| `scene_samples` | 2 retains the horizontal sample grid. 1 reduces its width. |
| `af` | 0 preserves guest filtering. Values up to 16 request device-limited anisotropy on eligible samplers. |
| `filter`, `sharpen` | `linear`, `nearest`, or `lanczos` and optional sharpening from 0 to 100. |

Resizing adjusts the output window. Internal target allocation follows the configured resolution. Guest addresses, viewport coordinates and row pitches stay in guest units.

## Ultrawide GPS and command timing

The GPS projects its icons with the current camera. The renderer leaves the stencil-enabled, depth-disabled marker pass at full width. The speedometer, mini-map and controller strip still use the selected HUD anchor. In a replay at 3440 × 1440, the player arrow, active target and four pumps were within one pixel of the positions measured at 2560 × 1440 plus the 440-pixel offset.

A gray scene clear follows a black clear on the 1920 × 704 scene surface. On ultrawide outputs the second clear now covers the original 16:9 area only when both clears target the same pass. This leaves dark margins beyond the map without resizing the city viewport. Other screen ratios and alternate map zooms still need testing.

Geometry workers initially leave a self-jump where the command reader must wait. A multiword transfer replacing that jump now copies its payload before releasing the aligned first word. The reader uses an acquire load on the mapped command page. Ordinary transfers outside that page and transfers involving reserved lines retain the SDK behavior. The host also asks Windows to honor the process's existing 1 ms timing request while hidden. Timings from runs with rejected DMA transfers are invalid.

## Graphics checks on BLUS30442 01.06

The game builds display commands in CPU memory before transferring them to the graphics queue. The FIFO adapter recognizes the staged context and reserves aligned payload bits for the display buffer ID. This keeps the frame flip behind the final mini-map draws. The adapter checks the callback, slot, cursor and reserved space before writing. Ordinary mapped command buffers keep their original format.

The game also uses a 1280 × 1280 depth buffer with the 1280 × 720 display surface. At higher resolutions the allocation must cover the scaled image so that the depth clear and the subsequent mission panel draw use the same attachment. The guest dimensions stay unchanged. A separate transfer barrier orders the full swapchain clear before a letterboxed window blit.

For a 3440 × 1440 monitor the trial used 100 percent scale, `wide=1`, `hud=center`, `af=16`, `scene_samples=2` and stock 30 FPS timing. The two samples form a horizontal grid in the scene pass. The HUD heuristic now includes the depth-tested source-over gauges. The December 19 test covered the full GPS overview and mission menu. Other menus remain unverified. Revert to `wide=0` and a 16:9 resolution if alignment is wrong.

## Where geometry runs

The CPU executes the translated SPU jobs. These jobs also fill command buffers, write shared memory and signal completion to other game threads. The draw engine collects the completed vertex data in host-owned buffers so the game can reuse its memory.

For five common scene layouts, `gpu_vertex_fetch=1` passes the GPU a float3 position, a packed 11/11/10 normal, optional byte colors and half-precision texture coordinates. Vulkan expands the colors and texture coordinates. The vertex shader sign-extends and scales the normal without clamping its negative endpoint. Vertex strides of 48, 64, 80 and 96 bytes become 20, 24, 32 and 40 bytes respectively. This uses the existing upload ring and draw call. It requires no separate compute dispatch or readback.

The CPU still validates spans, adjusts byte order and handles subnormal half values. Unsupported formats, unusual attribute frequencies, NaN payloads and out-of-range spans fall back to the full-width path. The device probe, shader key, pipeline stride and on-disk recipe guard keep incompatible layouts separate.

## Diagnostics and fallback

- `MCLA_RSX_TRACE=20` reports sampled frame counters and host timings every 20 frames. A zero interval disables reporting.
- `MCLA_GPU_VERTEX=0` and `MCLA_VK_RECORD=0` override the corresponding INI options. Use one at a time to isolate rendering issues. With tracing enabled, `[gpu-input]` reports cumulative compact draws, vertices and avoided bytes compared with the float4 stream. Counts include loading and menu draws.
- `MCLA_RSX_BINDINGS=verify` compares cached binding data, texture spans and view IDs against the backend. `MCLA_RSX_BINDINGS=0` selects the reference checks. `MCLA_VK_STATE=0` disables redundant state suppression.
- `MCLA_VK_ASYNC=1` allows a second command and upload ring protected by a fence. It requires extra mapped memory. A failed allocation keeps synchronous operation.
- `MCLA_VK_MERGE_PASSES=0` separates consecutive draws. `MCLA_VK_RETIRE=0` restores immediate texture destruction. Deferred release is bounded at 128 images and 64 MiB.
- `MCLA_RSX_VERTEX=0` selects SDK vertex conversion and index compaction. `MCLA_RSX_MIP_VIEWS=0` disables render-target mip assembly.
- `-DMCLA_TEXTURE_CACHE=3072` is the default build-time guest texture capacity. Lowering it to 256 exercises texture eviction in the display test.

## Checks

Configure with `-DMCLA_SHADER_TESTS=ON`, build `mcla_vk_tests` and run `ctest --test-dir <build> -R mcla.vulkan --output-on-failure`. See [shader cache checks](vk_shaders.md) for driver and shader replay.

Headless tests cover 4K edges, scene and depth dimensions, scissored clears, disabled colour targets, depth conversion, vertex texture reads, mip feedback, indexed geometry, texture streaming, filtering and aspect preservation. The RGB565 clear test checks six packed colors through Vulkan readback. White must include a full red channel because the nighttime road shader uses it as a light mask. The new packed vertex path and RGB565 checks ran on an RTX 5090. Earlier tests also ran on integrated AMD Radeon graphics. Real exclusive ownership, display changes across physical monitors and all HUD layouts require interactive verification. No complete campaign or sustained frame-rate claim is implied.
