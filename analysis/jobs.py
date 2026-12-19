#!/usr/bin/env python3
"""Discover the title's linked SPURS jobs from their PPU references and SPU entry veneers.

discover_jobs(path) returns numeric byte ranges. End addresses are exclusive. No copy of
a job is emitted. The public script contains no address list or title binary patterns.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import re
import struct

if __package__:
    from .inventory import PPU, InvalidImage, check, hx
else:
    from inventory import PPU, InvalidImage, check, hx


def fingerprint(data):
    """Match ps3recomp's nonstandard FNV-1a offset basis for job registration."""
    h = 1469598103934665603
    for b in data:
        h = ((h ^ b) * 1099511628211) & 0xffffffffffffffff
    return f"{h:016X}"


def veneer_target(data, start):
    """Recognize four ILA r2 instructions and a pair of mirrored XORI/BR stubs."""
    if start + 32 > len(data):
        return None
    words = struct.unpack_from(">8I", data, start)
    if not all(w >> 25 == 0x21 and w & 127 == 2 for w in words[:4]):
        return None
    if words[4] != words[6] or words[4] >> 24 != 0x44:
        return None
    if not all(w & 0xFF80007F == 0x32000000 for w in words[5::2]):
        return None
    if (words[5] >> 7) & 0xFFFF != 1:
        return None
    disp = (words[7] >> 7) & 0xFFFF
    return 28 + 4 * ((disp ^ 0x8000) - 0x8000)


def infer_code_size(image):
    """Infer a unique code end from padding, direct branches and relative loads.

    These relocatable blobs place their constant pools after the code. Indirect
    branch targets cannot be proven. Return None if the evidence is ambiguous.
    """
    words = struct.unpack(f">{len(image) // 4}I", image)
    candidates = []
    highest_branch = 0
    first_constant = len(image)
    for i, word in enumerate(words):
        pc = i * 4
        if pc >= first_constant:
            break
        op = word >> 23
        disp = ((word >> 7 & 0xffff) ^ 0x8000) - 0x8000
        target = pc + 4 * disp
        if op in (0x60, 0x62):  # Absolute targets depend on the load address.
            break
        if op in (0x40, 0x42, 0x44, 0x46, 0x64, 0x66):
            if not 0 <= target < len(image):
                break
            highest_branch = max(highest_branch, target)
        elif op == 0x67:  # LQR, rounded down to the quadword being read
            constant = target & ~15
            if not pc < constant <= len(image) - 16:
                break
            first_constant = min(first_constant, constant)
        if op != 0x64 and word >> 21 != 0x1A8:  # BR or BI
            continue
        end = (pc + 16) & ~15
        padding = words[i + 1:end // 4]
        if padding not in ((0x00200000,), (0x00200000, 0, 0),
                           (0x00200000, 0x40200000, 0x00200000)):
            continue
        if highest_branch <= pc and end <= first_constant < len(image):
            candidates.append(end)
    return candidates[0] if len(candidates) == 1 else None


def linked_sizes(ppu, ea, minimum):
    """Return (pointer EA, size EA, size) triples from adjacent metadata in writable segments."""
    needle = struct.pack(">I", ea)
    for seg in ppu.loads:
        if not seg.flags & 2:
            continue
        pos = seg.offset
        while (pos := ppu.data.find(needle, pos, seg.offset + seg.size)) != -1:
            pointer = seg.va + pos - seg.offset
            pos += 1
            if pointer % 4:
                continue
            for loc in (pointer + 4, pointer - 4):
                if seg.va <= loc <= seg.va + seg.size - 4:
                    value, = ppu.guest(">I", loc)
                    if minimum <= value <= 256 * 1024 and value % 4 == 0:
                        yield pointer, loc, value


def candidate_name(ppu, pointer, size_ea):
    """The title often places an identifier pointer just after an EA/size pair."""
    try:
        ptr, = ppu.guest(">I", max(pointer, size_ea) + 4)
        name = ppu.name(ptr)
        if re.fullmatch(r"[A-Za-z_][A-Za-z_0-9]{2,63}", name):
            return name
    except InvalidImage:
        pass
    return None


def discover_jobs(elf: Path | str | bytes | bytearray) -> list[dict]:
    data = elf if isinstance(elf, (bytes, bytearray)) else Path(elf).read_bytes()
    ppu = PPU(data)
    jobs = []
    for seg in ppu.loads:
        # SPURS eaBinary points to a 128-byte aligned local-store image.
        for ea in range((seg.va + 127) & ~127, seg.va + seg.size - 31, 128):
            offset = seg.offset + ea - seg.va
            if data[offset] >> 1 != 0x21:
                continue
            destination = veneer_target(data, offset)
            if destination is None:
                continue
            check(destination >= 32, f"Invalid branch target at {hx(ea)}")
            candidates = list(linked_sizes(ppu, ea, destination + 4))
            check(len(candidates) == 1, f"Expected one size reference at {hx(ea)}, found {len(candidates)}")
            pointer, size_ea, raw = candidates[0]
            # CellSpursJobHeader.sizeBinary represents a count of 16-byte units.
            size = (raw + 15) & ~15
            check(ea + size <= seg.va + seg.size, f"Truncated SPU image at {hx(ea)}")
            image = data[offset:offset+size]
            check(not any(image[raw:]), f"Unexpected transfer padding at {hx(ea)}")
            name = candidate_name(ppu, pointer, size_ea)
            code_size = infer_code_size(image)
            jobs.append(dict(ea=ea, offset=offset, raw_size=raw, size=size, end=ea+size,
                             file_end=offset+size, raw_end=ea+raw, raw_file_end=offset+raw,
                             code_size=code_size or size, code_size_inferred=code_size is not None,
                             pointer_ea=pointer, size_ea=size_ea, branch_target_offset=destination,
                             name=name or f"job_{ea:08x}", name_inferred=name is not None,
                             sha256=hashlib.sha256(image).hexdigest(), fingerprint=fingerprint(image)))
    jobs.sort(key=lambda job: job["ea"])
    for left, right in zip(jobs, jobs[1:]):
        check(left["end"] <= right["ea"], f"Overlapping images near {hx(right['ea'])}")
    return jobs


def match_captures(jobs, directory: Path):
    """Verify private miss dump identity with length, SHA-256 and the runtime fingerprint."""
    paths = sorted(directory.glob("spujob_*.bin"))
    check(paths, "No SPURS job captures found")
    result = []
    for path in paths:
        data = path.read_bytes()
        ident = fingerprint(data)
        sha256 = hashlib.sha256(data).hexdigest()
        check(path.name.lower() == f"spujob_{ident}_{len(data)}.bin".lower(),
              f"Capture name or contents disagree for {path.name}")
        matches = [j["ea"] for j in jobs if j["size"] == len(data)
                   and j["fingerprint"] == ident and j["sha256"] == sha256]
        check(matches, f"Unmatched job capture {path.name}")
        result.append(dict(name=path.name, eas=matches))
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--elf", type=Path, required=True)
    parser.add_argument("--out", type=Path, help="Optional private output folder for jobs.json")
    parser.add_argument("--compare", type=Path, help="Directory with SDK spujob_*.bin captures")
    args = parser.parse_args()
    try:
        jobs = discover_jobs(args.elf)
        check(jobs, "No matching SPURS jobs")
        result = dict(schema_version=1, jobs=jobs)
        if args.compare:
            result["verified_captures"] = match_captures(jobs, args.compare)
        if args.out:
            args.out.mkdir(parents=True, exist_ok=True)
            target = args.out / "jobs.json"
            check(target.resolve() != args.elf.resolve(), "Refusing to overwrite input")
            target.write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8", newline="\n")
    except (OSError, ValueError) as error:
        parser.error(str(error))
    print("PPU EA      ELF offset  Raw bytes  DMA bytes  Code est.  Fingerprint       Candidate name")
    for job in jobs:
        print(f"{hx(job['ea'])}  {hx(job['offset'])}  {job['raw_size']:9}  {job['size']:9}  "
              f"{job['code_size']:9}  {job['fingerprint']}  {job['name']}")
    print(f"{len(jobs)} job images identified.")
    if args.compare:
        print(f"{len(result['verified_captures'])} captures matched.")


if __name__ == "__main__":
    main()
