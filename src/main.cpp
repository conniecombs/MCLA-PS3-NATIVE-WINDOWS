#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <timeapi.h>
#include <dbghelp.h>
#include <atomic>
#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>
#include <cstdint>
#include "ppu_recomp.h"
#include "pad_api.h"

namespace fs = std::filesystem;
using namespace std::chrono;
using Clock = steady_clock;
using u32 = uint32_t;
using u64 = uint64_t;

extern "C" {
uint8_t *vm_base = nullptr;
int mcla_batch_timer_reads=1, mcla_vector_jobs=1, mcla_parallel_edge=1;
int mcla_geometry_workers=2;
int mcla_yield_stream_lock = 1, mcla_fast_boot = 0;
int mcla_variable_step = 0, mcla_short_sleep = 0, mcla_no_blur = 0;
extern u32 ppu_vm_size, g_ppu_main_stack_addr, g_ppu_main_stack_size;
extern const char *ppu_vfs_root;
extern int g_sys_process_exit_called;
extern int32_t g_sys_process_exit_code;
u32 ppu_load_elf(const char *);
int32_t cellAudioQuit(void);
void cellGame_init_from_paramsfo(const char*);
void mcla_raw_jobs();
void ppu_recomp_register(), ppu_hle_init(), ppu_sysprx_register(), ppu_fs_register(), lv2_init_syscalls();
int ppu_run(u32, u32);
void ps3_host_quit(const char *);
int ps3_host_quitting();
void sys_process_exit(int32_t);
int ps3_savedata_busy();
void ps3_hle_register_ctx(u32,const char*,void(*)(ppu_context*));
using GuestCallback = void (*)(u32,u64,u64,u64,u64,u64,u64,u64,u64);
extern GuestCallback g_ps3_guest_caller;
u64 ppu_guest_call(u32,u64,u64,u64,u64,u64,u64,u64,u64);
void cellGcmTickVBlank(), cellGcmTickFlip(), cellGcm_rsx_process_fifo();
void mcla_draw_sync();
void cellGcm_fifo_kick_wait(unsigned);
int cellGcm_take_flip_pending();
unsigned cellGcm_flip_request_count();
int rsx_vulkan_backend_init(u32,u32,const char*);
int rsx_vulkan_backend_pump_messages();
void rsx_vulkan_backend_present();
void rsx_vulkan_backend_shutdown();
u32 rsx_vulkan_backend_guest_draws(), rsx_vulkan_backend_presented_center();
int rsx_vulkan_backend_guest_programs();
void ppu_report_guest_lrs();
}

static std::atomic<unsigned> frames{0};
extern "C" unsigned ppu_boot_frames_presented() { return frames.load(); }

extern "C" unsigned char *mcla_image(long *len) {
    auto id = FindResourceW(nullptr, MAKEINTRESOURCEW(101), MAKEINTRESOURCEW(10));
    if (!id) return nullptr;
    DWORD n = SizeofResource(nullptr, id);
    auto data = LockResource(LoadResource(nullptr,id));
    if (!data || n != 12458568) return nullptr;
    auto bytes = static_cast<unsigned char*>(malloc(n));
    if (bytes) { memcpy(bytes,data,n); *len = static_cast<long>(n); }
    return bytes;
}

namespace {
std::string ini, disc, user;
constexpr size_t limit = 1ull << 32;
LONG CALLBACK page(EXCEPTION_POINTERS* state) {
    const auto& e = *state->ExceptionRecord;
    if (e.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && e.NumberParameters >= 2 &&
        e.ExceptionInformation[0] != 8 && vm_base) {
        uintptr_t off = e.ExceptionInformation[1] - reinterpret_cast<uintptr_t>(vm_base);
        if (off < limit && VirtualAlloc(vm_base + (off & ~uintptr_t(0xffff)), 65536,
                                       MEM_COMMIT, PAGE_READWRITE))
            return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

bool memory() {
    // Keep host addresses congruent with 32-bit guest addresses. No executable guest pages.
    for (uintptr_t n = 32; n < 4096 && !vm_base; ++n) {
        vm_base = static_cast<uint8_t*>(VirtualAlloc(reinterpret_cast<void*>(n * limit),
                   limit, MEM_RESERVE, PAGE_READWRITE));
    }
    ppu_vm_size = 0;
    return vm_base && AddVectoredExceptionHandler(1, page);
}

LONG WINAPI crash(EXCEPTION_POINTERS* ep) {
    auto e = ep->ExceptionRecord;
    fprintf(stderr, "[fatal] host exception %08lx ip=%p rva=%llx fault=%llx\n",e->ExceptionCode,
        e->ExceptionAddress,(uintptr_t)e->ExceptionAddress-(uintptr_t)GetModuleHandleW(nullptr),
        e->NumberParameters > 1 ? e->ExceptionInformation[1] : 0ull);
    auto handle = CreateFileA((user + "/failure.dmp").c_str(), GENERIC_WRITE,0,nullptr,
                              CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
    if (handle != INVALID_HANDLE_VALUE) {
        MINIDUMP_EXCEPTION_INFORMATION info{GetCurrentThreadId(),ep,FALSE};
        MiniDumpWriteDump(GetCurrentProcess(),GetCurrentProcessId(),handle,MiniDumpNormal,&info,nullptr,nullptr);
        CloseHandle(handle);
    }
    auto ctx = *ep->ContextRecord;
    for (int i = 0; ctx.Rip && i < 50; ++i) {
        DWORD64 base = 0;
        auto fn = RtlLookupFunctionEntry(ctx.Rip,&base,nullptr);
        fprintf(stderr,"[stack] %llx + %llx\n",base,ctx.Rip-base);
        if (!fn) break;
        DWORD64 establisher = 0;
        PVOID handler = nullptr;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER,base,ctx.Rip,fn,&ctx,&handler,&establisher,nullptr);
    }
    fflush(nullptr);
    return EXCEPTION_EXECUTE_HANDLER;
}

int cfg(const char* section, const char* key, int fallback) {
    return int(GetPrivateProfileIntA(section,key,fallback,ini.c_str()));
}
std::string env(const char *name, const fs::path &fallback) {
    auto value = getenv(name);
    return (value && *value ? fs::path(value) : fallback).lexically_normal().string();
}
void setup_paths(const fs::path& exe) {
    ini = env("MCLA_CONFIG",exe/"config.ini");
    _putenv_s("MCLA_CONFIG",ini.c_str());
    disc = env("MCLA_DISC",exe/"data");
    fs::path home = cfg("storage","portable",0) ? exe : fs::path(env("LOCALAPPDATA",exe))/"MCLA-Native";
    user = env("MCLA_USER",home);
    auto mount = [](const char *name, const std::string &path) {
        fs::create_directories(path);
        _putenv_s(name,path.c_str());
    };
    mount("PS3_GAMEDATA_ROOT",user);
    _putenv_s("PS3_DEV_FLASH",env("MCLA_FLASH",exe/"dev_flash").c_str());
    _putenv_s("SPU_MISS_FATAL","1");
    // The geometry producer commits thousands of requests per frame.
    // Give each policy worker its own wake instead of waking every slot.
    if (!getenv("PS3RECOMP_SPURS_WORKER_WAKE")) _putenv_s("PS3RECOMP_SPURS_WORKER_WAKE","1");
    mount("PS3_HDD0_ROOT",user+"/dev_hdd0");
    mount("PS3_HDD1_ROOT",user+"/cache");
    mount("MCLA_SHADER_CACHE",user+"/cache/shaders");
    if (cfg("storage","mods",0)) mount("MCLA_MODS",env("MCLA_MODS",exe/"mods"));
    else _putenv_s("MCLA_MODS","");
    _putenv_s("PS3_VFS_ROOT",disc.c_str());
    _putenv_s("PS3_HLE_UNRESOLVED","fail");
    if (!getenv("PS3_QUIT_GRACE_MS")) _putenv_s("PS3_QUIT_GRACE_MS","10000");
    if (!getenv("PS3_VERBOSE")) _putenv_s("PS3_VERBOSE","0");
    _putenv_s("PS3RECOMP_VK_WINDOW",getenv("MCLA_HEADLESS") ? "0" : "1");
    _putenv_s("PS3RECOMP_VK_GUEST_PROGRAMS","1");
    _putenv_s("PS3RECOMP_RSX_SINGLE_PRESENT","1");
    _putenv_s("GCM_FLIP_NEEDS_FIFO","1");
    // The SPU replaces an RSX self-jump once its vertex data is ready.
    // Discarding the rest of this list can strand the output ring forever.
    if (!getenv("GCM_PARK_GRACE_MS")) _putenv_s("GCM_PARK_GRACE_MS","2500");
    _putenv_s("VK_DRAW_BATCH","1");
    _putenv_s("VK_DRAW_BATCH_MAX","1024");
    if (!getenv("MCLA_VK_ASYNC")) _putenv_s("MCLA_VK_ASYNC",cfg("display","async_vulkan",1) ? "1":"0");
    if (!getenv("MCLA_GPU_VERTEX")) _putenv_s("MCLA_GPU_VERTEX",cfg("display","gpu_vertex_fetch",0) ? "1":"0");
    if (!getenv("MCLA_VK_RECORD")) _putenv_s("MCLA_VK_RECORD",cfg("display","record_thread",0) ? "1":"0");
    _putenv_s("PS3RECOMP_VK_DIRECT_PRESENT","1");
    _putenv_s("PS3RECOMP_RSX_ENGINE","dispatch");
    _putenv_s("PS3RECOMP_SPIRV_CACHE",getenv("MCLA_SHADER_CACHE"));
    if (auto capture = getenv("MCLA_CAPTURE")) _putenv_s("PS3RECOMP_VK_DUMP",capture);
    if (cfg("display","fullscreen",0)) _putenv_s("PS3RECOMP_VK_FULLSCREEN","1");
    ppu_vfs_root = disc.c_str();
}

std::atomic<int> ready{0};
std::atomic<bool> stopping{false}, closed{false}, exit_ack{false};

// BLUS30442's Windows-close equivalent sets a global request flag, sleeps
// for 3 seconds, closes audio/network, then calls the same exit(1) helper
// used by disc errors. Only normalize the host result after the game's own
// Sysutil handler acknowledged our request and took that exact call path.
void process_exit(ppu_context* c) {
    int32_t code=int32_t(c->gpr[3]);
    u32 sp=u32(c->gpr[1]);
    if (code==1 && exit_ack.load() && ps3_host_quitting() && c->lr==0x10330 &&
        sp>=0x0fe00000 && sp<0x0ff00000) {
        // The title loop dispatches quit through a callback. In the city
        // the same shutdown helper returns through the main update loop.
        const u32 city[]={0x327f8,0x4e557c,0x11248,0x12234};
        const u32 title[]={0x327f8,0x4e557c,0x11248,0x4e55bc,0x703cdc,0x2e61ac,0x4c4bcc};
        auto matches=[sp](const auto& trace) {
            u32 p=sp;
            for (u32 address : trace) {
                while (p<0x0ff00000 && p-sp<4096 && vm_read32(p)!=address) p+=4;
                if (p>=0x0ff00000 || p-sp>=4096) return false;
                p+=4;
            }
            return true;
        };
        if (matches(city) || matches(title)) {
            for (int i=0;i<1000 && ps3_savedata_busy();++i) Sleep(10);
            if (!ps3_savedata_busy()) {
                fprintf(stderr,"[host] confirmed Sysutil exit (guest status 1), save queue drained\n");
                code=0;
            } else fprintf(stderr,"[host] close timed out with a save in progress\n");
        }
    }
    sys_process_exit(code);
}
DWORD video_id = 0;
void video() {
    SetThreadDescription(GetCurrentThread(),L"MCLA RSX");
    int width = std::clamp(cfg("display","width",1280),640,7680);
    int height = std::clamp(cfg("display","height",720),360,4320);
    if (!rsx_vulkan_backend_guest_programs() || rsx_vulkan_backend_init(width,height,"MCLA | Native Windows") != 0) {
        fprintf(stderr,"[fatal] Vulkan could not initialize\n");
        ready = -1;
        return;
    }
    if (cfg("display","wide",0)) {
        // BLUS30442 projection constant, identified by Virjoinga.
        uint32_t bits = _byteswap_ulong(std::bit_cast<u32>(float(width)/height));
        memcpy(vm_base+0xb4109c,&bits,4);
    }
    int hz = mcla_variable_step ? std::clamp(cfg("timing","fps",60),30,240)*2 : 60;
    auto interval = nanoseconds(1000000000LL / hz);
    auto deadline = Clock::now();
    u32 last = 0;
    fprintf(stderr,"[host] Vulkan ready %dx%d clock=%d Hz\n",width,height,hz);
    mcla_input_attach(nullptr);
    video_id=GetCurrentThreadId();
    const char* stop_marker=getenv("MCLA_HEADLESS") ? getenv("MCLA_STOP_FILE") : nullptr;
    const char* stop_after=getenv("MCLA_HEADLESS") ? getenv("MCLA_STOP_AFTER") : nullptr;
    unsigned count=stop_after ? strtoul(stop_after,nullptr,10) : 0;
    bool requested=false;
    const char* stats=getenv("MCLA_FRAME_LOG");
    FILE* metrics=stats && *stats ? fopen(stats,"wx") : nullptr;
    if (metrics) fprintf(metrics,"frame,request,elapsed_us,interval_us,fifo_us,present_us,draws,drains,idle_us\n");
    else if (stats && *stats) fprintf(stderr,"[host] Unable to create new frame timing file\n");
    const auto origin=Clock::now();
    auto previous=origin;
    Clock::duration fifo{},idle{};
    unsigned drains=0;
    ready = 1;
    while (!stopping.load()) {
        auto now = Clock::now();
        if (now >= deadline) {
            cellGcmTickVBlank();
            cellGcmTickFlip();
            deadline += interval;
            if (deadline < now - 3*interval) deadline = now + interval;
        }
        // A producer can set the pending flag between this poll and the
        // count read. Acknowledge the flag, but present each count once.
        cellGcm_take_flip_pending();
        auto next = cellGcm_flip_request_count();
        if (next != last) {
            auto begin=metrics ? Clock::now() : Clock::time_point{};
#if MCLA_DRAW_QUEUE
            // Backend calls in the draw engine already synchronize. Empty
            // FIFO polls and Windows message pumping need no renderer data.
            mcla_draw_sync();
#endif
            rsx_vulkan_backend_present();
            last = next;
            auto presented = ++frames;
            u32 draws = rsx_vulkan_backend_guest_draws();
            if (metrics) {
                auto end=Clock::now();
                auto us=[](Clock::duration d){return duration_cast<microseconds>(d).count();};
                fprintf(metrics,"%u,%u,%lld,%lld,%lld,%lld,%u,%u,%lld\n",presented,next,us(end-origin),
                        us(end-previous),us(fifo),us(end-begin),draws,drains,us(idle));
                if (presented%60==0) fflush(metrics);
                previous=end;
                fifo={};
                idle={};
                drains=0;
            }
            static bool first_draw = true;
            if (presented <= 3 || presented % 60 == 0 || (draws && first_draw))
                fprintf(stderr,"[video] guest presents=%u requests=%u draws=%u center=%08x\n",
                        presented,next,draws,rsx_vulkan_backend_presented_center());
            if (draws) first_draw = false;
        }
        auto before=metrics ? Clock::now() : Clock::time_point{};
        cellGcm_rsx_process_fifo();
        if (metrics) { fifo+=Clock::now()-before; ++drains; }
        bool quit = rsx_vulkan_backend_pump_messages()!=0;
        if (!requested && (quit || (count && frames>=count) ||
            (stop_marker && GetFileAttributesA(stop_marker)!=INVALID_FILE_ATTRIBUTES))) {
            requested=true;
            ps3_host_quit(quit ? "render window closed" : "end of test");
        }
        auto wait=metrics ? Clock::now() : Clock::time_point{};
        cellGcm_fifo_kick_wait(1);
        if (metrics) idle+=Clock::now()-wait;
    }
    if (metrics) fclose(metrics);
#if MCLA_DRAW_QUEUE
    mcla_draw_sync();
#endif
    mcla_input_shutdown();
    rsx_vulkan_backend_shutdown();
    closed=true;
    fprintf(stderr,"[host] Vulkan stopped after %u presentations\n",frames.load());
}
}

// This callback runs on guest-requested exits as well as host window closes.
// Let the graphics owner drain its own Vulkan work and write the driver cache.
extern "C" void mcla_shutdown() {
    if (ready.load()!=1) return;
    if (stopping.exchange(true)) return;
    if (GetCurrentThreadId()==video_id) return;
    for (unsigned n=0;!closed.load() && n<8000;++n) Sleep(1);
    if (!closed.load()) fprintf(stderr,"[host] Renderer shutdown timeout\n");
    timeEndPeriod(1);
}

int main() try {
    mcla_input_normalize_headless();
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    wchar_t module[32768] = {};
    GetModuleFileNameW(nullptr,module,32768);
    setup_paths(fs::path(module).parent_path());
    SetUnhandledExceptionFilter(crash);
    fprintf(stderr, "[host] BLUS30442 01.06 | disc=%s user=%s\n",disc.c_str(),user.c_str());
    if (!fs::is_regular_file(fs::path(disc)/"PS3_GAME"/"USRDIR"/"carchive_cache.rpf")) {
        fprintf(stderr,"[fatal] Missing private data directory, see Build.ps1.\n"); return 2;
    }
    if (!memory()) { fprintf(stderr,"[fatal] Failed to reserve 4 GiB arena\n"); return 3; }
    // Occluded or headless Windows 11 processes can lose their timer
    // resolution request. A 1 ms FIFO wait then takes a whole clock tick.
    // Honor the existing request for this process only.
#ifdef PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION
    PROCESS_POWER_THROTTLING_STATE timer_policy{};
    timer_policy.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    timer_policy.ControlMask = PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
    if (!SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling,
                               &timer_policy, sizeof timer_policy))
        fprintf(stderr, "[host] Timer policy unavailable (%lu)\n", GetLastError());
#endif
    timeBeginPeriod(1);
    auto entry = ppu_load_elf("local-image");
    if (entry != 0xb68c18) return 4;
    mcla_batch_timer_reads = cfg("fixes","batch_timer_reads",1);
    mcla_vector_jobs = cfg("fixes","vector_jobs",1);
    mcla_parallel_edge = cfg("fixes","parallel_geometry",1);
    mcla_geometry_workers = std::clamp(cfg("fixes","geometry_workers",2),2,6);
    if (!getenv("PS3_USLEEP_WAIT_US")) _putenv_s("PS3_USLEEP_WAIT_US","80");
    mcla_fast_boot = cfg("startup","fast_boot",0);
    mcla_variable_step = cfg("timing","delta_time",0);
    mcla_short_sleep = cfg("timing","short_sleep",0);
    mcla_yield_stream_lock = cfg("fixes","yield_stream_lock",1);
    mcla_no_blur = cfg("display","disable_blur",0);
    ppu_recomp_register();
    mcla_raw_jobs();
    cellGame_init_from_paramsfo((disc+"/PS3_GAME/PARAM.SFO").c_str());
    extern void install_title_hle();
    install_title_hle();
    extern void install_storage();
    install_storage();
    extern void install_devices(int);
    const int target = cfg("timing","fps",mcla_variable_step ? 60 : 30);
    ps3_hle_register_ctx(0xe6f2c1e7,"sys_process_exit",process_exit);
    install_devices(target==0 ? 0 : std::clamp(target,15,240));
    ppu_hle_init();
    ppu_sysprx_register();
    ppu_fs_register();
    lv2_init_syscalls();
    if (getenv("MCLA_TRACE")) {
        extern void ps3_sampler_start();
        ps3_sampler_start();
        std::thread([]{
            unsigned previous=UINT32_MAX;
            for (;;) {
                Sleep(5000);
                if (stopping.load()) return;
                fprintf(stderr,"[watch] stage frames=%u\n",frames.load());
                auto current=frames.load();
                if (previous==current && !ps3_host_quitting()) ppu_report_guest_lrs();
                previous=current;
            }
        }).detach();
    }
    g_ps3_guest_caller = [](u32 d,u64 a,u64 b,u64 c,u64 x,u64 y,u64 z,u64 i,u64 j) {
        (void)ppu_guest_call(d,a,b,c,x,y,z,i,j);
        if (a==0x101 && ps3_host_quitting() && d==0xb7a960u && c && c<0xfffffe00 &&
            vm_read8(u32(c)+0x1ee)==1) {
            exit_ack.store(true);
            fprintf(stderr,"[host] Sysutil quit request acknowledged\n");
        }
    };
    constexpr u32 top = 0x0ff00000;
    g_ppu_main_stack_size = 0x100000;
    g_ppu_main_stack_addr = top - g_ppu_main_stack_size;
    std::thread(video).detach();
    while (ready == 0) Sleep(1);
    if (ready < 0) return 5;
    fprintf(stderr,"[host] starting static PPU at OPD=%#x\n",entry);
    std::atexit(mcla_shutdown);
    int status = ppu_run(entry,top);
    (void)cellAudioQuit();
    mcla_shutdown();
    fprintf(stderr,"[host] entry returned %d, frames=%u\n",status,frames.load());
    return g_sys_process_exit_called ? g_sys_process_exit_code : status;
} catch (const std::exception& e) {
    fprintf(stderr,"[fatal] %s\n",e.what());
    return 6;
}
