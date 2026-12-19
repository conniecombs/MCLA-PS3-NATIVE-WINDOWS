# MCLA Native v0.1.0-alpha.1

**Windows 11 x64 · Vulkan · Experimental source prerelease**

This unofficial toolkit builds a private Windows executable from locally supplied files for the US Complete Edition of *Midnight Club: Los Angeles*, PS3 **BLUS30442 revision 01.06**. The download contains source and documentation only. It excludes the game, assets, firmware, keys, translated game code and playable binaries.

## License

The original toolkit is released under the **MCLA Native Noncommercial Source-Available License 1.0**. It allows private noncommercial builds and free source forks under the same terms, with notices preserved and changes dated and identified. Commercial use requires separate permission. The license grants no rights to the game or permission to distribute compiled builds or translated game code. Separately licensed material retains its own terms.

## Getting started

1. Download `MCLA-Native-v0.1.0-alpha.1-source.zip` and `SHA256SUMS.txt`. Compare the ZIP's SHA-256 with the entry of the same name using `Get-FileHash .\MCLA-Native-v0.1.0-alpha.1-source.zip -Algorithm SHA256` in PowerShell.
2. Extract the whole archive. Read `LICENSE`, `NOTICE.md`, `THIRD_PARTY.md` and the prerequisites in `README.md`.
3. Run `Build.cmd` with your authorized disc dump and matching existing `EBOOT.ELF`. The builder downloads pinned development dependencies. It provides no game downloads or access-control conversion. Keep the entire output private, including `mcla.exe`, which embeds the original ELF.
4. Back up your saves. Start at 1280 × 720 with stock 30 FPS timing. Press Enter to start and F1 for controls.

## Testing and limitations

- Earlier scripted testing completed the first race, saved and loaded the next objective. Later races, full career progression and physical controller behavior remain unverified.
- Ultrawide fixes cover gauge proportions, mission panels, GPS marker alignment and map margins. In a 3440 × 1440 test six GPS marker centers matched the centered reference within one pixel.
- Three headless replays averaged 29.59–29.78 FPS over the same 2,060-frame window, with 5–13 intervals over two frame periods per run. Each included menus, GPS and driving. This does not establish a locked frame rate or physical display pacing.
- A nighttime mission transition can stall. Use the stock timing profile. The experimental 60 FPS profile can hang on mission selection. See `STATUS.md` for details.

For bug reports, provide reproducible steps, settings and a brief redacted error message only. Do not attach game materials, generated code, builds, screenshots, saves, keys or full logs. For rights concerns, see `NOTICE.md` or [GitHub's DMCA procedure](https://docs.github.com/en/site-policy/content-removal-policies/guide-to-submitting-a-dmca-takedown-notice).
