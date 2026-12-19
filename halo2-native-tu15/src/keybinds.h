/*
 * keybinds.h -- the player's key map as Config.exe and the F1 menu edit it.
 *
 * keymap.ini (read by the toolkit's input/keyboard.c) binds up to four keys
 * or mouse inputs to each Xbox controller input. Here the controller inputs
 * are listed as Halo 2's actions, after the Halo 2 for Windows manual, and a
 * key belongs to one action at a time: binding it takes it off any other
 * (except the left weapon key's sharing, kb_may_share).
 * The player's copy is SaveData\keymap.ini; the install's keymap.ini holds
 * the defaults.
 */
#ifndef H2_KEYBINDS_H
#define H2_KEYBINDS_H

#include <stddef.h>

/* The key map's controls: the Xbox pad's 24 inputs ([keys], read by the
 * toolkit too), then the game's own two ([game], read by h2_keys.c): a
 * grenade key (left trigger, only while not dual wielding) and a left weapon
 * key (left trigger, only while dual wielding). Those two let a player throw
 * grenades and fire the left weapon from different keys, which one Xbox
 * input cannot. The left weapon key may share a key with Zoom or the grenade
 * key, since only one of them applies at a time. */
#define KB_NXBOX   24      /* Xbox controller inputs in the key map */
#define KB_GRENADE 24      /* the game's grenade key */
#define KB_LEFTGUN 25      /* the game's left weapon key */
#define KB_RELOAD  26      /* MCC's Reload: a tap of X that never turns into the held action (h2_keys.c) */
#define KB_ACTION  27      /* MCC's Action: X held (pick up, board, use), never a reload */
#define KB_SWITCH  28      /* MCC's Change weapon: a tap of Y */
#define KB_DUAL    29      /* MCC's Dual wield: Y held, never a weapon change */
#define KB_ZOOMOUT 30      /* MCC's Zoom out: one zoom level back */
#define KB_NCTRL   31      /* all controls in the key map */
#define KB_MAXKEYS 4       /* keys per input in the file */
#define KB_SLOTS   3       /* keys per action shown for editing */

typedef struct {
    char key[KB_NCTRL][KB_MAXKEYS][24];   /* key map names: "w", "mouse1", "capslock" */
    int count[KB_NCTRL];
} KbMap;

/* An action row. tone: 0 white, 1 single wield only (yellow). dual: what it
 * does when dual wielding (shown in orange), or NULL. */
typedef struct {
    const char *section;      /* first row of a section names it, else NULL */
    const char *label;
    const char *dual;
    int tone;
    int ctrl;                 /* index into the key map's controls */
} KbAction;

extern const KbAction kb_actions[];
extern const int kb_action_count;

/* The player's copy over the install's. Returns 2 when the player's copy is
 * from before the grenade and left weapon keys: its left trigger keys were
 * moved to both (what they did before), and the caller should save it. */
int  kb_load(const char *root, KbMap *m);
int  kb_load_defaults(const char *root, KbMap *m);   /* the install's keymap.ini */
int  kb_save(const char *root, const KbMap *m);      /* SaveData\keymap.ini */

/* The key in an action's slot, or NULL. */
const char *kb_slot(const KbMap *m, int action, int slot);
/* Bind a key (key map name) to an action's slot. It comes off any other
 * action first; the action it came from is returned (or -1). */
int  kb_bind(KbMap *m, int action, int slot, const char *name);
/* May two controls hold the same key (the left weapon key with Zoom or the
 * grenade key)? */
int  kb_may_share(int a, int b);
void kb_clear(KbMap *m, int action, int slot);

/* Windows virtual-key code (with the left/right side for Shift, Ctrl and Alt,
 * and the wheel as 0x0E up / 0x0F down) to a key map name, or NULL for a key
 * that cannot be bound (Esc, F1, F9 and the like). */
const char *kb_name_from_vk(int vk);
/* A key map name as the player reads it: "Left Mouse", "Caps Lock", "Q". */
void kb_display(const char *name, char *out, size_t n);

#endif
