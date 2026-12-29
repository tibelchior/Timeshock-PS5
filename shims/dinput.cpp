// DirectInput keyboard: the game reads flippers, plunger and menus with IDirectInputDevice::GetDeviceState (256 DIK bytes).
#include <cstring>
#include "shim.h"
#include "input.h"
using namespace shim;

namespace {
#define M(name, n) \
    static uint32_t name##_impl(X86* c, const shim::Args& a); \
    static void name(X86* c) { const shim::Args a{c}; c->eax = name##_impl(c, a); c->esp += 4 + 4 * (n); } \
    static uint32_t name##_impl([[maybe_unused]] X86* c, [[maybe_unused]] const shim::Args& a)
constexpr uint32_t OK = 0, E_NOINTERFACE_ = 0x80004002;
uint32_t g_di, g_kbd;
uint32_t make_object(std::initializer_list<recomp_fn> fns) {
    const uint32_t vt = rt::heap_alloc(uint32_t(fns.size()) * 4, true);
    uint32_t i = 0;
    for (recomp_fn f : fns) wr32(vt + 4 * i++, rt::alloc_thunk(f));
    const uint32_t obj = rt::heap_alloc(8, true);
    wr32(obj, vt);
    return obj;
}
M(d_QI, 3) { return E_NOINTERFACE_; }
M(ref, 1) { return 1; }
M(di_CreateDevice, 4) { wr32(a[2], g_kbd); return OK; }
M(di_EnumDevices, 5) { return OK; }
M(ok2, 2) { return OK; }
M(ok3, 3) { return OK; }
M(ok1, 1) { return OK; }
M(ok4, 4) { return OK; }
M(ok5, 5) { return OK; }
M(dev_GetDeviceState, 3) {
    uint8_t keys[256];
    input_dik_state(keys);
    std::memcpy(rt::host_ptr(a[2]), keys, a[1] < 256 ? a[1] : 256);
    return OK;
}
M(dev_GetDeviceData, 5) { if (a[3]) wr32(a[3], 0); return OK; }
}  // namespace

STDCALL(dinput, DirectInputCreateA, 4) {
    if (!g_di) {
        // IDirectInputA: QI AddRef Release CreateDevice EnumDevices GetDeviceStatus RunControlPanel Initialize
        g_di = make_object({d_QI, ref, ref, di_CreateDevice, di_EnumDevices, ok2, ok3, ok3});
        // IDirectInputDeviceA
        g_kbd = make_object({d_QI, ref, ref, ok2 /*GetCapabilities*/, ok4 /*EnumObjects*/, ok3 /*GetProperty*/, ok3 /*SetProperty*/,
                             ok1 /*Acquire*/, ok1 /*Unacquire*/, dev_GetDeviceState, dev_GetDeviceData, ok2 /*SetDataFormat*/,
                             ok2 /*SetEventNotification*/, ok3 /*SetCooperativeLevel*/, ok4 /*GetObjectInfo*/, ok2 /*GetDeviceInfo*/,
                             ok3 /*RunControlPanel*/, ok4 /*Initialize*/});
    }
    wr32(a[2], g_di);
    return OK;
}
