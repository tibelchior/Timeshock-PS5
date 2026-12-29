// PS5 platform layer: frames go to the RADV presenter (ps5/glue/ps5_present.cpp), input comes from the pad thread (ps5_ts.cpp).
#include <chrono>
#include <algorithm>
#include <cstring>
#include <mutex>
#include <cstdlib>
#include <vector>
#include <unistd.h>

#include "platform.h"
#include "../shims/input.h"

extern "C" void ut_ps5_present(const void* pixels, int width, int height, int pitch);  // ps5_present.cpp
extern "C" void ut_ps5_present16(const void* pixels, int width, int height, int pitch);  // RGB565, converted by the GPU
extern "C" void ut_ps5_set_display_aspect(float aspect);                                // ps5_present.cpp
extern "C" int ut_ps5_audio_out(const int16_t* stereo, int frames);                      // ps5_ts.cpp
extern "C" void ut_ps5_kb_draw(void*, int, int, int) {}

namespace platform {
Window create_window(int, int, const char*) { return reinterpret_cast<Window>(1); }
void destroy_window(Window) {}
void set_window_size(Window, int, int) {}
void show_window(Window, bool) {}
void drawable_size(Window, int* w, int* h) { *w = 640; *h = 480; }
void set_fullscreen(Window, bool) {}
Renderer renderer() { return Renderer::DX9; }
void display_size(int* w, int* h) { *w = 640; *h = 480; }
const std::vector<DisplayMode>& display_modes() { static const std::vector<DisplayMode> m = {{640, 480, 60, 1.0f}}; return m; }

namespace {
std::mutex g_mu;
std::vector<uint32_t> g_frame;
std::vector<uint16_t> g_frame16;  // 16 bpp frames are kept as they are (the GPU converts them)
bool g_is16 = false;
uint32_t g_w = 0, g_h = 0;
bool g_dirty = false;
}  // namespace

// The game presents several times per displayed frame (menu fades, movies), in bursts of a few ms, and at hundreds of fps in 3D.
// Every call converts the frame into g_frame; the main loop hands the newest one to the presenter at ~60 Hz, so the last frame
// of a burst is never dropped (a throttle in this function lost the final menu frame: black screen).
void present_frame(const uint8_t* px, uint32_t w, uint32_t h, uint32_t bpp, uint32_t pitch, const uint32_t* pal) {
    std::lock_guard lk(g_mu);
    g_w = w; g_h = h;
    if (bpp == 16) {
        if (g_frame16.size() != size_t(w) * h) g_frame16.assign(size_t(w) * h, 0);
        for (uint32_t y = 0; y < h; ++y) std::memcpy(&g_frame16[size_t(y) * w], px + size_t(y) * pitch, size_t(w) * 2);
        g_is16 = true;
        g_dirty = true;
        return;
    }
    g_is16 = false;
    if (g_frame.size() != size_t(w) * h) g_frame.assign(size_t(w) * h, 0);
    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t* row = px + size_t(y) * pitch;
        uint32_t* out = &g_frame[size_t(y) * w];
        if (bpp == 8) for (uint32_t x = 0; x < w; ++x) out[x] = pal ? pal[row[x]] : row[x] * 0x010101u;
        else if (bpp == 16) for (uint32_t x = 0; x < w; ++x) { const uint16_t v = reinterpret_cast<const uint16_t*>(row)[x]; { const uint32_t r5 = v >> 11, g6 = (v >> 5) & 63, b5 = v & 31; out[x] = (r5 << 3 | r5 >> 2) << 16 | (g6 << 2 | g6 >> 4) << 8 | (b5 << 3 | b5 >> 2); } }
        else std::memcpy(out, row, size_t(w) * 4);
    }
    g_dirty = true;
}

bool audio_write(const int16_t* stereo, int frames) { return ut_ps5_audio_out(stereo, frames) != 0; }

bool run_main_loop(bool (*guest_done)()) {
    std::vector<uint32_t> copy;
    std::vector<uint16_t> copy16;
    bool is16 = false;
    while (!guest_done()) {
        uint32_t w = 0, h = 0;
        {
            std::lock_guard lk(g_mu);
            if (g_dirty) {
                is16 = g_is16;
                if (is16) std::swap(copy16, g_frame16); else copy = g_frame;
                w = g_w; h = g_h; g_dirty = false;
            }
        }
        if (!w) { usleep(1000); continue; }
        ut_ps5_set_display_aspect(0.0f);  // the game's own 4:3
        if (is16) ut_ps5_present16(copy16.data(), int(w), int(h), int(w * 2));  // blocks for the display's vsync
        else ut_ps5_present(copy.data(), int(w), int(h), int(w * 4));
    }
    return true;
}
}  // namespace platform
