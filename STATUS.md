# Windows Vulkan checkpoint

**2026-12-19, US Complete Edition BLUS30442 01.06**

This experimental Windows build has reached its first career milestone. An isolated test completed First Impressions, saved, and loaded the next objective. The rest of the career is unverified.

**Recommended for career testing** — Keep `fps=30`, `delta_time=0` and `short_sleep=0` under `[timing]`. The test machine used four geometry workers and enabled `async_vulkan`, `record_thread` and `gpu_vertex_fetch`. The 60 FPS profile completed the first race with pauses, then repeatedly stuck on a still frame when setting Trevor as the active target after reloading. Stock timing let the same inputs reach the mini-map tutorial and resume driving. Restart with stock timing if this happens. The previous build intermittently displayed an empty mini-map.

## December 19 graphics test

The Windows Vulkan build completed a 2,462-presentation headless replay from a copy of the post-race save with an empty game shader cache. The mission panel, map tutorial, pause menu, GPS overview and return to driving were captured at 3440 × 1440. The player arrow previously appeared 107 pixels left of its position in a centered 2560 × 1440 comparison. After the correction all six sampled marker centers agreed within one pixel.

The renderer now orders geometry command publication and preserves the original canvas during the second scene clear on ultrawide displays. The Windows host requests consistent timer resolution for its own process. The build passed 34 analysis tests, three flip tests and 11 native tests, including new checks for ring bounds, command payloads, marker placement and scene margins.

The same executable completed another 2,462 presentations with a warm shader cache and captures disabled. Frames 391–2450 averaged 29.78 FPS, with a 44.60 ms 99th percentile and five intervals over two frame periods. The cold run with captures averaged 29.59 FPS over the same interval. These are mixed menu, map and driving samples. The short warm driving interval from 2261–2429 averaged 30.00 FPS. The test profile enabled `record_thread`, `gpu_vertex_fetch`, a centered HUD, two scene samples, requested 16× filtering and four geometry workers.

The prerelease builder also passed three local-input tests covering missing, invalid and reused ELF inputs. The offline verification used existing private translation outputs and pinned packages. That relinked executable completed a third replay with 2,462 presentations. It averaged 29.59 FPS over frames 391–2450 with 13 intervals over two frame periods.

The previous build and an intermediate test lost FIFO synchronization during mission selection. Three completed replays cannot establish that this intermittent problem is fixed. Repeat the route under different loads and inspect the log for FIFO resynchronization, rejected transfers, skipped flips and SPU halts. Longer races and physical display pacing remain unverified.

## December 17 graphics test

At 3440 × 1440, the mini-map and speedometer retained circular proportions while driving. The original staged flip bypassed the graphics queue, allowing presentation before the map composite. A diagnostic run with ordered flips placed the composite before presentation for 301 consecutive frames. The mission panel was clipped at both 2560 × 1440 and 3440 × 1440. Sizing its shared depth attachment to cover the output restored the panel in a new ultrawide replay.

A capture-free day drive on an RTX 5090 averaged 29.95 FPS during frames 491–1250 at 3440 × 1440, 100% scale, 16× filtering requested and two horizontal scene samples. The median was 33.29 ms and p99 was 46.62 ms. The slowest 1% averaged 19.76 FPS. This is one short headless measurement. The graphics build passed 34 Python analysis checks, three display synchronization checks and 11 native tests.

**Earlier failure** — In the December 17 night replay the graphics FIFO lost synchronization and a guest SPU stopped. The run ended after 1,510 presentations, before the full GPS screen reopened. Its timing is invalid. The December 19 replay repeated this sequence. Keep the previous career checkpoint available. The observations below describe earlier runs unless specified.

## Verified in the local build

| Area | Observed result |
| --- | --- |
| Disc and executable | SHA-256 verification of 12 input files and the decrypted big-endian ELF. The inventory found 16,076 OPDs, 13,578 distinct OPD targets, 253 imports across 17 libraries, zero declared exports and zero relocation records. It inferred 49 distinct direct syscall IDs. No additional game PRX was needed for the observed boot path. |
| Code generation | 43,827 generated PPU functions including additional entries and wrappers, 378 indirect switch dispatchers, 12 embedded SPU programs, 14 raw job images and eight DSP modules in four overlays. These counts describe discovered code, with no guarantee of reachability or instruction-level equivalence. |
| Build | Windows x64 Release with clang-cl, Ninja and CMake. The CPU interpreter source and Direct3D renderer are excluded. Local ELF and game-derived translation units are incorporated into the private executable at build time. Dependency and generated-source compiler warnings remain. |
| Installed launch | A fresh user on a drive-letter installation passed all 10 checks in the headless smoke test. The test rendered the title prompt, sent Start, recognized a new-profile warning and shut down after 237 presentations. No physical display, input device or audio endpoint is opened by this test. |
| First run | The game created a save slot, played the opening Bink movie, presented the vehicle selection and in-engine scene, and reached the street with a car, traffic, pedestrians, map and speedometer. Scripted gamepad inputs exercised steering, acceleration, brake, reverse, pause and view changes. |
| First race | A scripted headless run used 17,532 presentations and pauses for steering decisions. It challenged Henry, exercised the restart and repair flow, recovered from a rollover and finished second. The results awarded 50 REP and $100 and marked First Impressions complete. The test harness controlled inputs and pauses. It made no edits to progress. |
| Relaunch | The ordinary executable loaded the test autosave and displayed Sunset Strip Race with the objective Race Trevor. The GPS map confirmed 50 REP, $5,100 and Trevor as the active target. After the synchronization fix the launcher reopened the map, resumed driving and exited cleanly at 2,462 presentations. |
| Media | 114 captured 1280 × 720 Bink frames matched a separate decode. The measured playback rate was 29.999 FPS. A separate stereo capture correlated above 0.99995 per channel with the decoded downmix. This does not measure simultaneous audio/video sync or perceived quality on physical speakers. |
| Saves | The guest created and updated `BLUS30190MC4_SAV` and later loaded its 537,428-byte `RAGE.SAV` through the original callbacks. The older slot identifier is intentional. Existing saves and test profiles are kept separate. |
| Windows | The private build opened a 1280 × 720 Win32 Vulkan swapchain on a separate desktop. Window messages opened the F1 guide, kept it open with F2, dismissed it with Esc and requested exit with a second Esc. WASAPI opened at 48 kHz stereo with game audio muted. Shutdown completed after 246 presentations. |
| Night driving | An RGB565 white clear was decoded as cyan, suppressing road lighting. The renderer now decodes packed values before clearing the Vulkan target. The same post-race scene showed illuminated pavement after the change. |
| Graphics | Headless Vulkan rendering and shader/target tests. One warm driving run restored a driver cache, precompiled 128 pipelines, reused 87, and reported zero invalid records or cache errors. The next machine or driver can have a cold cache. |
| Shutdown | A host close request reached the title's Sysutil callback, which closed its own services. The host drained the save queue and wrote the Vulkan cache. A return code of 1 becomes success only for the recognized host-requested shutdown sequence. The game's shared shutdown helper still prints a disc-error label during this path. |
| Automated checks | The prior build passed 34 Python analysis checks, two display synchronization tests and 11 CTest cases. These include synthetic Vulkan draw and clear readbacks, job channels, and simulated Windows input. |

### Performance

The recommended profile on a Ryzen 9 9950X and RTX 5090 averaged **30.00 FPS** across 1,000 consecutive headless daytime driving frames at 1280 × 720. The 1% low was 23.10 FPS. Median frame time was 33.32 ms, p95 was 35.74 ms and the slowest frame took 49.71 ms. That run included periodic captures and averaged 2,784 draws per frame. It does not guarantee steady pacing on the monitor.

On the same PC, the performance build before the Windows input and road fixes ran two headless 1280 × 720 city drives. They used 100% scene scale, vsync off, asynchronous Vulkan and the following experimental options. The public INI keeps stock timing.

```ini
[display]
record_thread=1
gpu_vertex_fetch=1
[timing]
fps=60
delta_time=1
short_sleep=1
[fixes]
geometry_workers=4
vector_jobs=1
```

| City drive | Average FPS | 1% low | Median | 95th percentile | Frames over 16.67 ms | Mean draws |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| First | 47.66 | 27.96 | 20.17 ms | 28.86 ms | 908 / 1,000 | 2,765 |
| Repeat | 37.41 | 16.07 | 25.79 ms | 34.37 ms | 997 / 1,000 | 2,782 |

Traffic, collisions and the route vary. Neither drive held 60 FPS. The December 16 busy run averaged 32.74 FPS over 400 frames with 3,115 draws per frame. The different workloads prevent a direct speedup comparison. The career test included intentional pauses and is excluded from all timing results.

To measure an isolated replay, set `MCLA_FRAME_LOG` to a new file named `times.csv` and capture stderr as `run.log` in the same directory. Run `python -B tests/frame_times.py <directory> --first 491 --last 1490` after shutdown. Verify scene motion separately. A menu or repeated scanout can produce misleading rates. Check simulation speed, audio and controls before relying on experimental settings for an extended session.

### Changes specific to this revision

- Decode packed normals, colors and half-precision coordinates on the GPU for five supported layouts. The host still runs the original SPU jobs and prepares the command stream. A dedicated Vulkan recording thread is optional.
- Protect direct flip completion and its request sequence with the same lock. A display tick could consume the request before the sequence changed, leaving the game waiting for a flip. Present once per observed request count. Recognize the title loop’s separate shutdown path after an acknowledged close.
- Correct focus loss with trigger driving, key repeats, guide dismissal, exit keys and false-valued headless overrides.
- Resolve the streamer's stack-based branch table at `0x5D101C` and yield its mutex while a pending reader finishes. The `yield_stream_lock` setting can disable the latter.
- Model SPURS guard counts, request bits, job descriptor layout, local-store worker IDs and the two graphics output rings. Bound the finite background task pool. `parallel_geometry`, `batch_timer_reads` and `vector_jobs` allow individual compatibility tests.
- The builder checks CPU support for AVX2 and FMA. Native graphics jobs can also use AVX-512 instructions where the compiler enables them. A locally optimized executable should stay on its build machine. Disable `MCLA_NATIVE_JOBS` when configuring CMake for a different CPU.
- Use the game's startup-logo opt-out for `fast_boot`. The optional delta-time, short-sleep, wide-camera and blur changes are address-specific and default off. The game image hash is verified before patching.
- Translate RSX draws and shaders to Vulkan. Use per-device pipeline data, bounded texture retirement and optional dual command rings. [Graphics configuration](graphics/display.md) includes fallback switches.
- A diagnostic stack walker once followed an invalid back-chain address. Bounds checks now cover the entire saved-register slot, and routine progress samples avoid walking active threads. Later drives passed the affected location.

## Remaining work

1. Continue from Sunset Strip Race, check event transitions, garage changes, saving and loading across multiple events. Verify a complete career.
2. Reduce graphics command processing time in dense traffic. Profile vertex conversion, texture validation and Vulkan recording separately. Compare frame time tails on longer drives, then verify simulation speed, steering, input and movie timing against the stock settings.
3. Validate frame pacing on a physical display, real controller transports and vibration, audible playback and surround output, monitor selection, exclusive fullscreen, ultrawide HUD placement and higher resolutions in gameplay. The control guide changes labels without replacing embedded game prompts.
4. Expand isolated CPU instruction and endian conformance coverage. Unknown SPU branches fail with diagnostics. A successful build and a valid import name do not establish full HLE behavior. Generic dynamic PRX handling, arbitrary video/ATRAC streams, network services, trophies and online races are unverified. USB/LDD passthrough presents no attached device. The job error policy is recorded and missing AOT dispatch is fatal.
5. Audit five mutex-destruction warnings observed when closing Bink. Audio and IO threads returned, but the held mutex slots can remain allocated. Check more cinematics, skipping and subtitle compositing.
6. Loose-file and whole-archive overrides are supported. Individual archive-member and GPU texture replacement, vendor upscalers and comprehensive in-game prompt replacement are outside the current checkpoint.

Keep test captures, dumps, original binaries, generated functions, dependency archives and saves private. See [README.md](README.md) for the build and launch procedure.
