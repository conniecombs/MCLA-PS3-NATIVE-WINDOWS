"""Exercise job discovery without needing a title binary or an SDK checkout."""
import hashlib
import os
from pathlib import Path
import struct
import tempfile
import unittest

if __package__:
    from . import jobs
else:
    import jobs


BASE = 0x100000
START = 0x180
REF = 0x500
RAW = 0x38


def fixture(*, reverse=False):
    """A small synthetic job, two constants and a linker record."""
    data = bytearray(0x800)
    struct.pack_into(">16sHHIQQQIHHHHHH", data, 0, b"\x7fELF\x02\x02\x01", 2, 21, 1,
                     0, 64, 0, 0, 64, 56, 1, 0, 0, 0)
    struct.pack_into(">IIQQQQQQ", data, 64, 1, 6, 0, BASE, BASE, len(data), len(data), 0x80)
    ila = [(0x21 << 25) | (i << 7) | 2 for i in range(4)]
    xori = 0x44000000
    br = 0x32000000 | (1 << 7)
    lqr = 0x33800000 | (4 << 7)
    struct.pack_into(">14I", data, START, *ila, xori, br, xori, br, lqr, 0x40200000,
                     0x35000000, 0x00200000, 123, 456)
    fields = [BASE + START, RAW]
    if reverse:
        fields.reverse()
    struct.pack_into(">3I", data, REF, *fields, BASE + 0x600)
    struct.pack_into(">16s", data, 0x600, b"UnitTestJob")
    return data


class DiscoveryTests(unittest.TestCase):
    def test_address_ranges_and_link_order(self):
        for reverse in (True, False):
            with self.subTest(reverse=reverse):
                data = fixture(reverse=reverse)
                job, = jobs.discover_jobs(data)
                self.assertEqual(job["name"], "UnitTestJob")
                self.assertEqual(job["offset"], START)
                self.assertEqual(job["ea"], BASE + START)
                self.assertEqual(job["raw_size"], RAW)
                self.assertEqual(job["raw_end"], BASE + START + RAW)
                self.assertEqual(job["end"], BASE + START + 64)
                self.assertEqual(job["size_ea"], BASE + REF + (0 if reverse else 4))
                self.assertTrue(job["code_size_inferred"])
                self.assertEqual(job["code_size"], 48)
                image = data[START:START + 64]
                self.assertEqual(job["sha256"], hashlib.sha256(image).hexdigest())

    def test_near_match(self):
        for rel in (3, 16, 22, 28):
            data = fixture()
            data[START + rel] ^= 1
            self.assertEqual(jobs.discover_jobs(data), [])

    def test_missing_or_ambiguous_reference(self):
        for count in (0, 2):
            data = fixture()
            if count == 0:
                data[REF:REF + 4] = bytes(4)
            else:
                data[REF + 32:REF + 40] = data[REF:REF + 8]
            with self.assertRaisesRegex(jobs.InvalidImage, f"found {count}"):
                jobs.discover_jobs(data)

    def test_reject_bad_size_or_padding(self):
        data = fixture()
        struct.pack_into(">I", data, REF + 4, len(data))
        with self.assertRaisesRegex(jobs.InvalidImage, "Truncated"):
            jobs.discover_jobs(data)
        data = fixture()
        data[START + RAW] = 1
        with self.assertRaisesRegex(jobs.InvalidImage, "padding"):
            jobs.discover_jobs(data)

    def test_no_code_bound_if_branch_reaches_data(self):
        data = fixture()
        struct.pack_into(">I", data, START + 36, 0x21000000 | (3 << 7))  # BRNZ to +48
        job, = jobs.discover_jobs(data)
        self.assertFalse(job["code_size_inferred"])
        self.assertEqual(job["code_size"], job["size"])

    def test_capture_validation(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            data = fixture()
            (root / "test.elf").write_bytes(data)
            records = jobs.discover_jobs(root / "test.elf")
            record, = records
            capture = root / f"spujob_{record['fingerprint']}_64.bin"
            capture.write_bytes(data[START:START+64])
            self.assertEqual(jobs.match_captures(records, root)[0]["eas"], [BASE + START])
            with self.assertRaisesRegex(jobs.InvalidImage, "Unmatched"):
                jobs.match_captures([], root)
            capture.write_bytes(bytes(64))
            with self.assertRaisesRegex(jobs.InvalidImage, "disagree"):
                jobs.match_captures(records, root)

    @unittest.skipUnless(os.getenv("MCLA_ANALYSIS_ELF"), "Supply MCLA_ANALYSIS_ELF for this check")
    def test_local_title(self):
        records = jobs.discover_jobs(os.environ["MCLA_ANALYSIS_ELF"])
        self.assertEqual(len(records), 14)
        self.assertEqual(len({row["fingerprint"] for row in records}), 14)
        self.assertEqual(sum(row["raw_size"] != row["size"] for row in records), 2)
        self.assertTrue(all(row["code_size_inferred"] for row in records))
        self.assertTrue(all(row["branch_target_offset"] < row["code_size"] < row["size"]
                            for row in records))


if __name__ == "__main__":
    unittest.main()
