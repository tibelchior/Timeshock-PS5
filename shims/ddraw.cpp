// DirectDraw (v1/v2 era) over host memory. Surfaces live in guest memory so the game can Lock and
// draw into them directly; presenting the primary surface goes to platform::present_frame().
#include <cstring>
#include <vector>
#include "osk.h"
#include <cstdio>
#include <unistd.h>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <chrono>
#include <algorithm>
#include "platform.h"
#include "shim.h"
#include "input.h"
using namespace shim;

namespace {

struct Palette { uint32_t rgb[256] = {}; };
struct Surface {
    uint32_t guest = 0;       // COM object address
    uint32_t w = 0, h = 0, bpp = 8, pitch = 0, mem = 0;
    uint32_t caps = 0;
    bool primary = false;
    uint32_t back = 0;        // attached back buffer (COM address)
    std::shared_ptr<Palette> pal;
    bool key = false; uint32_t key_lo = 0, key_hi = 0;
    uint32_t masks[3] = {0xF800, 0x07E0, 0x001F};
};
std::mutex g_mu;
std::map<uint32_t, std::shared_ptr<Surface>> g_surfaces;
std::map<uint32_t, std::shared_ptr<Palette>> g_palettes;
uint32_t g_vt_dd[2], g_vt_surf, g_vt_pal, g_vt_clip;  // vtable guest addresses (dd: v1, v2)
uint32_t g_dd_obj[2];                       // singleton IDirectDraw / IDirectDraw2 objects
uint32_t g_dm_w = 640, g_dm_h = 480, g_dm_bpp = 8;
std::shared_ptr<Surface> g_primary;
int g_frames = 0;

std::shared_ptr<Surface> surf(uint32_t g) { std::lock_guard lk(g_mu); auto it = g_surfaces.find(g); return it == g_surfaces.end() ? nullptr : it->second; }
bool trace() { static const bool t = std::getenv("I76_TRACE_DDRAW"); return t; }

uint32_t new_obj(uint32_t vt) { const uint32_t o = rt::heap_alloc(8, true); wr32(o, vt); return o; }

void pace_mission() {  // frame meter: one log line every 10 s
    using clk = std::chrono::steady_clock;
    static auto last = clk::now(), window = clk::now();
    static double gap_max = 0;
    static int frames = 0;
    const auto now = clk::now();
    gap_max = std::max(gap_max, std::chrono::duration<double, std::milli>(now - last).count());
    last = now; ++frames;
    if (now - window >= std::chrono::seconds(10)) {
        rt::log("frames: %.1f fps, %.1f ms worst frame", frames / std::chrono::duration<double>(now - window).count(), gap_max);
        window = now; frames = 0; gap_max = 0;
    }
}

void present(Surface& s) {
    pace_mission();
    ++g_frames;
    if (trace()) rt::log("DD present #%d %ux%u bpp%u", g_frames, s.w, s.h, s.bpp);
    if (s.bpp == 16 && shim::osk_active()) {   // the initials keyboard goes over a copy of the frame
        static std::vector<uint16_t> over;
        over.resize(size_t(s.w) * s.h);
        for (uint32_t y = 0; y < s.h; ++y) std::memcpy(&over[size_t(y) * s.w], rt::host_ptr(s.mem + y * s.pitch), size_t(s.w) * 2);
        shim::osk_draw16(over.data(), int(s.w), int(s.h));
        platform::present_frame(reinterpret_cast<const uint8_t*>(over.data()), s.w, s.h, 16, s.w * 2, nullptr);
        return;
    }
    platform::present_frame(rt::host_ptr(s.mem), s.w, s.h, s.bpp, s.pitch, s.pal ? s.pal->rgb : nullptr);
}

// The game copies several rectangles to the primary surface per frame: show the result once per refresh. A screen that
// is drawn without waiting for the blank (loading) is still shown, at most 25 ms late.
Surface* g_dirty_primary = nullptr;
std::chrono::steady_clock::time_point g_shown;
void show() {
    if (!g_dirty_primary) return;
    present(*g_dirty_primary);
    g_dirty_primary = nullptr;
    g_shown = std::chrono::steady_clock::now();
}
void touched(Surface& s) {
    g_dirty_primary = &s;
    if (std::chrono::steady_clock::now() - g_shown > std::chrono::milliseconds(25)) show();
}

void fill_desc(const Surface& s, uint32_t d) {
    wr32(d + 4, 0x1 | 0x2 | 0x4 | 0x8 | 0x1000 | 0x800);
    wr32(d + 8, s.h); wr32(d + 12, s.w); wr32(d + 16, s.pitch); wr32(d + 36, s.mem);
    wr32(d + 72, 32); wr32(d + 76, s.bpp == 8 ? 0x20 | 0x4 : 0x40);  // PALETTEINDEXED8|RGB or RGB
    wr32(d + 84, s.bpp);
    wr32(d + 88, s.bpp == 8 ? 0 : s.masks[0]); wr32(d + 92, s.bpp == 8 ? 0 : s.masks[1]); wr32(d + 96, s.bpp == 8 ? 0 : s.masks[2]);
    wr32(d + 104, s.caps);
}

#define M(name, n) \
    static uint32_t name##_impl(X86* c, const shim::Args& a); \
    static void name(X86* c) { const shim::Args a{c}; const uint32_t r = name##_impl(c, a); if (trace()) rt::log("DD %s(%08X,%08X,%08X,%08X) = %08X", #name, a[0], a[1], a[2], a[3], r); c->eax = r; c->esp += 4 + 4 * (n); } \
    static uint32_t name##_impl([[maybe_unused]] X86* c, [[maybe_unused]] const shim::Args& a)

constexpr uint32_t DD_OK = 0, DDERR_GENERIC = 0x80004005, DDERR_UNSUPPORTED = 0x80004001, DDERR_SURFACELOST = 0x887601C2,
                   DDERR_NOTFOUND = 0x887600FF, E_NOINTERFACE = 0x80004002;

// ---- IDirectDraw ----
M(dd_QI, 3) {
    // IID_IDirectDraw2 = B3A6F3E0-2B43-11CF-A2DE-00AA00B93356
    const uint32_t iid = a[1];
    const bool v2 = rd32(iid) == 0xB3A6F3E0;
    if (rd32(iid) != 0x6C14DB80 && !v2 && rd32(iid) != 0x9C59509A) { rt::log("IDirectDraw::QueryInterface unknown IID %08X", rd32(iid)); return E_NOINTERFACE; }
    wr32(a[2], g_dd_obj[v2 ? 1 : 0]);
    return DD_OK;
}
M(dd_AddRef, 1) { return 1; }
M(dd_Release, 1) { return 0; }
M(dd_Compact, 1) { return DD_OK; }
M(dd_CreateClipper, 4) { wr32(a[2], new_obj(g_vt_clip)); return DD_OK; }
M(dd_CreatePalette, 5) {
    auto p = std::make_shared<Palette>();
    if (a[2]) for (int i = 0; i < 256; ++i) { const uint32_t e = rd32(a[2] + 4 * i); p->rgb[i] = ((e & 0xFF) << 16) | (e & 0xFF00) | ((e >> 16) & 0xFF); }
    const uint32_t o = new_obj(g_vt_pal);
    { std::lock_guard lk(g_mu); g_palettes[o] = p; }
    wr32(a[3], o);
    return DD_OK;
}
M(dd_CreateSurface, 4) {
    const uint32_t d = a[1];
    const uint32_t flags = rd32(d + 4), caps = (flags & 1) ? rd32(d + 104) : 0;
    auto s = std::make_shared<Surface>();
    s->caps = caps;
    s->primary = (caps & 0x200) != 0;
    if (s->primary) { s->w = g_dm_w; s->h = g_dm_h; s->bpp = g_dm_bpp; }
    else {
        s->w = (flags & 4) ? rd32(d + 12) : g_dm_w; s->h = (flags & 2) ? rd32(d + 8) : g_dm_h;
        s->bpp = (flags & 0x1000) && rd32(d + 72 + 4) & 0x40 ? rd32(d + 84) : (flags & 0x1000) && (rd32(d + 76) & 0x20) ? 8 : g_dm_bpp;
    }
    s->pitch = (s->w * s->bpp / 8 + 3) & ~3u;
    s->mem = rt::heap_alloc(s->pitch * s->h + 64, true);
    s->guest = new_obj(g_vt_surf);
    { std::lock_guard lk(g_mu); g_surfaces[s->guest] = s; }
    if (s->primary) {
        g_primary = s;
        if ((flags & 0x20) && rd32(d + 20) > 0) {  // complex flipping chain: one back buffer
            auto b = std::make_shared<Surface>(*s);
            b->primary = false; b->caps = 4 | 0x40 | 0x4000; b->mem = rt::heap_alloc(s->pitch * s->h + 64, true);
            b->guest = new_obj(g_vt_surf);
            { std::lock_guard lk(g_mu); g_surfaces[b->guest] = b; }
            s->back = b->guest;
            s->caps |= 0x4000;   // Timeshock takes a flipping mode only when it is in video memory
        }
    }
    if (trace()) rt::log("DD CreateSurface caps=%X flags=%X %ux%u bpp%u -> %08X%s", caps, flags, s->w, s->h, s->bpp, s->guest, s->back ? " (+back)" : "");
    wr32(a[2], s->guest);
    return DD_OK;
}
M(dd_DuplicateSurface, 3) { return DDERR_UNSUPPORTED; }
M(dd_EnumDisplayModes, 5) {
    // callback(LPDDSURFACEDESC, LPVOID): the 4:3 sizes the game has table art for
    const uint32_t desc = rt::heap_alloc(108, true);
    for (auto [w, h, bpp] : {std::tuple{640u, 480u, 8u}, {800u, 600u, 8u}, {1024u, 768u, 8u}, {1280u, 1024u, 8u}, {1600u, 1200u, 8u}, {640u, 480u, 16u}, {800u, 600u, 16u}, {1024u, 768u, 16u}, {1280u, 1024u, 16u}, {1600u, 1200u, 16u}}) {
        std::memset(rt::host_ptr(desc), 0, 108);
        wr32(desc, 108); wr32(desc + 4, 0x2 | 0x4 | 0x1000 | 0x8);
        wr32(desc + 8, h); wr32(desc + 12, w); wr32(desc + 72, 32); wr32(desc + 76, bpp == 8 ? 0x24 : 0x40); wr32(desc + 84, bpp);
        if (bpp == 16) { wr32(desc + 88, 0xF800); wr32(desc + 92, 0x07E0); wr32(desc + 96, 0x001F); }
        if (rt::invoke(c, a[4], {desc, a[3]}, true) == 0) break;
    }
    rt::heap_free(desc);
    return DD_OK;
}
M(dd_EnumSurfaces, 5) { return DD_OK; }
M(dd_FlipToGDISurface, 1) { return DD_OK; }
M(dd_GetCaps, 3) {
    for (uint32_t p : {a[1], a[2]})
        if (p) { const uint32_t sz = rd32(p); std::memset(rt::host_ptr(p), 0, sz); wr32(p, sz);
                 wr32(p + 4, 0x1 | 0x40); wr32(p + 8, 64 * 1024 * 1024); wr32(p + 12, 64 * 1024 * 1024); wr32(p + 16, 0x1 | 0x40 | 0x10000); }
    return DD_OK;
}
M(dd_GetDisplayMode, 2) {
    const uint32_t d = a[1];
    std::memset(rt::host_ptr(d), 0, 108); wr32(d, 108); wr32(d + 4, 0x2 | 0x4 | 0x8 | 0x1000);
    wr32(d + 8, g_dm_h); wr32(d + 12, g_dm_w); wr32(d + 72, 32); wr32(d + 84, g_dm_bpp);
    return DD_OK;
}
M(dd_GetFourCCCodes, 3) { if (a[1]) wr32(a[1], 0); return DD_OK; }
M(dd_GetGDISurface, 2) { return DDERR_NOTFOUND; }
M(dd_GetMonitorFrequency, 2) { wr32(a[1], 60); return DD_OK; }
M(dd_GetScanLine, 2) { wr32(a[1], 0); return DD_OK; }
M(dd_GetVerticalBlankStatus, 2) { wr32(a[1], 1); return DD_OK; }
M(dd_Initialize, 2) { return DD_OK; }
M(dd_RestoreDisplayMode, 1) { return DD_OK; }
M(dd_SetCooperativeLevel, 3) { if (trace()) rt::log("DD SetCooperativeLevel hwnd=%X flags=%X", a[1], a[2]); return DD_OK; }
M(dd_SetDisplayMode1, 4) { if (a[3] != 8 && a[3] != 16) return DDERR_UNSUPPORTED;   // surfaces are indexed or RGB565
    g_dm_w = a[1]; g_dm_h = a[2]; g_dm_bpp = a[3]; if (trace()) rt::log("DD SetDisplayMode %ux%ux%u", g_dm_w, g_dm_h, g_dm_bpp); return DD_OK; }
M(dd_SetDisplayMode2, 6) { if (a[3] != 8 && a[3] != 16) return DDERR_UNSUPPORTED;   // surfaces are indexed or RGB565
    g_dm_w = a[1]; g_dm_h = a[2]; g_dm_bpp = a[3]; if (trace()) rt::log("DD SetDisplayMode2 %ux%ux%u", g_dm_w, g_dm_h, g_dm_bpp); return DD_OK; }
// The game paces itself on the vertical blank: wait for the next 60 Hz boundary.
M(dd_WaitForVerticalBlank, 3) {
    show();
    using clk = std::chrono::steady_clock;
    static const auto t0 = clk::now();
    static constexpr std::chrono::nanoseconds kFrame(16'666'667);
    std::this_thread::sleep_until(t0 + ((clk::now() - t0) / kFrame + 1) * kFrame);
    return DD_OK;
}
M(dd_GetAvailableVidMem, 4) { if (a[2]) wr32(a[2], 64 * 1024 * 1024); if (a[3]) wr32(a[3], 64 * 1024 * 1024); return DD_OK; }

// ---- IDirectDrawSurface ----
M(s_QI, 3) { rt::log("IDirectDrawSurface::QueryInterface IID %08X", rd32(a[1])); wr32(a[2], a[0]); return DD_OK; }  // surface2/3 share the vtable prefix
M(s_AddRef, 1) { return 1; }
M(s_Release, 1) { return 0; }
M(s_AddAttachedSurface, 2) { return DD_OK; }
M(s_AddOverlayDirtyRect, 2) { return DDERR_UNSUPPORTED; }
// Where a copy reads from. The nudge shake moves the picture by copying a surface onto itself; DirectDraw handles the
// overlap, so such a copy reads from a snapshot taken before anything is written.
uint32_t blit_source(const Surface& src, const Surface& dst) {
    if (src.mem != dst.mem) return src.mem;
    static uint32_t snap = 0, size = 0;
    const uint32_t need = src.pitch * src.h;
    if (need > size) { if (snap) rt::heap_free(snap); snap = rt::heap_alloc(need, false); size = need; }
    std::memcpy(rt::host_ptr(snap), rt::host_ptr(src.mem), need);
    return snap;
}
M(s_Blt, 6) {
    auto d = surf(a[0]); if (!d) return DDERR_GENERIC;
    auto sr = a[2] ? surf(a[2]) : nullptr;
    const uint32_t flags = a[4], fx = a[5];  // (this, dstRect, src, srcRect, flags, fx)
    int dx = 0, dy = 0, dw = d->w, dh = d->h;
    if (a[1]) { dx = int32_t(rd32(a[1])); dy = int32_t(rd32(a[1] + 4)); dw = int32_t(rd32(a[1] + 8)) - dx; dh = int32_t(rd32(a[1] + 12)) - dy; }
    const uint32_t bytes = d->bpp / 8;
    if (flags & 0x400) {  // COLORFILL
        const uint32_t color = rd32(fx + 80);
        for (int y = 0; y < dh; ++y)
            for (int x = 0; x < dw; ++x) {
                uint32_t o = d->mem + (dy + y) * d->pitch + (dx + x) * bytes;
                if (bytes == 1) wr8(o, uint8_t(color)); else if (bytes == 2) wr16(o, uint16_t(color)); else wr32(o, color);
            }
        if (d->primary) touched(*d);
        return DD_OK;
    }
    if (!sr) return DDERR_GENERIC;
    int sx = 0, sy = 0, sw = sr->w, sh = sr->h;
    if (a[3]) { sx = int32_t(rd32(a[3])); sy = int32_t(rd32(a[3] + 4)); sw = int32_t(rd32(a[3] + 8)) - sx; sh = int32_t(rd32(a[3] + 12)) - sy; }
    const bool key = (flags & 0x8000) && sr->key;
    const uint32_t from = blit_source(*sr, *d);
    for (int y = 0; y < dh; ++y) {
        const int syy = sh == dh ? sy + y : sy + y * sh / dh;
        for (int x = 0; x < dw; ++x) {
            const int sxx = sw == dw ? sx + x : sx + x * sw / dw;
            uint32_t v;
            const uint32_t so = from + syy * sr->pitch + sxx * bytes;
            v = bytes == 1 ? rd8(so) : bytes == 2 ? rd16(so) : rd32(so);
            if (key && v >= sr->key_lo && v <= sr->key_hi) continue;
            uint32_t o = d->mem + (dy + y) * d->pitch + (dx + x) * bytes;
            if (bytes == 1) wr8(o, uint8_t(v)); else if (bytes == 2) wr16(o, uint16_t(v)); else wr32(o, v);
        }
    }
    if (d->primary) touched(*d);
    return DD_OK;
}
M(s_BltBatch, 4) { return DDERR_UNSUPPORTED; }
M(s_BltFast, 6) {
    auto d = surf(a[0]); auto sr = surf(a[3]); if (!d || !sr) return DDERR_GENERIC;
    int sx = 0, sy = 0, sw = sr->w, sh = sr->h;
    if (a[4]) { sx = int32_t(rd32(a[4])); sy = int32_t(rd32(a[4] + 4)); sw = int32_t(rd32(a[4] + 8)) - sx; sh = int32_t(rd32(a[4] + 12)) - sy; }
    const uint32_t bytes = d->bpp / 8;
    const bool key = (a[5] & 0x2) && sr->key;
    const uint32_t from = blit_source(*sr, *d);
    for (int y = 0; y < sh; ++y) for (int x = 0; x < sw; ++x) {
        const uint32_t so = from + (sy + y) * sr->pitch + (sx + x) * bytes;
        const uint32_t v = bytes == 1 ? rd8(so) : bytes == 2 ? rd16(so) : rd32(so);
        if (key && v >= sr->key_lo && v <= sr->key_hi) continue;
        const uint32_t o = d->mem + (a[2] + y) * d->pitch + (a[1] + x) * bytes;
        if (bytes == 1) wr8(o, uint8_t(v)); else if (bytes == 2) wr16(o, uint16_t(v)); else wr32(o, v);
    }
    if (d->primary) touched(*d);
    return DD_OK;
}
M(s_DeleteAttachedSurface, 3) { return DD_OK; }
M(s_EnumAttachedSurfaces, 3) { return DD_OK; }
M(s_EnumOverlayZOrders, 4) { return DD_OK; }
M(s_Flip, 3) {
    auto s = surf(a[0]); if (!s) return DDERR_GENERIC;
    if (s->back) {  // swap the memory of primary and back buffer
        auto b = surf(s->back);
        std::swap(s->mem, b->mem);
    }
    present(*s);
    return DD_OK;
}
M(s_GetAttachedSurface, 3) {
    auto s = surf(a[0]);
    if (s && s->back) { wr32(a[2], s->back); return DD_OK; }
    return DDERR_NOTFOUND;
}
M(s_GetBltStatus, 2) { return DD_OK; }
M(s_GetCaps, 2) { wr32(a[1] , surf(a[0]) ? surf(a[0])->caps : 0); return DD_OK; }
M(s_GetClipper, 2) { return DDERR_NOTFOUND; }
M(s_GetColorKey, 3) { return DDERR_UNSUPPORTED; }
M(s_GetDC, 2) { return DDERR_UNSUPPORTED; }
M(s_GetFlipStatus, 2) { return DD_OK; }
M(s_GetOverlayPosition, 3) { return DDERR_UNSUPPORTED; }
M(s_GetPalette, 2) { return DDERR_NOTFOUND; }
M(s_GetPixelFormat, 2) {
    auto s = surf(a[0]); if (!s) return DDERR_GENERIC;
    const uint32_t p = a[1]; std::memset(rt::host_ptr(p), 0, 32); wr32(p, 32);
    wr32(p + 4, s->bpp == 8 ? 0x24 : 0x40); wr32(p + 12, s->bpp);
    if (s->bpp != 8) { wr32(p + 16, s->masks[0]); wr32(p + 20, s->masks[1]); wr32(p + 24, s->masks[2]); }
    return DD_OK;
}
M(s_GetSurfaceDesc, 2) { auto s = surf(a[0]); if (!s) return DDERR_GENERIC; std::memset(rt::host_ptr(a[1]), 0, 108); wr32(a[1], 108); fill_desc(*s, a[1]); return DD_OK; }
M(s_Initialize, 3) { return DD_OK; }
M(s_IsLost, 1) { return DD_OK; }
M(s_Lock, 5) {
    auto s = surf(a[0]); if (!s) return DDERR_GENERIC;
    std::memset(rt::host_ptr(a[2]), 0, 108); wr32(a[2], 108);
    fill_desc(*s, a[2]);
    if (a[1]) { const uint32_t x = rd32(a[1]), y = rd32(a[1] + 4); wr32(a[2] + 36, s->mem + y * s->pitch + x * (s->bpp / 8)); }
    return DD_OK;
}
M(s_ReleaseDC, 2) { return DD_OK; }
M(s_Restore, 1) { return DD_OK; }
M(s_SetClipper, 2) { return DD_OK; }
M(s_SetColorKey, 3) {
    auto s = surf(a[0]); if (!s) return DDERR_GENERIC;
    s->key = true; s->key_lo = a[2] ? rd32(a[2]) : 0; s->key_hi = a[2] ? rd32(a[2] + 4) : 0;
    return DD_OK;
}
M(s_SetOverlayPosition, 3) { return DDERR_UNSUPPORTED; }
M(s_SetPalette, 2) {
    auto s = surf(a[0]); if (!s) return DDERR_GENERIC;
    std::lock_guard lk(g_mu);
    auto it = g_palettes.find(a[1]);
    s->pal = it == g_palettes.end() ? nullptr : it->second;
    return DD_OK;
}
M(s_Unlock, 2) { auto s = surf(a[0]); if (s && s->primary) touched(*s); return DD_OK; }
M(s_UpdateOverlay, 6) { return DDERR_UNSUPPORTED; }
M(s_UpdateOverlayDisplay, 2) { return DDERR_UNSUPPORTED; }
M(s_UpdateOverlayZOrder, 3) { return DDERR_UNSUPPORTED; }
M(s_GetDDInterface, 2) { wr32(a[1], g_dd_obj[1]); return DD_OK; }
M(s_PageLock, 2) { return DD_OK; }
M(s_PageUnlock, 2) { return DD_OK; }

// ---- IDirectDrawPalette ----
M(p_QI, 3) { return E_NOINTERFACE; }
M(p_AddRef, 1) { return 1; }
M(p_Release, 1) { return 0; }
M(p_GetCaps, 2) { wr32(a[1], 0x4 | 0x40); return DD_OK; }
M(p_GetEntries, 5) {
    std::lock_guard lk(g_mu); auto p = g_palettes[a[0]];
    for (uint32_t i = 0; i < a[3]; ++i) { const uint32_t v = p->rgb[a[2] + i]; wr32(a[4] + 4 * i, ((v >> 16) & 0xFF) | (v & 0xFF00) | ((v & 0xFF) << 16)); }
    return DD_OK;
}
M(p_Initialize, 4) { return DD_OK; }
M(p_SetEntries, 5) {
    std::lock_guard lk(g_mu); auto p = g_palettes[a[0]];
    for (uint32_t i = 0; i < a[3]; ++i) { const uint32_t e = rd32(a[4] + 4 * i); p->rgb[a[2] + i] = ((e & 0xFF) << 16) | (e & 0xFF00) | ((e >> 16) & 0xFF); }
    return DD_OK;
}

M(k_QI, 3) { return E_NOINTERFACE; }
M(k_AddRef, 1) { return 1; }
M(k_Release, 1) { return 0; }
M(k_GetClipList, 4) { return DDERR_UNSUPPORTED; }
M(k_GetHWnd, 2) { wr32(a[1], 0x10010); return DD_OK; }
M(k_Initialize, 3) { return DD_OK; }
M(k_IsClipListChanged, 2) { wr32(a[1], 0); return DD_OK; }
M(k_SetClipList, 3) { return DD_OK; }
M(k_SetHWnd, 3) { return DD_OK; }

uint32_t make_vtable(std::initializer_list<recomp_fn> fns) {
    const uint32_t vt = rt::heap_alloc(uint32_t(fns.size()) * 4, true);
    uint32_t i = 0;
    for (recomp_fn f : fns) wr32(vt + 4 * i++, rt::alloc_thunk(f));
    return vt;
}
void ensure_init() {
    if (g_vt_surf) return;
    auto dd = [&](recomp_fn setmode) {
        return make_vtable({dd_QI, dd_AddRef, dd_Release, dd_Compact, dd_CreateClipper, dd_CreatePalette, dd_CreateSurface, dd_DuplicateSurface,
                            dd_EnumDisplayModes, dd_EnumSurfaces, dd_FlipToGDISurface, dd_GetCaps, dd_GetDisplayMode, dd_GetFourCCCodes,
                            dd_GetGDISurface, dd_GetMonitorFrequency, dd_GetScanLine, dd_GetVerticalBlankStatus, dd_Initialize,
                            dd_RestoreDisplayMode, dd_SetCooperativeLevel, setmode, dd_WaitForVerticalBlank, dd_GetAvailableVidMem});
    };
    g_vt_dd[0] = dd(dd_SetDisplayMode1);
    g_vt_dd[1] = dd(dd_SetDisplayMode2);
    g_vt_surf = make_vtable({s_QI, s_AddRef, s_Release, s_AddAttachedSurface, s_AddOverlayDirtyRect, s_Blt, s_BltBatch, s_BltFast,
                             s_DeleteAttachedSurface, s_EnumAttachedSurfaces, s_EnumOverlayZOrders, s_Flip, s_GetAttachedSurface,
                             s_GetBltStatus, s_GetCaps, s_GetClipper, s_GetColorKey, s_GetDC, s_GetFlipStatus, s_GetOverlayPosition,
                             s_GetPalette, s_GetPixelFormat, s_GetSurfaceDesc, s_Initialize, s_IsLost, s_Lock, s_ReleaseDC, s_Restore,
                             s_SetClipper, s_SetColorKey, s_SetOverlayPosition, s_SetPalette, s_Unlock, s_UpdateOverlay,
                             s_UpdateOverlayDisplay, s_UpdateOverlayZOrder, s_GetDDInterface, s_PageLock, s_PageUnlock});
    g_vt_pal = make_vtable({p_QI, p_AddRef, p_Release, p_GetCaps, p_GetEntries, p_Initialize, p_SetEntries});
    g_vt_clip = make_vtable({k_QI, k_AddRef, k_Release, k_GetClipList, k_GetHWnd, k_Initialize, k_IsClipListChanged, k_SetClipList, k_SetHWnd});
    g_dd_obj[0] = new_obj(g_vt_dd[0]);
    g_dd_obj[1] = new_obj(g_vt_dd[1]);
}
}  // namespace

void shim::screen_size(int* w, int* h) { *w = int(g_dm_w); *h = int(g_dm_h); }

STDCALL(ddraw, DirectDrawCreate, 3) {
    ensure_init();
    if (trace()) rt::log("DirectDrawCreate");
    wr32(a[1], g_dd_obj[0]);
    return 0;
}

namespace shim { void pace_frame() { pace_mission(); } }
