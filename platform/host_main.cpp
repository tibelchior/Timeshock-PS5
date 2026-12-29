// Host (macOS/Linux) test launcher: maps the lifted modules and runs the game's entry point.
// usage: ts <game folder> [pe dir]
#include <atomic>
#include <cstdio>
#include <thread>
#include "platform.h"
#include "../shims/input.h"
#include <chrono>
#include <fstream>
#include <sstream>
#include <cstdlib>
#include <string>
#include <vector>

#include "recomp/host.h"
#include "recomp/x86.h"
#include "recomp/modules.h"
#include "../shims/vfs.h"

namespace rt {
namespace { std::string g_game_dir; }
std::string game_dir() { return g_game_dir; }
void set_game_dir(const std::string& d) { g_game_dir = d; }
}  // namespace rt

int main(int argc, char** argv) {
    if (argc < 2) { std::fprintf(stderr, "usage: %s <game folder> [pe dir]\n", argv[0]); return 2; }
    const std::string dir = argv[1];
    const std::string pe = argc > 2 ? argv[2] : "generated/pe";
    rt::set_game_dir(dir);
    if (const char* d = std::getenv("TS_DATA_DIR")) vfs::set_data_dir(d);
    if (!rt::mem_init()) return 1;
    rt::install_crash_handler();
    std::string err;
    if (!rt::load_all(pe, err)) { std::fprintf(stderr, "error: %s\n", err.c_str()); return 1; }
    // TS_INPUT_SCRIPT=<file>: lines "<ms> move x y | down|up <vk> | click | key <vk>" injected from a test thread.
    if (const char* sf = std::getenv("TS_INPUT_SCRIPT")) {
        std::thread([path = std::string(sf)] {
            std::ifstream in(path); std::string line; const auto t0 = std::chrono::steady_clock::now();
            while (std::getline(in, line)) {
                std::istringstream ls(line); long ms; std::string cmd; if (!(ls >> ms >> cmd)) continue;
                std::this_thread::sleep_until(t0 + std::chrono::milliseconds(ms));
                int a = 0, b = 0, id = 0; ls >> a >> b >> id;
                if (cmd == "move") shim::input_mouse_move(a, b);
                else if (cmd == "pad") shim::input_pad_axes(a, b, id);
                else if (cmd == "joyb") shim::input_pad_buttons(uint32_t(a), b);
                else if (cmd == "down") shim::input_button(a, true);
                else if (cmd == "up") shim::input_button(a, false);
                else if (cmd == "hold") shim::input_key(a, true, false);
                else if (cmd == "release") shim::input_key(a, false, false);
                else if (cmd == "key") { shim::input_key(a, true, false); std::this_thread::sleep_for(std::chrono::milliseconds(80)); shim::input_key(a, false, false); }
            }
        }).detach();
    }
    if (std::getenv("TS_TRACE_FN")) recomp_trace_fn_on = 1;
    static std::atomic<bool> done{false};
    static int result = 0;
    auto run_guest = [] {
        X86* c = rt::create_main_thread();
        if (rt::Module* m = rt::module_by_name("PICN13.DLL")) rt::attach_module(c, *m);
        rt::log("entering guest at 0x%08X", rt::module_by_name("WINBALL.EXE")->info->entry);
        result = int(rt::invoke(c, rt::module_by_name("WINBALL.EXE")->info->entry, {}, true));
        rt::log("guest entry returned %d", result);
        done = true;
    };
    if (std::getenv("TS_HEADLESS")) { run_guest(); return result; }
    std::thread guest(run_guest);
    if (!platform::run_main_loop([] { return done.load(); })) { std::fprintf(stderr, "no display: running headless\n"); }
    guest.join();
    return result;
}
