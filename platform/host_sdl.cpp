// Host window + input (SDL3). Presents the game's frames letterboxed 4:3 and feeds mouse/keyboard state.
#include <SDL3/SDL.h>

#include <cstring>
#include <mutex>
#include <vector>

#include "input.h"
#include "platform.h"

namespace platform {
namespace {
std::mutex g_mu;
std::vector<uint32_t> g_frame;
uint32_t g_w = 0, g_h = 0;
bool g_dirty = false;

int vk_from(SDL_Keycode k, SDL_Scancode sc) {
    if (k >= 'a' && k <= 'z') return k - 'a' + 'A';
    if (k >= '0' && k <= '9') return int(k);
    if (k >= SDLK_F1 && k <= SDLK_F12) return 0x70 + int(k - SDLK_F1);
    switch (sc) {
        case SDL_SCANCODE_ESCAPE: return 0x1B; case SDL_SCANCODE_RETURN: return 0x0D; case SDL_SCANCODE_SPACE: return 0x20;
        case SDL_SCANCODE_TAB: return 0x09; case SDL_SCANCODE_BACKSPACE: return 0x08; case SDL_SCANCODE_LSHIFT: case SDL_SCANCODE_RSHIFT: return 0x10;
        case SDL_SCANCODE_LCTRL: case SDL_SCANCODE_RCTRL: return 0x11; case SDL_SCANCODE_LALT: case SDL_SCANCODE_RALT: return 0x12;
        case SDL_SCANCODE_LEFT: return 0x25; case SDL_SCANCODE_UP: return 0x26; case SDL_SCANCODE_RIGHT: return 0x27; case SDL_SCANCODE_DOWN: return 0x28;
        case SDL_SCANCODE_INSERT: return 0x2D; case SDL_SCANCODE_DELETE: return 0x2E; case SDL_SCANCODE_HOME: return 0x24; case SDL_SCANCODE_END: return 0x23;
        case SDL_SCANCODE_PAGEUP: return 0x21; case SDL_SCANCODE_PAGEDOWN: return 0x22;
        case SDL_SCANCODE_MINUS: return 0xBD; case SDL_SCANCODE_EQUALS: return 0xBB; case SDL_SCANCODE_COMMA: return 0xBC; case SDL_SCANCODE_PERIOD: return 0xBE;
        case SDL_SCANCODE_SLASH: return 0xBF; case SDL_SCANCODE_SEMICOLON: return 0xBA; case SDL_SCANCODE_APOSTROPHE: return 0xDE;
        case SDL_SCANCODE_LEFTBRACKET: return 0xDB; case SDL_SCANCODE_RIGHTBRACKET: return 0xDD; case SDL_SCANCODE_BACKSLASH: return 0xDC; case SDL_SCANCODE_GRAVE: return 0xC0;
        default: break;
    }
    return 0;
}
}  // namespace

void dump_frame(const uint8_t*, uint32_t, uint32_t, uint32_t, uint32_t, const uint32_t*);
void present_frame(const uint8_t* px, uint32_t w, uint32_t h, uint32_t bpp, uint32_t pitch, const uint32_t* pal) {
    dump_frame(px, w, h, bpp, pitch, pal);
    std::lock_guard lk(g_mu);
    if (w != g_w || h != g_h) { g_w = w; g_h = h; g_frame.assign(size_t(w) * h, 0); }
    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t* row = px + size_t(y) * pitch;
        uint32_t* out = &g_frame[size_t(y) * w];
        if (bpp == 8) for (uint32_t x = 0; x < w; ++x) out[x] = pal ? pal[row[x]] : row[x] * 0x010101u;
        else if (bpp == 16) for (uint32_t x = 0; x < w; ++x) { const uint16_t v = reinterpret_cast<const uint16_t*>(row)[x]; out[x] = ((v >> 11) * 255 / 31) << 16 | (((v >> 5) & 63) * 255 / 63) << 8 | ((v & 31) * 255 / 31); }
        else std::memcpy(out, row, size_t(w) * 4);
    }
    g_dirty = true;
}

bool run_main_loop(bool (*guest_done)()) {
    if (!SDL_Init(SDL_INIT_VIDEO)) return false;
    SDL_Window* win = SDL_CreateWindow("Interstate '76", 1280, 960, SDL_WINDOW_RESIZABLE);
    SDL_Renderer* ren = win ? SDL_CreateRenderer(win, nullptr) : nullptr;
    if (!ren) return false;
    SDL_SetRenderVSync(ren, 1);
    SDL_SetRenderLogicalPresentation(ren, 640, 480, SDL_LOGICAL_PRESENTATION_LETTERBOX);
    SDL_Texture* tex = nullptr;
    uint32_t tw = 0, th = 0;
    shim::input_activate(true);
    while (!guest_done()) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            switch (e.type) {
                case SDL_EVENT_QUIT: case SDL_EVENT_WINDOW_CLOSE_REQUESTED: shim::input_key(0x1B, true, false); shim::input_key(0x1B, false, false); break;
                case SDL_EVENT_MOUSE_MOTION: {
                    float x = e.motion.x, y = e.motion.y;
                    SDL_RenderCoordinatesFromWindow(ren, x, y, &x, &y);
                    shim::input_mouse_move(int(x), int(y));
                    break;
                }
                case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP: {
                    const int vk = e.button.button == SDL_BUTTON_LEFT ? 1 : e.button.button == SDL_BUTTON_RIGHT ? 2 : 4;
                    shim::input_button(vk, e.type == SDL_EVENT_MOUSE_BUTTON_DOWN);
                    break;
                }
                case SDL_EVENT_KEY_DOWN: case SDL_EVENT_KEY_UP: {
                    const int vk = vk_from(e.key.key, e.key.scancode);
                    if (vk) shim::input_key(vk, e.type == SDL_EVENT_KEY_DOWN, e.key.repeat);
                    break;
                }
                case SDL_EVENT_TEXT_INPUT: for (const char* c = e.text.text; *c; ++c) shim::input_char((unsigned char)*c); break;
                default: break;
            }
        }
        {
            std::lock_guard lk(g_mu);
            if (g_dirty && g_w) {
                if (!tex || tw != g_w || th != g_h) {
                    if (tex) SDL_DestroyTexture(tex);
                    tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_XRGB8888, SDL_TEXTUREACCESS_STREAMING, int(g_w), int(g_h));
                    SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_LINEAR);
                    tw = g_w; th = g_h;
                    SDL_SetRenderLogicalPresentation(ren, int(g_w), int(g_h), SDL_LOGICAL_PRESENTATION_LETTERBOX);
                }
                SDL_UpdateTexture(tex, nullptr, g_frame.data(), int(g_w * 4));
                g_dirty = false;
            }
        }
        SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
        SDL_RenderClear(ren);
        if (tex) SDL_RenderTexture(ren, tex, nullptr, nullptr);
        SDL_RenderPresent(ren);
    }
    return true;
}
}  // namespace platform
