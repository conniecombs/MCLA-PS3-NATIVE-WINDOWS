"""Build an offline, private Windows executable from the supported retail dump."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time

import deps
import media
from target import TITLE, VERSION, ELF_HASH, SDK_REVISION

SOURCE = Path(__file__).resolve().parents[1]
PYTHON = Path(sys.executable).resolve()
MARKER = ".mcla-private"
RECEIPT = "MCLA private build for " + TITLE + " " + VERSION + "\n"


def separated(root: Path, *others: Path):
    root = root.resolve()
    for folder in others:
        folder = folder.resolve()
        if root.is_relative_to(folder) or folder.is_relative_to(root):
            raise ValueError(f"Choose separate folders for {root} and {folder}")


def mark(root: Path):
    root.mkdir(parents=True,exist_ok=True)
    label = root / MARKER
    if label.exists():
        if label.read_text("ascii") != RECEIPT:
            raise ValueError(f"Wrong build marker in {root}")
        return
    if any(root.iterdir()):
        raise FileExistsError(f"Choose an empty destination or an existing MCLA private build, got {root}")
    (root/".gitignore").write_text("*\n",encoding="ascii")
    label.write_text(RECEIPT,encoding="ascii")


def arguments():
    p = argparse.ArgumentParser(description=__doc__)
    for name in ("disc","work","cache","output"):
        p.add_argument("--"+name,type=Path,required=True)
    p.add_argument("--jobs",type=int,default=min(12,os.cpu_count() or 1))
    p.add_argument("--offline",action="store_true")
    p.add_argument("--regenerate",action="store_true")
    p.add_argument("--prepare-only",action="store_true")
    p.add_argument("--skip-tests",action="store_true")
    p.add_argument("--elf",type=Path)
    opts = p.parse_args()
    for key,value in vars(opts).items():
        if isinstance(value,Path):
            setattr(opts,key,value.resolve())
    if not 1 <= opts.jobs <= 128:
        p.error("Jobs must be in the range 1 to 128")
    return opts


def run(work: Path, name: str, args: list, extra=None):
    start = time.perf_counter()
    log = work/"logs"/(name+".log")
    log.parent.mkdir(exist_ok=True)
    print(f"  {name}  |  {log}",flush=True)
    with log.open("wb") as stream:
        result = subprocess.run(args, cwd=work, env={**os.environ, **(extra or {})},
                                stdout=stream,stderr=subprocess.STDOUT)
    if result.returncode:
        lines=log.read_text("utf-8",errors="replace").splitlines()
        relevant = [line for line in lines if any(x in line.lower() for x in ("error:", "failed:", "undefined symbol"))]
        print("\n".join(x[:400] for x in relevant[:12]+lines[-14:]),file=sys.stderr)
        raise RuntimeError(f"{name} failed with code {result.returncode}. See {log}")
    print(f"  Finished {name} in {time.perf_counter()-start:.1f} s",flush=True)


def generate(opts,root,elf,sdk):
    work=opts.work
    tools=SOURCE/"tools"
    analysis=SOURCE/"analysis"
    key=hashlib.sha256((ELF_HASH+SDK_REVISION).encode("ascii"))
    for src in [tools/"lift.py",tools/"target.py",tools/"raw_jobs.py",*sorted(analysis.glob("*.py"))]:
        key.update(src.read_bytes())
    marker=work/"codegen.sha256"
    if (not opts.regenerate and marker.exists() and marker.read_text("ascii")==key.hexdigest()
            and all((work/path).exists() for path in ("lifted/ppu_recomp.h","spu/sources.cmake",
                    "raw/job_map.c","overlays/overlay_map.c","reports/inventory.json"))):
        print("Reusing verified build inputs and unchanged translation recipes.",flush=True)
        return
    marker.unlink(missing_ok=True)
    for name in ("out","reports"):
        (work/name).mkdir(exist_ok=True)
    run(work,"inventory",[PYTHON,analysis/"inventory.py","--elf",elf,"--sdk",sdk,
                           "--root",root,"--scan-archives","--out",work/"reports"])
    run(work,"jobs",[PYTHON,analysis/"jobs.py","--elf",elf,"--out",work/"reports"])
    run(work,"translate",[PYTHON,"-u",tools/"lift.py","all","--work",work,"--sdk",sdk,
                           "--workers",str(min(16,opts.jobs))])
    marker.write_text(key.hexdigest(),encoding="ascii")


def build(opts,root,elf,sdk):
    work=opts.work
    build=work/"build"
    cmake = shutil.which("cmake.exe")
    if not cmake or not all(shutil.which(t) for t in ("ninja.exe","clang-cl.exe","lld-link.exe","rc.exe")):
        raise RuntimeError("Missing CMake, Ninja, clang-cl, lld-link or the Windows SDK. Run Build.ps1 in the source directory.")
    options = {
        "CMAKE_BUILD_TYPE":"Release","CMAKE_C_COMPILER":"clang-cl","CMAKE_CXX_COMPILER":"clang-cl",
        "CMAKE_LINKER":"lld-link","PS3RECOMP_DIR":sdk,"MCLA_WORK":work,"Python3_EXECUTABLE":PYTHON,
        "GLSLANG_SOURCE_DIR":work/"deps/glslang","PS3RECOMP_VULKAN_INCLUDE_DIR":work/"deps/headers/include",
        "MCLA_INPUT_SDL3":"ON","FETCHCONTENT_SOURCE_DIR_MCLA_SDL3":work/"deps/sdl3",
        "FETCHCONTENT_FULLY_DISCONNECTED":"ON","MCLA_VK_CACHE":"ON","MCLA_DISPLAY":"ON",
        "BUILD_TESTING":"ON","MCLA_AUDIO_TESTS":"ON","MCLA_INPUT_TESTS":"ON","MCLA_SHADER_TESTS":"ON",
        "MCLA_MOVIE_TESTS":"ON","MCLA_STORAGE_TESTS":"ON",
    }
    run(work,"configure",[cmake,"-S",SOURCE,"-B",build,"-G","Ninja",
                          *(f"-D{k}={v.as_posix() if isinstance(v,Path) else v}" for k,v in options.items())])
    run(work,"compile",[cmake,"--build",build,"--parallel",str(opts.jobs)])
    if not opts.skip_tests:
        testenv={"PS3RECOMP_DIR":str(sdk),"MCLA_ANALYSIS_ELF":str(elf),"MCLA_HEADLESS":"1"}
        for group in ("analysis","tests"):
            if any((SOURCE/group).glob("test_*.py")):
                run(work,group+"-tests",[PYTHON,"-B","-m","unittest","discover","-s",SOURCE/group,
                    "-p","test_*.py"],testenv)
        run(work,"native-tests",["ctest.exe","--test-dir",build,"--output-on-failure",
                                  "--no-tests=error","-R","^(mcla[._]|ppu[.]vector$|spu[.]job_channels$)"],testenv)
    mark(opts.output)
    media.install_game(root,opts.output)
    if not (opts.output/"config.ini").exists():
        media.copy_atomic(SOURCE/"config.ini",opts.output/"config.ini")
    media.copy_atomic(build/"mcla.exe",opts.output/"mcla.exe")
    info={"title":TITLE,"version":VERSION,"elf":ELF_HASH,"sdk":SDK_REVISION,
          "private_exe_sha256":deps.digest(opts.output/"mcla.exe"),"tests_ran":not opts.skip_tests}
    (opts.output/"build-info.json").write_text(json.dumps(info,indent=2)+"\n",encoding="ascii")
    print(f"Private build ready at {opts.output/'mcla.exe'}\nKeep the entire output and work folders private.")


def main():
    opts=arguments()
    if os.name!="nt" or sys.maxsize<2**32 or sys.version_info < (3,11):
        raise ValueError("Use 64-bit Windows and Python 3.11 or newer.")
    work=opts.work
    separated(SOURCE,work,opts.output,opts.cache)
    separated(opts.output,work,opts.disc,opts.cache)
    separated(work,opts.cache)
    if opts.output.exists() and any(opts.output.iterdir()):
        mark(opts.output)
    work.mkdir(parents=True,exist_ok=True)
    scratch=work/"temp"
    scratch.mkdir(exist_ok=True)
    for name in ("TEMP","TMP","TMPDIR"):
        os.environ[name]=str(scratch)
    tempfile.tempdir=str(scratch)
    os.environ.update(PYTHONUTF8="1",PYTHONDONTWRITEBYTECODE="1",PYTHONUNBUFFERED="1")
    print(f"Verifying {TITLE} disc revision {VERSION}",flush=True)
    root=media.read_disc(opts.disc,work)
    elf=media.executable(root,work,opts.elf)
    sdk=deps.install(work,opts.cache,opts.offline)["ps3recomp"]
    generate(opts,root,elf,sdk)
    if opts.prepare_only:
        print(f"Private translations ready in {work}")
        return
    build(opts,root,elf,sdk)


if __name__=="__main__":
    try:
        main()
    except (OSError, RuntimeError, ValueError, subprocess.SubprocessError) as error:
        print(f"Build stopped. {error}",file=sys.stderr)
        sys.exit(1)
