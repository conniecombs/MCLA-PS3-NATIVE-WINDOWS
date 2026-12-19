"""Use the title's startup-movie opt-out path in the verified BLUS30442 lift.

Call apply(lifted_dir) after the ordinary PPU lift. The executable provides
a zero-initialized extern "C" int mcla_fast_boot and sets it before boot.
"""
from pathlib import Path
import re
import sys


# At 0x14e1a4 the title registers its noloadmovie option. At 0x1502fc it
# reads the same option's value, compares it with zero and branches to the
# startup SWF allocation at 0x150850. Fallthrough continues initialization.
# No changes to the general movie player, stream reader, or game-state logic.
EDGE = b"goto loc_00150850;"
DECLARATION = b'extern "C" int mcla_fast_boot;'
PREFIX = b"if (!mcla_fast_boot) { "
BRANCH = re.compile(rb"if\s*\([^\r\n;]*\)\s+goto loc_00150850;")


def edit(source: bytes) -> tuple[bytes, int]:
    """Patch every copy. Overlapping entry points can duplicate this block."""
    if EDGE not in source:
        return source, 0
    lines = source.splitlines(keepends=True)
    count = 0
    for i, line in enumerate(lines):
        if EDGE not in line:
            continue
        current = line.strip()
        applied = current.startswith(PREFIX) and current.endswith(b" }")
        instruction = current[len(PREFIX):-2] if applied else current
        if (not BRANCH.fullmatch(instruction) or i + 1 >= len(lines)
                or lines[i + 1].strip() != b"loc_0015030C:"):
            raise ValueError("Unexpected startup branch or continuation in the PPU lift")
        if not any(b"0xB8" in prev and b"vm_read32" in prev for prev in lines[max(0, i - 5):i]):
            raise ValueError("Startup option read did not precede the SWF branch")
        target = next((j for j in range(i + 1, min(i + 1024, len(lines)))
                       if lines[j].strip() == b"loc_00150850:"), None)
        if target is None or not any(b"func_002B3140(ctx)" in candidate
                                     for candidate in lines[target:target + 20]):
            raise ValueError("Startup branch no longer leads to the SWF constructor")
        if not applied:
            lines[i] = line.replace(current, PREFIX + current + b" }")
        count += 1
    if DECLARATION not in source:
        newline = b"\r\n" if b"\r\n" in source else b"\n"
        lines.insert(0, DECLARATION + newline)
    return b"".join(lines), count


def apply(directory: Path) -> int:
    """Preflight the complete lift before changing any private translation."""
    count = 0
    writes = []
    for path in sorted(Path(directory).glob("ppu_recomp_*.cpp")):
        source = path.read_bytes()
        result, matches = edit(source)
        count += matches
        if result != source:
            writes.append((path, result))
    if not count:
        raise ValueError("No startup SWF branch in the generated PPU sources")
    for path, result in writes:
        path.write_bytes(result)
    return count


if __name__ == "__main__":
    print(f"Guarded {apply(Path(sys.argv[1]))} startup movie branch(es)")
