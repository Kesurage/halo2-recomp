/* lcd_hat.h - the Linux server's optional status screen and admin menus (lcd_hat.c) and what they read from and
 * change in the server (h2_server_ui.inc). The user, 2026-12-15: a Waveshare 1.3inch LCD HAT on the Raspberry Pi
 * server; a dashboard first, then menus for nearly every setting: playlist, moderation, a quick map change. */
#ifndef LCD_HAT_H
#define LCD_HAT_H

#include <stdint.h>

typedef struct {
    char name[20];          /* the server's name now */
    char phase[12];         /* lobby, match, postgame, starting */
    char type[32], map[32]; /* the playlist entry on now */
    char next_type[32], next_map[32];
    int joined;             /* people from other machines in the lobby */
    int bots_now;           /* bots on this server in the lobby now */
    int web_port;
    int entry, entries;     /* 0-based entry on now, how many */
    int matches;            /* played since the start */
    int locked;             /* the lobby is locked */
    int min_players;
    int start_in_ms;        /* lobby: ms until the countdown, -1 when not counting */
} H2LcdInfo;

typedef struct {
    int slot;               /* the console's player number - 1 */
    char name[20];
    int self, bot, banned;  /* self: this machine's own player (the server or one of its bots) */
    int score, team, has_score;
} H2LcdPlayer;

typedef struct {
    int min_players, start_delay, countdown, bots, bot_limit, shuffle, host_bot, score, time;
    int web_on, web_port;
    char name[20], bot_name[3][20];
} H2LcdSettings;

int h2_server_lcd_info(H2LcdInfo *o);                       /* 0 = not ready yet */
int h2_server_lcd_players(H2LcdPlayer *p, int max);         /* the lobby (with scores in a match) */
int h2_server_lcd_scores(H2LcdPlayer *p, int max);         /* a match's players and scores (0 outside a match) */
int h2_server_lcd_bans(char (*names)[24], int max);
int h2_server_lcd_playlist(char (*lines)[160], int max, int *at, int *next);   /* "type | map | host | score=.." */
int h2_server_lcd_playlist_save(const char *text);          /* one entry a line; returns the entries saved */
int h2_server_lcd_tables(char (*maps)[32], int *nmaps, char (*types)[32], int *ntypes, int max);
int h2_server_lcd_settings(H2LcdSettings *s);
int h2_server_lcd_qr(const char *ip, uint8_t *dark, int max, char *url, int url_n);   /* web sign-in QR: its size */
int h2_server_ini_int(const char *sec, const char *key, int def);
int h2_server_ini_str(const char *sec, const char *key, const char *def, char *out, int n);   /* 1 = not empty */
int h2_server_ini_set(const char *sec, const char *key, const char *val);   /* written, then server.ini read again */
int h2_server_cmd(const char *line, char *out, int n);     /* a console command line -> its reply */
void h2_server_restart(void);                               /* server_main.c: this program again */

void h2_lcd_start(void);                                    /* lcd_hat.c: on with [lcd] enabled=1 or H2_LCD=1 */

#endif
