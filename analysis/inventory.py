#!/usr/bin/env python3
"""Generate a private static inventory from a PS3 PPU executable and a pinned ps3recomp SDK.

Only decoded metadata is written. No disassembly, game payload, runtime probes or remote
lookups are required. See README.md for limits, in particular the syscall heuristic.
"""
from __future__ import annotations

import argparse
from collections import Counter, defaultdict
from dataclasses import dataclass
import hashlib
import json
import mmap
from pathlib import Path
import re
import struct
import sys

PT_LOAD = 1
PT_PROCESS = 0x60000001
PT_LINK = 0x60000002
PT_PRX_RELA = 0x700000A4
PRX = 0xFFA4
PT_TYPES = {1: "LOAD", 2: "DYNAMIC", 4: "NOTE", 7: "TLS", PT_PROCESS: "PROCESS",
            PT_LINK: "PROCESS_PRX", PT_PRX_RELA: "PRX_RELA"}
SHT_TYPES = {0: "NULL", 1: "PROGBITS", 2: "SYMTAB", 3: "STRTAB", 4: "RELA",
             7: "NOTE", 8: "NOBITS", 9: "REL", 11: "DYNSYM"}


def hx(number: int) -> str:
    return f"0x{number:08X}"


class InvalidImage(ValueError):
    """The requested read would be invalid for this file."""


def check(condition: bool, message: str):
    if not condition:
        raise InvalidImage(message)


def without_comments(path: Path) -> str:
    source = path.read_text(encoding="utf-8", errors="replace")
    return re.sub(r"/\*.*?\*/|//[^\n]*", " ", source, flags=re.S)


class Symbols:
    """Correlate declared NIDs with *possible* bindings in the selected SDK's sources."""

    def __init__(self, sdk: Path, names: Path | None):
        tools = sdk / "tools"
        for module in ("nid_database", "gen_hle_nids", "spu_elf"):
            check((tools / (module + ".py")).is_file(), f"Missing {module}.py in SDK tools")
        sys.path.insert(0, str(tools))
        import nid_database
        import gen_hle_nids
        import spu_elf

        self.spu = spu_elf
        compute = nid_database.compute_nid
        catalog = nid_database.NIDDatabase()
        for module, identifier in nid_database._BUILTIN_FUNCTIONS:
            catalog.add(module, identifier)
        catalog.load_json(tools / "nid_from_protos.json")
        self.names = {nid: name for nid, _, name in catalog.all_entries() if compute(name) == nid}
        self.hle = {}
        # Use the SDK's own module discovery and function pattern. A name alone does
        # not prove a handler exists. Manual context handlers can override this list.
        modules = set(gen_hle_nids.discover_all())
        for source in sorted((sdk / "libs").glob("*/*.c")):
            if source.stem not in modules:
                continue
            for match in gen_hle_nids.DEF_RE.finditer(source.read_text(encoding="latin1")):
                name = match[1]
                self.names.setdefault(compute(name), name)
                self.hle.setdefault(compute(name), f"generated/{name}")
        ctx = re.compile(r'\bps3_hle_register(?:_ctx)?\s*\(\s*(?:'
                         r'ps3_compute_nid\(\s*"(\w+)"\s*\)|(0x\w+?)u?)\s*,\s*"(\w+)"\s*,\s*(\w+)')
        for src in ("ppu_fs.cpp", "ppu_sysprx.cpp", "ppu_hle.cpp", "ppu_loader.cpp"):
            for hashed, literal, name, function in ctx.findall(without_comments(sdk / "runtime/ppu" / src)):
                nid = compute(hashed) if hashed else int(literal, 0)
                if compute(name) == nid:
                    self.names.setdefault(nid, name)
                self.hle[nid] = f"{src}/{function}"
        # Supplement the built-in database with known symbol names, never arbitrary
        # NID => name assignments. Duplicate names must agree on the hash.
        for symbol in ("module_start", "module_stop", "module_exit", "module_prologue",
                       "module_epilogue", "module_info", "module_sdk_version"):
            self.names.setdefault(compute(symbol), symbol)
        if names:
            for entry in names.read_text(encoding="utf-8-sig").splitlines():
                name = entry.partition("#")[0].strip()
                if name:
                    check(name.isidentifier() and name.isascii(), "Expected one C identifier per line")
                    nid = compute(name)
                    check(self.names.setdefault(nid, name) == name, f"Conflicting names for {hx(nid)}")
        sysdir = sdk / "runtime/syscalls"
        header = without_comments(sysdir / "lv2_syscall_table.h")
        defs = {k: int(v) for k, v in re.findall(r"^#define\s+(SYS_\w+)\s+(\d+)\b", header, re.M)}
        self.sysnames = {number: key.lower() for key, number in defs.items()}
        self.systargets = defaultdict(list)
        calls = re.compile(r"\blv2_syscall_register\s*\(\s*\w+\s*,\s*(\w+)\s*,\s*(\w+)\s*\)")
        for src in [*sorted(sysdir.glob("*.c")), sdk / "runtime/spu/spu_raw.c", sdk / "libs/video/sys_rsx.c"]:
            for key, func in calls.findall(without_comments(src)):
                number = int(key) if key.isdigit() else defs.get(key)
                if number is None:
                    continue
                self.systargets[number].append(func)
                self.sysnames.setdefault(number, re.sub(r"^sc_", "sys_", func.removesuffix("_handler")))


@dataclass(frozen=True)
class Segment:
    kind: int
    flags: int
    offset: int
    va: int
    pa: int
    size: int
    memory: int
    alignment: int

    def info(self) -> dict:
        return dict(type=PT_TYPES.get(self.kind, hx(self.kind)), file_offset=hx(self.offset),
                    va=hx(self.va), pa=hx(self.pa), file_bytes=self.size, memory_bytes=self.memory,
                    flags="".join(c if self.flags & b else "-" for b, c in [(4, "R"), (2, "W"), (1, "X")]),
                    alignment=self.alignment)


class PPU:
    """Big-endian ELF64 reader. File offsets and guest effective addresses are kept distinct."""

    def __init__(self, data, base=0):
        self.data = data
        self.base = base
        self.notes = []
        self.extent = 0
        check(data[base:base+4] != b"SCE\0", "SELF container supplied, expected a decrypted ELF")
        (ident, self.kind, cpu, version, self.entry, phoff, shoff, _flags, hsize,
         phstride, phcount, shstride, shcount, shstr) = self.read(">16sHHIQQQIHHHHHH", 0)
        check(ident[:7] == b"\x7fELF\x02\x02\x01" and cpu == 21 and version == 1,
              "Expected a big-endian ELF64 PowerPC64 executable")
        check(self.kind in (2, 3, PRX), "Unexpected ELF type")
        check(hsize == 64 and phstride == 56 and 0 < phcount < 0xffff and phoff >= hsize,
              "Invalid program header table")
        check(not shcount or (shoff >= hsize and shstride == 64 and shstr < shcount),
              "Invalid section header table")
        check(shcount or not (shoff or shstr), "Extended section counts are unsupported")
        self.segments = []
        self.loads = []
        for i in range(phcount):
            seg = Segment(*self.read(">IIQQQQQQ", phoff + i * phstride))
            if seg.size:
                self.bounds(seg.offset, seg.size)
            if seg.kind == PT_LOAD:
                check(seg.size <= seg.memory and seg.va + seg.memory <= 2**32,
                      f"Invalid PT_LOAD at {hx(seg.va)}")
                self.loads.append(seg)
            self.segments.append(seg)
        check(self.loads, "Missing PT_LOAD")
        self.sections = []
        for i in range(shcount):
            start, typ, flags, va, pos, size, link, info, align, stride = self.read(
                ">IIQQQQIIQQ", shoff + i * shstride)
            if typ not in (0, 8) and size:
                self.bounds(pos, size)
            self.sections.append(dict(index=i, name_offset=start, kind=typ, flags=flags, va=va,
                                      offset=pos, size=size, link=link, info=info, align=align, stride=stride))
        strings = b""
        if shstr:
            table = self.sections[shstr]
            check(table["kind"] == 3 and table["size"] <= 2**24, "Invalid section name string table")
            end = table["offset"] + table["size"]
            strings = data[base + table["offset"]:base + end]
        for sec in self.sections:
            idx = sec.pop("name_offset")
            sec["name"] = strings[idx:idx+512].partition(b"\0")[0].decode("ascii", "replace")

    def bounds(self, pos, size):
        check(0 <= pos and 0 <= size and pos + size <= len(self.data) - self.base,
              f"File range {hx(pos)} + {size} exceeds image")
        self.extent = max(self.extent, pos + size)

    def read(self, fmt, offset):
        self.bounds(offset, struct.calcsize(fmt))
        return struct.unpack_from(fmt, self.data, self.base + offset)

    def position(self, va, size):
        for seg in self.loads:
            if seg.va <= va and va + size <= seg.va + seg.size:
                return seg.offset + va - seg.va
        raise InvalidImage(f"Address {hx(va)} + {size} does not map to file-backed PT_LOAD")

    def guest(self, fmt, va):
        return self.read(fmt, self.position(va, struct.calcsize(fmt)))

    def name(self, va):
        if not va:
            return "(module)"
        start = self.base + self.position(va, 1)
        field = self.data[start:start+256]
        end = field.find(b"\0")
        check(end >= 0, "Unterminated module name")
        self.position(va, end + 1)
        return field[:end].decode("ascii", "replace")

    def code_ranges(self):
        ranges = []
        for sec in self.sections:
            if sec["flags"] & 6 == 6 and sec["kind"] == 1 and sec["size"]:
                start, end = sec["va"], sec["va"] + sec["size"]
                if any(s.flags & 1 and s.va <= start and end <= s.va + s.size for s in self.loads):
                    check(self.position(start, sec["size"]) == sec["offset"], "Unmapped code section")
                    ranges.append((start, end))
        if not ranges:
            self.notes.append("No executable sections available. Code scans include data in executable segments.")
            ranges = [(s.va, s.va + s.size) for s in self.loads if s.flags & 1 and s.size]
        return sorted(ranges)

    def descriptors(self, ranges):
        # An executable's e_entry is an address of an OPD, not the start of instructions.
        # A relocatable PRX has a different entry mechanism (its module exports).
        def is_code(target):
            return target % 4 == 0 and any(low <= target < high for low, high in ranges)

        entry = dict(header=hx(self.entry), code=None, toc=None)
        if self.kind == 2:
            if is_code(self.entry):
                entry["code"] = hx(self.entry)
                self.notes.append("Entry points directly to code. No entry OPD was inferred.")
            else:
                function, toc = self.guest(">II", self.entry)
                check(is_code(function), "Entry OPD does not point to executable bytes")
                entry.update(code=hx(function), toc=hx(toc))
        candidates = [s for s in self.sections if s["kind"] == 1 and (s["name"] == ".opd" or
                      (entry["toc"] and s["va"] <= self.entry < s["va"] + s["size"]))]
        records = []
        if candidates:
            section = min(candidates, key=lambda s: (s["name"] != ".opd", s["size"]))
            start, size = section["va"], section["size"]
            check(size <= 8 * 1_000_000, "Excessive descriptor count")
            skipped = []
            for addr in range(start, start + size - 7, 8):
                fn, toc = self.guest(">II", addr)
                if not is_code(fn):
                    skipped.append(hx(addr))
                    continue
                records.append(dict(address=hx(addr), function=hx(fn), toc=hx(toc)))
            if size % 8:
                self.notes.append("Descriptor section ends in a partial row.")
            if skipped:
                self.notes.append(f"{len(skipped)} OPD slots have no executable target.")
            region = dict(section=section["index"], start=hx(start), bytes=size, skipped=skipped)
        else:
            region = None
            if entry["toc"]:
                records.append(dict(address=entry["header"], function=entry["code"], toc=entry["toc"]))
                self.notes.append("No OPD section identified. Only the entry descriptor is included.")
        return entry, dict(region=region, count=len(records),
                           unique_targets=len({r["function"] for r in records}),
                           toc_histogram=dict(Counter(r["toc"] for r in records)), rows=records)

    def linkage(self, symbols):
        process = {}
        tables = None
        if self.kind in (3, PRX):
            at = self.loads[0].pa & 0xFFFFFFFF
            if at:
                _attr, _ver, raw_name, toc, *tables = self.read(">HH28s5I", at)
                process.update(module_name=raw_name.partition(b"\0")[0].decode("ascii", "replace"),
                               toc=hx(toc), module_info_offset=hx(at))
            else:
                self.notes.append("Module has no SCE module-info pointer.")
        else:
            for seg in self.segments:
                if seg.kind == PT_PROCESS and seg.size >= 24:
                    _size, magic, _version, sdk, priority, stack = self.read(">4IiI", seg.offset)
                    if magic == 0x13BCC5F6:
                        process.update(sdk=hx(sdk), primary_priority=priority, primary_stack_bytes=stack)
                    else:
                        self.notes.append("Unrecognized process parameter header.")
                if seg.kind == PT_LINK:
                    check(seg.size >= 32, "Truncated process PRX metadata")
                    size, magic, version, _, *tables = self.read(">8I", seg.offset)
                    check(size >= 32 and magic == 0x1B434CEC, "Invalid process PRX metadata")
                    process["prx_version"] = version
        if tables is None:
            self.notes.append("No SCE library tables found.")
            return process, [], []
        exports = self.library_rows(*tables[:2], False, symbols)
        imports = self.library_rows(*tables[2:], True, symbols)
        return process, imports, exports

    def library_rows(self, start, end, imported, symbols):
        rows = []
        check(start <= end, "Inverted library table bounds")
        while start < end:
            size, _, version, flags, nf, nv, nt, name_ptr, nid_ptr, slot_ptr = self.guest(
                ">BB5H4x3I", start)
            size = size or 44
            check(start + size <= end and size >= 28, "Invalid library header length")
            self.position(start, size)
            lib = self.name(name_ptr)
            kinds = [("function", nf), ("variable", nv), ("tls", nt)]
            for i, (kind, count) in enumerate(kinds):
                if not count:
                    continue
                if imported and i:
                    required = 28 + i * 8
                    check(size >= required, f"Short {kind} import block in {lib}")
                    nid_ptr, slot_ptr = self.guest(">II", start + required - 8)
                check(nid_ptr and slot_ptr, f"Missing {kind} pointers for {lib}")
                check(len(rows) + count < 1_000_000, "Excessive library declarations")
                for j in range(count):
                    nid, = self.guest(">I", nid_ptr + j * 4)
                    value, = self.guest(">I", slot_ptr + j * 4)
                    row = dict(library=lib, kind=kind, nid=hx(nid), name=symbols.names.get(nid),
                               table=hx(start), flags=hx(flags), version=version, address=hx(value),
                               slot=hx(slot_ptr + j * 4))
                    if imported and kind == "function":
                        row["sdk_binding"] = symbols.hle.get(nid)
                        if flags & 0x2000:
                            refs, = self.guest(">I", nid_ptr + 4 * (count + j))
                            row["reference_table"] = hx(refs)
                    rows.append(row)
                # The export arrays pack functions, variables and TLS consecutively.
                nid_ptr += count * 4
                slot_ptr += count * 4
            start += size
        return rows

    def relocations(self):
        # Deduplicate if PT_SCE_PPURELA and SHT_RELA point to the same rows.
        tables = [(s.offset, s.size, 24, True, True) for s in self.segments if s.kind == PT_PRX_RELA]
        for section in self.sections:
            if section["kind"] in (4, 9):
                rela = section["kind"] == 4
                tables.append((section["offset"], section["size"], section["stride"] or (24 if rela else 16),
                               rela, False))
        result = {}
        for start, size, stride, rela, sce in tables:
            check(stride >= (24 if rela else 16) and size % stride == 0, "Invalid relocation stride")
            check(len(result) + size // stride < 1_000_000, "Excessive relocation count")
            for at in range(start, start + size, stride):
                location, info, *values = self.read(">QQq" if rela else ">QQ", at)
                row = dict(file_offset=hx(at), target=hx(location), type=info & 0xFFFFFFFF,
                           symbol=info >> 32, addend=values[0] if values else None)
                if sce:
                    row.update(target_segment=(info >> 32) & 0xFF, symbol_segment=(info >> 40) & 0xFF)
                result.setdefault(at, row)
        return list(result.values())

    def inventory(self, symbols):
        ranges = self.code_ranges()
        entry, opd = self.descriptors(ranges)
        process, imports, exports = self.linkage(symbols)
        sections = []
        for section in self.sections:
            s = section.copy()
            kind = s.pop("kind")
            s.update(type=SHT_TYPES.get(kind, hx(kind)), va=hx(s["va"]), offset=hx(s["offset"]))
            sections.append(s)
        sites, calls = self.instructions(ranges, imports)
        for entry_row in imports:
            if entry_row["kind"] == "function":
                entry_row["direct_branches"] = calls.get(entry_row["address"], [])
        for site in sites:
            num = site["number"]
            site.update(name=symbols.sysnames.get(num), sdk_targets=symbols.systargets.get(num, []))
        return dict(elf_type=hx(self.kind), entry=entry, process=process, opd=opd,
                    segments=[s.info() for s in self.segments], sections=sections,
                    executable_ranges=[dict(start=hx(a), end_exclusive=hx(b)) for a, b in ranges],
                    imports=imports, exports=exports, relocations=self.relocations(),
                    syscall_sites=sites, notes=self.notes)


    def instructions(self, ranges, imports):
        """Collect immediate references to import stubs and direct branch predecessors."""
        stubs = {int(i["address"], 16) for i in imports if i["kind"] == "function"}
        calls = defaultdict(list)
        incoming = defaultdict(list)
        locations = []
        call_targets = set()
        for low, high in ranges:
            check(low % 4 == high % 4 == 0, "Unaligned PPU code")
            start = self.base + self.position(low, high - low)
            code = self.data[start:start+high-low]
            for n, (word,) in enumerate(struct.iter_unpack(">I", code)):
                primary = word >> 26
                if primary in (16, 18):
                    source = low + 4 * n
                    sign = 1 << (15 if primary == 16 else 25)
                    delta = ((word & (2 * sign - 4)) ^ sign) - sign
                    target = (delta + (0 if word & 2 else source)) & 0xFFFFFFFF
                    if word & 1:
                        call_targets.add(target)
                    else:
                        incoming[target].append(source)
                    if target in stubs:
                        calls[hx(target)].append(dict(address=hx(source), link=bool(word & 1)))
                elif word == 0x44000002:
                    locations.append(low + 4 * n)
        sites = [self.infer_syscall(pc, ranges, incoming, call_targets) for pc in locations]
        return sites, calls

    def infer_syscall(self, pc, ranges, edges, call_targets):
        """Backtrack r11 across local direct branches. Stop at anything that could clobber it."""
        pending = [(pc, 11)]
        visited = set()
        candidates = {}
        barriers = set()
        while pending:
            at, reg = pending.pop()
            if (at, reg) in visited:
                continue
            if len(visited) >= 128:
                barriers.add("search limit")
                break
            visited.add((at, reg))
            if at in call_targets:
                barriers.add("entry from call")
            # The r11 value at an ordinary non-link branch originates before that branch.
            pending.extend((source, reg) for source in edges.get(at, []))
            address = at - 4
            if not any(a <= address < b for a, b in ranges):
                if at not in edges:
                    barriers.add("code boundary")
                continue
            word, = self.guest(">I", address)
            op, rt, ra, rb, xo = word >> 26, word >> 21 & 31, word >> 16 & 31, word >> 11 & 31, word >> 1 & 1023
            if op == 14 and rt == reg and not ra:             # li (addi rt,0,simm)
                candidates[hx(address)] = (word & 0xffff) - ((word & 0x8000) << 1)
                continue
            if op in (16, 18) or (op == 19 and xo in (16, 528)):
                if word & 1:
                    barriers.add("call")
                    continue
                if op == 18 or rt & 20 == 20:               # no fallthrough
                    continue
            elif op == 31 and xo == 444 and ra == reg and rt == rb:
                reg = rt                                    # mr (or ra,rt,rt)
            elif op in (7, 8, 12, 13, 14, 15, 32, 34, 40, 42) or (
                    op == 58 and (word & 3) in (0, 2)) or (op == 31 and xo in (40, 235, 266, 339, 491)):
                if rt == reg:
                    barriers.add("register overwritten")
                    continue
            elif op in (20, 21, 23, 24, 25, 26, 27, 28, 29, 30) or (op == 31 and xo in (444, 986)):
                if ra == reg:
                    barriers.add("register overwritten")
                    continue
            elif op in (10, 11, 36, 38, 44, 48, 50, 52, 54) or (
                    op == 62 and (word & 3) == 0) or (op == 31 and xo in (0, 32, 144, 151, 467)):
                pass                                        # compares, stores, non-GPR destinations
            else:
                barriers.add("unknown effect or previous syscall")
                continue
            pending.append((address, reg))
        values = set(candidates.values())
        number = next(iter(values)) if len(values) == 1 and not barriers else None
        if len(values) > 1:
            barriers.add("inconsistent predecessors")
        if not values and not barriers:
            barriers.add("no immediate predecessor")
        return dict(address=hx(pc), number=number, immediate_sites=candidates, barriers=sorted(barriers))


def embedded_spus(data, symbols, container=None):
    """Inventory complete SPU images and the reasons invalid candidates were rejected."""
    out = []
    for offset, info, error in symbols.spu.scan_spu_candidates(data):
        item = dict(file_offset=hx(offset), error=error)
        if info:
            size = info["size"]
            raw = data[offset:offset+size]
            item.update(bytes=size, sha256=hashlib.sha256(raw).hexdigest(), entry=hx(info["entry"]),
                        loads=info["loads"], executable_segments=len(info["executable"]),
                        entry_in_code=any(p["addr"] <= info["entry"] < p["addr"]+p["filesz"]
                                          for p in info["executable"]))
            if container is not None:
                item["ppu_va"] = next((hx(seg.va + offset - seg.offset) for seg in container.loads
                                       if seg.offset <= offset and offset + size <= seg.offset + seg.size), None)
        out.append(item)
    return out


def embedded_prxs(data, symbols):
    """Find unwrapped PPU modules by ELF identity. Skip wrapped SELF headers."""
    result = []
    pos = 1
    while (pos := data.find(b"\x7fELF\x02\x02\x01", pos)) >= 0:
        if data[pos+16:pos+20] in (b"\xff\xa4\x00\x15", b"\0\x03\0\x15"):
            item = dict(file_offset=hx(pos))
            try:
                image = PPU(data, pos)
                item.update(elf=image.inventory(symbols), bytes=image.extent,
                            sha256=hashlib.sha256(data[pos:pos+image.extent]).hexdigest())
            except InvalidImage as error:
                item["error"] = str(error)
            result.append(item)
        pos += 4
    return result


def inspect_file(path, symbols, primary=False):
    check(path.stat().st_size > 0, f"Empty input {path.name}")
    with path.open("rb") as handle, mmap.mmap(handle.fileno(), 0, access=mmap.ACCESS_READ) as data:
        result = dict(name=path.name, bytes=len(data), sha256=hashlib.sha256(data).hexdigest())
        if not primary and data[:4] == b"SCE\0":
            result.update(kind="SELF", note="Wrapped module, metadata and executable not decoded.")
            return result
        ppu = None
        if primary or data[:7] == b"\x7fELF\x02\x02\x01":
            ppu = PPU(data)
            result.update(kind="PPU", elf=ppu.inventory(symbols))
        else:
            result.update(kind="other")
        result["spu_images"] = embedded_spus(data, symbols, ppu)
        result["embedded_prxs"] = embedded_prxs(data, symbols)
        return result



def summarize(image):
    imports = image["imports"]
    funcs = [i for i in imports if i["kind"] == "function"]
    sites = image["syscall_sites"]
    return dict(opds=image["opd"]["count"], unique_opd_targets=image["opd"]["unique_targets"],
                imports=len(imports), imported_libraries=len({i["library"] for i in imports}),
                resolved_names=sum(bool(i["name"]) for i in imports), function_imports=len(funcs),
                sdk_binding_candidates=sum(bool(i["sdk_binding"]) for i in funcs),
                direct_import_branches=sum(len(i["direct_branches"]) for i in funcs),
                directly_referenced_stubs=sum(bool(i["direct_branches"]) for i in funcs),
                exports=len(image["exports"]), relocation_entries=len(image["relocations"]),
                sc_sites=len(sites), inferred_sc_ids=len({s["number"] for s in sites} - {None}),
                unresolved_sc_sites=sum(s["number"] is None for s in sites))


def evidence_symbols(image):
    for row in image["imports"]:
        binding = row.get("sdk_binding")
        if row["kind"] == "function" and not binding:
            yield f"- No SDK registration found for {row['library']} / {row['name'] or row['nid']}."
        elif binding and binding.split("/")[-1] in {"crt_ok", "hle_net_zero", "hle_net_wouldblock"}:
            yield f"- {row['library']} / {row['name'] or row['nid']} uses a limited handler ({binding})."
    checked = set()
    for site in image["syscall_sites"]:
        if site["number"] is None or site["number"] in checked:
            continue
        checked.add(site["number"])
        targets = site["sdk_targets"]
        if not targets or all("stub" in t for t in targets):
            yield f"- No non-stub registration identified for syscall {site['number']} ({site['name'] or '?'})."


def markdown(report):
    main = report["executable"]
    image = main["elf"]
    counts = report["summary"]
    entry = image["entry"]
    out = [
        "# Private PS3 static inventory", "",
        f"**{main['name']}** · {main['bytes']:,} bytes · SHA-256 `{main['sha256']}`", "",
        f"Entry descriptor {entry['header']} resolves to **{entry['code']}**, initial r2 **{entry['toc']}**.",
        f"Found {counts['opds']:,} OPD entries pointing to {counts['unique_opd_targets']:,} distinct code addresses.",
        f"The executable declares {counts['imports']} imports from {counts['imported_libraries']} libraries, "
        f"{counts['exports']} exports and {counts['relocation_entries']} relocation records.",
        f"Identified {counts['resolved_names']} import names by NID. Found possible SDK registrations for "
        f"{counts['sdk_binding_candidates']} of {counts['function_imports']} imported functions.",
        f"Found {counts['direct_import_branches']} direct branches to "
        f"{counts['directly_referenced_stubs']} distinct import stubs.",
        f"Identified {counts['sc_sites']} candidate syscall sites and inferred {counts['inferred_sc_ids']} "
        f"distinct IDs. {counts['unresolved_sc_sites']} sites remain unresolved.", "",
        "## Evidence limits", "",
        "This report inspects files only. An import declaration or direct branch does not establish execution. "
        "NID names are hash matches. SDK registrations come from source text and can point to stubs. "
        "Custom port bindings, build flags and dynamic PRX resolution can change runtime coverage.",
        "Syscall numbers come from bounded backward analysis of r11 at aligned sc instructions. "
        "Only fallthrough and direct non-link paths are followed. Code-like data, indirect entries "
        "and unreachable paths can affect the results. Per-site evidence is in inventory.json.",
        "The SPU scan recognizes complete, uncompressed big-endian ELF images. It does not extract "
        "compressed archive members, recognize raw SPURS job blobs or prove successful execution.", "",
        "## Input coverage", "",
        "| File | Kind | Bytes | SPU candidates | Embedded PRX candidates |",
        "|---|---|---:|---:|---:|",
    ]
    files = [main, *report["additional_files"]]
    for item in files:
        out.append(f"| {item['name']} | {item['kind']} | {item['bytes']} | "
                   f"{len(item.get('spu_images', []))} | {len(item.get('embedded_prxs', []))} |")
    out += ["", f"Module scan scope includes {report['scan_scope']}.", ""]
    out += [f"- {f['name']} — {f['note']}" for f in files if "note" in f]
    out += [f"- {note}" for note in image["notes"]]
    out += ["", "## SPU images", "",
            "| Container | File offset | PPU VA | LS entry | Bytes | SHA-256 prefix or error |",
            "|---|---|---|---|---:|---|"]
    for item in files:
        for s in item.get("spu_images", []):
            out.append(f"| {item['name']} | {s['file_offset']} | {s.get('ppu_va') or '—'} | "
                       f"{s.get('entry', '—')} | {s.get('bytes', '—')} | {s['error'] or s['sha256'][:16]} |")
    entries = defaultdict(set)
    for item in files:
        for s in item.get("spu_images", []):
            if not s["error"]:
                entries[s["entry"]].add(s["sha256"])
    out += [""]
    for address, hashes in sorted(entries.items()):
        if len(hashes) > 1:
            out.append(f"- {len(hashes)} different images use LS entry {address}. "
                       "Dispatch must also identify the image.")
    out += ["", "## PPU sections", "",
            "| Index | Name | Kind | Flags | VA | File offset | Size |",
            "|---:|---|---|---|---|---|---:|"]
    for s in image["sections"]:
        out.append(f"| {s['index']} | {s['name'] or '—'} | {s['type']} | {hex(s['flags'])} | "
                   f"{s['va']} | {s['offset']} | {s['size']} |")
    out += ["", "## SDK coverage to review", "", *evidence_symbols(image)]
    for title in ("imports", "exports"):
        out += ["", f"## PPU {title}", ""]
        if not image[title]:
            out += ["No entries found."]
            continue
        out += ["| Library | Kind | NID | Name | Address | Direct references | SDK candidate |",
                "|---|---|---|---|---|---:|---|"]
        for i in image[title]:
            calls = str(len(i["direct_branches"])) if "direct_branches" in i else "—"
            out.append(f"| {i['library']} | {i['kind']} | {i['nid']} | {i['name'] or '?'} | "
                       f"{i['address']} | {calls} | {i.get('sdk_binding') or '—'} |")
    out += ["", "## LV2 syscall candidates", "",
            "| Number | Name | Count | Site example | SDK registration candidates |", "|---:|---|---:|---|---|"]
    groups = defaultdict(list)
    for site in image["syscall_sites"]:
        groups[site["number"]].append(site)
    for number in sorted(groups, key=lambda i: -1 if i is None else i):
        group, example = groups[number], groups[number][0]
        out.append(f"| {number if number is not None else '?'} | {example['name'] or '?'} | "
                   f"{len(group)} | {example['address']} | {', '.join(example['sdk_targets']) or '—'} |")
    out += ["", "The JSON report includes each OPD, relocation and syscall site, all direct import references, "
            "module metadata, full hashes, local-store ranges and rejected ELF candidates.", ""]
    return "\n".join(out)


def collect(elf: Path, symbols, root: Path | None, scan_archives: bool):
    main = inspect_file(elf, symbols, True)
    suffixes = {".prx", ".sprx"}
    if scan_archives:
        suffixes.add(".rpf")
    folder = (root or elf.parent).resolve(strict=True)
    check(folder.is_dir(), "Module search root must be a directory")
    additional = []
    for path in sorted(folder.rglob("*")):
        if path.suffix.lower() in suffixes and path.is_file() and path.resolve() != elf.resolve():
            item = inspect_file(path, symbols)
            item["name"] = path.relative_to(folder).as_posix()
            additional.append(item)
    scope = f"{', '.join(sorted(suffixes))} under " + ("the supplied root" if root else "the ELF directory")
    return dict(schema_version=1, summary=summarize(main["elf"]), scan_scope=scope,
                executable=main, additional_files=additional)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--elf", type=Path, required=True, help="Decrypted big-endian PPU ELF64")
    parser.add_argument("--sdk", type=Path, required=True, help="Trusted ps3recomp source checkout")
    parser.add_argument("--out", type=Path, required=True, help="Private output directory")
    parser.add_argument("--root", type=Path, help="Search .prx and .sprx below this directory (default ELF parent)")
    parser.add_argument("--scan-archives", action="store_true", help="Also scan raw .rpf files for embedded ELFs")
    parser.add_argument("--names", type=Path, default=Path(__file__).with_name("firmware_symbols.txt"),
                        help="Optional list of candidate public firmware identifiers, one per line")
    args = parser.parse_args()
    try:
        symbols = Symbols(args.sdk.resolve(), args.names)
        report = collect(args.elf, symbols, args.root, args.scan_archives)
        args.out.mkdir(parents=True, exist_ok=True)
        for name, text in (("inventory.json", json.dumps(report, indent=2, ensure_ascii=False) + "\n"),
                           ("inventory.md", markdown(report))):
            target = args.out / name
            check(target.resolve() != args.elf.resolve(), "Refusing to overwrite input")
            target.write_text(text, encoding="utf-8", newline="\n")
    except (OSError, ImportError, ValueError, struct.error) as issue:
        parser.error(str(issue))
    print(json.dumps(report["summary"], indent=2))


if __name__ == "__main__":
    main()
