"""Check direct flip publication against the pinned SDK, without a game."""
import importlib.util
import os
from pathlib import Path
import unittest


spec = importlib.util.spec_from_file_location(
    "commands", Path(__file__).resolve().parents[1] / "graphics" / "commands.py")
commands = importlib.util.module_from_spec(spec)
spec.loader.exec_module(commands)


@unittest.skipUnless(os.environ.get("PS3RECOMP_DIR"), "SDK path required")
class FlipPublication(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        path = Path(os.environ["PS3RECOMP_DIR"]) / "libs" / "video" / "cellGcmSys.c"
        cls.original = path.read_text(encoding="utf-8")
        cls.generated = commands.fifo(cls.original)

    def test_direct_request(self):
        # A tick must never see an executable request paired with the
        # previous sequence, even after ResetFlipStatus marked it waiting.
        start = self.generated.index("static s32 gcm_flip_request(")
        body = self.generated[start:self.generated.index("\n}", start)]
        self.assertEqual(body.count("s_flip_direct_pending = 1;"), 1)
        lock = body.index("FLIP_LOCK();")
        unlock = body.index("FLIP_UNLOCK();", lock)
        guarded = body[lock:unlock]
        self.assertIn("s_flip_status = CELL_GCM_FLIP_STATUS_WAITING;", guarded)
        self.assertIn("s_flip_req_seq++;", guarded)
        self.assertIn("if (!in_fifo) s_flip_direct_pending = 1;", guarded)

    def test_staged_flip_precedes_mapped_ring_handling(self):
        start = self.generated.index("static int gcm_flip_into_fifo(")
        body = self.generated[start:self.generated.index("\n}", start)]
        stage = body.index("if (mcla_flip_slot(")
        self.assertLess(body.index("!s_display_buffer_set[bufferId]"), stage)
        branch = body[stage:body.index("if (!gcm_ctx_room(")]
        self.assertIn("GCM_FLIP_MARKER | mcla_flip_tag(bufferId)", branch)
        self.assertEqual(branch.count("s_fifo_flips_queued++;"), 1)
        self.assertLess(branch.index("s_fifo_flips_queued++;"), branch.index("vm_write32(ctx + 8, at + 4);"))
        self.assertIn("gcm_set_current_display_buffer(mcla_flip_buffer(w));", self.generated)

    def test_unexpected_sdk_layout_is_rejected(self):
        with self.assertRaises(ValueError):
            commands.guard_flip_request(self.generated)


if __name__ == "__main__":
    unittest.main()
