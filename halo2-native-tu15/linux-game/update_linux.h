/* update_linux.h - the Linux game's own update from the F1 menu (update_linux.c): the Windows game's update check
 * and Halo2 Updater.exe, for the AppImage. */
#ifndef H2_UPDATE_LINUX_H
#define H2_UPDATE_LINUX_H

#include <stddef.h>

/* UL_OFF and UL_CHECKING / UL_CURRENT show nothing; the menu's Update row shows from UL_AVAILABLE on */
enum { UL_OFF, UL_CHECKING, UL_CURRENT, UL_AVAILABLE, UL_RUNNING, UL_DONE, UL_FAILED, UL_STOPPED };

void ul_check(const char *root);         /* once per start: asks Setup whether a newer release is out */
int ul_state(void);
void ul_version(char *out, size_t n);    /* the newer version, "1.2.5" */
double ul_mb(void);                      /* its download in MB */
void ul_install(const char *root);       /* downloads it and puts it in place of the running AppImage */
void ul_stop(void);                      /* stops the download (kept for the next try) */
void ul_short(char *out, size_t n);      /* the row's value: "Downloading 45%" */
void ul_text(char *out, size_t n);       /* the row's help: the download's line, or the failure */

#endif
