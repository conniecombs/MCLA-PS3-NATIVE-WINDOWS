# Windows audio

Include `audio/wasapi.cmake` after creating the SDK runtime, the title’s object library and executable. The build writes modified translation units to the private build directory. It leaves the checkout, lifted files and user data intact. The Windows SDK supplies WASAPI, MMCSS and the Media Foundation interfaces.

## Controls

Set these in the `[audio]` section of the same `config.ini` as the other host options. `MCLA_CONFIG` can point to an absolute path. The default is beside the executable. Restart after editing.

| Key | Default | Effect |
| --- | ---: | --- |
| `master_volume` | 100 | Percentage of the final PCM mix, from 0 to 100 |
| `sfx_volume` | 100 | Percentage of the in-game effects slider |
| `music_volume` | 100 | Percentage of the in-game music slider |
| `channels` | 0 | Auto. Set 2 for stereo, 6 for 5.1 or 8 for 7.1. The endpoint's channel count limits the result. |
| `buffer_ms` | 20 | Queue target, 16 to 100 ms. The Windows shared-mode buffer limits the actual depth. |

The verified US build applies five normalized sliders in a single loop at guest address `0x2E4580`. The host scales the first two transient floating-point arguments at `0x2E45C8`. Voice, vehicle and cutscene sliders keep their in-game values. The hook leaves saved settings intact. Titles can also route audio independently of these categories.

The device opens in shared, event-driven mode with 48 kHz float frames. A 7.1 stream keeps distinct back and side pairs. 5.1 combines those pairs, and stereo folds in the center and surrounds with no dedicated LFE contribution. If surround initialization fails, the host retries stereo. If the device disappears, the guest continues to receive timed ring-buffer updates while the host retries the default endpoint.

### Enabling discrete 7.1

The SDK normally advertises a six-channel destination, even with an eight-channel guest ring. For a 7.1 endpoint, configure CMake with `-DMCLA_AUDIO_SURROUND=ON`, rebuild and leave `channels=0` or set `channels=8`. This experimental option offers the title eight LPCM channels at 48 kHz and returns the selected channel count and downmixer in its configuration and state queries. The Windows output still falls back to the physical endpoint's capabilities. The default build keeps the SDK's original destination negotiation.

## Compressed sound and effects

With `MCLA_AUDIO_MP3=ON` (the default), the private build routes the mixer's two Layer III decoder calls to the Windows Media Foundation MP3 transform. Windows must have the Media Foundation components installed. This path requires neither a firmware decoder nor a bundled codec. It keeps separate MP3 state for each voice, clears it when the guest recycles a channel and hands planar big-endian PCM back to the game’s original mixer. The title's own effects, timing and routing remain in the privately generated code.

Turning `MCLA_AUDIO_MP3` off is a build diagnostic. It restores the guest firmware request, which cannot play those streams on an asset-free installation. This bridge handles MPEG Layer III only. Video sound still depends on the title's own video path.

The default `MCLA_AUDIO_DSP=ON` option accelerates the mixer’s single-precision audio operations on CPUs with FMA3. It checks OS register support at runtime. Round-to-zero, denormal flushing and zero sign match the guest. Double precision and unusual exponent ranges use the SDK. Set `MCLA_AUDIO_SIMD=0` in the environment for a fallback run or configure `-DMCLA_AUDIO_DSP=OFF` to keep the original SDK helpers throughout.

## Diagnostics and checks

- `MCLA_HEADLESS=1` keeps timed mixing and guest read indices active without opening an audio device.
- `PS3_MUTE=1` keeps the device clock active and submits silence.
- Leave `PS3_STDIO_UNBUFFERED` unset during normal play. Unbuffered diagnostic writes can take longer than a full audio block.
- `AUDIO_PEAK=1` reports stereo peaks. `AUDIO_RATE=1` reports block pacing, silent blocks, underruns and drops. A first nonzero PCM message means samples reached the mixer. It does not establish that playback sounded correct.
- `MCLA_AUDIO_TRACE=1` adds per-stage timings, guest channel levels before downmix and compressed-frame counts. A steady stream of 512-frame requests needs approximately 93.75 calls per second. Each call spans two 256-frame output blocks.
- Configure with `-DMCLA_AUDIO_TESTS=ON`, build `mcla_audio_tests` and, when enabled, `mcla_dsp_tests` and run CTest. The default test uses synthetic signals and a private guest-memory fixture. It checks speaker order, volume, clipping, non-finite samples, guest-endian reads, ring clearing, wraparound, initialization and shutdown. With MP3 enabled the fixture also decodes synthetic mono and stereo silent frames and checks malformed input. With `MCLA_AUDIO_SURROUND=ON`, it checks output negotiation and big-endian state round trips. The DSP tests compare ordinary, extreme and random arithmetic against the SDK with and without FMA acceleration.
- Running `mcla_audio_tests.exe --silent-device` additionally submits 36 silent packets to the default Windows output. This requires an available endpoint. The test does not change system volume or mute settings.
