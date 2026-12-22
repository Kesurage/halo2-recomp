/* texture_job.h - download and install the hi-res texture pack from config.exe or the game's F1 menu
 * (texture_job.c): halo2_texture_download.exe --install, run in the background (from Marvel vs. Capcom 2's). */
#pragma once
#include <stddef.h>

enum { TJ_IDLE, TJ_RUNNING, TJ_DONE, TJ_FAILED, TJ_STOPPED };

/* Start it for the install folder root (no-op while one runs). The helper stops by itself if this program exits; it
 * resumes next time. */
void tj_start(const char *root);
/* Ask it to stop; the download made so far is kept. */
void tj_stop(void);
int tj_state(void);
/* What it is doing, for a line of text: "Downloading 42% (270 / 635 MB, 11.8 MB/s)", "Unpacking 61%",
 * "Installed", "Stopped: run it again to resume", "Failed: <why>". */
void tj_text(char *out, size_t n);
/* The same while it runs, short: "Downloading 42%", "Checking 80%", "Unpacking 61%", "Installing". */
void tj_short(char *out, size_t n);
/* 0..1000, or -1 while there is no measure. */
int tj_permille(void);
/* The textures folder under root holds an earlier official revision of the pack (its manifest.txt is one listed in
 * texture_payload.iss TextureOlderManifests): an update is offered, and the install replaces that folder. Read once and
 * kept; tj_start and a finished install read it again. */
int tj_pack_outdated(const char *root);
/* The small update's download in MB when the installed pack is the revision it starts from (tj_pack_outdated read
 * it; texture_payload.iss TexturePatchFrom), else 0: an update downloads the whole pack. */
double tj_update_mb(void);
/* The whole pack's download and unpacked sizes in GB; 0 when unknown. */
int tj_pack_sizes(double *download_gb, double *installed_gb);
