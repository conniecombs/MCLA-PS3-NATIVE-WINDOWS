"""Lift the verified game privately. The upstream tools are an out-of-tree build dependency."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import sys

import target

def repair_chain_dispatch(lifter, image):
    # The streamer loads this table's base from a stack spill, not the TOC.
    # Its bctr lands in the same function and must retain that function's frame.
    discover = lifter.discover_jump_tables
    def discover_with_spill(*args, **kwargs):
        tables = discover(*args, **kwargs)
        site = 0x5D101C
        base = site + 4
        offsets = struct.unpack_from('>8i', image, base - 0x10000)
        if min(offsets) != 32 or any(x % 4 or x + base >= 0x5d19b0 for x in offsets):
            raise ValueError("unexpected switch extent")
        targets = sorted(set(base + off for off in offsets))
        if site in tables and tables[site] != targets:
            raise RuntimeError("SDK disagrees on the streamer's switch")
        tables[site] = targets
        return tables
    lifter.discover_jump_tables = discover_with_spill

def guard_branch(directory):
    # The upstream instruction-patch helper supports conditional branches in
    # original code but cannot yet emit a replacement branch. It emitted a
    # guarded nop here, now branch only on the variable-step path.
    count = 0
    for file in directory.glob("ppu_recomp_*.cpp"):
        data = file.read_bytes()
        if b'insn patch 0x004C5FE0:' not in data:
            continue
        lines = data.splitlines(keepends=True)
        if b'loc_004C6064:' not in data:
            raise RuntimeError('expected delta-time target was not recovered')
        for i, line in enumerate(lines):
            if b'insn patch 0x004C5FE0:' in line:
                if b'if (mcla_variable_step)' not in line or b'/* nop */;' not in line:
                    raise RuntimeError('unexpected timing switch')
                lines[i] = line.replace(b'/* nop */;', b'goto loc_004C6064;')
                count += 1
        file.write_bytes(b''.join(lines))
    if count != 1:
        raise RuntimeError(f'expected one timing switch, got {count}')

def streamer_yield(directory):
    key = b'ctx->lr = 0x004D42D8; func_004C4CA0(ctx);'
    replacement = b'ctx->lr = 0x004D42D8; { extern void mcla_wait_reader(ppu_context*); mcla_wait_reader(ctx); }'
    matches = 0
    for file in directory.glob('ppu_recomp_*.cpp'):
        data = file.read_bytes()
        if key in data:
            matches += data.count(key)
            file.write_bytes(data.replace(key,replacement))
    if matches != 1:
        raise RuntimeError('Expected one streaming close wait loop')

def ppu(sdk, work, elf, workers=8):
    image = target.verify_elf(elf)
    tools = sdk/'tools'
    meta, gen = work/'out', work/'lifted'
    subprocess.run([sys.executable, tools/'ppu_loader.py', elf, '-o', meta], check=True)
    target.guards(elf, work/'switches.json')
    sys.path.insert(0, str(tools))
    import ppu_lifter
    repair_chain_dispatch(ppu_lifter, image)
    sys.argv = list(map(str, [tools/'ppu_lifter.py', elf,
        '--functions', meta/'EBOOT.functions.json', '--hle-stubs', meta/'EBOOT.imports.json',
        '--jobs', workers, '--chunks', 224, '--code-end', hex(target.CODE_END),
        '--insn-patches', work/'switches.json', '--output', gen]))
    ppu_lifter.main()
    guard_branch(gen)
    streamer_yield(gen)
    sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
    from analysis import fast_boot
    fast_boot.apply(gen)

def task_options(sdk, image):
    """Lift indirect switch targets and C++ constructor/destructor lists."""
    sys.path.insert(0,str(sdk/'tools'))
    from spu_elf import scan_spu_candidates
    from spu_program_pipeline import code_ranges
    from raw_jobs import indirect_entries
    seen, flags = set(), []
    for offset, info, error in scan_spu_candidates(image):
        if error:
            raise ValueError(error)
        blob = image[offset:offset+info['size']]
        name = 'spu_'+hashlib.sha256(blob).hexdigest()
        if name in seen:
            continue
        seen.add(name)
        seg = info['executable'][0]
        ranges = code_ranges(info)
        base = seg['addr']
        end = max(b for a,b in ranges)
        targets = set(indirect_entries(blob[seg['off']:seg['off']+end-base],base))
        for s in info['sections']:
            if s['flags'] & 3 != 3 or s['size'] < 12 or s['size'] % 4:
                continue
            n = s['size']//4
            if n>256 or s['off']+s['size'] > len(blob):
                continue
            table = struct.unpack_from(f'>{n}I',blob,s['off'])
            if table[0]==0xffffffff and not table[-1]:
                targets.update(table[1:-1])
        if targets:
            if not all(any(a<=p<b and not p%4 for a,b in ranges) for p in targets):
                raise ValueError(f'Invalid ELF function table in {name}')
            print(f'{name[:14]}: {len(targets)} additional static targets')
            flags += ['--extra-funcs',name+'='+','.join(map(hex,sorted(targets)))]
    return flags

def spu(sdk, work, elf):
    flags = task_options(sdk,target.verify_elf(elf))
    out = work/'spu'
    subprocess.run([sys.executable, sdk/'tools'/'build_spu_workloads.py', '--input', elf,
                    '--lifted', out, '--out', out/'spu_workloads.c', '--constructor',*flags], check=True)
    inventory = json.loads((out/'inventory.json').read_text('utf-8'))
    if not inventory['complete'] or len(inventory['programs']) != 12:
        raise RuntimeError("incomplete SPU image coverage")
    sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
    from analysis.overlays import generate
    generate(sdk,work,elf)

if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('phase', choices=['ppu','spu','jobs','all'])
    parser.add_argument('--work', required=True, type=Path)
    parser.add_argument('--sdk', required=True, type=Path)
    parser.add_argument('--workers', type=int, default=min(os.cpu_count() or 1, 12))
    args = parser.parse_args()
    w, sdk = args.work.resolve(),args.sdk.resolve()
    elf = w/'input'/'EBOOT.ELF'
    if args.phase in ('ppu','all'):
        ppu(sdk,w,elf,args.workers)
    if args.phase in ('spu','all'):
        spu(sdk,w,elf)
    if args.phase in ('jobs','all'):
        from raw_jobs import generate
        generate(sdk,w,elf)
