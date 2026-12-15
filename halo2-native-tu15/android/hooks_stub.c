/* Hooks the generated code's work tree calls that this branch does not have yet (an empty body keeps the game's
 * own behaviour): built only when src/ has no file of that name. h2_buttons.c: redraws the controller-button
 * glyphs in prompts for the input used last (main branch work, 2026-12-14). */
#include <stdint.h>
void h2_btn_char(uint32_t ch, uint32_t font) { (void)ch; (void)font; }
void h2_btn_glyph(uint32_t buf, uint32_t hdr) { (void)buf; (void)hdr; }
