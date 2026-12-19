#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mferror.h>
#include <mftransform.h>
#include <wmcodecdsp.h>
#include <mmreg.h>
#include <wrl/client.h>

#include "mp3.h"
#include "mp3_frame.h"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <new>

namespace {
using Microsoft::WRL::ComPtr;
using namespace mcla::audio;

constexpr unsigned frame_limit = 1152;
constexpr unsigned pcm_stride = 4096;
constexpr unsigned ls_size = 256 * 1024;
constexpr unsigned history = 0x33000;
constexpr unsigned slot_id = 0x35d68;

uint32_t read_be(const uint8_t* src) {
    uint32_t n;
    std::memcpy(&n, src, 4);
    return _byteswap_ulong(n);
}

void write_be(uint8_t* dst, uint32_t n) {
    n = _byteswap_ulong(n);
    std::memcpy(dst, &n, 4);
}

#define MF_TRY(expr) do { HRESULT mcla_hr = (expr); if (FAILED(mcla_hr)) return mcla_hr; } while (0)

// Keep one transform per active guest stream so the MP3 bit reservoir,
// synthesis history and sample rate remain independent.
struct Decoder {
    ComPtr<IMFTransform> transform;
    Layer3 format;
    uint64_t position = 0;
    uint32_t epoch = 0;
    DWORD capacity = 0;

    HRESULT feed(const uint8_t* data, Layer3 h, uint8_t* out) {
        ComPtr<IMFSample> input;
        ComPtr<IMFMediaBuffer> encoded;
        MF_TRY(MFCreateSample(&input));
        MF_TRY(MFCreateMemoryBuffer(h.length, &encoded));
        BYTE* dst = nullptr;
        MF_TRY(encoded->Lock(&dst, nullptr, nullptr));
        std::memcpy(dst, data, h.length);
        MF_TRY(encoded->Unlock());
        MF_TRY(encoded->SetCurrentLength(h.length));
        MF_TRY(input->AddBuffer(encoded.Get()));
        const auto timestamp = [=](uint64_t sample) { return sample * 10000000ull / h.rate; };
        MF_TRY(input->SetSampleTime(timestamp(position)));
        MF_TRY(input->SetSampleDuration(timestamp(position + h.samples) - timestamp(position)));
        MF_TRY(transform->ProcessInput(0, input.Get(), 0));
        position += h.samples;

        // The first real packet can return a tail of the priming frame.
        // Take exactly the most recent complete frame, in signed 16-bit PCM.
        const unsigned required = h.samples * h.channels * 2;
        bool got_pcm = false;
        for (unsigned i = 0; i < 8; ++i) {
            ComPtr<IMFSample> output;
            ComPtr<IMFMediaBuffer> pcm;
            MF_TRY(MFCreateSample(&output));
            MF_TRY(MFCreateMemoryBuffer(capacity, &pcm));
            MF_TRY(output->AddBuffer(pcm.Get()));
            MFT_OUTPUT_DATA_BUFFER packet{};
            packet.pSample = output.Get();
            DWORD status = 0;
            HRESULT hr = transform->ProcessOutput(0, 1, &packet, &status);
            if (packet.pEvents) packet.pEvents->Release();
            if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT)
                return (!out || got_pcm) ? S_OK : hr;
            if (FAILED(hr)) return hr;
            if (!out) continue;
            BYTE* src = nullptr;
            DWORD length = 0;
            MF_TRY(pcm->Lock(&src, nullptr, &length));
            if (length >= required) {
                src += length - required;
                for (unsigned n = 0; n < h.samples; ++n) {
                    for (unsigned ch = 0; ch < h.channels; ++ch, src += 2) {
                        auto* sample = out + ch * pcm_stride + 2 * n;
                        sample[0] = src[1];
                        sample[1] = src[0];
                    }
                }
                got_pcm = true;
            }
            MF_TRY(pcm->Unlock());
        }
        return E_UNEXPECTED;
    }

    HRESULT open(const uint8_t* first, Layer3 h) {
        transform.Reset();
        format = h;
        position = 0;
        MF_TRY(CoCreateInstance(CLSID_CMP3DecMediaObject, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&transform)));
        MPEGLAYER3WAVEFORMAT wave{};
        wave.wfx.wFormatTag = WAVE_FORMAT_MPEGLAYER3;
        wave.wfx.nChannels = WORD(h.channels);
        wave.wfx.nSamplesPerSec = h.rate;
        wave.wfx.nAvgBytesPerSec = 125 * h.kbps;
        wave.wfx.nBlockAlign = 1;
        wave.wfx.cbSize = MPEGLAYER3_WFX_EXTRA_BYTES;
        wave.wID = MPEGLAYER3_ID_MPEG;
        wave.fdwFlags = MPEGLAYER3_FLAG_PADDING_ISO;
        wave.nBlockSize = WORD(h.length);
        wave.nFramesPerBlock = 1;
        ComPtr<IMFMediaType> type;
        MF_TRY(MFCreateMediaType(&type));
        MF_TRY(MFInitMediaTypeFromWaveFormatEx(type.Get(), &wave.wfx, sizeof wave));
        MF_TRY(transform->SetInputType(0, type.Get(), 0));
        bool found = false;
        for (DWORD index = 0; index < 32; ++index) {
            type.Reset();
            MF_TRY(transform->GetOutputAvailableType(0, index, &type));
            GUID subtype{};
            if (FAILED(type->GetGUID(MF_MT_SUBTYPE, &subtype)) || subtype != MFAudioFormat_PCM)
                continue;
            if (MFGetAttributeUINT32(type.Get(), MF_MT_AUDIO_NUM_CHANNELS, 0) == h.channels &&
                MFGetAttributeUINT32(type.Get(), MF_MT_AUDIO_SAMPLES_PER_SECOND, 0) == h.rate &&
                MFGetAttributeUINT32(type.Get(), MF_MT_AUDIO_BITS_PER_SAMPLE, 0) == 16) {
                MF_TRY(transform->SetOutputType(0, type.Get(), 0));
                found = true;
                break;
            }
        }
        if (!found) return MF_E_INVALIDMEDIATYPE;
        MFT_OUTPUT_STREAM_INFO info{};
        MF_TRY(transform->GetOutputStreamInfo(0, &info));
        if (info.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) return E_UNEXPECTED;
        capacity = std::max<DWORD>(info.cbSize, 4 * 2 * frame_limit);
        MF_TRY(transform->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0));
        MF_TRY(transform->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0));

        // Windows initially buffers one packet. Prime with the same MPEG
        // format and an empty side-information block to make the first
        // request synchronous without reading beyond the guest's DMA window.
        std::array<uint8_t, 2048> silence{};
        if (h.length > silence.size()) return E_INVALIDARG;
        std::copy_n(first, 4, silence.begin());
        silence[1] |= 1; // No CRC on the generated frame.
        return feed(silence.data(), h, nullptr);
    }
};

struct CodecBank {
    std::array<Decoder, 128> voices;
    uint32_t generation = 0;
    unsigned failures = 0;
    uint64_t frames = 0;
    bool trace = GetEnvironmentVariableW(L"MCLA_AUDIO_TRACE", nullptr, 0) > 0;
    HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    HRESULT startup = SUCCEEDED(com) || com == RPC_E_CHANGED_MODE
        ? MFStartup(MF_VERSION, MFSTARTUP_LITE) : com;

    ~CodecBank() {
        for (auto& voice : voices) voice.transform.Reset();
        if (SUCCEEDED(startup)) MFShutdown();
        if (SUCCEEDED(com)) CoUninitialize();
    }

    HRESULT decode(uint8_t* ls, unsigned slot, const uint8_t* frame, Layer3 h,
                   uint8_t* dst, bool reset) {
        if (FAILED(startup)) return startup;
        auto& v = voices[slot];
        // The worker moves a private 4992-byte history block per channel.
        // Keep a generation number there so a cleared/reused guest channel
        // starts fresh even if it reuses an identical slot and format.
        if (reset || !v.transform || v.epoch != read_be(ls + history) ||
            v.format.rate != h.rate || v.format.channels != h.channels) {
            MF_TRY(v.open(frame, h));
            v.epoch = ++generation;
            write_be(ls + history, v.epoch);
        }
        return v.feed(frame, h, dst);
    }
};
#undef MF_TRY

// The worker must shut Media Foundation down before it leaves user code.
// MFShutdown in a Windows thread-local destructor can deadlock under the
// loader lock, so the lifted worker explicitly closes its decoder bank.
thread_local CodecBank* codecs = nullptr;

} // namespace

extern "C" void mcla_audio_submit_stage(unsigned stage, unsigned distance) {
    static const bool trace = GetEnvironmentVariableW(L"MCLA_AUDIO_TRACE", nullptr, 0) > 0;
    if (!trace) return;
    struct Timing {
        int64_t start{}, previous{}, total[6]{};
        unsigned loops{}, late{}, prior{};
    };
    static thread_local Timing t{};
    if (stage == 1 && t.prior == 1) return; // repeated read-index polling
    t.prior = stage;
    LARGE_INTEGER now{}, freq{};
    QueryPerformanceCounter(&now);
    if (t.previous) t.total[stage] += now.QuadPart - t.previous;
    else t.start = now.QuadPart;
    t.previous = now.QuadPart;
    if (stage == 2 && distance > 2) ++t.late;
    if (stage != 5) return;
    ++t.loops;
    QueryPerformanceFrequency(&freq);
    const auto elapsed = now.QuadPart - t.start;
    if (elapsed < 2 * freq.QuadPart) return;
    const double us = 1000000.0 / (freq.QuadPart * t.loops);
    std::fprintf(stderr, "[audio-ppu] %.1f calls/s late=%u/%u, us per call "
        "callbacks=%.0f setup=%.0f ring=%.0f prepare=%.0f signal=%.0f wait=%.0f\n",
        double(t.loops) * freq.QuadPart / elapsed, t.late, t.loops,
        t.total[0] * us, t.total[1] * us, t.total[2] * us, t.total[3] * us, t.total[4] * us, t.total[5] * us);
    t = {};
}

extern "C" void mcla_audio_stage(unsigned stage, const uint8_t* ls) {
    static const bool trace = GetEnvironmentVariableW(L"MCLA_AUDIO_TRACE", nullptr, 0) > 0;
    if (!trace) return;
    struct Timing {
        int64_t start{}, previous{}, total[6]{};
        unsigned loops{}, frames{};
    };
    static thread_local Timing t{};
    LARGE_INTEGER now{}, freq{};
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    if (t.previous) t.total[stage] += now.QuadPart - t.previous;
    else t.start = now.QuadPart;
    t.previous = now.QuadPart;
    if (stage != 5) return;
    t.frames += read_be(ls + 0x35800);
    ++t.loops;
    const auto elapsed = now.QuadPart - t.start;
    if (elapsed < 2 * freq.QuadPart) return;
    const double us = 1000000.0 / (freq.QuadPart * t.loops);
    const double hz = static_cast<double>(freq.QuadPart) / elapsed;
    std::fprintf(stderr, "[audio-spu] %.1f calls/s %.0f frames/s, us per call "
        "wait=%.0f setup=%.0f decode=%.0f voices=%.0f effects=%.0f submit=%.0f\n",
        t.loops * hz, t.frames * hz, t.total[0] * us, t.total[1] * us, t.total[2] * us,
        t.total[3] * us, t.total[4] * us, t.total[5] * us);
    t = {};
}

extern "C" void mcla_mp3_prepare() {
    std::fprintf(stderr, "[audio] MP3 via Windows Media Foundation\n");
}

extern "C" void mcla_mp3_close() {
    if (!codecs) return;
    std::fprintf(stderr, "[mp3] Decoded %llu frames, %u errors\n", codecs->frames, codecs->failures);
    delete codecs;
    codecs = nullptr;
}

extern "C" uint32_t mcla_mp3_decode(uint8_t* ls, const MclaMp3Call* args) {
    if (!ls || !args) return 0;
    const auto& a = *args;
    if (a.consumed > ls_size - 16 || a.produced > ls_size - 16 ||
        a.input >= ls_size || a.output > ls_size - 2 * pcm_stride || a.reset > ls_size - 4) {
        std::fprintf(stderr, "[mp3] Invalid local store pointers in decode request\n");
        return 0;
    }
    std::memset(ls + a.consumed, 0, 16);
    std::memset(ls + a.produced, 0, 16);
    const unsigned slot = read_be(ls + slot_id);
    const unsigned length = std::min(a.available, ls_size - a.input);
    std::span<const uint8_t> input(ls + a.input, length);
    Layer3 h;
    unsigned skip = 0;
    while (skip < length && !(h = frame_header(input.subspan(skip)))) ++skip;
    write_be(ls + a.consumed, skip + h.length);
    bool reset = read_be(ls + a.reset) != 0;
    if (!codecs) codecs = new (std::nothrow) CodecBank{};
    if (!codecs) return 0;
    auto& bank = *codecs;
    HRESULT result = !h || slot >= bank.voices.size() ? E_INVALIDARG :
        bank.decode(ls, slot, input.data() + skip, h, ls + a.output, reset);
    if (FAILED(result)) {
        if (slot < bank.voices.size()) bank.voices[slot].transform.Reset();
        if (++bank.failures <= 12 || !(bank.failures % 1000))
            std::fprintf(stderr, "[mp3] Error 0x%08lX slot=%u input=%#x size=%u skip=%u errors=%u\n",
                         static_cast<unsigned long>(result), slot, a.input, length, skip, bank.failures);
        return 0;
    }
    write_be(ls + a.produced, h.samples * 2);
    write_be(ls + a.reset, 0);
    ++bank.frames;
    if (bank.frames == 1 || (bank.trace && (bank.frames <= 16 || !(bank.frames % 500))))
        std::fprintf(stderr, "[mp3] frame=%llu slot=%u rate=%u ch=%u bytes=%u PCM=%u reset=%u\n",
                     bank.frames, slot, h.rate, h.channels, h.length, h.samples * 2, unsigned(reset));
    return a.output;
}
