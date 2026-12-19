# MCLA Native

MCLA Native is an independent static recompilation toolkit for the US PS3 Complete Edition of *Midnight Club: Los Angeles*, **BLUS30442 revision 01.06**. It targets Windows 11 x64 and renders with Vulkan.

**v0.1.0-alpha.1 · Source only · Experimental**

## Clean-room policy and static recompilation

**This repository contains no Rockstar source code, and the build requires no access to it.** Our clean-room policy is to develop the Windows host and Vulkan integration independently, without consulting or copying Rockstar's proprietary source code. The [third-party notices](THIRD_PARTY.md) identify the libraries, tools and technical references we use.

The game logic comes from your own copy of the game. You supply a disc dump and a matching `EBOOT.ELF` you are authorized to use. On your PC, the [static recompiler](tools/lift.py) translates the compiled PS3 instructions, and the [Windows build](cmake/Runtime.cmake) embeds the original ELF in `mcla.exe`. **Keep the executable and generated code private.**

## License

The [MCLA Native Noncommercial Source-Available License 1.0](LICENSE) covers the original toolkit. You may study, modify and build it privately for noncommercial purposes. You may also share free source forks under the same terms. Preserve the license and notices, identify your changes and date them. Commercial use requires separate permission from the relevant rights holders.

The license grants no rights to game content. Never distribute `mcla.exe` or generated game code under this license. See the [rights notice](NOTICE.md) and [separate third-party terms](THIRD_PARTY.md).

## What works

A local build boots into the city. An earlier career test completed the first race and reloaded its autosave. The new 3440 × 1440 replay covered the mission list, GPS and a return to driving. Start with the default **1280 × 720 at 30 FPS**. Nighttime mission transitions can stall and the rest of the career is unverified. Back up saves before testing.

See [release notes](RELEASE_NOTES.md), [test results and limitations](STATUS.md) and [Vulkan display options](graphics/display.md).

## What stays private

This repository contains the toolkit, settings, tests, verification hashes and numeric patch locations for one disc revision. It excludes game binaries, assets, translated game code and console firmware.

Keep your disc dump, work directory, installation, logs, captures, saves and caches out of public repositories, releases and issue reports.

## Build on Windows

Extract the complete source ZIP to a writable folder. Install the following on 64-bit Windows 11.

- Visual Studio 2022 or newer or its Build Tools with Desktop development with C++, MSVC x64 tools, Windows SDK, C++ Clang tools for Windows and CMake tools for Windows. The builder uses clang-cl, lld-link, CMake 3.25 or newer and Ninja.
- 64-bit Python 3.11 or newer. Python 3.13 was tested. The build scripts use the standard library.
- 7-Zip for ISO input. An extracted disc folder works too.
- A GPU with an up-to-date Windows Vulkan driver. The compiler headers and SPIR-V tools are fetched by the builder. Windows Media Foundation supplies the MP3 decoder.

Use a writable local work directory, an installation directory and a dependency cache **outside** the repository. Budget around 20 GB of working and installation space in addition to the source dump. Use drive-letter paths. Raw UNC shares and junctions are rejected by the game filesystem. An SSD is preferable for streaming.

1. Double-click `Build.cmd` and choose your disc ISO or the extracted `PS3_GAME\USRDIR\EBOOT.BIN`.
2. Select your existing `EBOOT.ELF` for the same revision. The builder verifies the file locally. It cannot create this input. The default work and cache folders are under `%LOCALAPPDATA%\MCLA-Builder`.
3. Wait for verification, private translation, compilation, tests and installation. The default installation is `%USERPROFILE%\Games\MCLA-Native`. Launch `mcla.exe` from that directory. Keep its `data` directory beside it.

For explicit paths, run this from the source folder in PowerShell. Replace the example paths with your own.

```powershell
.\Build.ps1 -Disc 'D:\Discs\MyDisc.iso' -Elf 'D:\Discs\EBOOT.ELF' `
    -Work 'D:\Private\MCLA-work' -Cache 'D:\Private\MCLA-packages' `
    -Output 'D:\Games\MCLA' -Jobs 12
```

Use `-Disc` with an extracted root or its `PS3_GAME` subdirectory for a folder build. A different revision fails verification. `-Offline` reuses local packages. `-PrepareOnly` stops after source generation. `-Regenerate` repeats translation. `-Python` selects a Python executable. Incremental builds preserve the installed INI. Use a separate work directory when changing dumps.

The first build needs internet access to fetch [six pinned dependencies](tools/deps.py). It verifies their SHA-256 digests and stages them in the private workspace. See [third-party notices](THIRD_PARTY.md) for versions, credits and upstream terms.

## Play and configure

The first run builds the game's local cache. Wait for it to finish. The title and the starting car appear after loading. Edit [config.ini](config.ini) beside the private executable and restart to apply changes.

| Action | Default keyboard control |
| --- | --- |
| Start, pause | Enter |
| Challenge a nearby racer | Z or left click |
| Confirm, back | Z or left click, Backspace or right click |
| Steer | A and D |
| Accelerator, brake or reverse | W and S |
| Handbrake, nitrous | Space, Shift |
| Map, change camera | Tab, C |
| Look left or right | Q and E |
| Control guide, change guide labels | F1, F2 |
| Request exit | Esc or close the game window |

Drive toward Henry's green marker. When **Challenge Racer** appears, press **Z** or **left click** to flash your headlights. Follow the checkpoint arrows. If you get stuck, press **Enter** and choose **Restart Race**. After the results, press **Tab** for the mission log and **Z** to set the next race as your active target.

The stock gamepad uses right-stick Y for acceleration and braking. Set `drive_with_triggers=1` for trigger driving. Controller labels apply to the guide. The game's original artwork can still show PlayStation symbols.

- [Display](graphics/display.md) and [Vulkan cache](graphics/vk_shaders.md) cover render scaling, window modes, aspect ratio, HUD anchoring, filtering, shader warmup and debugging. Start at 1280 × 720 with `fps=30`. The asynchronous command buffer is enabled by default. Use `async_vulkan=0` for a compatibility check.
- [Input](input/README.md) describes rebinding, XInput, SDL HID, deadzones, mouse and optional gyro.
- [Audio](audio/README.md) and [movies](media/README.md) cover mixing, levels and playback.
- [Storage](storage/README.md) describes saves, recovery and optional loose-file overrides. Saves default to `%LOCALAPPDATA%\MCLA-Native\saves`. Set `portable=1` to store user data next to the executable. Wait for the saving icon to disappear before closing the game.
- `fast_boot=1` uses the game's startup-logo skip. It preserves the story movie. Higher frame limits, the timestep switch, short sleeps and camera patches remain experimental. **Keep stock timing for career play** (`fps=30`, `delta_time=0`, `short_sleep=0`). The experimental 60 FPS profile can leave the game stuck after selecting a mission. See [STATUS.md](STATUS.md).

## Verify a build

The normal build runs the Python analysis tests and CTest suites. See the work directory's `logs` and `reports` subdirectories. Source generation also produces private PPU and SPU manifests. Use the installed executable for a separate headless launch test.

```powershell
py -3 -B .\tests\smoke.py --exe 'D:\Games\MCLA\mcla.exe' --work 'D:\Private\MCLA-smoke'
```

This test uses an isolated new profile, captures private Vulkan frames, checks for a title prompt and a menu change after Start, requests shutdown and records the results in `result.json`. It requires the supported local data and a Vulkan device. The evidence directory can contain original game imagery. Keep it private.

## How it works

[tools/lift.py](tools/lift.py) invokes the pinned static lifters on the verified executable. It handles an indirect stream dispatcher, applies optional timing changes and registers embedded SPU tasks, raw SPURS jobs and audio overlays. CMake compiles the output into native objects. The Windows host reserves a 4 GiB guest address range and provides system calls, files, saves, scheduling, audio, controller and display services. Untranslated SPU execution is treated as an error. The Vulkan backend translates RSX programs to SPIR-V and caches device-specific pipelines.

## Reporting bugs

Give the version, Windows build, GPU and driver, settings, steps to reproduce and a short error excerpt with personal paths removed. Keep all copyrighted content, keys, build outputs, saves and raw diagnostics out of public reports. For copyright concerns, use the [reporting instructions](NOTICE.md#copyright-concerns).
