"""Strictly local import of a user-provided disc and executable."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

from deps import digest
from target import verify_elf

MANIFEST = json.loads(Path(__file__).with_suffix(".json").read_text(encoding="utf-8"))
BOOT = "USRDIR/EBOOT.BIN"


def validates(path: Path, key: str):
    size, sha = MANIFEST[key]
    return path.is_file() and path.stat().st_size == size and digest(path) == sha


def check_disc(root: Path):
    """Reject wrong or incomplete revisions before generating any C/C++."""
    for key in MANIFEST:
        if not validates(root / key, key):
            raise ValueError(f"Missing or incorrect {key}. Requires the unmodified US Complete Edition, BLUS30442 01.06.")
    return root


def extract(iso: Path, work: Path):
    location = work / "disc" / "PS3_GAME"
    if location.exists():
        return check_disc(location)
    exe = shutil.which("7z.exe") or Path(os.getenv("ProgramFiles", r"C:\Program Files"))/"7-Zip"/"7z.exe"
    if not Path(exe).is_file():
        raise ValueError("7-Zip is required to read an ISO. You can also select an extracted disc folder.")
    with tempfile.TemporaryDirectory(dir=work) as tmp:
        root = Path(tmp)/"PS3_GAME"
        subprocess.run([exe,"x","-tiso","-y","-bsp0","-o"+tmp,iso,
                        *("PS3_GAME/"+key for key in MANIFEST)],cwd=tmp,check=True)
        check_disc(root)
        location.parent.mkdir(exist_ok=True)
        os.replace(root,location)
    return location


def read_disc(source: Path, work: Path):
    source = source.resolve(strict=True)
    if source.is_file() and source.suffix.lower()==".iso":
        return extract(source,work)
    if source.name.upper()=="EBOOT.BIN":
        source = source.parent
    if source.name.upper()=="USRDIR":
        source = source.parent
    root = source if source.name.upper()=="PS3_GAME" else source/"PS3_GAME"
    return check_disc(root)


def executable(root: Path, work: Path, supplied: Path | None):
    destination = work/"input"/"EBOOT.ELF"
    destination.parent.mkdir(exist_ok=True)
    choices = (supplied,) if supplied else (destination,root/"USRDIR"/"EBOOT.ELF",root.parent/"EBOOT.ELF")
    for path in choices:
        if path and path.is_file():
            image = verify_elf(path)
            if path.resolve()!=destination.resolve():
                destination.write_bytes(image)
            return destination
    raise ValueError("Provide an existing EBOOT.ELF for BLUS30442 01.06 with -Elf. No conversion is performed.")


def copy_atomic(source: Path, destination: Path):
    destination.parent.mkdir(parents=True,exist_ok=True)
    with tempfile.TemporaryDirectory(dir=destination.parent) as tmp:
        stage = Path(tmp)/destination.name
        shutil.copy2(source,stage)
        os.replace(stage,destination)


def install_game(root: Path, output: Path):
    # Never copy an entire user directory. Executables and any unrelated files
    # are deliberately absent from the deployed data tree.
    for key in MANIFEST:
        if key == BOOT:
            continue
        destination = output/"data"/"PS3_GAME"/key
        if not destination.resolve().is_relative_to(output.resolve()):
            raise ValueError("A data path points outside the installation")
        if destination.exists() and validates(destination,key):
            continue
        if destination.exists():
            raise FileExistsError(f"Unexpected existing file at {destination}. Choose a new output directory.")
        print(f"Installing {key}",flush=True)
        copy_atomic(root/key,destination)
        if not validates(destination,key):
            raise ValueError(f"Copied data failed verification at {destination}")
