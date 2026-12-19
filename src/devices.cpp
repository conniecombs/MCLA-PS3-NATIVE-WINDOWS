#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <atomic>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <thread>
#include <utility>
#include <unordered_set>
#include "ppu_recomp.h"

using u32 = uint32_t;
extern "C" {
void ps3_hle_register_ctx(u32,const char*,void(*)(ppu_context*));
int32_t _cellGcmSetFlipCommand(void*,u32);
unsigned cellGcm_flip_request_count();
int ps3_host_quitting();
void cellKb_keyEvent(u32,uint16_t,int);
int32_t cellKbGetData(u32,void*);
}

namespace {
int limit = 30;
std::atomic<u32> leds;
std::mutex usb_lock, kb_lock;
std::unordered_set<u32> listeners;
std::array<bool,256> down;

// Guest keyboard packet codes follow USB HID usage page 7. This is distinct
// from the separately configurable virtual gamepad exposed to the title.
constexpr uint16_t usage(unsigned key) {
    if (key>='A' && key<='Z') return uint16_t(key-'A'+4);
    if (key>='1' && key<='9') return uint16_t(key-'1'+30);
    if (key>=VK_F1 && key<=VK_F12) return uint16_t(key-VK_F1+58);
    switch(key) {
        case '0':return 39; case VK_RETURN:return 40; case VK_ESCAPE:return 41;
        case VK_BACK:return 42; case VK_TAB:return 43; case VK_SPACE:return 44;
        case VK_OEM_MINUS:return 45; case VK_OEM_PLUS:return 46;
        case VK_OEM_4:return 47; case VK_OEM_6:return 48; case VK_OEM_5:return 49;
        case VK_OEM_1:return 51; case VK_OEM_7:return 52; case VK_OEM_3:return 53;
        case VK_OEM_COMMA:return 54; case VK_OEM_PERIOD:return 55; case VK_OEM_2:return 56;
        case VK_CAPITAL:return 57; case VK_INSERT:return 73; case VK_HOME:return 74;
        case VK_PRIOR:return 75; case VK_DELETE:return 76; case VK_END:return 77;
        case VK_NEXT:return 78; case VK_RIGHT:return 79; case VK_LEFT:return 80;
        case VK_DOWN:return 81; case VK_UP:return 82;
        case VK_LCONTROL:return 224; case VK_LSHIFT:return 225; case VK_LMENU:return 226;
        case VK_RCONTROL:return 228; case VK_RSHIFT:return 229; case VK_RMENU:return 230;
        default:return 0;
    }
}
void read_keyboard(ppu_context *ctx) {
    const u32 port = u32(ctx->gpr[3]), output = u32(ctx->gpr[4]);
    if (!output || output > UINT32_MAX-135) { ctx->gpr[3]=0x80121202; return; }
    std::scoped_lock guard(kb_lock);
    DWORD owner = 0;
    const auto foreground = GetForegroundWindow();
    if (foreground) GetWindowThreadProcessId(foreground,&owner);
    bool active = owner == GetCurrentProcessId() && !getenv("MCLA_HEADLESS");
    for (unsigned i=0; i<down.size(); ++i) {
        const auto code = usage(i);
        if (!code) continue;
        const bool value = active && (GetAsyncKeyState(int(i)) & 0x8000);
        if (value != down[i]) {
            down[i] = value;
            cellKb_keyEvent(0,code,int(value));
        }
    }
    auto rc = cellKbGetData(port, reinterpret_cast<void*>(uintptr_t(output)));
    if (!rc) vm_write32(output,leds);
    ctx->gpr[3] = int64_t(rc);
}
void set_led(ppu_context *ctx) {
    if (ctx->gpr[3] || (ctx->gpr[4]&~31ull)) {ctx->gpr[3]=0x80121202;return;}
    leds = u32(ctx->gpr[4]); // The physical keyboard's indicators belong to Windows.
    ctx->gpr[3] = 0;
}

void register_extra(ppu_context *ctx) {
    const u32 ops = u32(ctx->gpr[3]);
    if (!ops || ctx->gpr[5]>ctx->gpr[6]) { ctx->gpr[3] = 0x80110003;return; }
    std::scoped_lock guard(usb_lock);
    listeners.insert(ops);
    // No USB passthrough. No probe or attach callback without a matching device.
    fprintf(stderr,"[usb] listening for vendor %#x products %#x-%#x, no guest USB devices\n",
        u32(ctx->gpr[4]),u32(ctx->gpr[5]),u32(ctx->gpr[6]));
    ctx->gpr[3]=0;
}
void unregister_extra(ppu_context *ctx) {
    std::scoped_lock guard(usb_lock);
    ctx->gpr[3] = listeners.erase(u32(ctx->gpr[3])) ? 0 : 0x80110003;
}
void no_usb(ppu_context *ctx) { ctx->gpr[3] = 0x80110004; }
void no_device_pointer(ppu_context *ctx) { ctx->gpr[3] = 0; }
void no_pad(ppu_context *ctx) { ctx->gpr[3] = 0x80121107; }

// A test driver can advance to a specific flip, inspect the offscreen
// image, then atomically replace its replay before releasing the next step.
// Only the producing thread waits. The renderer can still drain and quit.
void wait_for_test_driver() {
    static const char* gate=getenv("MCLA_HEADLESS") ? getenv("MCLA_FRAME_GATE") : nullptr;
    if (!gate) return;
    static thread_local unsigned limit_frame=0;
    const auto frame=cellGcm_flip_request_count();
    bool logged=false;
    while (frame>=limit_frame && !ps3_host_quitting()) {
        FILE *f=fopen(gate,"r");
        if (!f) return;
        unsigned target=0;
        int read=fscanf(f,"%u",&target);
        fclose(f);
        if (read==1 && target>frame) {
            limit_frame=target;
            return;
        }
        if (!logged) {
            fprintf(stderr,"[test] holding at request %u\n",frame);
            logged=true;
        }
        Sleep(10);
    }
}

void flip(ppu_context *c) {
    using namespace std::chrono;
    using Clock = steady_clock;
    static thread_local Clock::time_point deadline;
    if (limit > 0) {
        auto period = nanoseconds(1000000000LL / limit);
        auto now = Clock::now();
        if (deadline > now) {
            std::this_thread::sleep_until(deadline);
        } else if (now - deadline >= period) {
            deadline = now;
        }
        deadline += period;
    }
    c->gpr[3] = int64_t(_cellGcmSetFlipCommand(reinterpret_cast<void*>(uintptr_t(u32(c->gpr[3]))),u32(c->gpr[4])));
    wait_for_test_driver();
}
}
extern "C" int mcla_yield_stream_lock;
// A reader can complete synchronously or submit another read from its callback.
// The latter must enter the stream manager while close waits on the read count.
// Keep the handle alive and wait on the original counter, reacquiring the same
// guest mutex before the title examines it or changes its lists.
void mcla_wait_reader(ppu_context *c) {
    const auto scope = u32(c->gpr[27]);
    const auto entry = u32(c->gpr[31]);
    const auto guard = vm_read32(scope+4);
    const bool yield = mcla_yield_stream_lock && guard && vm_read32(scope)==1;
    static std::atomic<unsigned> hits;
    if (hits++ < 8)
        fprintf(stderr,"[stream] thread %u closing %#x handle=%#x readers=%d lock=%#x yield=%u\n",
            u32(c->thread_id),entry,vm_read32(entry),int(vm_read32(entry+12)),guard,unsigned(yield));
    if (yield) {
        c->gpr[3]=guard;
        func_004C4860(c);
    }
    c->gpr[3]=10;
    func_004C4CA0(c);
    if (yield) {
        c->gpr[3]=guard;
        func_004C4918(c);
    }
}
void install_devices(int target) {
    limit = target;
    ps3_hle_register_ctx(0x21397818,"_cellGcmSetFlipCommand",flip);
    ps3_hle_register_ctx(0x3f72c56e,"cellKbSetLEDStatus",set_led);
    ps3_hle_register_ctx(0xff0a21b7,"cellKbRead",read_keyboard);
    ps3_hle_register_ctx(0xbd554bcb,"cellUsbdRegisterExtraLdd2",register_extra);
    ps3_hle_register_ctx(0x90460081,"cellUsbdUnregisterExtraLdd",unregister_extra);
    ps3_hle_register_ctx(0x0f411262,"cellUsbdInterruptTransfer",no_usb);
    ps3_hle_register_ctx(0x2fb08e1e,"cellUsbdScanStaticDescriptor",no_device_pointer);
    ps3_hle_register_ctx(0x5de3af36,"cellUsbdGetPrivateData",no_device_pointer);
    ps3_hle_register_ctx(0x63bfdb97,"cellUsbdSetPrivateData",no_usb);
    ps3_hle_register_ctx(0xdb819e03,"cellUsbdGetDeviceLocation",no_usb);
    ps3_hle_register_ctx(0x20a97ba2,"cellPadLddRegisterController",no_pad);
    ps3_hle_register_ctx(0x8b8231e5,"cellPadLddGetPortNo",no_pad);
    ps3_hle_register_ctx(0xbafd6409,"cellPadLddDataInsert",no_pad);
    ps3_hle_register_ctx(0xe442faa8,"cellPadLddUnregisterController",no_pad);
}
