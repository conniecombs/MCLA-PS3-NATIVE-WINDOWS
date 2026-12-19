"""Build private native SPU effects at the local-store addresses used by the mixer.

Usage from the project build: generate(sdk, work, elf) after the SPU inventory
exists. Compile overlays/overlay_map.c and overlays/fx_*/spu_recomp.c with the
same settings as the statically lifted SPU sources. No runtime file I/O.
"""
from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
from hashlib import sha256
import json
from pathlib import Path
import re
import struct
import subprocess
import sys


LS_BASE = 0x35F00
BANK_BYTES = 0x3000
# The PPU registers eight effects in sequence. Each occupies a 128-byte
# aligned region in a bank. The mixer loads one whole bank at LS_BASE.
# The two modules with identical entry and size have distinct IDs 3 and 7.
# Each tuple is (registration index, offset within bank).
BANKS = (
    ((0, 0),),
    ((1, 0), (2, 0xE80), (3, 0x2580), (7, 0x2680)),
    ((4, 0), (6, 0xE80)),
    ((5, 0),),
)
EFFECTS = ("biquadfilter", "reverb", "compressor", "convolution", "delay",
           "waveshaper", "sourcefilter", "r360limiter")
# Dedicated image IDs outside the SDK's content-derived range for title ELFs.
IMAGE_ID = 0x41000000


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def identify(elf: bytes, inventory: dict) -> list[dict]:
    """Validate the ELF hashes, derive effect addresses and relocate function bounds."""
    modules = {}
    require(inventory["complete"], "Incomplete SPU inventory")
    for program in inventory["programs"]:
        if program["entry"] >= 0x3000:
            continue
        start = program["occurrences"][0]["offset"]
        raw = elf[start:start + program["size"]]
        require(sha256(raw).hexdigest() == program["sha256"], "SPU inventory hash mismatch")
        name = re.search(rb"([a-z0-9]+)effect_psn", raw)
        require(name, "Unknown low-address SPU module")
        idx = EFFECTS.index(name[1].decode("ascii"))
        require(idx not in modules, "Duplicate DSP module")
        phoff, = struct.unpack_from(">I", raw, 28)
        kind, offset, va, _, filesz, memsz, flags, _ = struct.unpack_from(">8I", raw, phoff)
        require(kind == 1 and va == 0 and flags & 1 and filesz == memsz,
                "Expected a zero-based SPU text segment")
        require(offset + filesz <= len(raw) and filesz <= BANK_BYTES, "Invalid DSP segment size")
        code = raw[offset:offset + filesz]
        entry = program["entry"]
        require(entry + 40 <= filesz, "Invalid DSP entry")
        # Each effect derives its runtime base with BRSL and publishes two
        # function pointers via ILA. These must resolve in the relocated map.
        targets = [(w >> 7) & 0x3FFFF for w in struct.unpack_from(">10I", code, entry)
                   if w >> 25 == 0x21]
        require(len(targets) == 3 and targets[0] == entry + 8, "Unexpected DSP callback protocol")
        modules[idx] = dict(index=idx, code=code, entry=entry, callbacks=targets[1:],
                            bounds=program["diagnostics"]["functions"])
    require(len(modules) == len(EFFECTS), "Expected all eight DSP effects")
    occupied = {p["image_id"] for p in inventory["programs"]}
    result = []
    signatures = set()
    for bank, group in enumerate(BANKS):
        end = 0
        require(IMAGE_ID + bank not in occupied, "SPU image ID collision")
        for idx, offset in group:
            item = modules[idx]
            code = item["code"]
            require(offset == end, "DSP packing mismatch")
            end = offset + ((len(code) + 127) & ~127)
            require(end <= BANK_BYTES, "DSP bank overflow")
            base = LS_BASE + offset
            bounds = item["bounds"]
            require(all(0 <= lo < hi <= len(code) and not ((lo | hi) & 3)
                        for lo, hi in bounds), "Bad DSP function ranges")
            require({item["entry"], *item["callbacks"]} <= {lo for lo, _ in bounds},
                    "Missing DSP entry or callback")
            item.update(bank=bank, address=base, image_id=IMAGE_ID + bank,
                        symbol=f"fx_{idx}_", signature=code[:16].hex())
            if not offset:
                signatures.add(code[:16])
            result.append(item)
    require(len(signatures) == len(BANKS), "Ambiguous DSP bank signatures")
    return result


def lift(sdk: Path, out: Path, item: dict) -> dict:
    folder = out / f"fx_{item['index']}"
    folder.mkdir(exist_ok=True)
    base = item["address"]
    ranges = [dict(start=base + lo, end=base + hi) for lo, hi in item["bounds"]]
    (folder / "functions.json").write_text(json.dumps(ranges), encoding="ascii")
    (folder / "code.bin").write_bytes(item["code"])
    args = [sys.executable, "-B", sdk / "tools/spu_lifter.py", folder / "code.bin",
            "--base", hex(base), "--functions", folder / "functions.json",
            "--symbol-prefix", item["symbol"], "--return-entries", "--merge-chunks",
            "--output", folder, "--report", folder / "lift.json"]
    with (folder / "generation.log").open("w", encoding="utf-8") as log:
        subprocess.run(args, stdout=log, stderr=subprocess.STDOUT, check=True)
    for name in ("spu_recomp.h", "spu_recomp.c"):
        path = folder / name
        text = path.read_text(encoding="utf-8").replace("../../runtime/spu/", "")
        path.write_text(text, encoding="utf-8", newline="\n")
    for address in (item["entry"], *item["callbacks"]):
        symbol = f"{item['symbol']}spu_func_{base+address:08X}"
        require(f"void {symbol}(" in text, f"Missing relocated entry {symbol}")
    require("spu_unsupported(" not in text, "Unexpected unsupported DSP operation")
    return {key: value for key, value in item.items() if key not in ("code", "bounds")}


def registry(rows: list[dict]) -> str:
    lines = ['#include <stdint.h>', 'extern void spu_begin_image(int);',
             'extern void spu_overlay_register_sig(const uint8_t*, int);']
    calls = ['__attribute__((constructor)) static void mcla_register_audio_overlays(void) {']
    for row in rows:
        register = row["symbol"] + "spu_recomp_register"
        lines.append(f"extern void {register}(void);")
        if row["address"] == LS_BASE:
            signature = ", ".join(f"0x{x:02x}" for x in bytes.fromhex(row["signature"]))
            key = f"bank_{row['bank']}"
            lines.append(f"static const uint8_t {key}[16] = {{ {signature} }};")
            calls.append(f"    spu_begin_image({row['image_id']});")
            calls.append(f"    spu_overlay_register_sig({key}, {row['image_id']});")
        calls.append(f"    {register}();")
    return "\n".join(lines + calls + ["    spu_begin_image(0);", "}", ""])


def generate(sdk: Path, work: Path, elf: Path, inventory=None) -> list[dict]:
    """Generate native objects' C sources and their startup registrar in work/overlays."""
    work, sdk = Path(work).resolve(), Path(sdk).resolve()
    if inventory is None:
        inventory = work / "spu/inventory.json"
    if not isinstance(inventory, dict):
        inventory = json.loads(Path(inventory).read_text(encoding="utf-8"))
    modules = identify(Path(elf).read_bytes(), inventory)
    out = work / "overlays"
    out.mkdir(parents=True, exist_ok=True)
    with ThreadPoolExecutor(max_workers=4) as pool:
        rows = list(pool.map(lambda m: lift(sdk, out, m), modules))
    (out / "coverage.json").write_text(json.dumps(rows, indent=2) + "\n", encoding="ascii")
    (out / "overlay_map.c").write_text(registry(rows), encoding="ascii", newline="\n")
    print(f"Lifted {len(rows)} DSP modules in {len(BANKS)} banks at LS {LS_BASE:#x}")
    return rows


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", type=Path, required=True)
    parser.add_argument("--elf", type=Path, required=True)
    parser.add_argument("--work", type=Path, required=True)
    parser.add_argument("--inventory", type=Path, help="Optional path to the SPU workload inventory")
    args = parser.parse_args()
    generate(args.sdk, args.work, args.elf, args.inventory)
