"""The register pass must never hide a live value from a channel or a branch."""
import unittest
import sys
import struct
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tools.job_math import local_registers, shuffle_candidates, SHUFFLES


def synthetic(body="", early=False):
    head = "void sample_spu_func_00001400(spu_context* ctx) {\nloc_00001400:\n"
    arithmetic = "        ctx->gpr[4] = spu_a(ctx->gpr[3], ctx->gpr[4]);\n" * 15
    store = "        spu_ls_write128(ctx, ctx->gpr[8]._u32[0], ctx->gpr[4]);\n"
    test = "if (ctx->gpr[4]._u32[0] == 0) "
    loop = "goto loc_00001400;"
    tail = "{ SPU_DIRECT(ctx, 0x1500, sample_spu_func_00001500); }"
    first, last = (tail, loop) if early else (loop, tail)
    return head + arithmetic + store + body + f"        {test}{first}\n        {last}\n}}\n"


class RegisterPass(unittest.TestCase):
    def test_both_loop_shapes(self):
        for early in (False, True):
            source = synthetic(early=early)
            result = local_registers(source)
            self.assertEqual(result.count("ctx->gpr[4]=r4;"), 1)
            self.assertNotIn("ctx->gpr[3]=r3;", result)
            self.assertIn("mcla_write_quad(ctx, r8._u32[0], r4);", result)
            self.assertIn("goto loc_00001400_local;", result)
            self.assertTrue(result.endswith(source[source.index("loc_"):]))
            self.assertLess(result.index("ctx->gpr[4]=r4;"), result.index("SPU_DIRECT"))

    def test_nonlocal_effects(self):
        for op in ("ctx->gpr[5] = spu_rdch(ctx, MFC_RdTagStat);",
                   "spu_wrch(ctx, MFC_Cmd, ctx->gpr[3]);",
                   "{ SPU_DIRECT(ctx, 0x1700, sample_spu_func_00001700); }",
                   "goto loc_00001500;", "return;"):
            source = synthetic(f"        {op}\n")
            self.assertEqual(local_registers(source), source)

    def test_selector_is_guarded_before_the_first_side_effect(self):
        source = synthetic()
        value = "mcla_constant(1ull,2ull)"
        generated = local_registers(source, {0x1400: {3: value}})
        check = f"mcla_expected(ctx->gpr[3],{value})"
        self.assertLess(generated.index(check), generated.index("mcla_write_quad"))
        self.assertIn(f"const u128 r3={value};", generated)
        self.assertTrue(generated.endswith(source[source.index("loc_"):]))
        for selector in (4, 12):  # modified or absent
            with self.assertRaisesRegex(ValueError, "invariant selector"):
                local_registers(source, {0x1400: {selector: value}})

    def test_private_image_layout_and_lane_order(self):
        image = bytearray(128 + 0x11300)
        image[:6] = b"\x7fELF\x01\x02"
        struct.pack_into(">I", image, 28, 52)
        struct.pack_into(">5I", image, 52, 1, 128, 0, 0, 0x11300)
        pc = next(iter(SHUFFLES))
        reg, offset = next(iter(SHUFFLES[pc].items()))
        struct.pack_into(">4I", image, 128 + offset, 1, 2, 3, 4)
        self.assertEqual(shuffle_candidates(image)[pc][reg],
                         "mcla_constant(0x0000000200000001ull,0x0000000400000003ull)")
        for invalid in (b"", image[:60], image[:-1]):
            with self.assertRaises(ValueError):
                shuffle_candidates(invalid)


if __name__ == "__main__":
    unittest.main()
