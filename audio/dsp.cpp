#include <immintrin.h>
#include <intrin.h>
#include <cstdlib>

namespace {
// Native packed fused multiply-add is safe only when Windows has enabled
// extended register state for this process and the CPU implements FMA3.
bool can_use_fma() {
    char value[2]{};
    size_t length{};
    if (!getenv_s(&length, value, sizeof(value), "MCLA_AUDIO_SIMD") && value[0] == '0') return false;
    int regs[4];
    __cpuid(regs, 1);
    constexpr int required = (1 << 12) | (1 << 27) | (1 << 28);
    return (regs[2] & required) == required && (_xgetbv(0) & 6) == 6;
}
thread_local unsigned normal_csr;
}

extern "C" {
__declspec(thread) int mcla_dsp_active;
void mcla_dsp_enter() {
    static const bool enabled = can_use_fma();
    if (!enabled || mcla_dsp_active) return;
    normal_csr = _mm_getcsr();
    _mm_setcsr(_MM_MASK_MASK | _MM_ROUND_TOWARD_ZERO | _MM_DENORMALS_ZERO_ON | _MM_FLUSH_ZERO_ON);
    mcla_dsp_active = 1;
}
void mcla_dsp_leave() {
    if (!mcla_dsp_active) return;
    mcla_dsp_active = 0;
    _mm_setcsr(normal_csr);
}
}
