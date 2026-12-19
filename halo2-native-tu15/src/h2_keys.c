/*
 * h2_keys.c -- the game's own keys: a grenade key and a left weapon key.
 *
 * Hand-written; reads game state, writes only pad 0's state as the pad poll
 * builds it.
 *
 * Halo 2 throws a grenade and fires the left weapon (dual wielding) with the
 * same input, the left trigger, so a key bound to the left trigger does both.
 * On a keyboard players want them apart (GitHub issue #22): a grenade key
 * such as G, and the left weapon on the right mouse button, sharing it with
 * Zoom (a player can't zoom while dual wielding). The key map's [game]
 * section (keybinds.h KB_GRENADE, KB_LEFTGUN) holds those keys, and here they
 * press the left trigger only when they apply:
 *   - grenade: while the player is not dual wielding (Halo 2 throws none then);
 *   - left_weapon: while the player is dual wielding. Zoom (the right stick
 *     click) is let go at the same time, for a key that holds both.
 *   - in a vehicle seat both press it (the vehicle's left trigger: boost, the
 *     Banshee's bomb), so the right mouse button works there as in MCC.
 *
 * Dual wielding: the player's unit has a weapon in its left hand, unit +0x213
 * (char, -1 when none; next to the current weapon +0x212 and the four weapons
 * +0x218). The player is the unit at the view camera (0x48BA34), as in
 * h2_bot.c; not found (a vehicle seat, a cutscene, the menus) reads as not dual
 * wielding.
 *
 * Mouse buttons count only while mouse aim is on in play, like the rest of the
 * key map (h2_mouse.c, and linux_mouse.c in the Linux game, pass that in).
 *
 * MCC's separate keys (the [game] section's reload, action, switch_weapon, dual_wield, zoom_out): Halo 2 reads X
 * and Y as a tap or a hold. Each tick the per-player control update (0x001898A0) has 0x001889D0 turn the pad into
 * the player's control bits, in a struct on its stack (the pad's state, 0x4F2AAC + local player * 0x48, in the word
 * 8 bytes below it): +0x1C
 * bit 0 change weapon (a tap of Y, on its release), +0x20 bit 0 X down, bit 1 X held past the hold time (pick up,
 * board, use), bit 4 Y down, bit 5 Y held (pick up a second weapon). A hand hook right after that call
 * (h2_keys_controls, analysis/apply-gen-patches.py) sets those bits from the keys instead, for local player 0 (the
 * keyboard's pad): reload is X down that never turns into held, action is X held, switch_weapon is the change
 * weapon bit, dual_wield is Y held. zoom_out steps the player's zoom level back (player control +0x2E, -1 not
 * zoomed, the entries 0x94 bytes from *0x4F9B54 + 0x14).
 *
 * Crouch and Zoom settings (input/crouch_toggle, input/zoom_hold): Toggle crouch keeps the left stick click down
 * from one press of a crouch key to the next; Hold zoom zooms out when the zoom key is let go.
 *
 * Balance: Halo 2 itself throws no grenade while dual wielding (the HUD's
 * grenade count goes away), and these keys keep that: they only split which
 * key presses the left trigger in each case, they add no input.
 */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "h2_layout.h"
#include "keybinds.h"
#include "settings.h"
#include "gen/recomp_types.h"

extern int xbox_FramebufferKeyDown(int vk);     /* toolkit input/keyboard.c */
extern int halo2_in_play(void);                 /* h2_mouse.c (Linux: server_stubs.c): a player is in control */
extern void xbox_InputKeymapReload(void);

#define NONE_IDX 0xFFFFFFFFu
#define MAXVK 12

#ifdef _WIN32
#define XCHG(p, v) InterlockedExchange((p), (v))
#else
#define XCHG(p, v) __atomic_exchange_n((p), (v), __ATOMIC_ACQ_REL)
#endif

static volatile long s_loaded;                   /* 0: read the key map on the next poll */
enum { K_GREN, K_LEFT, K_RELOAD, K_ACTION, K_SWITCH, K_DUAL, K_ZOOMOUT, K_CROUCH, K_ZOOM, K_N };
static uint8_t s_vk[K_N][MAXVK];
static int s_nvk[K_N];
/* for the control hook (the game's tick): keys held, presses not yet used, and the pad poll's count */
static volatile long s_held, s_switch_n, s_zoomout_n, s_zoomrel_n, s_poll_n;
/* the first key of the action, dual wield, grenade and left weapon keys, for the keyboard prompts (h2_buttons.c) */
static char s_prompt[4][24];
static volatile long s_hand;    /* HAND_* at the last pad poll: the left trigger's prompt follows it */

static int is_mouse_vk(int vk)
{
    return vk == 0x01 || vk == 0x02 || vk == 0x04 || vk == 0x05 || vk == 0x06 || vk == 0x0E || vk == 0x0F;
}

static void add_vk(int which, int vk)
{
    int i;
    if (vk <= 0 || vk > 255) return;
    for (i = 0; i < s_nvk[which]; i++)
        if (s_vk[which][i] == vk) return;
    if (s_nvk[which] < MAXVK) s_vk[which][s_nvk[which]++] = (uint8_t)vk;
}

/* A key map name to its key(s): the names keybinds.c writes, and the either-side ones a file may hold. */
static void add_name(int which, const char *name)
{
    int vk;
    if (!_stricmp(name, "shift")) { add_vk(which, 0xA0); add_vk(which, 0xA1); return; }       /* VK_LSHIFT, VK_RSHIFT */
    if (!_stricmp(name, "ctrl") || !_stricmp(name, "control")) { add_vk(which, 0xA2); add_vk(which, 0xA3); return; }
    if (!_stricmp(name, "alt")) { add_vk(which, 0xA4); add_vk(which, 0xA5); return; }          /* VK_LMENU, VK_RMENU */
    if (!_stricmp(name, "return")) { add_vk(which, 0x0D); return; }
    if (!_stricmp(name, "delete")) { add_vk(which, 0x2E); return; }
    for (vk = 1; vk < 256; vk++) {
        const char *n = kb_name_from_vk(vk);
        if (n && !_stricmp(n, name)) { add_vk(which, vk); return; }
    }
}

static void load(void)
{
    char root[2048];
    KbMap m;
    int k, r;
#ifdef _WIN32
    halo2_install_root(root, sizeof root);
#else
    const char *d = getenv("H2_DIR");          /* the Linux game's install folder (linux_menu.c, linux_mouse.c) */
    snprintf(root, sizeof root, "%s", d && *d ? d : ".");
#endif
    r = kb_load(root, &m);
    if (r == 2) {
        /* An older key map (kb_load moved its keys to the [game] section's new keys). Save it, so the lines
         * the toolkit reads no longer hold those keys and none is pressed twice. */
        if (kb_save(root, &m)) {
            fprintf(stderr, "[KEYS] key map updated to the separate keys (grenade, left weapon, reload, action, switch weapon, dual wield, zoom out)\n");
            xbox_InputKeymapReload();
        }
    }
    {
        static const int CTRL[K_N] = { KB_GRENADE, KB_LEFTGUN, KB_RELOAD, KB_ACTION, KB_SWITCH, KB_DUAL, KB_ZOOMOUT,
                                       6 /* left_thumb: crouch */, 7 /* right_thumb: zoom */ };
        int w;
        for (w = 0; w < K_N; w++) {
            s_nvk[w] = 0;
            for (k = 0; k < m.count[CTRL[w]]; k++) add_name(w, m.key[CTRL[w]][k]);
        }
    }
    snprintf(s_prompt[0], sizeof s_prompt[0], "%s", m.count[KB_ACTION] ? m.key[KB_ACTION][0] : "");
    snprintf(s_prompt[1], sizeof s_prompt[1], "%s", m.count[KB_DUAL] ? m.key[KB_DUAL][0] : "");
    snprintf(s_prompt[2], sizeof s_prompt[2], "%s", m.count[KB_GRENADE] ? m.key[KB_GRENADE][0] : "");
    snprintf(s_prompt[3], sizeof s_prompt[3], "%s", m.count[KB_LEFTGUN] ? m.key[KB_LEFTGUN][0] : "");
    fprintf(stderr, "[KEYS] grenade key(s) %d, left weapon key(s) %d, reload %d, action %d, switch weapon %d, "
            "dual wield %d, zoom out %d\n", s_nvk[K_GREN], s_nvk[K_LEFT], s_nvk[K_RELOAD], s_nvk[K_ACTION],
            s_nvk[K_SWITCH], s_nvk[K_DUAL], s_nvk[K_ZOOMOUT]);
}

void h2_keys_reload(void) { XCHG(&s_loaded, 0); }

/* The key a keyboard prompt shows for the game's X (0: the action key, its "hold X to pick up / board"), Y (1: the
 * dual wield key, "hold Y to pick up" a second weapon) or left trigger (2: the grenade key, or the left weapon key
 * while dual wielding, "fire your left weapon"), which the key map's [game] section holds instead of the Xbox input;
 * NULL when that key is unbound. */
const char *h2_keys_prompt_key(int which)
{
    if (which == 2 && s_hand != 0 /* HAND_TWO or HAND_SEAT: the left weapon key, MCC's vehicle boost (right mouse) */) which = 3;
    if (which < 0 || which > 3 || !s_prompt[which][0]) return NULL;
    return s_prompt[which];
}

/* changes when a prompt's key may have (the hand state): h2_buttons.c redraws its key caps then */
long h2_keys_prompt_gen(void) { return s_hand; }

static int any_down(int which, int mouse_keys)
{
    int i;
    for (i = 0; i < s_nvk[which]; i++) {
        int vk = s_vk[which][i];
        if ((mouse_keys || !is_mouse_vk(vk)) && xbox_FramebufferKeyDown(vk)) return 1;
    }
    return 0;
}

/* ---- the player's unit ---- */
static float memf(uint32_t a) { uint32_t u = MEM32(a); float f; memcpy(&f, &u, 4); return f; }

static int pool(uint32_t var, uint32_t *size, uint32_t *hw, uint32_t *data)
{
    uint32_t p = MEM32(var);
    if (!p) return 0;
    *size = MEM32(p + 0x24); *hw = MEM32(p + 0x38); *data = MEM32(p + 0x44);
    return *data && *size && *size <= 0x4000 && *hw <= 0x4000;
}

static uint32_t object_ptr(uint32_t index)
{
    uint32_t size, hw, data, e;
    if (index == NONE_IDX || !pool(0x4ECBD0, &size, &hw, &data)) return 0;
    if ((index & 0xFFFF) >= hw) return 0;
    e = data + (index & 0xFFFF) * size;
    if (!MEM16(e)) return 0;
    return MEM32(e + 8);
}

/* The player's unit at the view camera, or 0; *seated: it rides a vehicle (its parent, unit +0x14). On foot the
 * camera is at the unit (1.5 units); in a vehicle the driver's camera follows behind it, so a seated unit counts
 * further out (4 units), and only when no player stands at the camera. */
static uint32_t player_unit(int *seated)
{
    uint32_t size, hw, data, i, best = 0, ride = 0;
    float cx = memf(0x48BA34), cy = memf(0x48BA38), cz = memf(0x48BA3C), best_d = 2.25f, ride_d = 16.0f;
    *seated = 0;
    if (!pool(0x4F54F4, &size, &hw, &data)) return 0;
    for (i = 0; i < hw && i < 16; i++) {
        uint32_t e = data + i * size, obj;
        float dx, dy, dz, d;
        if (!MEM16(e) || !(obj = object_ptr(MEM32(e + 0x2C)))) continue;
        dx = memf(obj + 0x64) - cx; dy = memf(obj + 0x68) - cy; dz = memf(obj + 0x6C) - cz;
        d = dx * dx + dy * dy + dz * dz;
        if (MEM32(obj + 0x14) != NONE_IDX) {
            if (d < ride_d) { ride_d = d; ride = obj; }
        } else if (d < best_d) { best_d = d; best = obj; }
    }
    if (!best && ride) { *seated = 1; return ride; }
    return best;
}

/* The left trigger's job now: HAND_ONE (grenade: one weapon, or no player found), HAND_TWO (dual wielding: the left
 * weapon), HAND_SEAT (a vehicle seat: the vehicle's own left trigger, boost or the Banshee's bomb). */
enum { HAND_ONE, HAND_TWO, HAND_SEAT };
static int hand_state(void)
{
    static int was = -1;
    int seated, st;
    uint32_t u = player_unit(&seated);
    st = !u ? HAND_ONE : seated ? HAND_SEAT : (int8_t)MEM8(u + 0x213) >= 0 ? HAND_TWO : HAND_ONE;
    if (st != was && u) {
        fprintf(stderr, "[KEYS] %s (unit +0x210: %02X %02X %02X %02X  %02X %02X %02X %02X)\n",
                st == HAND_SEAT ? "in a vehicle" : st == HAND_TWO ? "dual wielding on" : "dual wielding off",
                MEM8(u + 0x210), MEM8(u + 0x211), MEM8(u + 0x212), MEM8(u + 0x213),
                MEM8(u + 0x214), MEM8(u + 0x215), MEM8(u + 0x216), MEM8(u + 0x217));
        was = st;
    }
    return st;
}

#ifdef _WIN32
static int crouch_toggle(void) { return halo2_settings_get()->crouch_toggle; }
static int zoom_hold(void) { return halo2_settings_get()->zoom_hold; }
#else
extern int app_menu_value(const char *name);    /* android/app_menu.c: settings.txt */
static int crouch_toggle(void) { return app_menu_value("crouch_toggle") == 1; }
static int zoom_hold(void) { return app_menu_value("zoom_hold") == 1; }
#endif

/* Pad 0's state once the keyboard and mouse are in it (h2_mouse_pad_end). */
void h2_keys_pad(unsigned short *buttons, unsigned char *analog, int mouse_keys)
{
    static int kb = -1, was[K_N], crouched;
    int d[K_N], w, st;
    long held = 0;
    if (kb < 0) {
        const char *v = getenv("RECOMP_KEYBOARD");
        kb = v && *v && *v != '0';
    }
    if (!kb) return;
    if (!XCHG(&s_loaded, 1)) load();
    for (w = 0; w < K_N; w++) d[w] = any_down(w, mouse_keys);
    for (w = K_RELOAD; w <= K_DUAL; w++)
        if (d[w]) held |= 1L << w;
    XCHG(&s_held, held);
    /* Out of play (the menus, a lobby: no control update for the hook) the keys are X and Y again, which the menus
     * read (X delays a lobby's countdown, Y is a menu's second choice). In play the hook gives each its MCC job. */
    if (!halo2_in_play()) {
        if (d[K_RELOAD] || d[K_ACTION]) analog[2] = 255;     /* XBOX_BUTTON_X */
        if (d[K_SWITCH] || d[K_DUAL]) analog[3] = 255;       /* XBOX_BUTTON_Y */
    }
    if (d[K_SWITCH] && !was[K_SWITCH]) XCHG(&s_switch_n, 1);
    if (d[K_ZOOMOUT] && !was[K_ZOOMOUT]) XCHG(&s_zoomout_n, 1);
    if (!d[K_ZOOM] && was[K_ZOOM] && zoom_hold()) XCHG(&s_zoomrel_n, 1);
    /* Toggle crouch: a press of a crouch key flips it; while one is down the toggle alone decides (the key map
     * pressed the left stick click for it). */
    if (!crouch_toggle()) crouched = 0;
    else {
        if (d[K_CROUCH] && !was[K_CROUCH]) {
            crouched = !crouched;
            fprintf(stderr, "[KEYS] crouch toggled %s\n", crouched ? "on" : "off");
        }
        if (crouched) *buttons |= 0x0040;                              /* LEFT_THUMB */
        else if (d[K_CROUCH]) *buttons &= (unsigned short)~0x0040;
    }
    for (w = 0; w < K_N; w++) was[w] = d[w];
    XCHG(&s_poll_n, s_poll_n + 1);
    {   /* the hand state for the left trigger's prompt, a few times a second (it walks the players) */
        static unsigned n;
        if (!(n++ & 7)) XCHG(&s_hand, hand_state());
    }
    if (!d[K_GREN] && !d[K_LEFT]) return;
    st = hand_state();
    /* in a vehicle either key is its left trigger (MCC's "vehicle function 1" is the right mouse button) */
    if (st == HAND_SEAT ? (d[K_GREN] || d[K_LEFT]) : st == HAND_TWO ? d[K_LEFT] : d[K_GREN]) analog[6] = 255;   /* XBOX_BUTTON_LTRIGGER */
    if (st != HAND_ONE && d[K_LEFT]) *buttons &= (unsigned short)~0x0080;                                   /* RIGHT_THUMB: not Zoom too */
}

/* The hand hook after 0x001889D0 in 0x001898A0 (see the top): ctl the control struct it built, pc the player's
 * control entry. Local player 0 only; keys go stale when the pad poll stops (the F1 menu open, the window away). */
void h2_keys_controls(uint32_t ctl, uint32_t pc)
{
    static long seen_poll;
    static int stale;
    long held;
    uint8_t b;
    uint32_t pad;
    /* The pad's state pointer is not in the struct: 0x001889D0 writes it to the caller's word just below it (its
     * fourth argument, esp+0x10 there), and only for a local player. Cleared after reading, so a player with no
     * pad (another machine's, in System Link) never finds the last one's. */
    pad = MEM32(ctl - 8);
    MEM32(ctl - 8) = 0;
    if (pad != 0x4F2AACu) return;
    if (s_poll_n != seen_poll) { seen_poll = s_poll_n; stale = 0; }
    else if (++stale > 10) { XCHG(&s_held, 0); XCHG(&s_switch_n, 0); XCHG(&s_zoomout_n, 0); XCHG(&s_zoomrel_n, 0); }
    held = s_held;
    b = MEM8(ctl + 0x20);
    if (held & (1L << K_RELOAD)) b |= 0x01;                 /* X down, never held: a reload */
    if (held & (1L << K_ACTION)) b |= 0x03;                 /* X held: pick up, board, use */
    if (held & (1L << K_DUAL)) b |= 0x30;                   /* Y held: pick up a second weapon */
    MEM8(ctl + 0x20) = b;
    if (XCHG(&s_switch_n, 0)) MEM32(ctl + 0x1C) |= 1u;      /* a tap of Y: change weapon */
    if (pc) {
        int16_t z = (int16_t)MEM16(pc + 0x2E), to = z;
        if (XCHG(&s_zoomout_n, 0) && z >= 0) to = (int16_t)(z - 1);
        if (XCHG(&s_zoomrel_n, 0)) to = -1;
        if (to != z) {
            MEM16(pc + 0x2E) = (uint16_t)to;
            fprintf(stderr, "[KEYS] zoom level %d -> %d\n", z, to);
        }
    }
}
