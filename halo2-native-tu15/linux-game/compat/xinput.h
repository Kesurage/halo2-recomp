/* xinput.h for the Linux game: no XInput there, every pad comes from SDL3 (overrides/xinput_device.c with
 * RECOMP_PADS_XINPUT unset, its default). The toolkit's win32_compat.h already has XINPUT_GAMEPAD, XINPUT_STATE,
 * the button bits and a XInputGetState that finds no pad; this adds the rest the override names. */
#ifndef H2_LINUX_XINPUT_H
#define H2_LINUX_XINPUT_H
#include <windows.h>

#define XUSER_MAX_COUNT 4
#define XINPUT_DEVTYPE_GAMEPAD 0x01
#define XINPUT_DEVSUBTYPE_GAMEPAD 0x01
#ifndef ERROR_DEVICE_NOT_CONNECTED
#define ERROR_DEVICE_NOT_CONNECTED 1167
#endif

typedef struct { WORD wLeftMotorSpeed, wRightMotorSpeed; } XINPUT_VIBRATION;
typedef struct { BYTE Type, SubType; WORD Flags; XINPUT_GAMEPAD Gamepad; XINPUT_VIBRATION Vibration; } XINPUT_CAPABILITIES;

static inline DWORD XInputSetState(DWORD i, XINPUT_VIBRATION *v) { (void)i; (void)v; return ERROR_DEVICE_NOT_CONNECTED; }
static inline DWORD XInputGetCapabilities(DWORD i, DWORD f, XINPUT_CAPABILITIES *c)
{ (void)i; (void)f; (void)c; return ERROR_DEVICE_NOT_CONNECTED; }
#endif
