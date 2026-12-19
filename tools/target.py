"""Identity and feature switches for the US disc. No game instruction data."""
from pathlib import Path
from hashlib import sha256
import json
import struct

TITLE = 'BLUS30442'
VERSION = '01.06'
SDK_REVISION = 'e85647a33ce5f9391788f0e3f52ab395a7fe6a89'
SELF_HASH = 'a9a2278bec1682a5bd8b1ec572625e5d5575a1086b7407ca62f5f0873be55d5e'
ELF_HASH = '4f958b7e78b0324c7b27b255bfce8ee24cb5056796d27c55f76065eecac37c8c'
CODE_END = 0x9c4eec

def verify_elf(elf: Path) -> bytes:
    if elf.stat().st_size != 12458568:
        raise ValueError('Expected the decrypted PPU ELF for BLUS30442 v01.06, not the disc SELF.')
    image = elf.read_bytes()
    if sha256(image).hexdigest() != ELF_HASH:
        raise ValueError('Unsupported executable hash. Refusing to apply address-specific changes.')
    return image

def guards(elf: Path, dest: Path) -> None:
    """Synthesize the guarded PPC changes in the private build directory only.

    Site credits: illusion, RPCS3 patch database (delta time, motion blur).
    Use these as optional experiments. Default playback retains console timing.
    """
    image = verify_elf(elf)
    changes = []
    def modify(address: int, instruction: int, name: str):
        word, = struct.unpack_from('>I', image, address - 0x10000)
        changes.append(dict(addr=hex(address), orig=hex(word), new=hex(instruction), guard=name))
    def load_immediate(reg, value):
        return (14 << 26) | (reg << 21) | (value & 65535)
    # Fall through to the delta path and dispatch to its common continuation.
    modify(0x4c5fc0, 24 << 26, 'mcla_variable_step')
    modify(0x4c5fe0, 24 << 26, 'mcla_variable_step')
    modify(0x4c4cac, load_immediate(3, 1000), 'mcla_short_sleep')
    modify(0x5109d0, load_immediate(3, 0), 'mcla_no_blur')
    dest.write_text(json.dumps({'patches': changes}, indent=2), encoding='ascii')
