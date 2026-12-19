# Local storage

The build generates adapted copies of the SDK filesystem sources under the build directory. The upstream checkout stays unchanged. Register `install_storage()` before `ppu_hle_init()`. The SDK chooses the first registered context handler, and its generated binding table includes another handler for `cellSaveDataListAutoLoad`.

## Save slots

The save directory is `<MCLA_USER>/saves`. If `MCLA_USER` is unset the port uses `<PS3_GAMEDATA_ROOT>/saves`. The launcher sets the latter to the local user-data directory. Keep this directory separate from the mounted disc and mod folders.

Each slot has a directory containing the game’s own save files and icon, a binary `PARAM.SFO`, and a port-specific `PARAM.PFD` that records the secure-file identifiers expected by the game’s callbacks. This format is local to this Windows port and stores the game payload in plaintext. Console save import, account binding and console signing are unsupported. Existing directories with unrecognized manifests are protected from replacement.

An autosave writes to a sibling staging directory. Callback failure leaves the existing slot in place. A successful save keeps the preceding slot as `.previous-<slot>`. If the process stops between the two directory renames the next save operation restores the preceding slot. The lock file serializes writers across processes. There is no guarantee of durability during an OS crash or sudden power loss.

The delete interface requests confirmation for each candidate and stops after the first confirmed deletion. Cancellation and headless mode preserve the slot. A confirmed deletion moves data to a hidden-from-the-game `.deleted-<slot>-...` directory. To restore it, close the game, back up the saves directory, and rename the recovery directory to the original slot name. Preserve any newer slot separately.

The four title imports use synchronous big-endian callback records in the reserved guest range `0x59000000–0x5901ffff`. The list handler reads its ninth argument from the PPU stack. The stat handler returns actual file sizes and times and leaves two readable zero-filled slots for the title’s metadata probe when fewer records are available.

## Disc, cache and overrides

- `/dev_bdvd`, `/app_home` and firmware mounts are read-only. Writes through guest filesystem calls must target `/dev_hdd0` or `/dev_hdd1`. Cache contents stay under the existing `PS3_HDD1_ROOT/cache/<id>` layout.
- Set `mods=1` under `[storage]` to enable resource overrides. Put a replacement at `mods/PS3_GAME/USRDIR/<relative path>` or `mods/<relative path>` beside the executable. The mirrored layout takes priority. With no replacement the disc file is used. `MCLA_MODS` can select a different directory when the setting is on.
- Overrides apply to loose files and entire archives opened by path. Archive members and GPU texture identifiers are not individually replaced. Enumeration uses the underlying mounted directory. Keep override modification times distinct from the original when substituting a cached archive. This title reads raw disc resources, so automatic SDK sidecar creation on reads is disabled.
- Windows path checks reject traversal, alternate data streams, device aliases, reparse points, hard-linked write targets and writable roots overlapping protected mounts. Use local drive paths and ASCII guest filenames. The path checks assume trusted local directories that are not being replaced by another process while the game is running.
- On first use with an older cache, timestamps can differ because earlier builds ignored `cellFsUtime`. The mount handler repairs a segment’s timestamp only after a full byte comparison against its source range. Cache mismatches remain available to the game’s usual validation and copy logic.

## Synthetic regression test

In the main build configure with `MCLA_STORAGE_TESTS=ON`. This creates the `mcla_storage_tests` target and `mcla.storage` CTest in a separate directory under the private build tree.

For a standalone check use an x64 Visual Studio developer shell with clang-cl, CMake, Ninja and Python 3.11 or newer. Set `$sdk` to the project’s pinned SDK checkout and `$build` to a separate disposable build directory. From the repository root run

```powershell
cmake -S storage/tests -B $build -G Ninja "-DSDK=$sdk" -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl -DCMAKE_BUILD_TYPE=Release
cmake --build $build
ctest --test-dir $build --output-on-failure
```

The test compiles the same overlays against SDK headers, registers synthetic guest callbacks and exercises save, list, select, load, partial writes, rollback, recovery, headless deletion cancellation, protected paths, mod priority, cross-layer filesystem access and cache timestamp handling. It needs no game files. A real career save and an interactive deletion still require separate gameplay verification.
