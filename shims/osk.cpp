// The game asks for three initials and picks each letter with the flippers. This opens the port's on-screen keyboard over
// that screen and writes the result straight into the game's entry buffer. Cancel leaves the game's own flipper method.
// The entry routine f_00432A48(player) is hooked (config/hooks_ts.txt); it runs once per frame while initials are asked for.
#include "osk.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <string>

#include "kbfont.h"
#include "shim.h"

namespace {

constexpr uint32_t kStarted = 0x49AF9C;   // 0 until the routine has set itself up for this entry
constexpr uint32_t kCursor = 0x49AF88;    // 0..2 letter, 3 the end/back choice, 4 done
constexpr uint32_t kLetters = 0x49AF8C;   // three characters

constexpr const char* kGrid[] = {"ABCDEFGHIJ", "KLMNOPQRST", "UVWXYZ.   "};
constexpr int kRows = 3, kCols = 10, kCommands = 4;
constexpr const char* kCommandNames[kCommands] = {"SPACE", "DEL", "OK", "CANCEL"};
constexpr int kWidth[kRows] = {10, 10, 7};
constexpr size_t kMax = 3;

std::mutex g_mu;
std::atomic<bool> g_active{false};
bool g_confirmed = false;
std::string g_text;
int g_row = 0, g_col = 0;
std::chrono::steady_clock::time_point g_seen;

int row_width(int row) { return row < kRows ? kWidth[row] : kCommands; }
void type(char c) { if (g_text.size() < kMax) g_text += c; }
void erase() { if (!g_text.empty()) g_text.pop_back(); }

void move(int dx, int dy) {
    if (dy) {
        const bool from_commands = g_row == kRows;
        g_row = (g_row + dy + kRows + 1) % (kRows + 1);
        if (g_row == kRows) g_col = g_col * kCommands / kCols;
        else if (from_commands) g_col = g_col * kCols / kCommands + 1;
        g_col = std::min(g_col, row_width(g_row) - 1);
    }
    if (dx) g_col = (g_col + dx + row_width(g_row)) % row_width(g_row);
    if (g_text.size() == kMax && dy == 0 && dx == 0) g_row = kRows, g_col = 2;
}

void confirm() { g_confirmed = true; g_active = false; }

void press() {
    if (g_row < kRows) {
        type(kGrid[g_row][g_col]);
        move(0, 0);   // all three typed: jump to OK
        return;
    }
    if (g_col == 0) type(' ');
    else if (g_col == 1) erase();
    else if (g_col == 2) confirm();
    else g_active = false;
}

struct Canvas {
    uint16_t* pixels;
    int w, h;
    static uint16_t rgb565(uint32_t c) { return uint16_t((c >> 8 & 0xF800) | (c >> 5 & 0x07E0) | (c >> 3 & 0x1F)); }
    void fill(int x, int y, int fw, int fh, uint32_t color) const {
        const uint16_t v = rgb565(color);
        for (int j = std::max(0, y); j < std::min(h, y + fh); ++j)
            for (int i = std::max(0, x); i < std::min(w, x + fw); ++i) pixels[size_t(j) * w + i] = v;
    }
    void text(int x, int y, const std::string& s, int px, uint32_t color) const {
        for (char ch : s) {
            for (int row = 0; row < 8; ++row) {
                const uint8_t bits = kKbFont[static_cast<unsigned char>(ch) & 127][row];
                for (int col = 0; col < 5; ++col)
                    if (bits & (0x10 >> col)) fill(x + col * px, y + row * px, px, px, color);
            }
            x += 6 * px;
        }
    }
};

}  // namespace

namespace shim {

bool osk_active() { return g_active; }

void osk_vk(int vk) {
    std::lock_guard lk(g_mu);
    if (!g_active) return;
    switch (vk) {
        case 0x26: move(0, -1); break;
        case 0x28: move(0, 1); break;
        case 0x25: case 0xA0: move(-1, 0); break;   // arrows and the flippers
        case 0x27: case 0xA1: move(1, 0); break;
        case 0x0D: press(); break;                  // cross
        case 0x20: erase(); break;                  // square
        case 'S': type(' '); break;                 // triangle
        case 0x1B: g_active = false; break;         // circle / options
        default: break;
    }
}

void osk_draw16(uint16_t* pixels, int w, int h) {
    std::lock_guard lk(g_mu);
    if (!g_active) return;
    const Canvas c{pixels, w, h};
    const int px = std::max(2, h / 240), cell = 8 * px, kw = cell * 2, kh = cell * 3 / 2;
    const int pw = kw * kCols + cell * 2, ph = kh * (kRows + 1) + cell * 6;
    const int x0 = (w - pw) / 2, y0 = (h - ph) / 2;
    c.fill(x0 - 3, y0 - 3, pw + 6, ph + 6, 0xFF6400);
    c.fill(x0, y0, pw, ph, 0x080838);
    c.text(x0 + cell, y0 + cell / 2, "ENTER YOUR INITIALS", px, 0xFFE060);
    std::string shown = g_text + std::string(kMax - g_text.size(), '_');
    c.text(x0 + (pw - 3 * 12 * px) / 2, y0 + cell * 2, shown, 2 * px, 0xFFFFFF);
    const int gy = y0 + cell * 7 / 2 + cell / 2;
    for (int row = 0; row <= kRows; ++row) {
        for (int col = 0; col < row_width(row); ++col) {
            const bool sel = g_row == row && g_col == col;
            const int cw = row < kRows ? kw : kw * kCols / kCommands;
            const int cx = x0 + cell + col * cw, cy = gy + row * kh;
            c.fill(cx + 1, cy + 1, cw - 2, kh - 2, sel ? 0xFFE060 : row < kRows ? 0x181860 : 0x602808);
            const std::string label = row < kRows ? std::string(1, kGrid[row][col]) : std::string(kCommandNames[col]);
            c.text(cx + (cw - int(label.size()) * 6 * px) / 2, cy + (kh - cell) / 2, label, px, sel ? 0x000000 : 0xFFFFFF);
        }
    }
}

}  // namespace shim

// While editing, the game keeps '.' and space as its own codes (the characters after 'Z' in its lamp font).
static uint8_t to_game(char c) { return c == '.' ? 0x5C : c == ' ' ? 0x5D : uint8_t(c); }
static char from_game(uint8_t c) { return c == 0x5C ? '.' : c == 0x5D ? ' ' : char(c); }

static bool g_stored_entry = false;

extern "C" void f_00432A48_orig(X86* c);
extern "C" void f_00432A48(X86* c) {
    const bool fresh = rd32(kStarted) == 0;
    {
        std::lock_guard lk(g_mu);
        if (g_confirmed) {
            g_confirmed = false;
            if (!fresh) {
                for (size_t i = 0; i < kMax; ++i) wr8(kLetters + uint32_t(i), to_game(i < g_text.size() ? g_text[i] : ' '));
                wr32(kCursor, 4);   // the routine now stores them and reports the entry as finished
                rt::log("initials: '%s'", g_text.c_str());
            }
        }
    }
    f_00432A48_orig(c);
    std::lock_guard lk(g_mu);
    if (c->eax) { g_stored_entry = true; g_active = false; }
    if (fresh) {
        g_text.clear();
        for (size_t i = 0; i < kMax; ++i) g_text += from_game(rd8(kLetters + uint32_t(i)));
        while (!g_text.empty() && g_text.back() == ' ') g_text.pop_back();   // the remembered initials, if any
        g_row = g_col = 0;
        move(0, 0);
        g_confirmed = false;
        g_active = true;
        rt::log("initials: keyboard opened ('%s')", g_text.c_str());
    }
    g_seen = std::chrono::steady_clock::now();
}

// The game writes game.dat (high scores, settings) only when it is quit from its own menu; a console title is usually just
// closed. So it is also written as soon as an entry is stored: f_00433200 puts it in the table right after the entry
// routine finishes, f_0043B518 is the game's save.
extern "C" void f_0043B518(X86* c);
extern "C" void f_00433200_orig(X86* c);
extern "C" void f_00433200(X86* c) {
    f_00433200_orig(c);
    if (!g_stored_entry) return;
    g_stored_entry = false;
    const X86 saved = *c;
    push32(c, 0);
    f_0043B518(c);
    *c = saved;
    rt::log("initials: high scores saved");
}
