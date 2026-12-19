"""Fetch and verify pinned compiler sources. No game files or runtime downloads."""
from dataclasses import dataclass
import hashlib
import os
from pathlib import Path, PurePosixPath
import shutil
import tarfile
import tempfile
import time
from urllib.request import urlopen, Request

from target import SDK_REVISION

@dataclass(frozen=True)
class Source:
    name: str
    url: str
    sha: str
    dest: str

def github(repo, ref):
    return 'https://codeload.github.com/' + repo + '/tar.gz/' + ref

PACKAGES = (
    Source("ps3recomp", github("sp00nznet/ps3recomp", SDK_REVISION),
           "c715ee742b319fe711b0af55c4b36b1bc9e07ee0684f382f2838b701f9f0d75d", "sdk"),
    Source("Vulkan-Headers", github("KhronosGroup/Vulkan-Headers","refs/tags/v1.4.341"),
           "8876aad926b2e72bdefddc34885472d5332e2d20aa3ed57313466f0bc982cf3f", "headers"),
    Source("glslang", github("KhronosGroup/glslang","refs/tags/16.1.0"),
           "32c605822ed63a0cdc2d24f318c3d912fa14e58573aff1d8eac0cf69f1a6b6d2", "glslang"),
    Source("SPIRV-Tools", github("KhronosGroup/SPIRV-Tools","262bdab48146c937467f826699a40da0fdfc0f1a"),
           "8f830936b057003be77e90d37068ff6066eb87a1bab0033f8f2f5feaa966ce56",
           "glslang/External/spirv-tools"),
    Source("SPIRV-Headers", github("KhronosGroup/SPIRV-Headers","b824a462d4256d720bebb40e78b9eb8f78bbb305"),
           "c693867f10a7760ef1bcf85419d51783586768cc2c601d03841bc6a8b2554b9c",
           "glslang/External/spirv-tools/external/spirv-headers"),
    Source("SDL3","https://github.com/libsdl-org/SDL/releases/download/release-3.4.22/SDL3-3.4.22.tar.gz",
           "60311d7eb782ba4db8dcf29c01c25e04071973a464a31dd96016dcdbe3ec9427","sdl3"),
)

def digest(path: Path):
    with path.open("rb") as file:
        return hashlib.file_digest(file,"sha256").hexdigest()

def archive(dep, cache, offline):
    dest = cache / (dep.sha + ".tar.gz")
    if dest.is_file() and digest(dest) == dep.sha:
        return dest
    if offline:
        raise ValueError(f"Offline cache missing or incorrect for {dep.name} at {dest}")
    print(f"Fetching {dep.name} from {dep.url}", flush=True)
    for attempt in range(3):
        try:
            with tempfile.TemporaryDirectory(dir=cache) as tmp:
                part = Path(tmp)/"download"
                request = Request(dep.url,headers={"User-Agent":"MCLA-Native-Build"})
                with urlopen(request,timeout=90) as data, part.open("xb") as sink:
                    if not data.geturl().startswith("https://"):
                        raise ValueError("Refusing an insecure redirect")
                    shutil.copyfileobj(data,sink,1024*1024)
                if digest(part) != dep.sha:
                    raise ValueError(f"{dep.name} failed SHA-256 verification")
                os.replace(part,dest)
            return dest
        except OSError:
            if attempt==2:
                raise
            time.sleep(2+attempt)
    raise RuntimeError("Download failed")

def unpack(archive_path: Path, root: Path):
    # Store regular files only. No links, absolute paths, device nodes, or
    # alternate data streams from an archive can be created by this installer.
    root = root.resolve()
    with tarfile.open(archive_path, "r:gz") as tgz:
        for member in tgz:
            if not member.isfile():
                continue
            item = PurePosixPath(member.name)
            if (item.is_absolute() or ".." in item.parts or ":" in member.name or
                    "\\" in member.name or len(item.parts)<2):
                raise ValueError("Invalid source path in archive")
            target = root.joinpath(*item.parts[1:]).resolve()
            if not target.is_relative_to(root):
                raise ValueError("Archive member outside temporary directory")
            target.parent.mkdir(parents=True,exist_ok=True)
            with tgz.extractfile(member) as src, target.open("wb") as dst:
                shutil.copyfileobj(src,dst)

def install(work: Path, cache: Path, offline=False):
    root = work.resolve() / "deps"
    root.mkdir(parents=True, exist_ok=True)
    cache.mkdir(parents=True, exist_ok=True)
    result = {}
    for dep in PACKAGES:
        where = root / dep.dest
        receipt = where/".mcla.sha256"
        result[dep.name] = where
        if not where.resolve().is_relative_to(work.resolve()):
            raise ValueError("A compiler directory points outside this workspace")
        if receipt.is_file() and receipt.read_text("ascii") == dep.sha:
            continue
        if where.exists() and any(where.iterdir()):
            raise FileExistsError(f"Unrecognized or obsolete sources at {where}. Choose a fresh Work directory.")
        target = archive(dep,cache,offline)
        where.parent.mkdir(parents=True,exist_ok=True)
        print(f"Preparing {dep.name}",flush=True)
        with tempfile.TemporaryDirectory(dir=root) as tmp:
            stage = Path(tmp)/"stage"
            unpack(target,stage)
            (stage/".mcla.sha256").write_text(dep.sha,encoding="ascii")
            if where.exists():
                where.rmdir()  # Empty placeholder directory only.
            os.replace(stage,where)
    return result
