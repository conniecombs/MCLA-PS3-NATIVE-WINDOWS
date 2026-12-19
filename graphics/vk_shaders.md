# Vulkan shader translation and pipeline warmup

The host supplies synthetic tests and cache management. The separately fetched ps3recomp SDK decodes RSX vertex and fragment instructions to HLSL. Its glslang front end targets Vulkan 1.0, and SPIRV-Tools legalizes and validates the result. The compiler and optimizer link into the runtime. No standalone shader compiler executable or shader source archive is needed at launch.

## Build integration

Include `graphics/vk_shaders.cmake` after `cmake/Runtime.cmake` and any display overlay. It reads the selected `rsx_vulkan_backend.c` and `rsx_shader_spirv.cpp` from the SDK target and generates private variants in the build directory. It checks the expected call sites at configure time. The checkout, the launcher's copy and the SDK memory cache remain intact. Set `MCLA_VK_CACHE=OFF` at configure time to bypass all hooks and use the SDK's translator and cache as supplied.

The dispatch engine uses set 0. Buffers b0 and b1 bind at 0 and 1. A 16-image array starts at 16 and the sampler array starts at 48. When individual textures are declared, t0 through t15 occupy 16 through 31. Vertex attributes follow declaration order, including the SDK's compact vertex layout. The compiler flips the vertex Y coordinate and preserves the viewport's zero-to-one depth range.

## Runtime behavior

- The executable sets `MCLA_SHADER_CACHE` to the user's shader directory. The host creates a `vk1` subdirectory there. An empty, relative, or inaccessible directory disables disk access. For a test host, `MCLA_SHADER_CACHE=off` requests memory only.
- Each `.spvbin` holds one compiled module. Its key covers the full HLSL, shader stage, SDK translator and pinned compiler dependencies. A reader checks size, digest, SPIR-V structure, stage and entry point before use. It never loads HLSL from disk.
- Each `.vkp` describes a successful draw-engine pipeline with shader digests and render state. A subdirectory of `variants` identifies the recipe layout, SDK backend, shader compiler and display integration. Incidental changes to presentation and scheduling preserve that directory. The startup pass reconstructs the current device's shader modules, render pass, layout and pipeline. An exact match transfers ownership of that pipeline to the live draw. Unused pipelines are released at shutdown. `MCLA_PSO_PREWARM` limits the number built at startup. The default is 128, the maximum is 8192, and 0 disables recording and prewarming. First-time shaders and variants outside that budget compile on demand.
- Each `.vkpc` holds the driver's opaque [pipeline cache data](https://docs.vulkan.org/refpages/latest/refpages/source/vkGetPipelineCacheData.html). Driver version, vendor, device and [pipeline cache UUID](https://docs.vulkan.org/refpages/latest/refpages/source/VkPipelineCacheHeaderVersionOne.html) scope the data. The host requests an empty cache on a miss or rejection. A clean renderer shutdown saves the driver's exact byte count. A force quit can lose that update. Shader modules and pipeline records are written as they are created.
- Cache files use SHA-256 for integrity and publish via a temporary sibling followed by an atomic replacement. Keep these files private and out of release packages. Delete the `vk1` folder while the application is closed to rebuild it.

## Verification

Configure with `-DMCLA_SHADER_TESTS=ON`, build `mcla_vk_tests` and run `ctest --test-dir <build> -R mcla.vulkan.shaders --output-on-failure`. Use `PS3RECOMP_VK_DEVICE` to choose a Vulkan device by index.

Eight fresh processes exercise a cold start, warm reuse, corrupt modules, a truncated variant, corrupt driver data, a second warm start, disabled prewarming and memory-only operation. Each renders a synthetic triangle through the register-file engine, compares the swizzled center pixel and verifies one translated draw. A ninth process verifies read-only cache replay. Additional checks cover concurrent translation, descriptor assignments, insufficient output space and malformed SPIR-V.

To inspect an existing cache, set `MCLA_SHADER_CACHE` to its absolute parent folder containing `vk1` and run `mcla_vk_tests audit` on the same GPU and driver. The test sets `MCLA_VK_READONLY=1`, opens a headless Vulkan device and checks that both the driver cache and at least one matching pipeline are restored. It makes no writes to the supplied cache.

The test passed on an NVIDIA GeForce RTX 5090 and AMD Radeon integrated graphics on Windows. Both reused the warmed pipeline and reported zero repeat shader translations. These checks establish that the synthetic programs render and the caches work. They do not exercise the game's shader library, its frame pacing or a complete playthrough.
