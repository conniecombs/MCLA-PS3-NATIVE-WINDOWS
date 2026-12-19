"""Generate title-specific SDK source variants in the private build directory."""

from __future__ import annotations

import re
import sys
from pathlib import Path


def once(source: str, old: str, new: str) -> str:
    if source.count(old) != 1:
        raise ValueError(f"Storage overlay expected one copy of {old!r}")
    return source.replace(old, new)


def function(source: str, signature: str, transform) -> str:
    """SDK functions have their closing brace in column zero."""
    start = source.index(signature)
    end = source.index("\n}", start) + 2
    return once(source, source[start:end], transform(source[start:end]))


def replace_body(source: str, signature: str, body: str) -> str:
    return function(source, signature, lambda old: old[:old.index("{")] + "{\n" + body + "\n}")


def ppu(source: str) -> str:
    # Avoid redeclaring CELL_OK from the shared SDK error constants.
    source = once(source, "#define CELL_OK              0",
                  "#ifndef CELL_OK\n#define CELL_OK 0\n#endif")
    # Prevent unterminated or truncated guest strings from naming a *different*
    # writable file. The runtime reserves 4 GiB when ppu_vm_size is zero.
    source = replace_body(source, "static void guest_strcpy(", r"""    dst[0] = 0;
    const uint64_t limit = ppu_vm_size ? ppu_vm_size : (1ULL << 32);
    if (!gaddr || gaddr >= limit) return;
    size_t n = cap < limit - gaddr ? cap : (size_t)(limit - gaddr);
    const char* text = (const char*)vm_base + gaddr;
    size_t len = strnlen(text, n);
    if (len < n) memcpy(dst, text, len + 1);""")
    source = function(source, "static void host_path(", lambda _: "")
    source = once(source, "ctx->gpr[3] = CELL_OK;   /* existing dir is benign for boot */",
                  "ctx->gpr[3] = r ? (uint64_t)(int64_t)(int32_t)CELL_FS_EIO : CELL_OK;")
    for name, writing in (("Open", "MCLA_FS_MODIFIES(flags)"), ("Mkdir", "1"),
                          ("AllocateFileAreaWithoutZeroFill", "1"), ("Unlink", "1")):
        guest, host = ("guest", "host") if name == "Unlink" else ("gpath", "hpath")
        call = f"host_path({host}, sizeof {host}, {guest});"
        check = (f"if (mcla_resolve({guest}, {host}, sizeof {host}, {writing})) "
                 f"{{ ctx->gpr[3] = (uint64_t)(int64_t)(int32_t)({writing} ? "
                 "0x80010026u : CELL_FS_ENOENT); return; }")
        source = function(source, f"static void cellFs{name}(", lambda f: once(f, call, check))
    read = "host_path(hpath, sizeof hpath, gpath);"
    if source.count(read) != 3:
        raise ValueError("Check read-only PPU path callers")
    source = source.replace(read,
        "if (mcla_resolve(gpath, hpath, sizeof hpath, 0)) "
        "{ ctx->gpr[3] = (uint64_t)(int64_t)(int32_t)CELL_FS_ENOENT; return; }")
    guard = """    char guest[1024], host[1100];
    guest_strcpy(guest, (uint32_t)ctx->gpr[3], sizeof guest);
    if (mcla_resolve(guest, host, sizeof host, 1)) {
        ctx->gpr[3] = (uint64_t)(int64_t)(int32_t)0x80010026u; return;
    }
"""
    for name, action in (("Rmdir", "_rmdir(host)"), ("Utime", "_utime64(host, &times)")):
        init = "" if name == "Rmdir" else """    const uint32_t addr = (uint32_t)ctx->gpr[4];
    if (!addr || addr > 0xfffffff0u || (ppu_vm_size && addr + 16ULL > ppu_vm_size)) {
        ctx->gpr[3] = (uint64_t)(int64_t)(int32_t)CELL_EFAULT; return;
    }
    uint64_t raw[2]; memcpy(raw, vm_base + addr, sizeof raw);
    struct __utimbuf64 times = {(__time64_t)_byteswap_uint64(raw[0]), (__time64_t)_byteswap_uint64(raw[1])};
"""
        body = guard + init + f"    ctx->gpr[3] = {action} ? (uint64_t)(int64_t)(int32_t)CELL_FS_EIO : CELL_OK;"
        source, count = re.subn(rf"static void cellFs{name}\(ppu_context\* ctx\) *\{{[^\n]*",
                                f"static void cellFs{name}(ppu_context* ctx)\n{{\n{body}\n}}", source)
        if count != 1:
            raise ValueError(f"Check PPU {name} body")
    # This disc contains raw resources. The SDK's automatic sidecar conversion
    # can create a sibling .dec during a read. Exclude it in both open paths.
    source, count = re.subn(r"    \{ char dec_path\[1200\];\s+const char\* use = edat_resolve\(hpath,[^}]+}",
                            "", source)
    if count != 2 or re.search(r"\bhost_path\(", source):
        raise ValueError("Check remaining PPU path callers and EDAT handling")
    return '#include <direct.h>\n#include <sys/utime.h>\n' + source


def sysfs(source: str) -> str:
    source = replace_body(source, "void sys_fs_translate_path(", """    if (host_path_size > 0)
        (void)mcla_resolve(ps3_path, host_path, (size_t)host_path_size, 0);""")
    # Drop title-specific fallbacks and automatic EDAT conversion between the
    # mapping check and the call to fopen. None may rewrite a validated path.
    start = source.index("\n    { extern char* getenv(", source.index("int64_t sys_fs_open("))
    end = source.index("    /* Determine fopen mode", start)
    source = source[:start] + "\n" + source[end:]
    for name, writing in (("open", "MCLA_FS_MODIFIES(flags)"), ("stat", "0"),
                          ("opendir", "0"), ("mkdir", "1"), ("unlink", "1"),
                          ("rmdir", "1"), ("rename", "1")):
        args = [("old_ps3", "old_host"), ("new_ps3", "new_host")] if name == "rename" else [
            ("ps3_path", "host_path")]
        for guest, host in args:
            call = f"sys_fs_translate_path({guest}, {host}, sizeof({host}));"
            check = (f"if (mcla_resolve({guest}, {host}, sizeof({host}), {writing}))\n"
                     f"        return (int64_t)(int32_t)({writing} ? 0x80010026u : CELL_ENOENT);")
            source = function(source, f"int64_t sys_fs_{name}(", lambda f: once(f, call, check))
    if source.count("sys_fs_translate_path(") != 1:
        raise ValueError("Check remaining syscall path callers")
    return source


def cellfs(source: str) -> str:
    source = function(source, "static int host_path_is_absolute(", lambda _: "")
    source = replace_body(source, "static int translate_path(",
                          "    return mcla_resolve(ps3_path, host_buf, buf_size, 0);")
    for name in ("Open", "Truncate", "Mkdir", "Rename", "Unlink"):
        operands = ("from", "to") if name == "Rename" else ("path",)
        for guest in operands:
            host = f"host_{guest}"
            old = f"translate_path(gpath({guest}), {host}, sizeof({host}))"
            writing = "MCLA_FS_MODIFIES(flags)" if name == "Open" else "1"
            new = f"mcla_resolve(gpath({guest}), {host}, sizeof({host}), {writing})"
            source = function(source, f"s32 cellFs{name}(", lambda f: once(f, old, new))
    # Host permission bits are not a guest API. Refuse changes to protected
    # mounts even on the SDK version that ignores chmod on writable media.
    source = replace_body(source, "s32 cellFsChmod(", """    (void)mode;
    char host[CELL_FS_MAX_FS_PATH_LENGTH];
    return mcla_resolve(gpath(path), host, sizeof host, 1) ? (s32)CELL_EROFS : CELL_OK;""")
    if source.count("translate_path(gpath(") != 3:
        raise ValueError("Check remaining cellFs path callers")
    return source


def savedata(source: str) -> str:
    # Include our callback and commit window in the SDK's quit-time wait.
    return once(source, "return __atomic_load_n(&s_savedata_busy, __ATOMIC_ACQUIRE);",
                "return mcla_saving() || __atomic_load_n(&s_savedata_busy, __ATOMIC_ACQUIRE);")


def generate(sdk: Path, out: Path) -> None:
    out.mkdir(parents=True, exist_ok=True)
    for rel, edit in (("runtime/ppu/ppu_fs.cpp", ppu), ("runtime/syscalls/sys_fs.c", sysfs),
                      ("libs/filesystem/cellFs.c", cellfs), ("libs/system/cellSaveData.c", savedata)):
        source = sdk / rel
        dest = out / source.name
        text = '#include "storage.h"\n' + edit(source.read_text(encoding="utf-8"))
        if not dest.exists() or dest.read_text(encoding="utf-8") != text:
            dest.write_text(text, encoding="utf-8", newline="\n")


if __name__ == "__main__":
    generate(Path(sys.argv[1]), Path(sys.argv[2]))
