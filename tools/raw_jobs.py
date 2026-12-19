"""Stage raw SPURS job images and generate a separate native function map per job."""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import json
import sys
import subprocess
import re
import struct
import os
import target

def indirect_entries(raw, origin=0):
    """Find SPU switch tables addressed by an ILA and guarded by CLGTI."""
    words = struct.unpack(f">{len(raw)//4}I", raw)
    addresses = set()
    for i, instr in enumerate(words):
        if instr >> 21 != 0x1a8:  # bi
            continue
        base = origin + (i+1)*4
        window = words[max(0,i-32):i]
        if not any(w >> 25 == 0x21 and (w >> 7) & 0x3ffff == base for w in window):
            continue
        bounds = [1+((w>>14)&1023) for w in window if w>>24 == 0x5c]
        if not bounds:
            continue
        count = bounds[-1]
        # Non-relocatable tasks here link to 0x3000 and branch directly
        # through a table of local addresses. Raw/PIC jobs add their base.
        delta = 0 if origin else base
        dest = [(delta+w)&0xffffffff for w in words[i+1:i+1+count]]
        if len(dest) != count or any(p&3 or not origin<=p<origin+len(raw) or base<=p<base+count*4 for p in dest):
            raise ValueError(f'Unrecognized SPU jump table at {base:#x}')
        addresses.update(dest)
    return sorted(addresses)


def generate(sdk, work, elf):
    data = target.verify_elf(elf)
    sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'analysis'))
    sys.path.insert(0, str(sdk / 'tools'))
    from jobs import discover_jobs
    from wrap_spu_elf import wrap
    parts = discover_jobs(elf)
    if len(parts) != 14:
        raise RuntimeError("Expected 14 raw jobs in this revision")
    out = work / 'raw'
    out.mkdir(exist_ok=True)
    def lift(job):
        ea = job['ea']
        base, n = job['offset'], job['size']
        raw = data[base:base+n]
        folder = out / f'j_{ea:x}'
        folder.mkdir(exist_ok=True)
        file = folder / 'local.elf'
        file.write_bytes(wrap(raw, base=0, entry=0))
        prefix = f'j_{ea:x}_'
        flags = [sys.executable, sdk/'tools'/'spu_lifter.py', '--auto-functions',file,
                 '--symbol-prefix',prefix,'--output',folder,'--report',folder/'report.json']
        if not job['code_size_inferred']:
            raise RuntimeError('could not infer end of SPU code')
        flags += ['--code-end', str(job['code_size'])]
        targets = indirect_entries(raw[:job['code_size']])
        if targets:
            flags.extend(['--extra-funcs', ','.join(map(hex, targets))])
        job['indirect_entries'] = len(targets)
        if int(os.environ.get('MCLA_TRACE_JOB','0'),0) == ea:
            flags.append('--trace')
        with (folder/'generation.log').open('w',encoding='utf-8') as log:
            subprocess.run(flags, check=True, stdout=log, stderr=subprocess.STDOUT)
        for src in ['spu_recomp.c','spu_recomp.h']:
            file = folder / src
            text = file.read_text('utf-8').replace('../../runtime/spu/','')
            file.write_text(text,encoding='utf-8',newline='\n')
        fp = 1469598103934665603
        for b in raw:
            fp = ((fp ^ b) * 1099511628211) & 0xffffffffffffffff
        code = (folder/'spu_recomp.c').read_text(encoding='utf8')
        if f'void {prefix}spu_func_00000000(' not in code:
            raise ValueError('missing job entry point')
        notes = re.findall(r'spu_unsupported\((0x[0-9A-Fa-f]+), "([^"]+)"',code)
        print(f'job {ea:08x} {n} bytes, hash {fp:016x}, {len(notes)} decode diagnostics')
        return (prefix, fp, ea, notes)

    heads = ['#include "spu_workload.h"','extern void spu_begin_image(int);']
    calls = ['void mcla_raw_jobs(void) {']
    with ThreadPoolExecutor(max_workers=6) as pool:
        for (prefix, fp, addr, notes), desc in zip(pool.map(lift,parts), parts):
            # One image ID per binary because every raw job starts at LS zero.
            heads += [f'extern void {prefix}spu_func_00000000(spu_context*);',
                      f'extern void {prefix}spu_recomp_register(void);']
            calls += [f'    spu_begin_image({addr});', f'    {prefix}spu_recomp_register();',
                      f'    spu_workload_register_img(0x{fp:016x}ull, {prefix}spu_func_00000000, {addr}, "{prefix}");']
            desc['decode_diagnostics'] = notes
    (out/'job_map.c').write_text('\n'.join(heads+calls+['}', '']),encoding='ascii')
    (out/'coverage.json').write_text(json.dumps(parts,indent=2),encoding='utf-8')
