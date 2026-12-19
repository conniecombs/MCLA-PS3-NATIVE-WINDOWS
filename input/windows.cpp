#include "guide.h"
#include "replay.h"
#include <commctrl.h>
#include <atomic>
#include <cstdlib>
#include <mutex>
#ifdef MCLA_INPUT_SDL3
#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_init.h>
#endif

namespace mcla::input {

#ifdef MCLA_INPUT_TESTING
namespace test {
    bool foreground = true;
    unsigned probes{};
    bool down[256]{};
    bool connected[MCLA_PORTS]{};
    XINPUT_STATE state[MCLA_PORTS]{};
    XINPUT_VIBRATION rumble[MCLA_PORTS]{};
}
#endif

namespace {

constexpr UINT_PTR mouse_subclass_id = 0x4d434c41;
std::atomic<HWND> attached_window{};
std::atomic<int> mouse_x{}, mouse_y{};
std::atomic<bool> flush_mouse{};
std::atomic<bool> guide_owns_escape{};
Guide guide;
bool registered_mouse{};

void reset_mouse() {
    mouse_x = 0;
    mouse_y = 0;
    flush_mouse = true;
}

void add_motion(const RAWMOUSE& data) {
    if (!(data.usFlags & MOUSE_MOVE_ABSOLUTE)) {
        mouse_x.fetch_add(int(data.lLastX), std::memory_order_relaxed);
        mouse_y.fetch_add(int(data.lLastY), std::memory_order_relaxed);
    }
}

bool focused() {
#ifdef MCLA_INPUT_TESTING
    return test::foreground;
#else
    const HWND fg = GetForegroundWindow();
    if (!fg) return false;
    if (const HWND window = attached_window.load()) return window == fg;
    DWORD pid{};
    GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
#endif
}

bool key_down(int vk) {
    if (vk == VK_ESCAPE && guide_owns_escape.load()) return false;
#ifdef MCLA_INPUT_TESTING
    ++test::probes;
    return test::down[vk];
#else
    return (GetAsyncKeyState(vk) & 0x8000) != 0;
#endif
}

LRESULT CALLBACK watch_mouse(HWND window, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR) {
    if (msg == WM_KEYDOWN && guide.key(window, wp, (lp & (1LL << 30)) != 0)) {
        // The pad polls independently. Dismissing the guide with a bound
        // Esc must not also press that button until the next keystroke.
        guide_owns_escape = guide.panel || wp == VK_ESCAPE;
        return 0;
    }
    if ((msg == WM_KEYUP || msg == WM_SYSKEYUP) && wp == VK_ESCAPE)
        guide_owns_escape = guide.panel != nullptr;
    if (msg == WM_KEYDOWN && wp == VK_ESCAPE && guide.config && guide.config->keyboard) {
        for (const auto& binding : guide.config->bindings)
            if (std::find(binding.keys.begin(), binding.keys.end(), VK_ESCAPE) != binding.keys.end())
                return 0; // When rebound to a button, don't let the SDK close the game.
    }
    if (msg == WM_KILLFOCUS || msg == WM_NCDESTROY) {
        guide.hide();
        guide_owns_escape = false;
    }
    if (msg == WM_WINDOWPOSCHANGED && guide.panel) {
        guide.place(window);
        if (!guide.panel) guide_owns_escape = false;
    }
    if (registered_mouse && msg == WM_INPUT && GET_RAWINPUT_CODE_WPARAM(wp) == RIM_INPUT && focused()) {
        RAWINPUT input{};
        UINT bytes = sizeof(input);
        if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lp), RID_INPUT, &input, &bytes,
                            sizeof(RAWINPUTHEADER)) == sizeof(input) &&
            input.header.dwType == RIM_TYPEMOUSE)
            add_motion(input.data.mouse);
    }
    if (msg == WM_KILLFOCUS || msg == WM_SETFOCUS) reset_mouse();
    if (msg == WM_NCDESTROY) {
        if (window == attached_window.load()) {
            if (registered_mouse) {
                RAWINPUTDEVICE remove{1, 2, RIDEV_REMOVE, nullptr};
                RegisterRawInputDevices(&remove, 1, sizeof(remove));
                registered_mouse = false;
            }
            attached_window = nullptr;
            reset_mouse();
        }
        RemoveWindowSubclass(window, watch_mouse, id);
    }
    // DefWindowProc must release the foreground WM_INPUT buffer.
    return DefSubclassProc(window, msg, wp, lp);
}

BOOL CALLBACK find_window(HWND candidate, LPARAM parameter) {
    wchar_t name[128]{};
    GetClassNameW(candidate, name, int(std::size(name)));
    if (!std::wcscmp(name, L"ps3recomp_vulkan")) {
        *reinterpret_cast<HWND*>(parameter) = candidate;
        return FALSE;
    }
    return TRUE;
}

#ifndef MCLA_INPUT_TESTING
struct XboxApi {
    decltype(&XInputGetState) read{};
    decltype(&XInputSetState) vibrate{};
    XboxApi() {
        // XInput 1.4 is part of Windows 11. Resolve it from the OS, never
        // the working directory, even when the user builds on a network share.
        if (auto dll = LoadLibraryExW(L"xinput1_4.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
            read = reinterpret_cast<decltype(read)>(GetProcAddress(dll, "XInputGetState"));
            vibrate = reinterpret_cast<decltype(vibrate)>(GetProcAddress(dll, "XInputSetState"));
        }
        if (!read || !vibrate) std::fprintf(stderr, "[input] System XInput 1.4 unavailable\n");
    }
};
XboxApi& xbox_api() {
    static XboxApi instance;
    return instance;
}
#endif

bool xbox_state(unsigned slot, XINPUT_STATE& state) {
#ifdef MCLA_INPUT_TESTING
    ++test::probes;
    state = test::state[slot];
    return test::connected[slot];
#else
    auto read = xbox_api().read;
    return read && read(slot, &state) == ERROR_SUCCESS;
#endif
}
void xbox_motors(unsigned slot, uint16_t low, uint16_t high) {
    XINPUT_VIBRATION motors{low, high};
#ifdef MCLA_INPUT_TESTING
    ++test::probes;
    test::rumble[slot] = motors;
#else
    if (auto vibrate = xbox_api().vibrate) vibrate(slot, &motors);
#endif
}

#ifdef MCLA_INPUT_SDL3
bool sony_controller(SDL_JoystickID id) {
#ifdef MCLA_INPUT_TESTING
    return SDL_IsJoystickVirtual(id);
#else
    switch (SDL_GetRealGamepadTypeForID(id)) {
    case SDL_GAMEPAD_TYPE_PS3:
    case SDL_GAMEPAD_TYPE_PS4:
    case SDL_GAMEPAD_TYPE_PS5:
        return true;
    default:
        return SDL_GetGamepadVendorForID(id) == 0x054c;
    }
#endif
}

Device from_sony(SDL_Gamepad* pad) {
    Device out;
    constexpr SDL_GamepadButton buttons[] = {
        SDL_GAMEPAD_BUTTON_BACK, SDL_GAMEPAD_BUTTON_LEFT_STICK, SDL_GAMEPAD_BUTTON_RIGHT_STICK,
        SDL_GAMEPAD_BUTTON_START, SDL_GAMEPAD_BUTTON_DPAD_UP, SDL_GAMEPAD_BUTTON_DPAD_RIGHT,
        SDL_GAMEPAD_BUTTON_DPAD_DOWN, SDL_GAMEPAD_BUTTON_DPAD_LEFT, SDL_GAMEPAD_BUTTON_INVALID,
        SDL_GAMEPAD_BUTTON_INVALID, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER,
        SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, SDL_GAMEPAD_BUTTON_NORTH, SDL_GAMEPAD_BUTTON_EAST,
        SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_WEST
    };
    for (unsigned b = 0; b < std::size(buttons); ++b)
        if (buttons[b] != SDL_GAMEPAD_BUTTON_INVALID && SDL_GetGamepadButton(pad, buttons[b]))
            out.buttons |= uint16_t(1u << b);
    if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_TOUCHPAD)) out.buttons |= bit(Select);
    auto read = [pad](SDL_GamepadAxis a) { return axis(SDL_GetGamepadAxis(pad, a)); };
    out.left = {read(SDL_GAMEPAD_AXIS_LEFTX), read(SDL_GAMEPAD_AXIS_LEFTY)};
    out.right = {read(SDL_GAMEPAD_AXIS_RIGHTX), read(SDL_GAMEPAD_AXIS_RIGHTY)};
    out.l2 = read(SDL_GAMEPAD_AXIS_LEFT_TRIGGER);
    out.r2 = read(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER);
    return out;
}
#endif

struct Port {
    int xbox = -1;
#ifdef MCLA_INPUT_SDL3
    SDL_Gamepad* sony = nullptr;
    SDL_JoystickID id{};
#endif
    uint16_t low{}, high{};
    uint64_t next_renewal{};

    bool empty() const {
#ifdef MCLA_INPUT_SDL3
        if (sony) return false;
#endif
        return xbox < 0;
    }
    void motors(uint16_t next_low, uint16_t next_high) {
        if (empty()) return;
        if (xbox >= 0) xbox_motors(unsigned(xbox), next_low, next_high);
#ifdef MCLA_INPUT_SDL3
        else if (sony) {
            SDL_RumbleGamepad(sony, next_low, next_high, 850);
            next_renewal = GetTickCount64() + 400;
        }
#endif
        low = next_low;
        high = next_high;
    }
    void stop() {
        if (low || high) motors(0, 0);
    }
    void clear() {
        stop();
#ifdef MCLA_INPUT_SDL3
        if (sony) SDL_CloseGamepad(sony);
#endif
        *this = {};
    }
};

bool unattended() {
    wchar_t mode[16]{};
    DWORD length = GetEnvironmentVariableW(L"MCLA_HEADLESS", mode, DWORD(std::size(mode)));
    if (!length || length >= std::size(mode)) return false;
    auto value = clean(mode);
    return value == L"1" || value == L"TRUE" || value == L"YES" || value == L"ON";
}

struct Host {
    std::mutex guard;
    const Config cfg{config_path()};
    const bool headless = unattended();
    std::array<Port, MCLA_PORTS> ports{};
    std::array<uint64_t, MCLA_PORTS> rescan_xbox{};
    Mouse mouse;
    bool stopped = false;
#ifdef MCLA_INPUT_SDL3
    bool sdl = false;
    uint64_t rescan_sony = 0;

    void start_sony() {
        if (!cfg.sony || sdl || stopped) return;
        // Raw mouse and XInput are handled by the host. Let SDL see Sony HID
        // devices, including Bluetooth. Avoid mode changes until requested.
        SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI, "1");
        SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS4, "1");
        SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS5, "1");
        SDL_SetHint(SDL_HINT_JOYSTICK_ENHANCED_REPORTS, "auto");
        SDL_SetHint(SDL_HINT_JOYSTICK_RAWINPUT, "0");
        SDL_SetHint(SDL_HINT_JOYSTICK_DIRECTINPUT, "0");
        SDL_SetHint(SDL_HINT_JOYSTICK_GAMEINPUT, "0");
        SDL_SetHint(SDL_HINT_XINPUT_ENABLED, "0");
        SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
#ifdef MCLA_INPUT_TESTING
        SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI, "0"); // Only virtual devices in tests.
#endif
        if (!(sdl = SDL_InitSubSystem(SDL_INIT_GAMEPAD))) {
            std::fprintf(stderr, "[input] SDL gamepads unavailable: %s\n", SDL_GetError());
            return;
        }
        SDL_SetGamepadEventsEnabled(false);
        SDL_SetJoystickEventsEnabled(false);
    }
    void scan_sony(uint64_t now) {
        if (!sdl) return;
        SDL_UpdateGamepads();
        for (auto& p : ports) if (p.sony && !SDL_GamepadConnected(p.sony)) {
            p.clear();
            rescan_sony = 0;
        }
        if (now < rescan_sony) return;
        rescan_sony = now + 750;
        int count = 0;
        SDL_JoystickID* ids = SDL_GetGamepads(&count);
        for (int n = 0; n < count; ++n) {
            const auto id = ids[n];
            if (!sony_controller(id)) continue;
            if (std::any_of(ports.begin(), ports.end(), [id](auto& p) { return p.id == id; }))
                continue;
            auto* p = first_free();
            if (!p) break;
            p->sony = SDL_OpenGamepad(id);
            if (!p->sony) continue;
            p->id = id;
            if (cfg.gyro && SDL_GamepadHasSensor(p->sony, SDL_SENSOR_GYRO))
                SDL_SetGamepadSensorEnabled(p->sony, SDL_SENSOR_GYRO, true);
            std::fprintf(stderr, "[input] PlayStation controller on port %d\n", int(p - ports.data()));
        }
        SDL_free(ids);
    }
#endif

    Port* first_free() {
        for (auto& p : ports) if (p.empty()) return &p;
        return nullptr;
    }
    void scan_xbox(uint64_t now, std::array<XINPUT_STATE, MCLA_PORTS>& states) {
        if (!cfg.xinput) return;
        for (int i = 0; i < MCLA_PORTS; ++i) {
            if (now < rescan_xbox[i]) continue;
            auto it = std::find_if(ports.begin(), ports.end(), [i](auto& p) { return p.xbox == i; });
            if (xbox_state(i, states[i])) {
                if (it == ports.end()) if (auto* p = first_free()) {
                    p->xbox = i;
                    std::fprintf(stderr, "[input] XInput %d on port %d\n", i, int(p - ports.data()));
                }
            } else {
                if (it != ports.end()) it->clear();
                rescan_xbox[i] = now + 650 + i * 75;
            }
        }
    }
    void release() {
        for (auto& p : ports) p.stop();
        mouse = {};
        reset_mouse();
    }

    void sample(MclaPad* out) {
        const auto now = GetTickCount64();
        for (int i = 0; i < MCLA_PORTS; ++i)
            out[i] = {0,128,128,128,128,0,0,uint8_t(!i || !ports[i].empty())};
        if (stopped) return;
        if (headless) { replay(out[0]); return; }
        const bool foreground = focused();
        if (!foreground) {
            release();
            if (!cfg.background) return;
        }
        std::array<XINPUT_STATE, MCLA_PORTS> states{};
        scan_xbox(now, states);
#ifdef MCLA_INPUT_SDL3
        scan_sony(now);
#endif
        // A disconnected primary should never strand the remaining player.
        if (ports[0].empty()) for (auto& p : ports) if (!p.empty()) {
            std::swap(ports[0], p);
            break;
        }
        if (flush_mouse.exchange(false)) mouse = {};
        mouse.update(now, mouse_x.exchange(0), mouse_y.exchange(0), cfg.tuning);
        for (unsigned i = 0; i < MCLA_PORTS; ++i) {
            auto& p = ports[i];
            if (p.empty() && i) { out[i].connected = 0; continue; }
            Device reading{};
            Axes camera = (i == 0 && foreground) ? mouse.rate : Axes{};
            if (p.xbox >= 0) reading = from_xinput(states[p.xbox].Gamepad);
#ifdef MCLA_INPUT_SDL3
            if (p.sony) {
                reading = from_sony(p.sony);
                if ((p.low || p.high) && now >= p.next_renewal) p.motors(p.low, p.high);
                float gyro[3]{};
                if (cfg.gyro && SDL_GamepadSensorEnabled(p.sony, SDL_SENSOR_GYRO) &&
                    SDL_GetGamepadSensorData(p.sony, SDL_SENSOR_GYRO, gyro, 3)) {
                    auto rate = [&](float a) {
                        return std::isfinite(a) && std::abs(a) > .07f ? a * cfg.gyro_sensitivity : 0;
                    };
                    camera.x -= rate(gyro[1]);
                    camera.y += (cfg.tuning.invert_y ? 1 : -1) * rate(gyro[0]);
                }
            }
#endif
            out[i] = compose(reading, i == 0 && foreground ? cfg.read_keyboard(key_down) : Keyboard{},
                             camera, cfg.tuning);
        }
    }
};

Host& host() {
    // Guest workers may be unwinding after the host exit callback. Keep the
    // lock alive and close device handles explicitly in mcla_input_shutdown.
    static Host* state = new Host;
    return *state;
}

} // namespace
} // namespace mcla::input

using namespace mcla::input;

extern "C" void mcla_input_normalize_headless() {
    // The renderer and save dialogs use presence checks. Match the input
    // parser and update both the CRT and Windows environment before startup.
    _putenv_s("MCLA_HEADLESS", unattended() ? "1" : "");
}

extern "C" void mcla_input_attach(void* candidate) {
    auto& h = host();
    if (h.headless || !h.cfg.enabled) return;
    std::scoped_lock lock(h.guard);
    if (h.stopped) return;
#ifdef MCLA_INPUT_SDL3
    h.start_sony();
#endif
    HWND window = static_cast<HWND>(candidate);
    if (!window) EnumThreadWindows(GetCurrentThreadId(), find_window, reinterpret_cast<LPARAM>(&window));
    if (!window || window == attached_window.load()) return;
    if (GetWindowThreadProcessId(window, nullptr) != GetCurrentThreadId()) {
        std::fprintf(stderr,"[input] Attach must run on the window thread\n");
        return;
    }
    if (!SetWindowSubclass(window, watch_mouse, mouse_subclass_id, 0)) {
        std::fprintf(stderr, "[input] Window integration failed (%lu)\n", GetLastError());
        return;
    }
    attached_window = window;
    guide.config = &h.cfg;
    guide.labels = h.cfg.labels;
    if (h.cfg.tuning.camera == Camera::off) return;
    RAWINPUTDEVICE device{1, 2, 0, window};
    registered_mouse = RegisterRawInputDevices(&device, 1, sizeof(device)) != FALSE;
    if (!registered_mouse)
        std::fprintf(stderr, "[input] Raw mouse registration failed (%lu)\n", GetLastError());
}

extern "C" int mcla_input_uses_sdk() {
    const auto& h = host();
    return !h.headless && !h.cfg.enabled;
}

extern "C" int mcla_input_sample(MclaPad* out) {
    auto& h = host();
    if (mcla_input_uses_sdk()) return 0;
    std::scoped_lock lock(h.guard);
    h.sample(out);
    return 1;
}

extern "C" void mcla_input_rumble(unsigned port, uint16_t low, uint16_t high) {
    auto& h = host();
    if (h.headless || port >= MCLA_PORTS) return;
    std::scoped_lock lock(h.guard);
    if (h.stopped) return;
    if (!h.cfg.enabled) { xbox_motors(port, low, high); return; }
    if (h.cfg.vibration && focused()) h.ports[port].motors(low, high);
    else h.ports[port].stop();
}

extern "C" void mcla_input_release() {
    auto& h = host();
    std::scoped_lock lock(h.guard);
    h.release();
}

extern "C" void mcla_input_shutdown() {
    auto& h = host();
    std::scoped_lock lock(h.guard);
    if (h.stopped) return;
    h.stopped = true;
    for (auto& p : h.ports) p.clear();
#ifdef MCLA_INPUT_SDL3
    if (h.sdl) SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
#endif
}

#ifdef MCLA_INPUT_TESTING
extern "C" void test_raw_mouse(int dx, int dy, bool absolute) {
    RAWMOUSE data{};
    data.lLastX = dx;
    data.lLastY = dy;
    data.usFlags = absolute ? MOUSE_MOVE_ABSOLUTE : MOUSE_MOVE_RELATIVE;
    add_motion(data);
}
#endif
