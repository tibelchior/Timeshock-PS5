// Host-fed input state, read by the user32 shims (GetCursorPos/GetAsyncKeyState/GetKeyState).
#pragma once
#include <cstdint>
#include <string>
namespace shim {
void input_mouse_move(int x, int y);               // client coordinates of the 640x480 game screen
void input_button(int vk, bool down);              // VK_LBUTTON=1, VK_RBUTTON=2, VK_MBUTTON=4
void input_key(int vk, bool down, bool repeat);    // Windows virtual-key code
void input_dik_state(uint8_t out[256]);           // DirectInput keyboard state (DIK codes)
void input_char(int ch);                           // WM_CHAR
void input_activate(bool active);
bool input_down(int vk);
void input_warp(int x, int y);               // SetCursorPos: no message
void input_cursor(int* x, int* y);
void input_stats(int* x, int* y, uint32_t* moves, uint32_t* warps, uint32_t* polls, uint32_t* buttons);  // counters since the last call (diagnostics)
void input_pad_axes(int x, int y, int id = 0);                 // left stick for the game's joystick1 (0..65535, centre 32767, up/left = 0)
void pad_axes(int* x, int* y, int id = 0);
void input_pad_buttons(uint32_t mask, int id = 0);             // joystick buttons: bit0 = JOY_BUTTON1 ... bit31
uint32_t pad_buttons(int id = 0);
void screen_size(int* w, int* h);                  // the game's display mode (ddraw), for the menu cursor
}  // namespace shim
