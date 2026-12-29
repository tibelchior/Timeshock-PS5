#include "input.h"
#include "osk.h"
#include <atomic>
#include <chrono>
#include <thread>
#include <cstring>
#include "shim.h"
namespace shim {
namespace {
std::atomic<uint8_t> g_down[256];
std::atomic<int> g_x{320}, g_y{240};
std::atomic<uint32_t> g_n_move{0}, g_n_warp{0}, g_n_poll{0}, g_n_btn{0};
std::atomic<int> g_jx[2] = {32767, 32767}, g_jy[2] = {32767, 32767};
uint32_t lparam_pos() { return uint32_t(g_y.load() & 0xFFFF) << 16 | uint32_t(g_x.load() & 0xFFFF); }
uint32_t mouse_flags() { return (g_down[1] ? 1 : 0) | (g_down[2] ? 2 : 0) | (g_down[4] ? 16 : 0); }
}  // namespace
void input_mouse_move(int x, int y) { ++g_n_move; g_x = x; g_y = y; post_message(0, 0x200, mouse_flags(), lparam_pos()); }
void input_button(int vk, bool down) {
    ++g_n_btn;
    g_down[vk] = down;
    static const uint32_t msgs[3][2] = {{0x201, 0x202}, {0x204, 0x205}, {0x207, 0x208}};
    const int i = vk == 1 ? 0 : vk == 2 ? 1 : 2;
    post_message(0, msgs[i][down ? 0 : 1], mouse_flags(), lparam_pos());
}
// Set-1 scan code (bit 8 = extended key) of a virtual key, US layout. The exe's key handler (0x44EAB0) indexes its
// binding table with lParam bits 16..23 (the DirectInput scan code of input.map) and bit 24 (extended); a key
// message without a scan code is ignored, so every WM_KEYDOWN/UP must carry one.
uint32_t scan_of_vk(int vk) {
    static const uint8_t kLetters[26] = {0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32,
                                         0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C};
    if (vk >= 'A' && vk <= 'Z') return kLetters[vk - 'A'];
    if (vk >= '1' && vk <= '9') return 0x02 + (vk - '1');
    if (vk == '0') return 0x0B;
    if (vk >= 0x70 && vk <= 0x79) return 0x3B + (vk - 0x70);  // F1..F10
    if (vk >= 0x60 && vk <= 0x69) { static const uint8_t np[10] = {0x52, 0x4F, 0x50, 0x51, 0x4B, 0x4C, 0x4D, 0x47, 0x48, 0x49}; return np[vk - 0x60]; }
    switch (vk) {
        case 0x08: return 0x0E; case 0x09: return 0x0F; case 0x0D: return 0x1C; case 0x10: case 0xA0: return 0x2A; case 0xA1: return 0x36;
        case 0x11: case 0xA2: return 0x1D; case 0xA3: return 0x11D; case 0x12: case 0xA4: return 0x38; case 0xA5: return 0x138;
        case 0x13: return 0x45; case 0x14: return 0x3A; case 0x1B: return 0x01; case 0x20: return 0x39;
        case 0x21: return 0x149; case 0x22: return 0x151; case 0x23: return 0x14F; case 0x24: return 0x147;
        case 0x25: return 0x14B; case 0x26: return 0x148; case 0x27: return 0x14D; case 0x28: return 0x150;
        case 0x2D: return 0x152; case 0x2E: return 0x153;
        case 0x6A: return 0x37; case 0x6B: return 0x4E; case 0x6D: return 0x4A; case 0x6E: return 0x53; case 0x6F: return 0x135;
        case 0x7A: return 0x57; case 0x7B: return 0x58;
        case 0xBA: return 0x27; case 0xBB: return 0x0D; case 0xBC: return 0x33; case 0xBD: return 0x0C; case 0xBE: return 0x34;
        case 0xBF: return 0x35; case 0xC0: return 0x29; case 0xDB: return 0x1A; case 0xDC: return 0x2B; case 0xDD: return 0x1B; case 0xDE: return 0x28;
        default: return 0;
    }
}
void input_key(int vk, bool down, bool repeat) {
    if (vk <= 0 || vk > 255) return;
    if (down && osk_active()) { if (!g_down[vk]) osk_vk(vk); return; }   // typing initials
    const bool was = g_down[vk];
    g_down[vk] = down;
    if (vk >= 0xA0 && vk <= 0xA5) g_down[0x10 + (vk - 0xA0) / 2] = down;  // left/right Shift/Ctrl/Alt also set the generic key
    const uint32_t sc = scan_of_vk(vk);
    const uint32_t lp = 1u | (sc & 0xFF) << 16 | (sc & 0x100 ? 1u << 24 : 0) | ((repeat || (down && was)) ? 1u << 30 : 0) | (down ? 0 : 0xC0000000u);
    const bool alt = g_down[0x12];
    const uint32_t msg = alt && vk != 0x12 ? (down ? 0x104 : 0x105) : (down ? 0x100 : 0x101);  // WM_SYSKEYDOWN/UP while Alt is held
    post_message(0, msg, uint32_t(vk >= 0xA0 && vk <= 0xA5 ? 0x10 + (vk - 0xA0) / 2 : vk), lp);
}
void input_dik_state(uint8_t out[256]) {
    std::memset(out, 0, 256);
    for (int vk = 1; vk < 256; ++vk) {
        if (!g_down[vk] || (vk >= 0x10 && vk <= 0x12)) continue;  // generic Shift/Ctrl/Alt: the left/right keys carry the position
        const uint32_t sc = scan_of_vk(vk);
        if (sc) out[(sc & 0x7F) | (sc & 0x100 ? 0x80 : 0)] = 0x80;
    }
    // a generic modifier sent without a side counts as the left key
    for (int i = 0; i < 3; ++i)
        if (g_down[0x10 + i] && !g_down[0xA0 + 2 * i] && !g_down[0xA1 + 2 * i]) out[scan_of_vk(0x10 + i) & 0x7F] = 0x80;
}
void input_char(int ch) { post_message(0, 0x102, uint32_t(ch), 1); }
void input_activate(bool active) { post_message(0, 0x1C, active ? 1 : 0, 0); post_message(0, 0x06, active ? 1 : 0, 0); }
bool input_down(int vk) { return vk > 0 && vk < 256 && g_down[vk]; }
void input_warp(int x, int y) { ++g_n_warp; g_x = x; g_y = y; }
void input_cursor(int* x, int* y) { ++g_n_poll; *x = g_x; *y = g_y; }
void input_stats(int* x, int* y, uint32_t* moves, uint32_t* warps, uint32_t* polls, uint32_t* buttons) { *x = g_x; *y = g_y; *moves = g_n_move.exchange(0); *warps = g_n_warp.exchange(0); *polls = g_n_poll.exchange(0); *buttons = g_n_btn.exchange(0); }
void input_pad_axes(int x, int y, int id) { if (id >= 0 && id < 2) { g_jx[id] = x; g_jy[id] = y; } }
static std::atomic<uint32_t> g_jb[2] = {0, 0};
void input_pad_buttons(uint32_t m, int id) { if (id >= 0 && id < 2) g_jb[id] = m; }
uint32_t pad_buttons(int id) { return id >= 0 && id < 2 ? g_jb[id].load() : 0; }
void pad_axes(int* x, int* y, int id) { id = id < 0 || id > 1 ? 0 : id; *x = g_jx[id]; *y = g_jy[id]; }
}  // namespace shim
