// On-screen keyboard for the high-score initials (after the UT99 port's, cut down to what the game accepts).
#pragma once
#include <cstdint>
namespace shim {
bool osk_active();
void osk_vk(int vk);                                  // a key pressed while it is open (the game does not see it)
void osk_draw16(uint16_t* pixels, int w, int h);      // over an RGB565 frame
}
