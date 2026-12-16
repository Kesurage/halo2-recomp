/* The public online servers every copy of the game lists in System Link's Available Games while its "Public
 * server" setting is on (Windows: settings.ini [network] public_server; Linux, Steam Deck, Android:
 * data/settings.txt public_server). Each one gets the game's System Link frames directly (the toolkit's
 * nvlink_set_public_peers), like a peers= address. Dedicated servers never add them.
 *
 * Their addresses are kept private (the user, 2026-12-16, against leaks and DDoS): the list and the code that reads
 * it are in private/h2_public_servers_private.h, which is not published. A build without it lists no public servers.
 * The game logs and lists them only as "public server" (nvnet_link.c). */
#ifndef H2_PUBLIC_SERVERS_H
#define H2_PUBLIC_SERVERS_H

#include <stddef.h>

#if defined(__has_include)
#if __has_include("../private/h2_public_servers_private.h")
#include "../private/h2_public_servers_private.h"
#define H2_HAVE_PUBLIC_SERVERS 1
#endif
#endif

#ifndef H2_HAVE_PUBLIC_SERVERS
/* the list as text in out (n bytes); 0 when there is none */
static int h2_public_servers_get(char *out, size_t n) { (void)out; (void)n; return 0; }
static void h2_public_servers_wipe(char *out, size_t n) { volatile char *p = out; while (n--) *p++ = 0; }
#endif

#endif
