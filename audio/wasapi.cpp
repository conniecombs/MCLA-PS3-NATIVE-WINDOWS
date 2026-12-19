#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <audioclient.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <ks.h>
#include <ksmedia.h>
#include <wrl/client.h>

#include "audio_api.h"
#include "mix.h"
#include <cstdio>
#include <string>

namespace {
using namespace mcla::audio;
using Microsoft::WRL::ComPtr;

struct Settings {
    float volume = 1, effects = 1, music = 1;
    unsigned layout = 0, queue_ms = 20;
    bool headless = false, mute = false, trace = false;
};

bool flag(const wchar_t* name) {
    wchar_t value[8]{};
    DWORD n = GetEnvironmentVariableW(name, value, 8);
    return n && !(n == 1 && value[0] == L'0');
}

Settings settings() {
    Settings cfg;
    cfg.headless = flag(L"MCLA_HEADLESS");
    cfg.trace = flag(L"MCLA_AUDIO_TRACE");
    cfg.mute = flag(L"PS3_MUTE");
    std::wstring ini(32768, 0);
    DWORD n = GetEnvironmentVariableW(L"MCLA_CONFIG", ini.data(), DWORD(ini.size()));
    if (!n || n >= ini.size()) {
        n = GetModuleFileNameW(nullptr, ini.data(), DWORD(ini.size()));
        if (!n || n >= ini.size()) return cfg;
        ini.resize(n);
        ini.resize(ini.find_last_of(L"\\/") + 1);
        ini += L"config.ini";
    }
    auto read = [&](const wchar_t* key, int fallback) {
        return int(GetPrivateProfileIntW(L"audio", key, fallback, ini.c_str()));
    };
    auto gain = [&](const wchar_t* key) {
        return std::clamp(read(key, 100), 0, 100) / 100.0f;
    };
    cfg.volume = gain(L"master_volume");
    cfg.effects = gain(L"sfx_volume");
    cfg.music = gain(L"music_volume");
    const int channels = read(L"channels", 0);
    if (channels == 2 || channels == 6 || channels == 8) cfg.layout = channels;
    cfg.queue_ms = std::clamp(read(L"buffer_ms", 20), 16, 100);
    return cfg;
}

struct Endpoint {
    ComPtr<IAudioClient> client;
    ComPtr<IAudioRenderClient> render;
    HANDLE event = nullptr;
    unsigned channels = 2, capacity = 0;
    ULONGLONG last_write = 0;
    bool started = false;

    void reset() {
        if (started) client->Stop();
        started = false;
        render.Reset();
        client.Reset();
        if (event) CloseHandle(event);
        event = nullptr;
        capacity = 0;
    }

    HRESULT start(const Settings& cfg, bool stereo) {
        ComPtr<IMMDeviceEnumerator> devices;
        ComPtr<IMMDevice> device;
        HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                      IID_PPV_ARGS(&devices));
        if (FAILED(hr)) return hr;
        hr = devices->GetDefaultAudioEndpoint(eRender, eMultimedia, &device);
        if (FAILED(hr)) return hr;
        hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                              reinterpret_cast<void**>(client.GetAddressOf()));
        if (FAILED(hr)) return hr;

        WAVEFORMATEX* native = nullptr;
        hr = client->GetMixFormat(&native);
        if (FAILED(hr)) return hr;
        DWORD mask = 0;
        if (native->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
            native->cbSize >= sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX))
            mask = reinterpret_cast<WAVEFORMATEXTENSIBLE*>(native)->dwChannelMask;
        const unsigned available = native->nChannels;
        CoTaskMemFree(native);

        unsigned limit = stereo ? 2 : (cfg.layout ? cfg.layout : 8);
        channels = limit >= 8 && available >= 8 ? 8 :
                   limit >= 6 && available >= 6 ? 6 : 2;
        WAVEFORMATEXTENSIBLE fmt{};
        fmt.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        fmt.Format.nChannels = WORD(channels);
        fmt.Format.nSamplesPerSec = rate;
        fmt.Format.wBitsPerSample = 32;
        fmt.Format.nBlockAlign = WORD(channels * sizeof(float));
        fmt.Format.nAvgBytesPerSec = rate * fmt.Format.nBlockAlign;
        fmt.Format.cbSize = sizeof(fmt) - sizeof(fmt.Format);
        fmt.Samples.wValidBitsPerSample = 32;
        fmt.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
        fmt.dwChannelMask = channels == 8 ? KSAUDIO_SPEAKER_7POINT1_SURROUND :
            channels == 6 ? (mask == KSAUDIO_SPEAKER_5POINT1 ? KSAUDIO_SPEAKER_5POINT1 :
                             KSAUDIO_SPEAKER_5POINT1_SURROUND) : KSAUDIO_SPEAKER_STEREO;

        // Shared event mode requires zero duration and periodicity. Bound the
        // amount queued in frames afterwards, using the negotiated capacity.
        const DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
            AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 0, 0, &fmt.Format, nullptr);
        if (FAILED(hr)) return hr;
        event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!event) return HRESULT_FROM_WIN32(GetLastError());
        hr = client->SetEventHandle(event);
        if (FAILED(hr)) return hr;
        UINT32 actual = 0;
        hr = client->GetBufferSize(&actual);
        if (FAILED(hr)) return hr;
        if (actual < frames) return AUDCLNT_E_BUFFER_TOO_LARGE;
        capacity = std::min(actual, cfg.queue_ms * rate / 1000);
        hr = client->GetService(IID_PPV_ARGS(&render));
        if (FAILED(hr)) return hr;
        // Start with a silent packet so opening a device never advances a
        // guest ring or consumes uninitialized PCM.
        BYTE* first = nullptr;
        hr = render->GetBuffer(frames, &first);
        if (FAILED(hr)) return hr;
        hr = render->ReleaseBuffer(frames, AUDCLNT_BUFFERFLAGS_SILENT);
        if (FAILED(hr)) return hr;
        hr = client->Start();
        if (FAILED(hr)) return hr;
        started = true;
        last_write = GetTickCount64();
        std::fprintf(stderr, "[audio] WASAPI %u ch, %u Hz, queue %u/%u frames, gain %.2f%s\n",
                     channels, rate, capacity, actual, cfg.volume, cfg.mute ? ", muted" : "");
        return S_OK;
    }
};

// All COM, MMCSS and endpoint calls happen on the SDK mix thread.
struct Stream {
    Settings cfg;
    Mix mix;
    std::array<float, frames * 8> output{};
    Endpoint device;
    std::array<double, 8> energy{};
    unsigned measured{};

    void measure(const void* src, unsigned channels) {
        if (!cfg.trace || !src || (channels != 2 && channels != 8)) return;
        auto* p = static_cast<const unsigned char*>(src);
        for (unsigned n = 0; n < frames; ++n) {
            for (unsigned i = 0; i < channels; ++i, p += 4) {
                const double sample = from_be(p);
                energy[i] += sample * sample;
            }
        }
        measured += frames;
        if (measured < 2 * rate) return;
        for (auto& e : energy) e = std::sqrt(e / measured);
        std::fprintf(stderr, "[audio-rms] guest ports FL %.5f FR %.5f C %.5f LFE %.5f "
            "SL %.5f SR %.5f BL %.5f BR %.5f\n",
            energy[0], energy[1], energy[2], energy[3], energy[4], energy[5], energy[6], energy[7]);
        energy = {};
        measured = 0;
    }
    HANDLE priority = nullptr;
    bool com = false;
    ULONGLONG retry = 0;
    HRESULT last_error = S_OK;

    void lost(HRESULT hr) {
        device.reset();
        if (hr != last_error) {
            std::fprintf(stderr, "[audio] WASAPI unavailable (0x%08lX), clock pacing until retry\n",
                         static_cast<unsigned long>(hr));
            last_error = hr;
        }
        retry = GetTickCount64() + 2000;
    }
};

thread_local Stream stream;
MclaAudioCounters counts{};
} // namespace

extern "C" double mcla_audio_category(unsigned offset, double level) {
    // The five float entries are effects, music, voice, vehicle and cutscene.
    // Scale the transient argument, leaving UI state and saved values intact.
    static const auto cfg = settings();
    if (offset == 0) return level * cfg.effects;
    if (offset == 4) return level * cfg.music;
    return level;
}

extern "C" void mcla_audio_open() {
    counts = {};
    auto& s = stream;
    s.cfg = settings();
    s.energy = {};
    s.measured = 0;
    s.last_error = S_OK;
    s.retry = 0;
    if (s.cfg.headless) {
        std::fprintf(stderr, "[audio] Headless mix, clock pacing, gain %.2f\n", s.cfg.volume);
        return;
    }
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    s.com = SUCCEEDED(hr);
    if (!s.com) {
        std::fprintf(stderr, "[audio] COM failed (0x%08lX), clock pacing\n",
                     static_cast<unsigned long>(hr));
        return;
    }
    DWORD task = 0;
    s.priority = AvSetMmThreadCharacteristicsW(L"Audio", &task);
}

extern "C" int mcla_audio_room() {
    auto& s = stream;
    auto& d = s.device;
    if (!s.com) return -1;
    if (!d.started) {
        if (GetTickCount64() < s.retry) return -1;
        ++counts.device_attempts;
        HRESULT hr = d.start(s.cfg, false);
        if (FAILED(hr) && d.channels > 2) {
            d.reset();
            hr = d.start(s.cfg, true);
        }
        if (FAILED(hr)) { s.lost(hr); return -1; }
        s.last_error = S_OK;
    }
    UINT32 padding = 0;
    HRESULT hr = d.client->GetCurrentPadding(&padding);
    if (FAILED(hr)) { s.lost(hr); return -1; }
    unsigned room = d.capacity - std::min(d.capacity, padding);
    if (room < frames && GetTickCount64() - d.last_write > 500) {
        s.lost(HRESULT_FROM_WIN32(ERROR_TIMEOUT));
        return -1;
    }
    return int(room);
}

extern "C" unsigned mcla_audio_capacity() { return stream.device.capacity; }

extern "C" void mcla_audio_wait() {
    if (WaitForSingleObject(stream.device.event, 20) == WAIT_FAILED)
        stream.lost(HRESULT_FROM_WIN32(GetLastError()));
}

extern "C" float mcla_audio_level(uint64_t attr, uint32_t level_bits) {
    return initial_level(attr, level_bits);
}

extern "C" void mcla_audio_begin() { stream.mix.clear(); }

extern "C" void mcla_audio_add(const void* src, unsigned channels, float level) {
    stream.measure(src, channels);
    stream.mix.add(src, channels, level);
}

extern "C" void mcla_audio_finish(float* stereo) {
    auto& s = stream;
    // Keep the SDK's stereo capture and peak diagnostics usable in surround.
    bool nz = s.mix.render(stereo, 2, s.cfg.volume);
    if (s.device.started) {
        if (s.device.channels == 2)
            std::copy_n(stereo, frames * 2, s.output.data());
        else
            nz = s.mix.render(s.output.data(), s.device.channels, s.cfg.volume);
    }
    ++counts.blocks;
    if (nz && !counts.nonzero)
        std::fprintf(stderr, "[audio] First nonzero PCM in block %llu\n", counts.blocks);
    counts.nonzero += nz;
}

extern "C" unsigned mcla_audio_submit() {
    auto& d = stream.device;
    if (!d.started) return 0;
    BYTE* dst = nullptr;
    HRESULT hr = d.render->GetBuffer(frames, &dst);
    if (FAILED(hr)) { stream.lost(hr); return frames; }
    if (!stream.cfg.mute)
        std::memcpy(dst, stream.output.data(), frames * d.channels * sizeof(float));
    hr = d.render->ReleaseBuffer(frames, stream.cfg.mute ? AUDCLNT_BUFFERFLAGS_SILENT : 0);
    if (FAILED(hr)) { stream.lost(hr); return frames; }
    ++counts.submitted;
    d.last_write = GetTickCount64();
    return 0;
}

extern "C" void mcla_audio_close() {
    auto& s = stream;
    s.device.reset();
    if (s.priority) AvRevertMmThreadCharacteristics(s.priority);
    s.priority = nullptr;
    if (s.com) CoUninitialize();
    s.com = false;
    std::fprintf(stderr, "[audio] mixed %llu blocks, %llu nonzero, %llu submitted\n",
                 counts.blocks, counts.nonzero, counts.submitted);
}

extern "C" MclaAudioCounters mcla_audio_counters() { return counts; }
