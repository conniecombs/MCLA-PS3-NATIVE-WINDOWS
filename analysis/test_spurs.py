"""Generate the private SPURS source variants and test native event delivery."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

if __package__:
    from . import spurs
else:
    import spurs


ROOT = Path(__file__).resolve().parent
SDK = os.getenv("PS3RECOMP_DIR")
CLANG = shutil.which("clang-cl.exe")


class PatchTests(unittest.TestCase):
    def test_unknown_sources_rejected(self):
        for transform in (spurs.adapt_lv2, spurs.adapt_spurs):
            with self.assertRaises(ValueError):
                transform("")


@unittest.skipUnless(SDK, "Set PS3RECOMP_DIR to the pinned checkout")
class SourceTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.sdk = Path(SDK).resolve()
        cls.spurs = spurs.adapt_spurs((cls.sdk / "libs/spurs/cellSpurs.c").read_text(encoding="utf-8"))
        cls.lv2 = spurs.adapt_lv2((cls.sdk / "runtime/syscalls/lv2_register.c").read_text(encoding="utf-8"))

    def test_both_job_constructors_carry_the_owner(self):
        self.assertEqual(self.spurs.count("jc_register((u32)spurs_ea,"), 2)
        self.assertIn("mcla_job_owner = s_jobchains[slot].owner;", self.spurs)
        self.assertIn("mcla_job_owner = previous_owner;", self.spurs)
        self.assertNotIn("sys_event_queue_push_by_id(", self.spurs)
        self.assertNotIn("spurs_port_queue(", self.lv2)
        self.assertIn("mcla_spurs_queue(port, spu->ls)", self.lv2)

    def test_repeated_patch_rejected(self):
        for transform, source in ((spurs.adapt_spurs, self.spurs), (spurs.adapt_lv2, self.lv2)):
            with self.assertRaises(ValueError):
                transform(source)

    @unittest.skipUnless(CLANG, "Run inside a Visual Studio x64 developer shell with clang-cl")
    def test_native_event_routing(self):
        def run(*args):
            result = subprocess.run(args, cwd=folder, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                    text=True, errors="replace", timeout=90)
            self.assertEqual(result.returncode, 0, result.stdout)
            return result.stdout

        with tempfile.TemporaryDirectory() as work:
            folder = Path(work)
            (folder / "cellSpurs.c").write_text(self.spurs, encoding="utf-8")
            (folder / "lv2_register.c").write_text(self.lv2, encoding="utf-8")
            includes = ["/I" + str(self.sdk / directory) for directory in
                        ("include", "libs/spurs", "runtime/ppu", "runtime/spu", "runtime/memory",
                         "runtime/syscalls", "runtime/platform")]
            run(CLANG, "/nologo", "/std:c17", "/TC", "/c", "/W2", "/D_CRT_SECURE_NO_WARNINGS",
                "-msse4.1", *includes, "cellSpurs.c", "lv2_register.c")
            # Compile the transformed handler itself against deterministic message queues.
            start = self.lv2.index("static int spu_deliver_user_event(")
            end = self.lv2.index("static int64_t sys_spu_thread_group_disconnect_event_handler(", start)
            (folder / "spurs_under_test.h").write_text(
                spurs.PORTS + spurs.COMPLETION + self.lv2[start:end], encoding="utf-8")
            run(CLANG, "/nologo", "/std:c17", "/TC", "/W4", "/WX", "/I.", str(ROOT / "spurs_test.c"),
                "/Fe:spurs_test.exe")
            self.assertIn("SPURS event routing tests passed.", run(str(folder / "spurs_test.exe")))


if __name__ == "__main__":
    unittest.main()
