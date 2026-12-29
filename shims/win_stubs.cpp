// Win32 APIs the 1997 binaries use that need no real behaviour on a console: constants or no-ops.
#include <chrono>
#include <map>
#include <mutex>
#include <cstdio>
#include "shim.h"
#include "input.h"
#include "vfs.h"
#include "guest_printf.h"
using namespace shim;

#define STUB(dll, name, nargs, val) STDCALL(dll, name, nargs) { return (val); }

// kernel32
STUB(kernel32, SetPriorityClass, 2, 1)
STUB(kernel32, HeapCompact, 2, 0x10000)
STUB(kernel32, HeapValidate, 3, 1)
STUB(kernel32, HeapLock, 1, 1)
STUB(kernel32, HeapUnlock, 1, 1)
STUB(kernel32, HeapWalk, 2, 0)
STUB(kernel32, GetSystemDefaultLCID, 0, 0x409)
STUB(kernel32, DisableThreadLibraryCalls, 1, 1)
STUB(kernel32, SetErrorMode, 1, 0)
STUB(kernel32, IsBadReadPtr, 2, 0)
STUB(kernel32, IsBadWritePtr, 2, 0)
STUB(kernel32, IsBadCodePtr, 1, 0)
STUB(kernel32, GetLogicalDrives, 0, 0x4)  // C:
STDCALL(kernel32, GetLogicalDriveStringsA, 2) { return copy_out(a[1], a[0], "C:\\") + 4 > 0 ? 3 : 0; }
STDCALL(kernel32, GetVolumeInformationA, 8) {
    if (a[1]) copy_out(a[1], a[2], "Timeshock!");  // the CD check compares the label
    if (a[3]) wr32(a[3], 0x1976);
    if (a[4]) wr32(a[4], 255);
    if (a[5]) wr32(a[5], 0x3);
    if (a[6]) copy_out(a[6], a[7], "NTFS");
    return 1;
}
STDCALL(kernel32, lstrcpyA, 2) { std::strcpy((char*)rt::host_ptr(a[0]), a.str(1)); return a[0]; }
STDCALL(kernel32, lstrcatA, 2) { std::strcat((char*)rt::host_ptr(a[0]), a.str(1)); return a[0]; }
STDCALL(kernel32, LoadModule, 2) { return 0; }

// user32
STDCALL(user32, SetCursorPos, 2) { input_warp(int(a[0]), int(a[1])); return 1; }
STUB(user32, SetCursor, 1, 0)
STUB(user32, GetFocus, 0, 0x10010)
STUB(user32, SetMenu, 2, 1)
STUB(user32, ValidateRect, 2, 1)
STUB(user32, FindWindowA, 2, 0)
STUB(user32, GetKeyboardType, 1, 4)
STDCALL(user32, GetKeyState, 1) { return input_down(int(a[0])) ? 0x8000 : 0; }
STDCALL(user32, GetAsyncKeyState, 1) { return input_down(int(a[0])) ? 0x8000 : 0; }
STUB(user32, WaitMessage, 0, 1)
STUB(user32, EndDialog, 2, 1)
STUB(user32, DialogBoxParamA, 5, 0)
STUB(user32, SetDlgItemTextA, 3, 1)
STUB(user32, GetDlgItem, 2, 0)
STUB(user32, GetDlgItemTextA, 4, 0)
STUB(user32, SendDlgItemMessageA, 5, 0)
STUB(user32, LoadCursorFromFileA, 1, 0)
STDCALL(user32, GetCursorPos, 1) { int x, y; input_cursor(&x, &y); wr32(a[0], uint32_t(x)); wr32(a[0] + 4, uint32_t(y)); return 1; }
STDCALL(user32, ScreenToClient, 2) { return 1; }
STDCALL(user32, ClientToScreen, 2) { return 1; }
STDCALL(user32, wvsprintfA, 3) {
    const std::string s = guest_format(a.str(1), a[2]);
    std::memcpy(rt::host_ptr(a[0]), s.c_str(), s.size() + 1);
    return uint32_t(s.size());
}

// gdi32 (palette/font/text drawing: the game draws through DirectDraw)
STUB(gdi32, GdiFlush, 0, 1)
STUB(gdi32, Rectangle, 5, 1)
STUB(gdi32, SetMapperFlags, 2, 0)
STUB(gdi32, CreatePalette, 1, 0x20001)
STUB(gdi32, SetPaletteEntries, 4, 0)
STUB(gdi32, SelectPalette, 3, 0)
STUB(gdi32, RealizePalette, 1, 0)
STUB(gdi32, GetSystemPaletteEntries, 4, 0)
STUB(gdi32, SetSystemPaletteUse, 2, 1)
STUB(gdi32, RemoveFontResourceA, 1, 1)
STUB(gdi32, CreateScalableFontResourceA, 4, 0)
STDCALL(gdi32, GetDeviceCaps, 2) {
    switch (a[1]) { case 12: return 32; case 14: return 1; case 8: return 640; case 10: return 480; case 24: return 256 ; default: return 0; }
}

// winmm (timers)
// One joystick (id 0) fed by the pad's left stick: steer and throttle are the game's joystick1 axes (kit input.map). Buttons go through keys.
static uint32_t joy_caps(uint32_t id, uint32_t caps) {
    if (id > 1) return 165;  // JOYERR_PARMS
    for (uint32_t i = 0; i < 404; i += 4) wr32(caps + i, 0);
    wr16(caps, 0x45); wr16(caps + 2, 0x76);
    const char* n = "PS5 Pad"; for (int i = 0; n[i]; ++i) wr8(caps + 4 + i, uint8_t(n[i]));
    wr32(caps + 36, 0); wr32(caps + 40, 65535); wr32(caps + 44, 0); wr32(caps + 48, 65535);   // X, Y range
    wr32(caps + 52, 0); wr32(caps + 56, 65535);                                               // Z
    wr32(caps + 60, 8);                                                                        // buttons
    wr32(caps + 100, 6); wr32(caps + 104, 2); wr32(caps + 108, 32);                            // max axes, axes, max buttons
    return 0;
}
static uint32_t joy_pos_ex(uint32_t id, uint32_t info) {
    if (id > 1) return 165;
    int x, y; shim::pad_axes(&x, &y, int(id));
    const uint32_t flags = rd32(info + 4);
    if (flags & 0x1) wr32(info + 8, uint32_t(x));
    if (flags & 0x2) wr32(info + 12, uint32_t(y));
    if (flags & 0x4) wr32(info + 16, 32767);
    if (flags & 0x8) wr32(info + 20, 32767);
    if (flags & 0x10) wr32(info + 24, 32767);
    if (flags & 0x20) wr32(info + 28, 32767);
    if (flags & 0x80) wr32(info + 32, shim::pad_buttons(int(id)));   // dwButtons
    if (flags & 0x100) wr32(info + 36, shim::pad_buttons(int(id)) ? 1 : 0);  // dwButtonNumber (approx.)
    if (flags & 0x40) wr32(info + 40, 65535);      // POV centred
    return 0;
}
STDCALL(winmm, joyGetNumDevs, 0) { return 2; }
STDCALL(winmm, joyGetDevCapsA, 3) { return joy_caps(a[0], a[1]); }
STDCALL(winmm, joyGetPosEx, 2) { return joy_pos_ex(a[0], a[1]); }
STDCALL(winmm, joyGetPos, 2) {
    if (a[0] > 1) return 165;
    int x, y; shim::pad_axes(&x, &y, int(a[0]));
    wr32(a[1], uint32_t(x)); wr32(a[1] + 4, uint32_t(y)); wr32(a[1] + 8, 32767); wr32(a[1] + 12, shim::pad_buttons(int(a[0])));  // JOYINFO: x, y, z, buttons
    return 0;
}
STUB(winmm, timeBeginPeriod, 1, 0)
STUB(winmm, timeEndPeriod, 1, 0)

// win32.dll: the GOG wrapper for the game's MCI/aux/joystick/timer calls (CD audio: shims/sound.cpp).
STDCALL(win32, timeGetTime, 0) {
    using namespace std::chrono;
    return shim::guest_ms();
}
STDCALL(win32, joyGetNumDevs, 0) { return 1; }
STDCALL(win32, joyGetDevCapsA, 3) { return joy_caps(a[0], a[1]); }
STDCALL(win32, joyGetPosEx, 2) { return joy_pos_ex(a[0], a[1]); }

// anetdll (DirectPlay-style networking): reports failure so the shell offers no multiplayer.
#define NET(name, n) STDCALL(anetdll, name, n) { return uint32_t(-1); }
NET(dpSend, 7) NET(dpEnumGroups, 4) NET(dpEnumPlayers, 4) NET(dpGetPlayerName, 4) NET(dpReceive, 7) NET(dpAddPlayerToGroup, 3)
NET(dpEnumGroupPlayers, 4) NET(dpDestroyPlayer, 2) NET(dpGetPlayerData, 5) NET(dpSetPlayerData, 5) NET(dpCreateGroup, 4)
NET(dpEnumTransports, 4) NET(dp_enableDebugPrint, 1) NET(dpCreate, 4) NET(dpGetSessionDesc, 3) NET(dpEnumSessions, 5)
NET(dpFreeze, 1) NET(dpSetGameServer, 2) NET(dpDestroy, 1) NET(dpOpen, 3) NET(dpClose, 1) NET(dpCreatePlayer, 4)

// misc
STUB(imm32, ImmAssociateContext, 2, 0)
STUB(ole32, CoInitialize, 1, 0)
STUB(ole32, CoUninitialize, 0, 0)
STDCALL(ddraw, DirectDrawEnumerateA, 2) { return 0; }

// more winmm / kernel32
STDCALL(winmm, timeGetTime, 0) {
    using namespace std::chrono;
    return shim::guest_ms();
}
// MCI: the game's CD check opens "cdaudio" (needs media present + a track list), its intro .avi is an MCI avivideo device, and
// its music plays through MCI too. Devices get unique ids; only the movie finishes at once (MM_MCINOTIFY), audio plays "forever"
// (no sound yet: TODO decode the wav/CD music) so the game's play-next-track loop does not spin.
STDCALL(winmm, mciSendStringA, 4) { return 263; }
STDCALL(kernel32, GetFileTime, 4) { for (int i = 1; i <= 3; ++i) if (a[i]) { wr32(a[i], 0xD53E8000); wr32(a[i] + 4, 0x01BF53EB); } return 1; }
STDCALL(kernel32, CopyFileA, 3) {
    FILE* in = std::fopen(vfs::host_path(vfs::full_path(a.str(0))).c_str(), "rb");
    if (!in) { set_last_error(ERROR_FILE_NOT_FOUND); return 0; }
    FILE* out = std::fopen(vfs::host_path(vfs::full_path(a.str(1))).c_str(), "wb");
    if (!out) { std::fclose(in); set_last_error(ERROR_ACCESS_DENIED); return 0; }
    char buf[8192]; size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, in)) > 0) std::fwrite(buf, 1, n, out);
    std::fclose(in); std::fclose(out);
    return 1;
}

// support for the lifted SMACKW32.DLL: no wave device / timer events (it falls back to polling), minimal window queries
STUB(gdi32, CreateCompatibleBitmap, 3, 0x20003)
STUB(gdi32, GetNearestPaletteIndex, 2, 0)
STUB(gdi32, GetSystemPaletteUse, 1, 1)
STUB(gdi32, SetStretchBltMode, 2, 1)
STUB(user32, CallWindowProcA, 5, 0)
STUB(user32, GetActiveWindow, 0, 0x10010)
STUB(user32, GetClassInfoA, 3, 0)
STUB(user32, GetTopWindow, 1, 0x10010)
STUB(user32, GetWindowThreadProcessId, 2, 1)
STUB(user32, GetWindow, 2, 0)
STUB(user32, InvalidateRect, 3, 1)
STUB(user32, IsWindow, 1, 1)
STUB(user32, LoadStringA, 4, 0)
