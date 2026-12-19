"""Self-contained ELF fixtures. Set PS3RECOMP_DIR and MCLA_ANALYSIS_ELF for optional integration tests."""
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

if __package__:
    from . import inventory as inv
else:
    import inventory as inv


ROOT = Path(__file__).resolve().parent
SDK = os.getenv("PS3RECOMP_DIR")
ELF = os.getenv("MCLA_ANALYSIS_ELF")
SC = 0x44000002
BLR = 0x4E800020


class Names:
    names = {0x12345678: "synthetic_function"}
    hle = {0x12345678: "test_handler"}
    sysnames = {104: "sys_mutex_unlock"}
    systargets = {104: ["sys_mutex_unlock"]}


def fixture(code=(0x39600068, SC, BLR), *, prx=False):
    """Construct a miniature PPU image with explicit virtual and file address domains."""
    raw = bytearray(0x600)

    def emit(pos, layout, *values):
        struct.pack_into(">" + layout, raw, pos, *values)

    emit(0, "16sHHIQQQIHHHHHH", b"\x7fELF\x02\x02\x01", inv.PRX if prx else 2, 21, 1,
         0 if prx else 0x1300, 64, 0x500, 0, 64, 56, 3, 64, 4, 3)
    emit(64, "IIQQQQQQ", 1, 5, 0x100, 0x1100, 0x340 if prx else 0x1100, 0x380, 0x400, 0x100)
    emit(120, "IIQQQQQQ", inv.PT_LINK, 0, 0x240, 0x1240, 0x1240, 32, 32, 4)
    emit(176, "IIQQQQQQ", inv.PT_PRX_RELA, 0, 0x400, 0, 0, 24, 24, 8)

    emit(0x100, f"{len(code)}I", *code)
    emit(0x180, "BB5H4x7I", 44, 0, 1, 1, 1, 1, 0, 0x12D0, 0x1280, 0x1288, 0, 0, 0, 0)
    emit(0x1B0, "BB5H4x7I", 44, 0, 2, 0x2000, 1, 1, 1, 0x12D0, 0x1290, 0x1298,
         0x12A0, 0x12A4, 0x12A8, 0x12AC)
    tables = (0x1180, 0x11AC, 0x11B0, 0x11DC)
    emit(0x240, "8I", 32, 0x1B434CEC, 2, 0, *tables)
    emit(0x280, "4I", 0x10101010, 0x20202020, 0x1300, 0x1200)
    emit(0x290, "3I", 0x12345678, 0x1270, 0x1130)
    emit(0x2A0, "4I", 0x11335577, 0x12B0, 0x22446688, 0x12B4)
    emit(0x2D0, "16s", b"TestLibrary")
    emit(0x300, "4I", 0x1100, 0x2300, 0x1100, 0x2300)
    emit(0x340, "HH28s5I", 0, 2, b"TestModule", 0x2300, *tables)
    names = b"\0.text\0.opd\0.shstrtab\0"
    raw[0x380:0x380 + len(names)] = names
    emit(0x400, "QQq", 0x20, 0x10000000001, -8)

    def section(index, name, kind, flags, pos, size):
        emit(0x500 + 64 * index, "IIQQQQIIQQ", names.index(name), kind, flags,
             0x1000 + pos if flags else 0, pos, size, 0, 0, 4, 0)

    section(1, b".text", 1, 6, 0x100, len(code) * 4)
    section(2, b".opd", 1, 3, 0x300, 16)
    section(3, b".shstrtab", 3, 0, 0x380, len(names))
    return raw


class ImageTests(unittest.TestCase):
    def test_inventory(self):
        obj = inv.PPU(fixture())
        doc = obj.inventory(Names)
        self.assertEqual(doc["entry"], {"header": inv.hx(0x1300), "code": inv.hx(0x1100),
                                        "toc": inv.hx(0x2300)})
        self.assertEqual(doc["opd"]["unique_targets"], 1)
        self.assertEqual(doc["opd"]["count"], 2)
        self.assertEqual([x["name"] for x in doc["sections"]], ["", ".text", ".opd", ".shstrtab"])
        self.assertEqual(doc["syscall_sites"][0]["name"], "sys_mutex_unlock")
        self.assertEqual(doc["syscall_sites"][0]["immediate_sites"], {inv.hx(0x1100): 104})
        self.assertEqual(doc["relocations"][0]["addend"], -8)
        self.assertEqual(doc["relocations"][0]["symbol_segment"], 1)
        self.assertEqual(doc["relocations"][0]["target_segment"], 0)
        self.assertEqual(inv.summarize(doc)["resolved_names"], 1)
        self.assertEqual(inv.summarize(doc)["sdk_binding_candidates"], 1)

    def test_variable_tls_and_export_tables(self):
        doc = inv.PPU(fixture()).inventory(Names)
        imports = doc["imports"]
        self.assertEqual([r["kind"] for r in imports], ["function", "variable", "tls"])
        self.assertEqual([r["nid"] for r in imports], ["0x12345678", "0x11335577", "0x22446688"])
        self.assertEqual(imports[0]["address"], inv.hx(0x1130))
        self.assertEqual(imports[0]["reference_table"], inv.hx(0x1270))
        self.assertEqual(imports[0]["name"], "synthetic_function")
        self.assertIsNone(imports[1]["name"])
        self.assertEqual([r["address"] for r in doc["exports"]], [inv.hx(0x1300), inv.hx(0x1200)])

    def test_prx_and_embedded_candidate(self):
        data = fixture(prx=True)
        result = inv.embedded_prxs(b"file prefix" + data, Names)
        self.assertEqual(len(result), 1)
        self.assertEqual(result[0]["file_offset"], inv.hx(11))
        self.assertEqual(result[0]["elf"]["process"]["module_name"], "TestModule")
        self.assertEqual(result[0]["elf"]["imports"][0]["library"], "TestLibrary")
        self.assertEqual(result[0]["sha256"], hashlib.sha256(data).hexdigest())

    def test_code_scan_skips_data(self):
        image = fixture()
        struct.pack_into(">II", image, 0x330, 0x39600064, SC)
        doc = inv.PPU(image).inventory(Names)
        self.assertEqual(len(doc["syscall_sites"]), 1)

    def test_file_backed_limits(self):
        obj = inv.PPU(fixture())
        self.assertEqual(obj.position(0x147C, 4), 0x47C)
        with self.assertRaisesRegex(inv.InvalidImage, "file-backed"):
            obj.position(0x147C, 8)

    def test_reject_wrong_or_malformed_input(self):
        broken_link = fixture()
        broken_link[0x1B0] = 0xFF
        endian = fixture()
        endian[5] = 1
        bad_entry = fixture()
        struct.pack_into(">I", bad_entry, 0x300, 0x2000)
        for case in [b"SCE\0", b"\x7fELF", fixture()[:-1], broken_link, endian, bad_entry]:
            with self.subTest(size=len(case)), self.assertRaises(inv.InvalidImage):
                inv.PPU(case).inventory(Names)


class FlowTests(unittest.TestCase):
    @staticmethod
    def site(*code):
        return inv.PPU(fixture(code)).inventory(Names)["syscall_sites"][0]

    def test_immediate_across_preserving_operations(self):
        self.assertEqual(self.site(0x39600068, 0x807F0018, 0x38800000, SC)["number"], 104)

    def test_bypassed_overwrite(self):
        # The only incoming path to sc is the direct branch. The other block returns.
        self.assertEqual(self.site(0x3960008D, 0x4800000C, 0x39600068, BLR, SC)["number"], 141)

    def test_predecessor_appears_later(self):
        self.assertEqual(self.site(0x48000008, SC, 0x39600068, 0x4BFFFFF8)["number"], 104)

    def test_inconsistent_paths(self):
        site = self.site(0x3960008D, 0x419E0008, 0x39600068, SC)
        self.assertIsNone(site["number"])
        self.assertIn("inconsistent predecessors", site["barriers"])

    def test_call_clobber_or_dynamic_overwrite(self):
        for word in (0x48000011, 0x81610000, SC):
            sites = inv.PPU(fixture([0x39600068, word, SC])).inventory(Names)["syscall_sites"]
            self.assertIsNone(sites[-1]["number"])

    def test_direct_branch_reference(self):
        code = (0x48000031, 0x4800002C, BLR)
        rows = inv.PPU(fixture(code)).inventory(Names)["imports"][0]["direct_branches"]
        self.assertEqual(rows, [dict(address=inv.hx(0x1100), link=True),
                                dict(address=inv.hx(0x1104), link=False)])


@unittest.skipUnless(SDK, "Set PS3RECOMP_DIR to enable SDK tests")
class SDKTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.symbols = inv.Symbols(Path(SDK).resolve(), ROOT / "firmware_symbols.txt")

    def test_registration_evidence(self):
        # The USB function is a name from the supplementary, hash-validated list.
        self.assertEqual(self.symbols.names[0x0F411262], "cellUsbdInterruptTransfer")
        self.assertEqual(self.symbols.names[0x3F09E20A], "socketselect")
        self.assertTrue(any(v.endswith("/cellFsOpen") for v in self.symbols.hle.values()))
        self.assertIn("sys_mutex_unlock", self.symbols.systargets[104])

    def test_spu_candidates(self):
        raw = bytearray(88)
        struct.pack_into(">16sHHIIIIIHHHHHH", raw, 0, b"\x7fELF\x01\x02\x01", 2, 23,
                         1, 0x40, 52, 0, 0, 52, 32, 1, 0, 0, 0)
        struct.pack_into(">8I", raw, 52, 1, 84, 0x40, 0x40, 4, 4, 5, 4)
        data = b"xx" + raw + raw[:-1]
        records = inv.embedded_spus(data, self.symbols)
        self.assertEqual(len(records), 2)
        self.assertEqual(records[0]["entry"], inv.hx(0x40))
        self.assertEqual(records[0]["sha256"], hashlib.sha256(raw).hexdigest())
        self.assertTrue(records[0]["entry_in_code"])
        self.assertTrue(records[1]["error"])

    def test_cli_does_not_change_input_or_follow_self_payload(self):
        with tempfile.TemporaryDirectory() as temporary:
            folder = Path(temporary)
            game = folder / "game.elf"
            source = fixture()
            game.write_bytes(source)
            (folder / "wrapped.sprx").write_bytes(b"SCE\0" + fixture(prx=True))
            out = folder / "result"
            args = [sys.executable, "-B", str(ROOT / "inventory.py"), "--elf", str(game), "--out",
                    str(out), "--sdk", SDK]
            subprocess.run(args, check=True, capture_output=True)
            result = json.loads((out / "inventory.json").read_text(encoding="utf-8"))
            self.assertEqual(result["summary"]["imports"], 3)
            self.assertEqual(result["additional_files"][0]["kind"], "SELF")
            self.assertEqual(game.read_bytes(), source)
            self.assertIn("LV2 syscall candidates", (out / "inventory.md").read_text(encoding="utf-8"))

    @unittest.skipUnless(ELF, "Set MCLA_ANALYSIS_ELF for the optional local title check")
    def test_supplied_title(self):
        item = inv.inspect_file(Path(ELF), self.symbols, True)
        summary = inv.summarize(item["elf"])
        self.assertEqual(summary["imports"], 253)
        self.assertEqual(summary["imported_libraries"], 17)
        self.assertEqual(summary["resolved_names"], 253)
        self.assertEqual(summary["opds"], 16076)
        self.assertEqual(summary["unique_opd_targets"], 13578)
        self.assertEqual(summary["sc_sites"], 359)
        self.assertEqual(summary["inferred_sc_ids"], 49)
        self.assertEqual(summary["unresolved_sc_sites"], 0)
        self.assertEqual(len({s["sha256"] for s in item["spu_images"]}), 12)
        self.assertEqual(summary["direct_import_branches"], 798)


if __name__ == "__main__":
    unittest.main()
