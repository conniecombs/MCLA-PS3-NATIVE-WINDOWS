#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <xinput.h>

#include "mapping.h"
#include <cerrno>
#include <cstdio>
#include <cwchar>
#include <cwctype>
#include <string>
#include <string_view>

namespace mcla::input {

inline std::wstring config_path() {
    wchar_t name[32768]{};
    DWORD length = GetEnvironmentVariableW(L"MCLA_CONFIG", name, DWORD(std::size(name)));
    if (length && length < std::size(name)) return std::wstring(name, length);
    length = GetModuleFileNameW(nullptr, name, DWORD(std::size(name)));
    std::wstring path(name, length);
    return path.substr(0, path.find_last_of(L"\\/") + 1) + L"config.ini";
}

inline std::wstring clean(std::wstring_view raw) {
    auto start = raw.find_first_not_of(L" \t");
    if (start == raw.npos) return {};
    std::wstring key(raw.substr(start, raw.find_last_not_of(L" \t") - start + 1));
    for (auto& c : key) c = wchar_t(std::towupper(c));
    return key;
}

inline int virtual_key(std::wstring_view word) {
    const std::wstring key = clean(word);
    if (key.empty() || key == L"NONE") return 0;
    if (key.size() == 1 && ((key[0] >= L'0' && key[0] <= L'9') ||
                            (key[0] >= L'A' && key[0] <= L'Z'))) return key[0];
    struct Name { const wchar_t* text; int code; };
    static constexpr Name names[] = {
        {L"UP",VK_UP}, {L"RIGHT",VK_RIGHT}, {L"DOWN",VK_DOWN}, {L"LEFT",VK_LEFT},
        {L"ENTER",VK_RETURN}, {L"TAB",VK_TAB}, {L"SPACE",VK_SPACE}, {L"ESC",VK_ESCAPE},
        {L"CTRL",VK_CONTROL}, {L"SHIFT",VK_SHIFT}, {L"BACKSPACE",VK_BACK},
        {L"ALT",VK_MENU}, {L"HOME",VK_HOME}, {L"END",VK_END},
        {L"PAGEUP",VK_PRIOR}, {L"PAGEDOWN",VK_NEXT}, {L"INSERT",VK_INSERT},
        {L"DELETE",VK_DELETE}, {L"MOUSE1",VK_LBUTTON}, {L"MOUSE2",VK_RBUTTON},
        {L"MOUSE3",VK_MBUTTON}, {L"MOUSE4",VK_XBUTTON1}, {L"MOUSE5",VK_XBUTTON2}
    };
    for (const auto& item : names) if (key == item.text) return item.code;
    wchar_t* end{};
    if (key[0] == L'F') {
        long n = std::wcstol(key.c_str() + 1, &end, 10);
        if (n > 0 && n <= 24 && !*end) return VK_F1 + int(n) - 1;
    }
    if (key.starts_with(L"0X")) {
        long n = std::wcstol(key.c_str(), &end, 16);
        if (n > 0 && n <= 254 && !*end) return int(n);
    }
    return -1;
}

struct Binding {
    std::array<int, 4> keys{};
    void set(std::wstring_view value, const wchar_t* name) {
        keys = {};
        unsigned index = 0;
        while (!value.empty()) {
            auto separator = value.find_first_of(L",|");
            auto token = value.substr(0, separator);
            int code = virtual_key(token);
            if (code < 0) {
                std::fprintf(stderr, "[input] Unknown key in [keys] %ls\n", name);
            } else if (code) {
                if (index == keys.size()) {
                    std::fprintf(stderr, "[input] Extra keys ignored in [keys] %ls\n", name);
                    break;
                }
                keys[index++] = code;
            }
            if (separator == value.npos) break;
            value.remove_prefix(separator + 1);
        }
    }
};

enum class Labels { keyboard, xbox, playstation };

struct Config {
    Tuning tuning;
    bool enabled, keyboard, xinput, sony, background, vibration, gyro, guide;
    Labels labels;
    float gyro_sensitivity;
    std::array<Binding, Count> bindings;

    explicit Config(const std::wstring& path) {
        auto setting = [&](const wchar_t* name, const wchar_t* fallback) {
            wchar_t buf[64]{};
            GetPrivateProfileStringW(L"input", name, fallback, buf, DWORD(std::size(buf)), path.c_str());
            return clean(buf);
        };
        auto flag = [&](const wchar_t* name, bool def) {
            const auto value = setting(name, def ? L"1" : L"0");
            return value == L"1" || value == L"ON" || value == L"TRUE" || value == L"YES";
        };
        auto number = [&](const wchar_t* name, float fallback, float low, float high) {
            const auto value = setting(name, L"");
            if (value.empty()) return fallback;
            wchar_t* end{};
            errno = 0;
            float n = std::wcstof(value.c_str(), &end);
            if (*end || errno || !std::isfinite(n)) {
                std::fprintf(stderr, "[input] Invalid number in [input] %ls\n", name);
                return fallback;
            }
            return std::clamp(n, low, high);
        };
        enabled = flag(L"enabled", true);
        guide = flag(L"guide", true);
        const auto hints = setting(L"prompts", L"keyboard");
        labels = hints == L"XBOX" ? Labels::xbox :
                (hints == L"PLAYSTATION" ? Labels::playstation : Labels::keyboard);
        keyboard = flag(L"keyboard", true) && !GetEnvironmentVariableW(L"PAD_NO_KEYBOARD", nullptr, 0);
        xinput = flag(L"xinput", true);
        sony = flag(L"playstation", true);
        background = flag(L"background_controller", false);
        vibration = flag(L"vibration", true);
        gyro = flag(L"gyro", false);
        gyro_sensitivity = number(L"gyro_sensitivity", 1, 0.01f, 20);
        tuning.steering_deadzone = number(L"left_deadzone", .14f, 0, .95f);
        tuning.camera_deadzone = number(L"right_deadzone", .14f, 0, .95f);
        tuning.trigger_deadzone = number(L"trigger_deadzone", .08f, 0, .95f);
        tuning.drive_with_triggers = flag(L"drive_with_triggers", false);
        tuning.sensitivity = number(L"mouse_sensitivity", 1, .01f, 20);
        tuning.smoothing_ms = number(L"mouse_smoothing_ms", 45, 0, 200);
        tuning.invert_y = flag(L"invert_y", false);
        const auto mode = setting(L"mouse_camera", L"look");
        tuning.camera = mode == L"LOOK" ? Camera::look : mode == L"STICK" ? Camera::stick : Camera::off;
        struct Default { const wchar_t* name; const wchar_t* keys; };
        static constexpr Default defaults[] = {
            {L"select", L"Tab"}, {L"l3", L"F"}, {L"r3", L"Shift"}, {L"start", L"Enter"},
            {L"up", L"Up"}, {L"right", L"Right"}, {L"down", L"Down"}, {L"left", L"Left"},
            {L"l2", L"Q"}, {L"r2", L"E"}, {L"l1", L"Ctrl"}, {L"r1", L"Space"},
            {L"triangle", L"C"}, {L"circle", L"Backspace|Mouse2"},
            {L"cross", L"Z|Mouse1"}, {L"square", L"X"},
            {L"left_stick_left", L"A"}, {L"left_stick_right", L"D"},
            {L"left_stick_up", L"I"}, {L"left_stick_down", L"K"},
            {L"right_stick_left", L"J"}, {L"right_stick_right", L"L"},
            {L"right_stick_up", L"W"}, {L"right_stick_down", L"S"}
        };
        static_assert(std::size(defaults) == Count);
        for (unsigned i = 0; i < Count; ++i) {
            const auto& d = defaults[i];
            wchar_t value[128]{};
            GetPrivateProfileStringW(L"keys", d.name, d.keys, value, DWORD(std::size(value)), path.c_str());
            bindings[i].set(value, d.name);
        }
    }

    template <typename IsDown>
    Keyboard read_keyboard(IsDown is_down) const {
        Keyboard result{};
        if (keyboard) for (unsigned i = 0; i < Count; ++i) {
            for (auto vk : bindings[i].keys) {
                if (!vk) break;
                if (is_down(vk)) { result[i] = true; break; }
            }
        }
        return result;
    }
};

inline Device from_xinput(const XINPUT_GAMEPAD& pad) {
    Device out;
    out.left = {axis(pad.sThumbLX), -axis(pad.sThumbLY)};
    out.right = {axis(pad.sThumbRX), -axis(pad.sThumbRY)};
    out.l2 = pad.bLeftTrigger / 255.f;
    out.r2 = pad.bRightTrigger / 255.f;
    static constexpr WORD buttons[] = {
        XINPUT_GAMEPAD_BACK, XINPUT_GAMEPAD_LEFT_THUMB, XINPUT_GAMEPAD_RIGHT_THUMB,
        XINPUT_GAMEPAD_START, XINPUT_GAMEPAD_DPAD_UP, XINPUT_GAMEPAD_DPAD_RIGHT,
        XINPUT_GAMEPAD_DPAD_DOWN, XINPUT_GAMEPAD_DPAD_LEFT, 0, 0,
        XINPUT_GAMEPAD_LEFT_SHOULDER, XINPUT_GAMEPAD_RIGHT_SHOULDER,
        XINPUT_GAMEPAD_Y, XINPUT_GAMEPAD_B, XINPUT_GAMEPAD_A, XINPUT_GAMEPAD_X
    };
    for (unsigned i = 0; i < std::size(buttons); ++i)
        if (pad.wButtons & buttons[i]) out.buttons |= uint16_t(1u << i);
    return out;
}

} // namespace mcla::input
