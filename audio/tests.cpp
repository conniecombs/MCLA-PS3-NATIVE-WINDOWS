#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "audio_api.h"
#include "cellAudio.h"
#ifdef MCLA_TEST_OUTPUT
#include "cellAvconfExt.h"
#endif
#include "mix.h"
#ifdef MCLA_TEST_MP3
#include "mp3.h"
#include "mp3_frame.h"
#endif
#include <cstdio>
#include <cstdlib>
#include <limits>

using namespace mcla::audio;

#define CHECK(x) do { if (!(x)) { \
    std::fprintf(stderr, "audio test failed at line %d: %s\n", __LINE__, #x); \
    std::exit(1); } } while (0)

static_assert(CELL_AUDIO_BLOCK_SAMPLES == frames && CELL_AUDIO_SAMPLE_RATE == rate);

// Test-only symbols for the SDK's compiled cellAudio.c. No executable image,
// user content, queue service or PPU/SPU execution is needed.
extern "C" {
uint8_t* vm_base = nullptr;
uint32_t ppu_vm_size{}, g_ww_lo{}, g_ww_hi{};
int g_resv_store_active{};
void ps3_ww_report_inline(uint32_t, uint64_t, int) { std::abort(); }
void spu_lockline_lock() { std::abort(); }
void spu_lockline_unlock() { std::abort(); }
void spu_coh_notify_write(uint32_t) { std::abort(); }
void ppu_resv_break_store(uint64_t) { std::abort(); }
int sys_event_queue_push_by_id(uint32_t, uint64_t, uint64_t, uint64_t, uint64_t) { std::abort(); }
uint32_t sys_event_find_queue_by_key(uint64_t) { std::abort(); }
uint32_t sys_event_queue_create_direct(uint64_t, int32_t) { std::abort(); }
}

uint32_t be(float f) { return _byteswap_ulong(std::bit_cast<uint32_t>(f)); }
bool near_value(float a, float b) { return std::abs(a - b) < 0.00001f; }

void matrices() {
    CHECK(initial_level(0, 0) == 1.0f);
    CHECK(initial_level(0x1000, 0) == 0.0f);
    CHECK(initial_level(0x1000, std::bit_cast<uint32_t>(0.25f)) == 0.25f);
    CHECK(initial_level(0x1000, 0x7fc00000) == 0);
    Mix m;
    std::array<uint32_t, frames * 8> src{};
    std::array<float, frames * 8> dst{};
    // One isolated impulse per speaker on a separate frame.
    for (unsigned i = 0; i < 8; ++i) src[9 * i] = be(1.0f);
    src[8 * 8] = be(std::numeric_limits<float>::infinity());
    src[8 * 8 + 1] = be(std::numeric_limits<float>::quiet_NaN());
    src.back() = be(-0.25f);
    m.add(src.data(), 8, 1.0f);
    CHECK(m.render(dst.data(), 8, 1.0f));
    constexpr unsigned index[] = {0, 1, 2, 3, 6, 7, 4, 5};
    for (unsigned i = 0; i < 8; ++i)
        for (unsigned j = 0; j < 8; ++j)
            CHECK(dst[i * 8 + j] == float(j == index[i]));
    CHECK(dst[64] == 0 && dst[65] == 0 && dst[frames * 8 - 3] == -0.25f);
    CHECK(m.render(dst.data(), 6, 1.0f));
    for (unsigned i = 0; i < 8; ++i)
        for (unsigned j = 0; j < 6; ++j)
            CHECK(near_value(dst[i*6+j], j == (i < 6 ? i : i-2) ? (i < 4 ? 1.f : 0.7071068f) : 0.f));
    CHECK(m.render(dst.data(), 2, 1.0f));
    constexpr float expected[] = {1,0, 0,1, .7071068f,.7071068f, 0,0, .5f,0, 0,.5f, .5f,0, 0,.5f};
    for (unsigned i = 0; i < 16; ++i) CHECK(near_value(dst[i], expected[i]));
    CHECK(!m.render(dst.data(), 2, 0));
    CHECK(!m.render(dst.data(), 3, 1));
    m.clear();
    src = {};
    src[0] = be(0.75f);
    src[1] = be(-1.0f);
    m.add(src.data(), 2, 0.5f);
    m.add(src.data(), 2, 1);
    CHECK(m.render(dst.data(), 2, 0.5f));
    CHECK(dst[0] == .5625f && dst[1] == -.75f);
    CHECK(m.render(dst.data(), 2, 1));
    CHECK(dst[0] == 1 && dst[1] == -1);
    m.clear();
    m.add(nullptr, 2, 1);
    m.add(src.data(), 4, 1);
    CHECK(!m.render(dst.data(), 2, 1));
}

void device_check(bool silent_device) {
    CHECK(SetEnvironmentVariableW(L"MCLA_HEADLESS", silent_device ? L"0" : L"1"));
    mcla_audio_open();
    std::array<uint32_t, frames * 2> src{};
    std::array<float, frames * 2> dst{};
    if (!silent_device) src[0] = be(0.5f);
    const auto start = GetTickCount64();
    for (unsigned i = 0; i < 36; ) {
        CHECK(GetTickCount64() - start < 5000);
        const int room = mcla_audio_room();
        if (silent_device) {
            CHECK(room >= 0 && mcla_audio_capacity() >= frames);
            if (room < int(frames)) { mcla_audio_wait(); continue; }
        } else CHECK(room == -1 && !mcla_audio_capacity());
        mcla_audio_begin();
        mcla_audio_add(src.data(), 2, 1);
        mcla_audio_finish(dst.data());
        CHECK(dst[0] == (silent_device ? 0 : 0.25f));
        CHECK(mcla_audio_submit() == 0);
        ++i;
    }
    mcla_audio_close();
    const auto counters = mcla_audio_counters();
    CHECK(counters.blocks == 36);
    CHECK(counters.nonzero == (silent_device ? 0u : 36u));
    CHECK(counters.device_attempts == (silent_device ? 1u : 0u));
    CHECK(counters.submitted == (silent_device ? 36u : 0u));
    if (silent_device) CHECK(GetTickCount64() - start >= 100);
}

uint64_t get64(uint32_t addr) {
    uint64_t val;
    std::memcpy(&val, vm_base + addr, sizeof val);
    return _byteswap_uint64(val);
}
uint32_t get32(uint32_t addr) {
    uint32_t val;
    std::memcpy(&val, vm_base + addr, sizeof val);
    return _byteswap_ulong(val);
}
void put64(uint32_t addr, uint64_t value) {
    auto v = _byteswap_uint64(value);
    std::memcpy(vm_base + addr, &v, sizeof v);
}

#ifdef MCLA_TEST_OUTPUT
struct ppu_context;
extern "C" void ps3_hle_register_ctx(uint32_t, const char*, void(*)(ppu_context*)) { std::abort(); }
extern "C" s32 cellAudioOutConfigure(u32, void*, void*, u32);

void output_check() {
    CHECK(cellAudioOutGetSoundAvailability(0, CELL_AUDIO_OUT_CODING_TYPE_LPCM,
        CELL_AUDIO_OUT_FS_48KHZ, 0) == CELL_AUDIO_OUT_CHNUM_8);
    CHECK(cellAudioOutGetSoundAvailability2(0, CELL_AUDIO_OUT_CODING_TYPE_LPCM,
        CELL_AUDIO_OUT_FS_48KHZ, CELL_AUDIO_OUT_CHNUM_8, 0) == 1);
    for (const auto channels : {8u,2u,6u,8u}) {
        auto* request = reinterpret_cast<void*>(0x900);
        auto* reply = reinterpret_cast<CellAudioOutConfiguration*>(0x920);
        const uint32_t downmix = channels == 8 ? 0 : 2;
        vm_base[0x900] = uint8_t(channels);
        vm_base[0x901] = CELL_AUDIO_OUT_CODING_TYPE_LPCM;
        vm_base[0x90f] = uint8_t(downmix);
        CHECK(cellAudioOutConfigure(0, request, nullptr, 0) == CELL_OK);
        CHECK(cellAudioOutGetConfiguration(0, reply, nullptr, 0) == CELL_OK);
        CHECK(vm_base[0x920] == channels && get32(0x92c) == downmix);
        CHECK(cellAudioOutGetState(0,0,reinterpret_cast<void*>(0x940)) == CELL_OK);
        CHECK(vm_base[0x940] == 0 && vm_base[0x949] == channels && get32(0x944) == downmix);
    }
}
#endif

void sdk_check(bool zero_level) {
    CHECK(SetEnvironmentVariableW(L"MCLA_HEADLESS", L"1"));
    CHECK(cellAudioInit() == CELL_OK);
    const unsigned channels = zero_level ? 2 : 8;
    put64(0x100, channels);
    put64(0x108, 8);
    put64(0x110, zero_level ? 0x1000 : 0);
    CHECK(cellAudioPortOpen(reinterpret_cast<CellAudioPortParam*>(0x100),
                            reinterpret_cast<u32*>(0x200)) == CELL_OK);
    CHECK(get32(0x200) == 0);
    CHECK(cellAudioGetPortConfig(0, reinterpret_cast<CellAudioPortConfig*>(0x300)) == CELL_OK);
    const auto read_index = get32(0x300);
    const auto pcm = get32(0x31c);
    CHECK(get64(0x308) == channels && get64(0x310) == 8);
    CHECK(get32(0x318) == 8 * frames * channels * 4);
    CHECK(read_index && pcm && get64(read_index) == 0);
    const auto sample = be(0.25f);
    std::memcpy(vm_base + pcm, &sample, sizeof sample);
    CHECK(cellAudioPortStart(0) == CELL_OK);
    const auto start = GetTickCount64();
    do {
        CHECK(GetTickCount64() - start < 2000);
        Sleep(2);
        CHECK(cellAudioGetPortBlockTag(0, 0, reinterpret_cast<u64*>(0x400)) == CELL_OK);
    } while (get64(0x400) < 16); // One full wrap plus the next read
    CHECK(cellAudioPortStop(0) == CELL_OK);
    CHECK(get32(pcm) == 0 && get64(read_index) < 8);
    CHECK(cellAudioPortClose(0) == CELL_OK);
    CHECK(cellAudioQuit() == CELL_OK);
    const auto stats = mcla_audio_counters();
    CHECK(stats.blocks >= 9 && stats.nonzero == (zero_level ? 0u : 1u));
    CHECK(!stats.device_attempts && !stats.submitted);
}

#ifdef MCLA_TEST_MP3
void codec_check() {
    // Synthesize silence by setting every Layer III side-information field,
    // scale factor and spectral coefficient to zero. No media file is needed.
    std::array<uint8_t, 262144> memory{};
    const MclaMp3Call call{0x31800,0x3e000,0x3e010,0x2b800,0x35f18,2048};
    auto packet = std::span(memory).subspan(call.input, call.available);
    auto word = [&](unsigned address) {
        uint32_t value;
        std::memcpy(&value, memory.data() + address, 4);
        return _byteswap_ulong(value);
    };
    auto set_word = [&](unsigned address, uint32_t value) {
        value = _byteswap_ulong(value);
        std::memcpy(memory.data() + address, &value, 4);
    };
    mcla_mp3_prepare();
    for (unsigned pass = 0; pass < 4; ++pass) {
        const bool stereo = pass % 2;
        // MPEG-1 Layer III, 96 kbps at 48 kHz or 128 kbps at 44.1 kHz.
        packet[0] = 0xff;
        packet[1] = 0xfb;
        packet[2] = stereo ? 0x90 : 0x74;
        packet[3] = stereo ? 0 : 0xc0;
        auto h = frame_header(packet);
        CHECK(h.length == (stereo ? 417 : 288));
        CHECK(h.channels == (stereo ? 2 : 1));
        CHECK(h.rate == (stereo ? 44100 : 48000));
        CHECK(h.samples == 1152 && !frame_header(packet.first(h.length - 1)));
        set_word(0x35d68, stereo ? 95 : 0);
        set_word(call.reset, 1);
        for (unsigned i = 0; i < 4; ++i) {
            auto* dst = memory.data() + call.output;
            std::memset(dst, 0xef, 8192);
            CHECK(mcla_mp3_decode(memory.data(), &call) == call.output);
            CHECK(word(call.consumed) == h.length && word(call.produced) == 2304);
            CHECK(word(call.reset) == 0);
            for (unsigned channel = 0; channel < h.channels; ++channel) {
                for (unsigned j = 0; j < 2304; ++j) CHECK(dst[channel * 4096 + j] == 0);
                CHECK(dst[channel * 4096 + 2304] == 0xef);
            }
            if (!stereo) CHECK(dst[4096] == 0xef);
        }
    }
    std::fprintf(stderr, "Testing the decoder's expected malformed-packet error\n");
    packet[0] = 0;
    CHECK(!frame_header(packet));
    CHECK(mcla_mp3_decode(memory.data(), &call) == 0);
    CHECK(word(call.consumed) == call.available && word(call.produced) == 0);
    mcla_mp3_close();
}
#endif

int main(int argc, char** argv) {
    wchar_t temp[MAX_PATH], file[MAX_PATH];
    DWORD n = GetTempPathW(MAX_PATH, temp);
    CHECK(n && n < MAX_PATH);
    CHECK(GetTempFileNameW(temp, L"mca", 0, file));
    CHECK(WritePrivateProfileStringW(L"audio", L"master_volume", L"50", file));
    CHECK(WritePrivateProfileStringW(L"audio", L"sfx_volume", L"25", file));
    CHECK(WritePrivateProfileStringW(L"audio", L"music_volume", L"0", file));
    CHECK(SetEnvironmentVariableW(L"MCLA_CONFIG", file));
    CHECK(mcla_audio_category(0, 0.5) == 0.125);
    CHECK(mcla_audio_category(4, 1.0) == 0.0);
    for (unsigned i : {8,12,16}) CHECK(mcla_audio_category(i, 0.75) == 0.75);
    CHECK(SetEnvironmentVariableW(L"PS3_MUTE", L"1"));
    _putenv_s("PS3_NO_AUDIO", "");
    _putenv_s("AUDIO_WAV", "");
    matrices();
#ifdef MCLA_TEST_MP3
    codec_check();
#endif
    device_check(false);
    if (argc == 2 && !std::strcmp(argv[1], "--silent-device")) device_check(true);
    vm_base = static_cast<uint8_t*>(VirtualAlloc(nullptr, 1ull << 32, MEM_RESERVE, PAGE_NOACCESS));
    CHECK(vm_base && VirtualAlloc(vm_base, 65536, MEM_COMMIT, PAGE_READWRITE));
#ifdef MCLA_TEST_OUTPUT
    output_check();
#endif
    sdk_check(false);
    sdk_check(true);
    CHECK(VirtualFree(vm_base, 0, MEM_RELEASE));
    CHECK(DeleteFileW(file));
    std::puts("Audio checks passed");
}
