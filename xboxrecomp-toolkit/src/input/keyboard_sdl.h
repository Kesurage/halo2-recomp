/**
 * xbox_input keyboard, SDL side (POSIX): the SDL window's key, mouse-button
 * and focus events into the key table of keyboard.h. See keyboard_sdl.c.
 */
#ifndef XBOX_INPUT_KEYBOARD_SDL_H
#define XBOX_INPUT_KEYBOARD_SDL_H

#ifdef XBOXRECOMP_SDL3
/* SDL3 (the Linux game): SDL2's names for what keyboard_sdl.c uses; the keycode values are the same */
#include <SDL3/SDL.h>
#define SDLK_a SDLK_A
#define SDLK_z SDLK_Z
#define SDLK_BACKQUOTE SDLK_GRAVE
#define SDLK_QUOTE SDLK_APOSTROPHE
#define KMOD_GUI SDL_KMOD_GUI
#define SDL_KEYDOWN SDL_EVENT_KEY_DOWN
#define SDL_KEYUP SDL_EVENT_KEY_UP
#define SDL_MOUSEBUTTONDOWN SDL_EVENT_MOUSE_BUTTON_DOWN
#define SDL_MOUSEBUTTONUP SDL_EVENT_MOUSE_BUTTON_UP
#define XBR_KEYSYM(ev) ((ev)->key.key)
#define XBR_KEYMOD(ev) ((ev)->key.mod)
#else
#include <SDL.h>
#define XBR_KEYSYM(ev) ((ev)->key.keysym.sym)
#define XBR_KEYMOD(ev) ((ev)->key.keysym.mod)
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* An SDL keycode (SDL_Keycode, unmodified) as a Windows VK, or 0 when the
 * key is not one the table records. Every key input_map.h has a name for
 * is recorded; a left or right modifier gives the either-side VK here. */
int  xbox_InputSdlKeyToVk(int sdl_keycode);
/* For a left or right Shift, Ctrl or Alt, its side-specific VK (VK_LSHIFT
 * and so on), which is recorded beside the one above; else 0. */
int  xbox_InputSdlKeyToSideVk(int sdl_keycode);
/* An SDL mouse button (SDL_BUTTON_LEFT ...) as its VK (VK_LBUTTON ...), or 0. */
int  xbox_InputSdlButtonToVk(int sdl_button);
/* Once the window exists: stop SDL's text input. */
void xbox_InputSdlInit(void);
/* Every event of the main loop: keys, mouse buttons, and the window events
 * that release them. Others are ignored. */
void xbox_InputSdlEvent(const SDL_Event *ev);

#ifdef __cplusplus
}
#endif

#endif /* XBOX_INPUT_KEYBOARD_SDL_H */
