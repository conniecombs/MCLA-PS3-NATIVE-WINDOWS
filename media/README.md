# In-game Bink video

The recompiled player opens the local movie through the game filesystem. It still handles decompression, audio, stream timing, skips and shutdown. The Windows bridge reads the completed image planes and uploads an RGBA image during Vulkan presentation. It needs no additional media files, decoder, DLL or conversion step.

## Integration

Include `media/media.cmake` after the active Vulkan and PPU targets. At configure time `adapt.py` checks the translated player and Vulkan insertion points and writes private build copies. A mismatched decoder or presenter stops the build. No input file is changed.

- After texture unlock at PPU address `0x903d64`, the player publishes the active frame slot. The bridge reads the player’s two pointers to the stream and frame table. Per-slot Y, Cr and Cb records contain guest addresses and byte strides.
- The producer validates dimensions, strides and memory bounds. It converts limited-range BT.601 4:2:0 into an owned RGBA buffer before the game can recycle the planes. A short mutex-protected swap publishes the image to the render thread.
- The renderer uses a host-visible staging allocation for each in-flight presentation slot. The existing fence protects reuse. Transfer occurs before both direct presentation and capture. The ordinary presenter resumes when the player stops or releases its stream.
- Audio continues through the game’s Bink audio thread and its own stereo cellAudio port. The bridge never advances the audio clock or submits duplicate samples.

## Verification

Set `MCLA_MOVIE_TESTS=ON` in the main CMake configure step. The `mcla_movie_tests` target builds the `mcla.movie` CTest using the main Vulkan headers. This check uses the Windows Vulkan loader and a graphics device. It creates no window.

For a standalone check from an x64 Visual Studio developer shell, set `$build` to a private build directory and `$headers` to the Vulkan include directory containing `vulkan/vulkan.h`. From the repository root run

```powershell
cmake -S media/tests -B $build -G Ninja "-DVULKAN_HEADERS=$headers" -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl -DCMAKE_BUILD_TYPE=Release
cmake --build $build
ctest --test-dir $build --output-on-failure
```

Use a fresh build directory and omit `VULKAN_HEADERS` for CPU-only checks. Synthetic tests cover padded rows, alternating slots, plane order, color conversion, memory lifetime, invalid descriptors, aspect ratio, concurrent updates and teardown. The Vulkan check sends a synthetic image through the actual transfer hook and compares every byte of a GPU readback.

For a private playback check, start the introduction on a fresh profile. Watch for `[movie] Using native`, `[movie] First Vulkan upload` and an end summary. The decoder can publish a frame between presentations, so decode and upload totals may differ. On this release the opening is 1280×720 at 30 fps. Keep frame captures and audio traces out of the repository. Unset `MCLA_MOVIE_DISABLE` for normal playback. Setting it to `1` bypasses the bridge for diagnosis.

## Current limits

The verified case is the full-screen opening movie. During playback the image replaces the logical color surface. Separate guest subtitle, transition or HUD layers drawn over that surface and an alpha plane are not composited. Other movies, alternative channel layouts and pressed-button skip timing need their own validation. The bridge preserves the source aspect ratio with black bars when needed. Final display scaling follows the ordinary presentation path.
