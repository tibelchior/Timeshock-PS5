// Headless platform layer for host testing. The PS5 build replaces this with real presentation.
#include "platform.h"
namespace platform {
Window create_window(int, int, const char*) { return reinterpret_cast<Window>(1); }
void destroy_window(Window) {}
void set_window_size(Window, int, int) {}
void show_window(Window, bool) {}
void drawable_size(Window, int* w, int* h) { *w = 640; *h = 480; }
void set_fullscreen(Window, bool) {}
Renderer renderer() { return Renderer::DX9; }
void display_size(int* w, int* h) { *w = 640; *h = 480; }
const std::vector<DisplayMode>& display_modes() {
    static const std::vector<DisplayMode> m = {{640, 480, 60, 1.0f}, {800, 600, 60, 1.0f}, {1024, 768, 60, 1.0f}};
    return m;
}
}  // namespace platform

#include <cstdio>
#include <cstdlib>
#include <string>
#include <chrono>
#include <vector>
namespace platform {
// Host test: I76_DUMP_FRAMES=<dir> writes every 30th presented frame as BMP.
void dump_frame(const uint8_t* px, uint32_t w, uint32_t h, uint32_t bpp, uint32_t pitch, const uint32_t* pal) {
    static int n = 0;
    const char* dir = std::getenv("I76_DUMP_FRAMES");
    static const int every = std::getenv("I76_DUMP_EVERY") ? std::atoi(std::getenv("I76_DUMP_EVERY")) : 30;
    if (!dir) return;
    // TS_DUMP_AT="12,20,30": also write a frame the first time the run passes each second mark (t<sec>.bmp)
    static const std::vector<int> marks = [] { std::vector<int> v; if (const char* e = std::getenv("TS_DUMP_AT")) { std::string t = e; size_t p = 0; while (p < t.size()) { v.push_back(std::atoi(t.c_str() + p)); p = t.find(',', p); if (p == std::string::npos) break; ++p; } } return v; }();
    static const auto t0 = std::chrono::steady_clock::now();
    static size_t next_mark = 0;
    std::string path;
    const double el = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    if (next_mark < marks.size() && el >= marks[next_mark]) { path = std::string(dir) + "/t" + std::to_string(marks[next_mark++]) + ".bmp"; ++n; }
    else if (n++ % every) return;
    else path = std::string(dir) + "/frame" + std::to_string(n) + ".bmp";
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return;
    const uint32_t row = (w * 3 + 3) & ~3u, size = row * h + 54;
    uint8_t hdr[54] = {'B', 'M'};
    auto p32 = [&](int o, uint32_t v) { for (int i = 0; i < 4; ++i) hdr[o + i] = uint8_t(v >> (8 * i)); };
    p32(2, size); p32(10, 54); p32(14, 40); p32(18, w); p32(22, h); hdr[26] = 1; hdr[28] = 24; p32(34, row * h);
    std::fwrite(hdr, 1, 54, f);
    std::string line(row, 0);
    for (int y = int(h) - 1; y >= 0; --y) {
        for (uint32_t x = 0; x < w; ++x) {
            uint32_t rgb;
            if (bpp == 8) rgb = pal ? pal[px[y * pitch + x]] : px[y * pitch + x] * 0x010101;
            else if (bpp == 16) { const uint16_t v = *(const uint16_t*)(px + y * pitch + 2 * x); rgb = ((v >> 11) * 255 / 31) << 16 | (((v >> 5) & 63) * 255 / 63) << 8 | ((v & 31) * 255 / 31); }
            else rgb = *(const uint32_t*)(px + y * pitch + 4 * x);
            line[3 * x] = char(rgb); line[3 * x + 1] = char(rgb >> 8); line[3 * x + 2] = char(rgb >> 16);
        }
        std::fwrite(line.data(), 1, row, f);
    }
    std::fclose(f);
}
}  // namespace platform

namespace platform {
#ifdef I76_NO_SDL
bool run_main_loop(bool (*)()) { return false; }  // headless build
void present_frame(const uint8_t* px, uint32_t w, uint32_t h, uint32_t bpp, uint32_t pitch, const uint32_t* pal) { dump_frame(px, w, h, bpp, pitch, pal); }
#endif
}  // namespace platform

#include <mutex>
namespace platform {
// Host test: I76_AUDIO_DUMP=<file.wav> writes the mixer's output (48 kHz stereo S16); otherwise there is no device.
bool audio_write(const int16_t* stereo, int frames) {
    static FILE* f = nullptr;
    static uint32_t bytes = 0;
    static bool tried = false;
    if (!tried) {
        tried = true;
        if (const char* path = std::getenv("I76_AUDIO_DUMP")) {
            f = std::fopen(path, "wb");
            if (f) { uint8_t hdr[44] = {}; std::fwrite(hdr, 1, 44, f); }
        }
    }
    if (!f) return false;
    std::fwrite(stereo, 4, size_t(frames), f);
    bytes += uint32_t(frames) * 4;
    // keep the header valid as the file grows
    const long at = std::ftell(f);
    uint8_t h[44] = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 2, 0, 0x80, 0xBB, 0, 0, 0, 0xEE, 2, 0, 4, 0, 16, 0, 'd', 'a', 't', 'a'};
    auto p32 = [&](int o, uint32_t v) { for (int i = 0; i < 4; ++i) h[o + i] = uint8_t(v >> (8 * i)); };
    p32(4, 36 + bytes); p32(40, bytes);
    std::fseek(f, 0, SEEK_SET); std::fwrite(h, 1, 44, f); std::fseek(f, at, SEEK_SET);
    return false;  // the caller keeps real time
}
}  // namespace platform
