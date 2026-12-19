"""Launch a private installation with a new isolated user and test the title screen."""
import argparse
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile


def pixels(path):
    data = path.read_bytes()
    offset, = struct.unpack_from("<I", data, 10)
    if (data[:2] != b"BM" or struct.unpack_from("<iiHH", data, 18) != (1280,-720,1,32)
            or len(data) != offset+1280*720*4):
        raise ValueError(f"Unexpected capture format in {path}")
    return memoryview(data)[offset:]


def colors(frame, x0, y0, x1, y1):
    for y in range(y0,y1):
        for x in range(x0,x1):
            pos=(1280*y+x)*4
            yield tuple(frame[pos:pos+3])


def title(frame):
    # A light label on a dark strip in the lower-right corner of an
    # animated city view. No image template, artwork or font is stored.
    region=list(colors(frame,1075,634,1177,660))
    bright=sum(min(pixel)>158 for pixel in region)
    dark=sum(max(pixel)<65 for pixel in region)
    return bright>=65 and dark>=1200


def warning(frame):
    # The new profile goes through a centered warning with a yellow heading.
    return sum(r>155 and g>125 and b<90 for b,g,r in colors(frame,440,208,680,277))>140


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--exe",type=Path,required=True)
    p.add_argument("--work",type=Path,required=True)
    p.add_argument("--timeout",type=int,default=360)
    args=p.parse_args()
    work=args.work.resolve()
    # Preserve the mapped drive letter used by the Windows VFS.
    exe=args.exe.absolute()
    if not exe.is_file():
        raise ValueError(f"Missing game executable at {exe}")
    if work.is_relative_to(Path(__file__).resolve().parents[1]) or work.is_relative_to(exe.parent.resolve()):
        raise ValueError("Select a private work folder outside the source and installation")
    work.mkdir(exist_ok=True,parents=True)
    run=Path(tempfile.mkdtemp(prefix="smoke-",dir=work))
    print(f"Private evidence directory {run}",flush=True)
    frames=run/"frames"
    frames.mkdir()
    config=run/"test.ini"
    config.write_text("[startup]\nfast_boot=1\n[display]\nwidth=1280\nheight=720\n[timing]\nfps=30\n",
                      encoding="ascii")
    env={k:v for k,v in os.environ.items() if not k.upper().startswith(
        ("PS3","MCLA_","PAD_","SPU_","GCM_","AUDIO_","VK_DRAW_"))}
    env.update(MCLA_HEADLESS="1",MCLA_USER=str(run/"profile"),MCLA_CONFIG=str(config),
               MCLA_CAPTURE=str(frames),MCLA_CAPTURE_LIMIT="18",MCLA_STOP_AFTER="235",
               MCLA_STOP_FILE=str(run/"quit"),PS3RECOMP_VK_DUMP_EVERY="18",PAD_CLOCK="flips",
               PAD_SCRIPT="46:0x0008,179:0x4000",TEMP=str(run),TMP=str(run),TMPDIR=str(run))
    with (run/"stdout.log").open("wb") as out, (run/"run.log").open("wb") as err:
        child=subprocess.Popen([exe],cwd=run,env=env,stdout=out,stderr=err,
                               creationflags=subprocess.CREATE_NO_WINDOW)
        try:
            rc=child.wait(timeout=args.timeout)
        except (subprocess.TimeoutExpired, KeyboardInterrupt):
            (run/"quit").touch()
            try:
                child.wait(timeout=25)
            except subprocess.TimeoutExpired:
                child.kill()
                child.wait()
            raise
    log="\n".join((run/f).read_text("utf-8",errors="replace") for f in ("run.log","stdout.log"))
    files={int(f.stem[6:]):f for f in frames.glob("frame_*.bmp")}
    checks={
        "exit_zero":rc==0,
        "aot_boot":"[host] starting static PPU" in log,
        "vulkan":"[host] Vulkan ready 1280x720" in log,
        "rendered":bool(re.search(r"\[video\].*draws=[1-9][0-9]{2,}",log)),
        "title":any(title(pixels(f)) for n,f in files.items() if n<46),
        "start":"press 0x0008" in log,
        "new_slot":"ListAutoLoad returned 0/0" in log,
        "menu_response":any(warning(pixels(f)) for n,f in files.items() if 140<=n<=234),
        "orderly_close":"[host] Vulkan stopped" in log and "Sysutil quit request acknowledged" in log
                        and "did not exit on its own" not in log,
        "no_fatal_diagnostics":not re.search(r"\[fatal\]|dispatch MISS|shutdown timeout",log,re.I),
    }
    (run/"result.json").write_text(json.dumps(checks,indent=2)+"\n",encoding="ascii")
    for name, passed in checks.items():
        print("PASS" if passed else "FAIL",name)
    return 0 if all(checks.values()) else 1


if __name__=="__main__":
    raise SystemExit(main())
