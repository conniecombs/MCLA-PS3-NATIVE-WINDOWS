"""Exercise local input handling with synthetic data and no game or SDK."""
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
try:
    import media
finally:
    sys.path.pop(0)


class LocalInput(unittest.TestCase):
    def setUp(self):
        td = tempfile.TemporaryDirectory()
        self.addCleanup(td.cleanup)
        self.root = Path(td.name) / "PS3_GAME"
        (self.root / "USRDIR").mkdir(parents=True)
        self.work = Path(td.name) / "work"
        self.work.mkdir()
        self.saved = self.work / "input" / "EBOOT.ELF"

    @patch("media.subprocess.run", side_effect=AssertionError("Unexpected process"))
    def test_no_elf_stops_without_starting_tools(self, run):
        (self.root / media.BOOT).write_bytes(b"placeholder")
        with self.assertRaisesRegex(ValueError, "existing EBOOT.ELF"):
            media.executable(self.root, self.work, None)
        self.assertFalse(self.saved.exists())
        run.assert_not_called()

    def test_bad_input_does_not_replace_previous_file(self):
        self.saved.parent.mkdir()
        self.saved.write_bytes(b"previous")
        candidate = self.root / "invalid.elf"
        candidate.write_bytes(b"invalid")
        with self.assertRaises(ValueError):
            media.executable(self.root, self.work, candidate)
        self.assertEqual(self.saved.read_bytes(), b"previous")
        with self.assertRaises(ValueError):
            media.executable(self.root, self.work, self.root / "missing.elf")
        self.assertEqual(self.saved.read_bytes(), b"previous")

    def test_verification_on_both_import_and_reuse(self):
        source = self.root / "example.elf"
        source.write_bytes(b"fixture")
        with patch("media.verify_elf", return_value=b"fixture") as verify:
            self.assertEqual(media.executable(self.root, self.work, source), self.saved)
            verify.assert_called_once_with(source)
            verify.reset_mock()
            self.assertEqual(media.executable(self.root, self.work, None), self.saved)
            verify.assert_called_once_with(self.saved)
        self.assertEqual(self.saved.read_bytes(), source.read_bytes())
