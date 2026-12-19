"""Synthetic lift fragments and branch behavior. No game data required."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

if __package__:
    from . import fast_boot
else:
    import fast_boot


def sample(name="boot"):
    return f"""int {name}(int* ctx) {{
    int option = vm_read32(0xB8);
    if (option == 0) goto loc_00150850;
loc_0015030C:
    return *ctx;
loc_00150850:
    func_002B3140(ctx);
    goto loc_0015030C;
}}
""".encode("ascii")


class BootTests(unittest.TestCase):
    def test_overlap_and_idempotence(self):
        source = sample() + sample("alternate")
        edited, count = fast_boot.edit(source)
        self.assertEqual(count, 2)
        self.assertEqual(edited.count(fast_boot.DECLARATION), 1)
        self.assertEqual(edited.count(fast_boot.PREFIX), 2)
        self.assertEqual(fast_boot.edit(edited), (edited, 2))
        self.assertEqual(fast_boot.edit(b"other"), (b"other", 0))

    def test_preflight(self):
        with tempfile.TemporaryDirectory() as temp:
            directory = Path(temp)
            first = directory / "ppu_recomp_000.cpp"
            second = directory / "ppu_recomp_001.cpp"
            with self.assertRaises(ValueError):
                fast_boot.apply(directory)
            first.write_bytes(sample())
            for old in (b"0xB8", b"func_002B3140", b"loc_0015030C:", b"if ("):
                second.write_bytes(sample().replace(old, b"changed"))
                with self.assertRaises(ValueError):
                    fast_boot.apply(directory)
                self.assertEqual(first.read_bytes(), sample())
            second.write_bytes(sample().replace(b"\n", b"\r\n"))
            self.assertEqual(fast_boot.apply(directory), 2)
            self.assertTrue(second.read_bytes().startswith(fast_boot.DECLARATION + b"\r\n"))

    @unittest.skipUnless(shutil.which("clang-cl") and shutil.which("link.exe"),
                         "Native branch check needs a Visual Studio developer shell")
    def test_compiled_switch(self):
        source = b"""
extern "C" { int mcla_fast_boot = 0; }
int configured;
int vm_read32(int) { return configured; }
void func_002B3140(int* count) { ++*count; }
""" + sample() + b"""
int main() {
    for (configured = 0; configured <= 1; ++configured) {
        for (mcla_fast_boot = 0; mcla_fast_boot <= 1; ++mcla_fast_boot) {
            int visits = 0;
            if (boot(&visits) != (!configured && !mcla_fast_boot)) return 1;
        }
    }
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "startup.cpp"
            path.write_bytes(fast_boot.edit(source)[0])
            subprocess.run(["clang-cl", "/nologo", "/std:c++20", path.name],
                           cwd=temp, check=True)
            subprocess.run([path.with_suffix(".exe")], cwd=temp, check=True)


if __name__ == "__main__":
    unittest.main()
