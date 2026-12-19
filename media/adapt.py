"""Wire the translated movie player to the active Vulkan backend in a private build."""
from pathlib import Path
import sys


def once(source: str, old: str, new: str) -> str:
    if source.count(old) != 1:
        raise ValueError(f"Unexpected Vulkan source near {old!r}")
    return source.replace(old, new)


def vulkan(source: str) -> str:
    end = "static void vk_present_record_end(VkCommandBuffer cb)\n{"
    source = once(source, end, '#include "movie_vk.h"\n\n' + end + "\n    mcla_movie_upload(cb);")
    release = "        vk_destroy_image(&s_vk.color);"
    source = once(source, release, "        mcla_movie_release();\n" + release)
    # Optional threaded presentation bypasses the normal command buffer.
    return once(source, "if (s_vpt.pt) {   /* present thread:",
                "if (s_vpt.pt && !mcla_movie_active()) {   /* present thread:")


def player(source: bytes) -> tuple[bytes, list[int]]:
    # 0x903d64 publishes a finished frame after the game's texture unlocks.
    # Two overlapping lifted entry points can contain the same basic block.
    hooks = []
    if b"loc_00903D68:" in source:
        lines = source.splitlines(keepends=True)
        for index, line in enumerate(lines):
            if line.strip() != b"loc_00903D68:":
                continue
            if not index or b"vm_write8" not in lines[index - 1] or b"+ 0x64," not in lines[index - 1]:
                raise ValueError("Expected a newly decoded frame at 0x903d64")
            lines[index] = b"        mcla_movie_frame((unsigned)ctx->gpr[31]);\n" + line
            hooks.append(0x903D64)
        source = b"".join(lines)
    for address in (0x903550, 0x9041D8):
        opening = f"void func_{address:08X}(ppu_context* ctx) {{".encode("ascii")
        if opening in source:
            if source.count(opening) != 1:
                raise ValueError("Duplicate movie lifecycle function")
            source = source.replace(opening, opening + b"\n    mcla_movie_end((unsigned)ctx->gpr[3]);")
            hooks.append(address)
    if hooks:
        source = (b'extern "C" void mcla_movie_frame(unsigned);\n'
                  b'extern "C" void mcla_movie_end(unsigned);\n' + source)
    return source, hooks


def write_changed(dest: Path, data: bytes) -> None:
    if not dest.is_file() or dest.read_bytes() != data:
        dest.write_bytes(data)


def generate(lifted: Path, backend: Path, output: Path) -> list[Path]:
    sources, found = {}, []
    for path in sorted(lifted.glob("ppu_recomp_*.cpp")):
        edited, hooks = player(path.read_bytes())
        if hooks:
            sources[path] = edited
            found.extend(hooks)
    if found.count(0x903550) != 1 or found.count(0x9041D8) != 1 or not found.count(0x903D64):
        raise ValueError("Missing translated Bink decode or shutdown hook in the verified lift")
    overlay = vulkan(backend.read_text(encoding="utf-8"))
    output.mkdir(parents=True, exist_ok=True)
    for path, content in sources.items():
        write_changed(output / path.name, content)
    write_changed(output / backend.name, overlay.encode("utf-8"))
    return list(sources)


if __name__ == "__main__":
    print(";".join(path.as_posix() for path in generate(*map(Path, sys.argv[1:]))))
