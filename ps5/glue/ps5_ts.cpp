// Pro Pinball: Timeshock! launch glue + controller for the installed title. The console mounts the title as /app0:
//   /app0/TS/            the PC game's files (WINBALL.EXE, winst.cfg, dat/), read only
//   /app0/pe/            the lifted modules' PE images (generated/pe), read only; without it they are made in data/pe
//   /app0/data/          everything the port writes: ts.log (previous run ts.prev.log), settings and high scores
// If /app0/data cannot be written, /data/timeshock is used.
#include <algorithm>
#include <cmath>
#include <csignal>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cctype>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <string>
#include <system_error>

#include <pthread.h>
#include <ucontext.h>
#include <unistd.h>

#include "perf_panel.h"
#include "prepare_pe.h"

#include "../../shims/input.h"
#include "../../shims/osk.h"

extern "C" {
int __real_main(int argc, char** argv);
int sceSystemServiceLoadExec(const char* path, char* const argv[]);
int sceSystemServiceHideSplashScreen(void);
int sceUserServiceInitialize(const void* params);
int sceUserServiceGetInitialUser(int32_t* user_id);
int scePadInit(void);
int scePadOpen(int32_t user_id, int32_t port_type, int32_t index, const void* params);
int scePadGetHandle(int32_t user_id, int32_t port_type, int32_t index);
int scePadRead(int32_t handle, void* samples, int32_t capacity);
int sceKernelUsleep(uint32_t microseconds);
int sceAudioOutInit(void);
int sceAudioOutOpen(int32_t user, int32_t type, int32_t index, uint32_t grain, uint32_t rate, uint32_t format);
int sceAudioOutOutput(int32_t port, const void* samples);
}

namespace {
std::string g_data = "/app0/data";

bool writable(const std::string& dir) {
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const std::string probe = dir + "/.write-test";
    if (FILE* f = std::fopen(probe.c_str(), "w")) { std::fclose(f); std::remove(probe.c_str()); return true; }
    return false;
}

void note(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void note(const char* fmt, ...) {
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    std::fprintf(stderr, "[ps5-ts] %s\n", line);
}

void open_log() {
    const std::string log = g_data + "/ts.log";
    std::rename(log.c_str(), (g_data + "/ts.prev.log").c_str());
    if (!std::freopen(log.c_str(), "a", stderr)) return;
    setvbuf(stderr, nullptr, _IOLBF, 0);
    if (std::freopen(log.c_str(), "a", stdout)) setvbuf(stdout, nullptr, _IOLBF, 0);
}

void crash(int sig, siginfo_t* info, void* ctx) {
    char text[256];
    const ucontext_t* uc = static_cast<const ucontext_t*>(ctx);
    const int n = std::snprintf(text, sizeof text, "\n[ps5-ts] CRASH: signal %d, fault address %p, code %d, rip %p, rsp %p, ref %p\n", sig,
                                info ? info->si_addr : nullptr, info ? info->si_code : 0, uc ? (void*)uc->uc_mcontext.mc_rip : nullptr,
                                uc ? (void*)uc->uc_mcontext.mc_rsp : nullptr, (void*)&sceKernelUsleep);
    if (n > 0) (void)!write(fileno(stderr), text, size_t(n));
    signal(sig, SIG_DFL);
    raise(sig);
}
}  // namespace

// The console's getcwd() jumps to a bad address; the title has no working directory, so the link wraps it (--wrap=getcwd).
extern "C" char* __wrap_getcwd(char* buf, size_t size) {
    const std::string dir = g_data;
    if (!buf) { buf = static_cast<char*>(std::malloc(dir.size() + 1)); if (!buf) return nullptr; }
    else if (size < dir.size() + 1) return nullptr;
    std::memcpy(buf, dir.c_str(), dir.size() + 1);
    return buf;
}
extern "C" const char* ut_ps5_game_dir(void) { return "/app0/TS"; }
extern "C" const char* ut_ps5_data_dir(void) { return g_data.c_str(); }
extern "C" void ut_ps5_log(const char* text) { note("%s", text); }
extern "C" void ut_ps5_hide_splash(void) {
    static bool done = false;
    if (done) return;
    done = true;
    note("splash dismissed: %d", sceSystemServiceHideSplashScreen());
}

// Sound: the mixer (shims/sound.cpp) hands 48 kHz stereo S16 blocks here; sceAudioOutOutput blocks at the device's pace.
extern "C" int ut_ps5_audio_out(const int16_t* stereo, int frames) {
    constexpr int kGrain = 256;
    static int32_t port = -1;
    static bool failed = false;
    static int errors = 0;
    if (failed) return 0;
    if (port < 0) {
        const int init = sceAudioOutInit();
        if (init < 0 && init != int(0x8026000e)) { note("sceAudioOutInit failed: 0x%08x", unsigned(init)); failed = true; return 0; }
        port = sceAudioOutOpen(0xff, 0, 0, kGrain, 48000, 1);  // system user's main port, S16 stereo
        if (port < 0) { note("sceAudioOutOpen failed: 0x%08x", unsigned(port)); failed = true; return 0; }
        note("sound output open: 48 kHz stereo, port %d", int(port));
    }
    alignas(64) static int16_t block[kGrain * 2];
    for (int done = 0; done < frames; done += kGrain) {
        const int n = std::min(kGrain, frames - done);
        std::memcpy(block, stereo + done * 2, size_t(n) * 4);
        if (n < kGrain) std::memset(block + n * 2, 0, size_t(kGrain - n) * 4);
        const int rc = sceAudioOutOutput(port, block);
        if (rc < 0 && errors++ < 5) { note("sceAudioOutOutput failed: 0x%08x", unsigned(rc)); sceKernelUsleep(5000); }
    }
    return 1;
}

// Every exit asks the system to close the title (a plain exit makes the console show an error screen).
extern "C" void __wrap_exit(int code) {
    ut_ps5_log("exit requested, asking the system to close the title");
    std::fflush(nullptr);
    usleep(300 * 1000);
    const int rc = sceSystemServiceLoadExec("exit", nullptr);
    std::fprintf(stderr, "[ps5] the system did not close the title: %d\n", rc);
    usleep(1500 * 1000);
    _exit(code);
}

namespace {
// ---- controller (scePad) -> the game's keyboard (DirectInput state and WM_KEYDOWN, shims/input.cpp)
struct Sample {
    uint32_t buttons;
    uint8_t left_x, left_y, right_x, right_y, l2, r2;
    uint8_t reserved[66];
    int32_t connected;
    uint64_t timestamp_us;
    uint8_t extension[16];
    uint8_t connected_count;
    uint8_t remaining[15];
};
static_assert(sizeof(Sample) == 120, "the console's pad samples are 120 bytes");
constexpr uint32_t kIntercepted = 0x80000000u;
enum : uint32_t {
    L3 = 0x2, R3 = 0x4, OPTIONS = 0x8, UP = 0x10, RIGHT = 0x20, DOWN = 0x40, LEFT = 0x80, L2 = 0x100, R2 = 0x200,
    L1 = 0x400, R1 = 0x800, TRIANGLE = 0x1000, CIRCLE = 0x2000, CROSS = 0x4000, SQUARE = 0x8000, TOUCHPAD = 0x100000,
};

// Virtual keys of the game's default bindings: flippers Shift/Ctrl, launch Enter, start S or F1, nudge Space / left Alt /
// right Alt, view Tab, menu Esc.
struct Key { int vk; uint32_t pad; };
constexpr Key kKeys[] = {
    {0xA0, L1 | L2},          // left flipper (left Shift)
    {0xA1, R1 | R2},          // right flipper (right Shift)
    {0x0D, CROSS},            // launch ball / select
    {'S', TRIANGLE},          // start a game
    {0x20, SQUARE},           // nudge up (also the left stick pushed up)
    {0x1B, OPTIONS | CIRCLE}, // pause menu / back
    {0x09, TOUCHPAD},         // change view
    {0xA4, 0},                // nudge left (left stick)
    {0xA5, 0},                // nudge right (left stick)
    {0x25, LEFT}, {0x26, UP}, {0x27, RIGHT}, {0x28, DOWN},
};

void* pad_main(void*) {
    (void)sceUserServiceInitialize(nullptr);
    if (scePadInit() < 0) { note("scePadInit failed"); return nullptr; }
    static Sample samples[16];
    int32_t handle = -1;
    unsigned tick = 0;
    bool connected = false;
    bool down[sizeof kKeys / sizeof kKeys[0]] = {};
    for (;; sceKernelUsleep(4000)) {
        if (handle < 0) {
            if (tick++ % 250 != 0) continue;
            int32_t user = -1;
            if (sceUserServiceGetInitialUser(&user) < 0) continue;
            handle = scePadOpen(user, 0, 0, nullptr);
            if (handle < 0) handle = scePadGetHandle(user, 0, 0);
            if (handle >= 0) note("controller opened for user %d", int(user));
            continue;
        }
        const int count = scePadRead(handle, samples, 16);
        if (count <= 0) continue;
        // every queued sample in turn, so a flipper tap shorter than the poll interval is not lost
        for (int n = 0; n < count; ++n) {
            const Sample& s = samples[n];
            const bool on = s.connected != 0 && !(s.buttons & kIntercepted);
            if (on != connected) { connected = on; note("controller %s", on ? "connected" : "disconnected / taken by the system"); }
            uint32_t b = on ? s.buttons : 0;
            if (pp_pad((b & L3) != 0, (b & R3) != 0)) b &= ~uint32_t(L3 | R3);  // L3+R3: the performance panel
            const int lx = on ? int(s.left_x) - 128 : 0, ly = on ? int(s.left_y) - 128 : 0;
            for (size_t k = 0; k < sizeof kKeys / sizeof kKeys[0]; ++k) {
                const int vk = kKeys[k].vk;
                bool now = (b & kKeys[k].pad) != 0;
                if (shim::osk_active()) {   // on the initials keyboard the stick moves the highlight
                    if (vk == 0x25) now = now || lx < -70;
                    if (vk == 0x27) now = now || lx > 70;
                    if (vk == 0x26) now = now || ly < -70;
                    if (vk == 0x28) now = now || ly > 70;
                } else {
                    if (vk == 0xA4) now = now || lx < -70;
                    if (vk == 0xA5) now = now || lx > 70;
                    if (vk == 0x20) now = now || ly < -70;
                }
                if (now != down[k]) { down[k] = now; shim::input_key(vk, now, false); }
            }
        }
    }
    return nullptr;
}
}  // namespace

extern "C" int __wrap_main(int, char**) {
    if (!writable(g_data)) g_data = "/data/timeshock";
    std::error_code ec;
    std::filesystem::create_directories(g_data, ec);
    open_log();
    struct sigaction sa = {};
    sa.sa_sigaction = crash;
    sa.sa_flags = SA_SIGINFO;
    for (int sig : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT}) sigaction(sig, &sa, nullptr);
    const std::time_t now = std::time(nullptr);
    std::fprintf(stderr, "[ps5-ts] Pro Pinball: Timeshock! PS5 starting, %s", std::ctime(&now));
    std::fprintf(stderr, "[ps5-ts] data %s, game %s\n", g_data.c_str(), ut_ps5_game_dir());
    for (const char* f : {"WINBALL.EXE", "winst.cfg", "DAT/PC/MENU.BIT"})
        std::fprintf(stderr, "[ps5-ts] %s/%s %s\n", ut_ps5_game_dir(), f, std::filesystem::exists(std::string(ut_ps5_game_dir()) + "/" + f, ec) ? "present" : "MISSING");
    setenv("TS_DATA_DIR", g_data.c_str(), 1);
    pthread_t th;
    if (pthread_create(&th, nullptr, pad_main, nullptr) != 0) note("no thread for the controller");
    ut_ps5_hide_splash();
    // A packaged build brings pe/ along; a release does not, so it is made from the player's files.
    std::string pe = "/app0/pe";
    if (!std::filesystem::exists(pe + "/WINBALL.EXE", ec) || !std::filesystem::exists(pe + "/PICN13.DLL", ec)) {
        pe = g_data + "/pe";
        std::filesystem::create_directories(pe, ec);
        if (const std::string problem = prepare_pe(ut_ps5_game_dir(), pe); !problem.empty()) note("%s", problem.c_str());
    }
    static char a0[] = "ts", a2[512];
    std::snprintf(a2, sizeof a2, "%s", pe.c_str());
    static char a1[64];
    std::snprintf(a1, sizeof a1, "%s", ut_ps5_game_dir());
    char* argv2[] = {a0, a1, a2, nullptr};
    const int code = __real_main(3, argv2);
    ut_ps5_log("game finished, asking the system to close the title");
    std::fflush(nullptr);
    usleep(500 * 1000);
    sceSystemServiceLoadExec("exit", nullptr);
    usleep(1500 * 1000);
    _exit(code);
}
