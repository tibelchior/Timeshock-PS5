// Minimal GDI: DIB sections, memory DCs and blits to the window DC, enough for the shell's menu drawing.
#include <cmath>
#include <cstdio>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "platform.h"
#include "shim.h"
#include "vfs.h"
#define STB_TRUETYPE_IMPLEMENTATION
#include "stb/stb_truetype.h"
#include "fonts/liberation_sans_bold.h"  // Arial Bold stand-in (metric compatible, SIL OFL): the PS5 has no Windows fonts
using namespace shim;

namespace {
struct Dib { uint32_t w = 0, h = 0, bpp = 8, bits = 0, stride = 0; bool top_down = false; uint32_t ct[256] = {}; };
struct Face { std::vector<uint8_t> data; stbtt_fontinfo info{}; bool ok = false; };
struct Font { int height = 16; bool bold = false; std::string face; };
struct Dc { uint32_t bitmap = 0; uint32_t font = 0; uint32_t text_rgb = 0; uint32_t bk_rgb = 0xFFFFFF; int bk_mode = 2; };
std::map<uint32_t, Font> g_fonts;
std::vector<std::string> g_added;                 // host paths of AddFontResourceA files
std::map<std::string, Face> g_faces;              // "lee" / "liberation"
std::mutex g_mu;
std::map<uint32_t, Dib> g_dibs;
std::map<uint32_t, Dc> g_dcs;
uint32_t g_next = 0x20000;
std::vector<uint32_t> g_screen;  // 32-bit window client contents
uint32_t g_sw = 640, g_sh = 480;

uint32_t px32(const Dib& d, int x, int y) {
    if (x < 0 || y < 0 || x >= int(d.w) || y >= int(d.h)) return 0;
    const int row = d.top_down ? y : int(d.h) - 1 - y;
    const uint32_t o = d.bits + row * d.stride + x * d.bpp / 8;
    switch (d.bpp) {
        case 8: return d.ct[rd8(o)];
        case 16: { const uint16_t v = rd16(o); return ((v >> 10 & 31) * 255 / 31) << 16 | ((v >> 5 & 31) * 255 / 31) << 8 | ((v & 31) * 255 / 31); }
        case 24: return rd8(o + 2) << 16 | rd8(o + 1) << 8 | rd8(o);
        default: return rd32(o) & 0xFFFFFF;
    }
}
void put_dib(Dib& d, int x, int y, uint32_t rgb_or_idx_src_bpp8, const Dib& s, int sx, int sy) {
    if (x < 0 || y < 0 || x >= int(d.w) || y >= int(d.h)) return;
    const int row = d.top_down ? y : int(d.h) - 1 - y;
    const uint32_t o = d.bits + row * d.stride + x * d.bpp / 8;
    if (d.bpp == 8 && s.bpp == 8) { const int srow = s.top_down ? sy : int(s.h) - 1 - sy; wr8(o, rd8(s.bits + srow * s.stride + sx)); return; }
    (void)rgb_or_idx_src_bpp8;
    const uint32_t v = px32(s, sx, sy);
    if (d.bpp == 32 || d.bpp == 24) { wr8(o, uint8_t(v)); wr8(o + 1, uint8_t(v >> 8)); wr8(o + 2, uint8_t(v >> 16)); }
}
void blit(uint32_t dst, int dx, int dy, int dw, int dh, uint32_t src, int sx, int sy, int sw, int sh) {
    std::lock_guard lk(g_mu);
    auto sdc = g_dcs.find(src);
    if (sdc == g_dcs.end() || !g_dibs.count(sdc->second.bitmap)) return;
    const Dib& s = g_dibs[sdc->second.bitmap];
    if (dw <= 0 || dh <= 0) return;
    if (sw <= 0) sw = dw;
    if (sh <= 0) sh = dh;
    auto ddc = g_dcs.find(dst);
    if (ddc != g_dcs.end() && g_dibs.count(ddc->second.bitmap)) {
        Dib& d = g_dibs[ddc->second.bitmap];
        for (int y = 0; y < dh; ++y) for (int x = 0; x < dw; ++x) put_dib(d, dx + x, dy + y, 0, s, sx + x * sw / dw, sy + y * sh / dh);
        return;
    }
    // window DC: composite into the screen image and present it
    if (std::getenv("I76_TRACE_GLIDE")) rt::log("gdi window blit dst=(%d,%d %dx%d) src=(%d,%d %dx%d)", dx, dy, dw, dh, sx, sy, sw, sh);
    if (g_screen.size() != size_t(g_sw) * g_sh) g_screen.assign(size_t(g_sw) * g_sh, 0);
    for (int y = 0; y < dh; ++y) {
        const int yy = dy + y; if (yy < 0 || yy >= int(g_sh)) continue;
        for (int x = 0; x < dw; ++x) {
            const int xx = dx + x; if (xx < 0 || xx >= int(g_sw)) continue;
            g_screen[size_t(yy) * g_sw + xx] = px32(s, sx + x * sw / dw, sy + y * sh / dh);
        }
    }
    platform::present_frame(reinterpret_cast<const uint8_t*>(g_screen.data()), g_sw, g_sh, 32, g_sw * 4, nullptr);
}

// ---- text: GDI TextOut / extents drawn with stb_truetype (a font the game ships if it registers one, else Liberation Sans Bold) ----
Face* face_for(const Font& f) {
    std::string key = "liberation", face = f.face;
    for (auto& ch : face) ch = char(std::tolower(ch));
    if (face.find("lee") == 0) for (const auto& path : g_added) { std::string lp = path; for (auto& ch : lp) ch = char(std::tolower(ch)); if (lp.find("lee") != std::string::npos) { key = path; break; } }
    auto it = g_faces.find(key);
    if (it != g_faces.end()) return it->second.ok ? &it->second : nullptr;
    Face& fc = g_faces[key];
    if (key == "liberation") fc.data.assign(LiberationSans_Bold_ttf, LiberationSans_Bold_ttf + LiberationSans_Bold_ttf_len);
    else if (FILE* fp = std::fopen(key.c_str(), "rb")) { std::fseek(fp, 0, SEEK_END); fc.data.resize(size_t(std::ftell(fp))); std::fseek(fp, 0, SEEK_SET); if (std::fread(fc.data.data(), 1, fc.data.size(), fp) != fc.data.size()) fc.data.clear(); std::fclose(fp); }
    fc.ok = !fc.data.empty() && stbtt_InitFont(&fc.info, fc.data.data(), 0);
    return fc.ok ? &fc : nullptr;
}
struct Metrics { Face* face = nullptr; float scale = 1; int ascent = 12, descent = 4; };
Metrics metrics_of(uint32_t dc_handle) {
    Metrics m;
    Font f; auto d = g_dcs.find(dc_handle);
    if (d != g_dcs.end()) { auto it = g_fonts.find(d->second.font); if (it != g_fonts.end()) f = it->second; }
    m.face = face_for(f);
    if (!m.face) return m;
    m.scale = f.height < 0 ? stbtt_ScaleForMappingEmToPixels(&m.face->info, float(-f.height)) : stbtt_ScaleForPixelHeight(&m.face->info, float(f.height ? f.height : 16));
    int a, dsc, gap; stbtt_GetFontVMetrics(&m.face->info, &a, &dsc, &gap);
    m.ascent = int(std::lround(a * m.scale)); m.descent = int(std::lround(-dsc * m.scale));
    return m;
}
int advance_of(const Metrics& m, unsigned char ch) {
    if (!m.face) return 8;
    int adv, lsb; stbtt_GetCodepointHMetrics(&m.face->info, ch, &adv, &lsb);
    return int(std::lround(adv * m.scale));
}
uint32_t nearest_index(const Dib& d, uint32_t rgb) {
    int best = 0, bd = 1 << 30;
    for (int i = 0; i < 256; ++i) {
        const int dr = int(rgb >> 16 & 255) - int(d.ct[i] >> 16 & 255), dg = int(rgb >> 8 & 255) - int(d.ct[i] >> 8 & 255), db = int(rgb & 255) - int(d.ct[i] & 255);
        const int dist = dr * dr * 3 + dg * dg * 4 + db * db * 2;
        if (dist < bd) { bd = dist; best = i; }
    }
    return uint32_t(best);
}
void set_rgb(Dib& d, int x, int y, uint32_t rgb) {
    if (x < 0 || y < 0 || x >= int(d.w) || y >= int(d.h)) return;
    const int row = d.top_down ? y : int(d.h) - 1 - y;
    const uint32_t o = d.bits + row * d.stride + x * d.bpp / 8;
    switch (d.bpp) {
        case 8: wr8(o, uint8_t(nearest_index(d, rgb))); break;
        case 16: wr16(o, uint16_t((rgb >> 19 & 31) << 10 | (rgb >> 11 & 31) << 5 | (rgb >> 3 & 31))); break;
        default: wr8(o, uint8_t(rgb)); wr8(o + 1, uint8_t(rgb >> 8)); wr8(o + 2, uint8_t(rgb >> 16)); break;
    }
}
uint32_t colorref_rgb(uint32_t c) { return (c & 255) << 16 | (c >> 8 & 255) << 8 | (c >> 16 & 255); }
void draw_text(uint32_t dc, int x, int y, const char* s, int n) {
    std::lock_guard lk(g_mu);
    auto d = g_dcs.find(dc);
    if (d == g_dcs.end() || !g_dibs.count(d->second.bitmap)) return;
    Dib& dib = g_dibs[d->second.bitmap];
    const Dc state = d->second;
    const Metrics m = metrics_of(dc);
    if (!m.face) return;
    int total = 0;
    for (int i = 0; i < n; ++i) total += advance_of(m, uint8_t(s[i]));
    if (state.bk_mode == 2) for (int yy = 0; yy < m.ascent + m.descent; ++yy) for (int xx = 0; xx < total; ++xx) set_rgb(dib, x + xx, y + yy, colorref_rgb(state.bk_rgb));
    const uint32_t fg = colorref_rgb(state.text_rgb);
    int pen = x;
    for (int i = 0; i < n; ++i) {
        const unsigned char ch = uint8_t(s[i]);
        int x0, y0, x1, y1;
        stbtt_GetCodepointBitmapBox(&m.face->info, ch, m.scale, m.scale, &x0, &y0, &x1, &y1);
        const int gw = x1 - x0, gh = y1 - y0;
        if (gw > 0 && gh > 0) {
            std::vector<uint8_t> bmp(size_t(gw) * gh);
            stbtt_MakeCodepointBitmap(&m.face->info, bmp.data(), gw, gh, gw, m.scale, m.scale, ch);
            for (int gy = 0; gy < gh; ++gy) for (int gx = 0; gx < gw; ++gx) {
                const int a = bmp[size_t(gy) * gw + gx]; if (!a) continue;
                const int px = pen + x0 + gx, py = y + m.ascent + y0 + gy;
                uint32_t out = fg;
                if (a < 255) { const uint32_t bg = px32(dib, px, py); out = 0; for (int sh = 0; sh <= 16; sh += 8) out |= uint32_t(((bg >> sh & 255) * (255 - a) + (fg >> sh & 255) * a) / 255) << sh; }
                set_rgb(dib, px, py, out);
            }
        }
        pen += advance_of(m, ch);
    }
}
}  // namespace

STDCALL(gdi32, CreateCompatibleDC, 1) { std::lock_guard lk(g_mu); const uint32_t h = g_next; g_next += 4; g_dcs[h] = {}; return h; }
STDCALL(gdi32, DeleteDC, 1) { std::lock_guard lk(g_mu); g_dcs.erase(a[0]); return 1; }
STDCALL(gdi32, DeleteObject, 1) { std::lock_guard lk(g_mu); g_dibs.erase(a[0]); g_fonts.erase(a[0]); return 1; }
STDCALL(gdi32, SelectObject, 2) {
    std::lock_guard lk(g_mu);
    auto it = g_dcs.find(a[0]);
    if (it == g_dcs.end()) return 0x00010301;
    const uint32_t old = it->second.bitmap;
    if (g_fonts.count(a[1])) { const uint32_t oldf = it->second.font; it->second.font = a[1]; return oldf ? oldf : 0x00010301; }
    if (g_dibs.count(a[1])) it->second.bitmap = a[1];
    return old ? old : 0x00010301;
}
STDCALL(gdi32, GetStockObject, 1) { return 0x00010400 + a[0]; }
STDCALL(gdi32, CreateBrushIndirect, 1) { return 0x00010501; }
STDCALL(gdi32, CreateDIBSection, 6) {
    const uint32_t bmi = a[1];
    Dib d;
    d.w = rd32(bmi + 4); const int32_t h = int32_t(rd32(bmi + 8)); d.h = uint32_t(h < 0 ? -h : h); d.top_down = h < 0;
    d.bpp = rd16(bmi + 14);
    d.stride = (d.w * d.bpp / 8 + 3) & ~3u;
    d.bits = rt::heap_alloc(d.stride * d.h + 16, true);
    const uint32_t used = rd32(bmi + 32) ? rd32(bmi + 32) : (d.bpp <= 8 ? 1u << d.bpp : 0);
    if (d.bpp <= 8 && a[2] == 0) for (uint32_t i = 0; i < used && i < 256; ++i) d.ct[i] = rd32(bmi + 40 + 4 * i) & 0xFFFFFF;
    if (a[3]) wr32(a[3], d.bits);
    std::lock_guard lk(g_mu);
    const uint32_t hb = g_next; g_next += 4; g_dibs[hb] = d;
    return hb;
}
STDCALL(gdi32, SetDIBColorTable, 4) {
    std::lock_guard lk(g_mu);
    auto it = g_dcs.find(a[0]); if (it == g_dcs.end() || !g_dibs.count(it->second.bitmap)) return 0;
    Dib& d = g_dibs[it->second.bitmap];
    for (uint32_t i = 0; i < a[2] && a[1] + i < 256; ++i) d.ct[a[1] + i] = rd32(a[3] + 4 * i) & 0xFFFFFF;
    return a[2];
}
STDCALL(gdi32, StretchBlt, 11) { blit(a[0], int(a[1]), int(a[2]), int(a[3]), int(a[4]), a[5], int(a[6]), int(a[7]), int(a[8]), int(a[9])); return 1; }
STDCALL(gdi32, BitBlt, 9) { blit(a[0], int(a[1]), int(a[2]), int(a[3]), int(a[4]), a[5], int(a[6]), int(a[7]), int(a[3]), int(a[4])); return 1; }
STDCALL(gdi32, SetDIBitsToDevice, 12) { return 0; }
STDCALL(gdi32, GetDIBits, 7) { return 0; }

// StretchDIBits(hdc, xD,yD,wD,hD, xS,yS,wS,hS, bits, bmi, usage, rop): wrap the source in a temporary DIB and blit it.
STDCALL(gdi32, StretchDIBits, 13) {
    const uint32_t bmi = a[10];
    Dib d;
    d.w = rd32(bmi + 4); const int32_t h = int32_t(rd32(bmi + 8)); d.h = uint32_t(h < 0 ? -h : h); d.top_down = h < 0;
    d.bpp = rd16(bmi + 14); d.stride = (d.w * d.bpp / 8 + 3) & ~3u; d.bits = a[9];
    if (d.bpp <= 8) { const uint32_t used = rd32(bmi + 32) ? rd32(bmi + 32) : 1u << d.bpp; for (uint32_t i = 0; i < used && i < 256; ++i) d.ct[i] = rd32(bmi + 40 + 4 * i) & 0xFFFFFF; }
    uint32_t hb, hdc;
    { std::lock_guard lk(g_mu); hb = g_next; g_next += 8; hdc = hb + 4; g_dibs[hb] = d; g_dcs[hdc].bitmap = hb; }
    blit(a[0], int(a[1]), int(a[2]), int(a[3]), int(a[4]), hdc, int(a[5]), int(a[6]), int(a[7]), int(a[8]));
    { std::lock_guard lk(g_mu); g_dibs.erase(hb); g_dcs.erase(hdc); }
    return a[8];
}

// ---- text API ----
STDCALL(gdi32, AddFontResourceA, 1) { std::lock_guard lk(g_mu); g_added.push_back(vfs::host_path(a.str(0))); return 1; }
STDCALL(gdi32, CreateFontIndirectA, 1) {
    Font f; f.height = int(rd32(a[0])); f.bold = int(rd32(a[0] + 16)) >= 600; f.face = rt::host_str(a[0] + 28);
    std::lock_guard lk(g_mu); const uint32_t h = g_next; g_next += 4; g_fonts[h] = f; return h;
}
STDCALL(gdi32, SetTextColor, 2) { std::lock_guard lk(g_mu); auto it = g_dcs.find(a[0]); if (it == g_dcs.end()) return 0; const uint32_t old = it->second.text_rgb; it->second.text_rgb = a[1] & 0xFFFFFF; return old; }
STDCALL(gdi32, SetBkColor, 2) { std::lock_guard lk(g_mu); auto it = g_dcs.find(a[0]); if (it == g_dcs.end()) return 0; const uint32_t old = it->second.bk_rgb; it->second.bk_rgb = a[1] & 0xFFFFFF; return old; }
STDCALL(gdi32, SetBkMode, 2) { std::lock_guard lk(g_mu); auto it = g_dcs.find(a[0]); if (it == g_dcs.end()) return 0; const int old = it->second.bk_mode; it->second.bk_mode = int(a[1]); return uint32_t(old); }
STDCALL(gdi32, TextOutA, 5) { draw_text(a[0], int(a[1]), int(a[2]), reinterpret_cast<const char*>(rt::host_ptr(a[3])), int(a[4])); return 1; }
STDCALL(gdi32, GetTextExtentPoint32A, 4) {
    std::lock_guard lk(g_mu); const Metrics m = metrics_of(a[0]); const uint8_t* s = reinterpret_cast<const uint8_t*>(rt::host_ptr(a[1]));
    int w = 0; for (int i = 0; i < int(a[2]); ++i) w += advance_of(m, s[i]);
    wr32(a[3], uint32_t(w)); wr32(a[3] + 4, uint32_t(m.ascent + m.descent)); return 1;
}
// GetTextExtentExPointA(hdc, str, count, maxExtent, lpnFit, alpDx, lpSize): cumulative extents, how many characters fit in maxExtent
STDCALL(gdi32, GetTextExtentExPointA, 7) {
    std::lock_guard lk(g_mu); const Metrics m = metrics_of(a[0]); const uint8_t* s = reinterpret_cast<const uint8_t*>(rt::host_ptr(a[1]));
    int w = 0, fit = 0; const int count = int(a[2]), maxw = int(a[3]);
    for (int i = 0; i < count; ++i) { w += advance_of(m, s[i]); if (a[5]) wr32(a[5] + 4 * i, uint32_t(w)); if (w <= maxw || !a[3]) fit = i + 1; }
    if (a[4]) wr32(a[4], uint32_t(fit));
    if (a[6]) { wr32(a[6], uint32_t(w)); wr32(a[6] + 4, uint32_t(m.ascent + m.descent)); }
    return 1;
}
