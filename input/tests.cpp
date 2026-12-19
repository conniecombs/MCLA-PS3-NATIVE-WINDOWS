#include "bindings.h"
#include "cellPad.h"
#include <cstdlib>
#include <limits>
#ifdef MCLA_INPUT_SDL3
#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_joystick.h>
#endif

// Exercise the actual SDK's guest-facing libio routines against isolated
// big-endian memory. These symbols are linked only into this test executable.
extern "C" {
uint8_t guest[1024]{};
uint8_t* vm_base = guest;
uint32_t g_ww_lo{}, g_ww_hi{};
int g_resv_store_active{};
void ps3_ww_report_inline(uint32_t, uint64_t, int) { std::abort(); }
void spu_lockline_lock() { std::abort(); }
void spu_lockline_unlock() { std::abort(); }
void spu_coh_notify_write(uint32_t) { std::abort(); }
void ppu_resv_break_store(uint64_t) { std::abort(); }
uint32_t cellGcm_flip_request_count() { return 0; }
void test_raw_mouse(int dx, int dy, bool absolute);
}
namespace mcla::input::test {
extern bool foreground;
extern unsigned probes;
extern bool down[256];
extern bool connected[MCLA_PORTS];
extern XINPUT_STATE state[MCLA_PORTS];
extern XINPUT_VIBRATION rumble[MCLA_PORTS];
}
using namespace mcla::input;

#define CHECK(expr) do { if (!(expr)) { \
    std::fprintf(stderr, "input check failed at line %d: %s\n", __LINE__, #expr); \
    std::exit(1); } } while (0)

static_assert(bit(Select) == CELL_PAD_CTRL_SELECT && bit(R3) == CELL_PAD_CTRL_R3);
static_assert(bit(R1) == CELL_PAD_CTRL_R1 && bit(Cross) == CELL_PAD_CTRL_CROSS);
static_assert(bit(Square) == CELL_PAD_CTRL_SQUARE && bit(Start) == CELL_PAD_CTRL_START);

void test_startup() {
    for (const char* off : {"0", "false", "OFF", " No ", ""}) {
        CHECK(_putenv_s("MCLA_HEADLESS", off) == 0);
        mcla_input_normalize_headless();
        CHECK(!std::getenv("MCLA_HEADLESS"));
        CHECK(!GetEnvironmentVariableW(L"MCLA_HEADLESS", nullptr, 0));
    }
    for (const char* on : {"1", "True", "ON", " yes "}) {
        CHECK(_putenv_s("MCLA_HEADLESS", on) == 0);
        mcla_input_normalize_headless();
        const char* mode = std::getenv("MCLA_HEADLESS");
        CHECK(mode && std::string_view(mode) == "1");
        wchar_t value[2]{};
        CHECK(GetEnvironmentVariableW(L"MCLA_HEADLESS", value, 2) == 1 && value[0] == L'1');
    }
    CHECK(_putenv_s("MCLA_HEADLESS", "") == 0);
}

void test_core() {
    CHECK(stick(0) == 128 && stick(-1) == 0 && stick(1) == 255);
    CHECK(axis(-32768) == -1 && axis(32767) == 1);
    CHECK(pressure(-2) == 0 && pressure(2) == 255);
    int previous = 0;
    for (int i = -32768; i <= 32767; ++i) {
        const int encoded = stick(stick_deadzone({axis(i), 0}, .14f).x);
        CHECK(encoded >= previous);
        previous = encoded;
    }
    CHECK(stick_deadzone({.03f,.01f}, .14f).x == 0);
    CHECK(stick_deadzone({1,1}, .14f).y == 1);
    CHECK(virtual_key(L" F12 ") == VK_F12 && virtual_key(L"0x25") == VK_LEFT);
    CHECK(virtual_key(L"None") == 0 && virtual_key(L"Mouse4") == VK_XBUTTON1);
    CHECK(virtual_key(L"F25") < 0 && virtual_key(L"0xFF") < 0);
    CHECK(virtual_key(L"F") == 'F' && virtual_key(L"1") == '1');
    Tuning t;
    auto pad = compose({}, {}, {}, t);
    CHECK(!pad.buttons && pad.lx == 128 && pad.ry == 128);
    Keyboard k{};
    k[LLeft] = k[LRight] = k[RUp] = k[R3] = true;
    pad = compose({}, k, {.8f,0}, t);
    CHECK(pad.lx == 128 && pad.ry == 0 && pad.r2 == 255 && pad.l2 == 0);
    CHECK(pad.buttons == (bit(R2) | bit(R3)));
    pad = compose({}, {}, {0,.8f}, t);
    CHECK(pad.l2 == 255 && pad.r2 == 255 && pad.ry == 128);
    t.camera = Camera::stick;
    pad = compose({}, {}, {1,-1}, t);
    CHECK(pad.rx == 255 && pad.ry == 0 && pad.buttons == 0);
    t.drive_with_triggers = true;
    Device xbox;
    xbox.r2 = 1; xbox.right.x = -1;
    pad = compose(xbox, {}, {}, t);
    CHECK(pad.ry == 0 && pad.l2 == 255 && pad.r2 == 0);
    t.invert_y = true;
    Mouse m;
    m.update(500, 64, 32, t);
    CHECK(m.rate.x > 0 && m.rate.y < 0);
    m.update(516, 0, 0, t);
    CHECK(m.rate.y < 0);
    m.update(900, 0, 0, t);
    CHECK(m.rate.x == 0 && m.rate.y == 0);
    t.smoothing_ms = 0;
    t.sensitivity = .5f;
    m.update(916, 8, 8, t);
    CHECK(m.rate.x == .25f && m.rate.y == -.25f);
}

constexpr unsigned report = 128;
static uint16_t word(unsigned index) {
    unsigned start = report + 4 + index * 2;
    return uint16_t((guest[start] << 8) | guest[start + 1]);
}
static uint16_t buttons() {
    return uint16_t(word(2) | (word(3) << 8));
}
void sample() {
    Sleep(25); // exceed the Windows tick and libio report intervals
    CHECK(cellPadGetData(0, reinterpret_cast<CellPadData*>(report)) == 0);
    CHECK(guest[report] == 0 && guest[report+1] == 0 && guest[report+2] == 0);
    CHECK(guest[report+3] == CELL_PAD_LEN_CHANGE_PRESS_ON);
    CHECK(word(0) == 0 && word(1) == 0x7c);
    CHECK(word(2) < 256 && word(3) < 256);
}

#ifdef MCLA_INPUT_SDL3
static unsigned sony_low{}, sony_high{};
static bool SDLCALL sony_actuator(void*, Uint16 lo, Uint16 hi) {
    sony_low = lo; sony_high = hi; return true;
}
static void test_sdl() {
    SDL_VirtualJoystickDesc desc{};
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    desc.name = "Synthetic test pad";
    desc.Rumble = sony_actuator;
    auto id = SDL_AttachVirtualJoystick(&desc);
    CHECK(id != 0 && SDL_IsJoystickVirtual(id));
    auto* js = SDL_OpenJoystick(id);
    CHECK(js != nullptr);
    CHECK(SDL_SetJoystickVirtualAxis(js, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, -32768));
    SDL_UpdateJoysticks();
    CHECK(cellPadInit(4) == 0);
    CHECK(cellPadSetPortSetting(0, CELL_PAD_SETTING_PRESS_ON) == 0);
    CHECK(SDL_SetJoystickVirtualButton(js, SDL_GAMEPAD_BUTTON_SOUTH, true));
    CHECK(SDL_SetJoystickVirtualButton(js, SDL_GAMEPAD_BUTTON_START, true));
    CHECK(SDL_SetJoystickVirtualAxis(js, SDL_GAMEPAD_AXIS_LEFTX, -32768));
    CHECK(SDL_SetJoystickVirtualAxis(js, SDL_GAMEPAD_AXIS_RIGHTY, 32767));
    CHECK(SDL_SetJoystickVirtualAxis(js, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 32767));
    SDL_UpdateJoysticks();
    sample();
    CHECK((buttons() & (bit(Cross) | bit(Start))) == (bit(Cross) | bit(Start)));
    CHECK(word(6) == 0 && word(5) == 255);
    CHECK(word(19) == 255 && word(14) == 255);
    guest[64] = 1; guest[65] = 101;
    CHECK(cellPadSetActDirect(0, reinterpret_cast<CellPadActParam*>(64)) == 0);
    CHECK(sony_low == 101 * 257 && sony_high == 65535);
    CHECK(cellPadEnd() == 0);
    CHECK(sony_low == 0 && sony_high == 0);
    SDL_CloseJoystick(js);
    CHECK(SDL_DetachVirtualJoystick(id));
}
#endif

void test_libio() {
    // Slot 3 is the only simulated Xbox device. The title reads port 0.
    test::connected[3] = true;
    auto& x = test::state[3].Gamepad;
    x.wButtons = XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_DPAD_DOWN | XINPUT_GAMEPAD_START;
    x.sThumbLX = 32767;
    x.sThumbRY = 32767;
    x.bLeftTrigger = 128;
    CHECK(cellPadInit(4) == 0);
    CHECK(cellPadSetPortSetting(0, CELL_PAD_SETTING_PRESS_ON) == 0);
    sample();
    CHECK(buttons() == (bit(Cross) | bit(Down) | bit(Start) | bit(L2)));
    CHECK(word(6) == 255 && word(5) == 0 && word(4) == 128);
    CHECK(word(14) == 255 && word(11) == 255);
    CHECK(word(18) > 100 && word(18) < 135);
    guest[64] = 1; guest[65] = 127;
    CHECK(cellPadSetActDirect(0, reinterpret_cast<CellPadActParam*>(64)) == 0);
    CHECK(test::rumble[3].wLeftMotorSpeed == 127 * 257);
    CHECK(test::rumble[3].wRightMotorSpeed == 65535);
    test::down['D'] = test::down['S'] = test::down['Z'] = true;
    x = {};
    sample();
    CHECK(word(6) == 255 && word(5) == 255 && buttons() == bit(Cross));
    test::down['Q'] = test::down['E'] = true;
    sample();
    CHECK(word(14) == 255 && word(18) == 255 && word(19) == 255);
    test::foreground = false;
    sample();
    CHECK(buttons() == 0 && word(6) == 128 && word(5) == 128);
    CHECK(!word(14) && !word(18) && !word(19));
    CHECK(test::rumble[3].wLeftMotorSpeed == 0 && test::rumble[3].wRightMotorSpeed == 0);
    test::down['Q'] = test::down['E'] = false;
    test::down['D'] = test::down['S'] = test::down['Z'] = false;
    test::foreground = true;
    test_raw_mouse(-300, 0, true);
    sample();
    CHECK(buttons() == 0);
    test_raw_mouse(300, 0, false);
    sample();
    CHECK(buttons() == bit(R2) && word(19) == 255 && word(5) == 128);
    test::connected[3] = false;
    mcla_input_release();
    sample();
    CHECK(buttons() == 0 && word(5) == 128);
    CHECK(cellPadEnd() == 0);
}

void test_headless() {
    CHECK(SetEnvironmentVariableW(L"MCLA_HEADLESS", L"1"));
    CHECK(_putenv_s("PAD_SCRIPT", "0:0x4008") == 0);
    CHECK(_putenv_s("PAD_STICK", "10,128,128,12") == 0);
    wchar_t dir[MAX_PATH]{}, path[MAX_PATH]{};
    CHECK(GetTempPathW(MAX_PATH, dir) != 0);
    CHECK(GetTempFileNameW(dir, L"pad", 0, path) != 0);
    FILE* mailbox = _wfopen(path, L"wb");
    CHECK(mailbox && std::fputs("0x0010 2", mailbox) >= 0);
    CHECK(std::fclose(mailbox) == 0);
    CHECK(_wputenv_s(L"PAD_FILE", path) == 0);
    test::down['A'] = true;
    test::connected[2] = true;
    test::state[2].Gamepad.wButtons = XINPUT_GAMEPAD_B;
    mcla_input_attach(nullptr);
    CHECK(!mcla_input_uses_sdk());
    CHECK(cellPadInit(4) == 0);
    CHECK(cellPadGetInfo2(reinterpret_cast<CellPadInfo2*>(512)) == 0);
    CHECK(guest[512+7] == 1 && (guest[512+15] & 1));
    CHECK(cellPadSetPortSetting(0, CELL_PAD_SETTING_PRESS_ON) == 0);
    sample();
    CHECK(buttons() == (bit(Up) | bit(Cross) | bit(Start)));
    CHECK(word(14) == 255 && word(6) == 10 && word(5) == 12);
    sample();
    CHECK(buttons() & bit(Up));
    sample();
    CHECK(buttons() == (bit(Cross) | bit(Start)));
    guest[64] = 1; guest[65] = 255;
    CHECK(cellPadSetActDirect(0, reinterpret_cast<CellPadActParam*>(64)) == 0);
    CHECK(cellPadEnd() == 0);
    mcla_input_shutdown();
    CHECK(test::probes == 0);
    CHECK(DeleteFileW(path));
    std::puts("PASS - no physical input in headless mode, SDK controls delivered");
}

int main(int argc, char** argv) {
    // Never read the player's configuration or a live input script in tests.
    test_startup();
    for (const char* name : {"PAD_NO_KEYBOARD","PAD_FILE","PAD_SCRIPT","PAD_AUTOPRESS",
                             "PAD_STICK","PAD_SWEEP","YDKJ_INJECT_PAD"})
        _putenv_s(name, "");
    wchar_t name[MAX_PATH]{};
    CHECK(GetFullPathNameW(L"mcla_input_test_defaults.ini", MAX_PATH, name, nullptr) < MAX_PATH);
    CHECK(SetEnvironmentVariableW(L"MCLA_CONFIG", name));
    if (argc == 2 && std::string_view(argv[1]) == "--headless") {
        test_headless();
        return 0;
    }
    SetEnvironmentVariableW(L"MCLA_HEADLESS", nullptr);
    test_core();
    mcla_input_attach(nullptr);
#ifdef MCLA_INPUT_SDL3
    test_sdl();
    Sleep(1050); // allow the previously empty XInput slots to be probed again
#endif
    test_libio();
    mcla_input_shutdown();
    mcla_input_shutdown();
    std::puts("PASS - synthetic input and PS3 libio packet checks");
}
