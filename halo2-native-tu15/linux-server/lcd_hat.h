/* lcd_hat.h - the Linux server's optional status screen (lcd_hat.c) and what it reads from the server
 * (h2_server_ui.inc). The user, 2026-12-15: a Waveshare 1.3inch LCD HAT on the Raspberry Pi server; for now one
 * simple page: address, players, bots, CPU and GPU use. */
#ifndef LCD_HAT_H
#define LCD_HAT_H

typedef struct {
    char name[20];          /* the server's name now */
    char phase[12];         /* lobby, match, postgame, starting */
    char type[32], map[32]; /* the playlist entry on now */
    int joined;             /* people from other machines in the lobby */
    int bots_now;           /* bots on this server in the lobby now */
    int web_port;
} H2LcdInfo;

int h2_server_lcd_info(H2LcdInfo *o);                       /* 0 = not ready yet */
int h2_server_ini_int(const char *sec, const char *key, int def);

void h2_lcd_start(void);                                    /* lcd_hat.c: on with [lcd] enabled=1 or H2_LCD=1 */

#endif
