// Host replacements for functions of WINBALL.EXE (listed in config/hooks_ts.txt).
#include "shim.h"

// "Are the screen modes already known?" The built-in settings say yes, yet hold no flipping mode, so the game would refuse
// 640x480 on a fresh install. Saying no makes it test every mode at start, which takes no time here.
extern "C" void f_00454B18(X86* c) {
    c->eax = 0;
    c->esp += 4;
}

// The game's built-in settings (used while there is no wgame.cfg) are 640x480 in 256 colours at middle detail. Here they
// are raised to the top of the Graphics menu. 32-bit colour is not offered by this port, so the most is 15-bit.
extern "C" void f_00454A84_orig(X86* c);
extern "C" void f_00454A84(X86* c) {
    f_00454A84_orig(c);
    wr32(0x4A379C, 11);   // screen mode 1600x1200x15 (entry 11 of the mode table at 0x47967C)
    wr32(0x4A37A4, 1);    // the second of the two variants of that colour depth
    wr32(0x4A3840, 4);    // detail, 0..4
    wr32(0x4A383C, 4);    // dot matrix setting, 0..4
    wr32(0x4A385C, 3);    // dot matrix setting, 0..3
}
