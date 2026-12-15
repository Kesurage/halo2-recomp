/* pad_stubs.c - what overrides/xinput_device.c calls that the Linux game has no host code for yet: the Windows
 * mouse-and-keyboard pad (toolkit mkb_input.c, Win32 raw input) and h2_mouse.c's mouse buttons. Keys still work
 * (keyboard.c's table, fed by keyboard_sdl.c); mouse aim on Linux is a later step. */
#include <windows.h>
#include "xinput_xbox.h"

int mkb_enabled(void) { return 0; }
int mkb_merge(DWORD dwPort, XBOX_INPUT_STATE *pState) { (void)dwPort; (void)pState; return 0; }
void mkb_set_enabled(int on) { (void)on; }
void mkb_set_mouse_only(int on) { (void)on; }
void mkb_set_aim(double sens, int invert_y) { (void)sens; (void)invert_y; }
void mkb_set_mouse_stick(int on) { (void)on; }
int mkb_take_mouse(long *dx, long *dy) { if (dx) *dx = 0; if (dy) *dy = 0; return 0; }
__attribute__((weak)) void h2_mouse_pad_begin(void) {}
__attribute__((weak)) void h2_mouse_pad_end(unsigned short *buttons, unsigned char *analog) { (void)buttons; (void)analog; }
