/* h2_console_link - real Xbox consoles on the LAN for the Linux game (issue #47, 2026-12-20).
 *
 * A console speaks System Link as raw Ethernet (IPv4 UDP port 3074). The game runs from inside its AppImage, which
 * cannot be given the raw-socket right, so this small program holds it instead: the game copies it to the install
 * folder's data/, has it given the right once (setcap cap_net_raw+ep, through pkexec) and starts it.
 *
 *   h2_console_link <interface|auto> <game port>
 *
 * Frames heard on the LAN card (the kernel filter passes only UDP 3074) go to the game's UDP socket on this machine
 * as "XBLC" + the frame; the game sends its System Link frames back the same way and they go out on the card as
 * they are. "XBLC" alone every 2 s tells the game where to send. Promiscuous mode while it runs (after discovery a
 * console sends to the game's own virtual MAC). It ends when the game does. Exit 3: no raw-socket right. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <linux/filter.h>
#include <linux/if_packet.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static int is_syslink(const unsigned char *f, int n)
{
    int ihl;
    unsigned sp, dp;
    if (n < 42 || f[12] != 0x08 || f[13] != 0x00 || f[23] != 17) return 0;
    ihl = (f[14] & 0x0F) * 4;
    if (ihl < 20 || n < 14 + ihl + 4) return 0;
    sp = ((unsigned)f[14 + ihl] << 8) | f[15 + ihl];
    dp = ((unsigned)f[16 + ihl] << 8) | f[17 + ihl];
    return sp == 3074 || dp == 3074;
}

static int default_iface(char *out, size_t n)
{
    char line[256], name[64];
    unsigned long dst, gw, flags;
    FILE *f = fopen("/proc/net/route", "r");
    int ok = 0;
    if (!f) return 0;
    while (fgets(line, sizeof line, f))
        if (sscanf(line, "%63s %lx %lx %lx", name, &dst, &gw, &flags) == 4 && dst == 0 && (flags & 1)) {
            snprintf(out, n, "%s", name); ok = 1; break;
        }
    fclose(f);
    return ok;
}

int main(int argc, char **argv)
{
    static struct sock_filter prog[] = {   /* tcpdump -dd "ip and udp port 3074" */
        { 0x28, 0, 0, 0x0000000C }, { 0x15, 0, 10, 0x00000800 }, { 0x30, 0, 0, 0x00000017 }, { 0x15, 0, 8, 0x00000011 },
        { 0x28, 0, 0, 0x00000014 }, { 0x45, 6, 0, 0x00001FFF }, { 0xB1, 0, 0, 0x0000000E }, { 0x48, 0, 0, 0x0000000E },
        { 0x15, 2, 0, 0x00000C02 }, { 0x48, 0, 0, 0x00000010 }, { 0x15, 0, 1, 0x00000C02 }, { 0x06, 0, 0, 0x00040000 },
        { 0x06, 0, 0, 0x00000000 },
    };
    struct sock_fprog fp = { (unsigned short)(sizeof prog / sizeof prog[0]), prog };
    struct sockaddr_ll ll;
    struct packet_mreq mr;
    struct sockaddr_in game, me, from;
    unsigned char buf[4 + 2048];
    char ifn[64];
    int raw, udp, idx, port, n;
    pid_t parent = getppid();
    time_t hello = 0;

    if (argc < 3 || (port = atoi(argv[2])) <= 0 || port > 65535) {
        fprintf(stderr, "usage: h2_console_link <interface|auto> <game port>\n");
        return 2;
    }
    if (!strcmp(argv[1], "auto")) {
        if (!default_iface(ifn, sizeof ifn)) { fprintf(stderr, "h2_console_link: no default route\n"); return 2; }
    } else snprintf(ifn, sizeof ifn, "%s", argv[1]);
    if (!(idx = (int)if_nametoindex(ifn))) { fprintf(stderr, "h2_console_link: no interface %s\n", ifn); return 2; }
    raw = socket(AF_PACKET, SOCK_RAW, htons(0x0003));
    if (raw < 0) return errno == EPERM || errno == EACCES ? 3 : 2;
    memset(&ll, 0, sizeof ll);
    ll.sll_family = AF_PACKET; ll.sll_protocol = htons(0x0003); ll.sll_ifindex = idx;
    if (setsockopt(raw, SOL_SOCKET, SO_ATTACH_FILTER, &fp, sizeof fp) < 0 || bind(raw, (struct sockaddr *)&ll, sizeof ll) < 0)
        return 2;
    memset(&mr, 0, sizeof mr);
    mr.mr_ifindex = idx; mr.mr_type = PACKET_MR_PROMISC;
    setsockopt(raw, SOL_PACKET, PACKET_ADD_MEMBERSHIP, &mr, sizeof mr);
    udp = socket(AF_INET, SOCK_DGRAM, 0);
    memset(&me, 0, sizeof me);
    me.sin_family = AF_INET; me.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (udp < 0 || bind(udp, (struct sockaddr *)&me, sizeof me) < 0) return 2;
    game = me; game.sin_port = htons((unsigned short)port);
    fprintf(stderr, "h2_console_link: %s <-> the game (port %d)\n", ifn, port);
    memcpy(buf, "XBLC", 4);
    for (;;) {
        fd_set rs;
        struct timeval tv = { 1, 0 };
        if (getppid() != parent) return 0;          /* the game ended */
        if (time(NULL) - hello >= 2) { sendto(udp, buf, 4, 0, (struct sockaddr *)&game, sizeof game); hello = time(NULL); }
        FD_ZERO(&rs); FD_SET(raw, &rs); FD_SET(udp, &rs);
        if (select((raw > udp ? raw : udp) + 1, &rs, NULL, NULL, &tv) <= 0) continue;
        if (FD_ISSET(raw, &rs)) {
            struct sockaddr_ll src;
            socklen_t sl = sizeof src;
            n = (int)recvfrom(raw, buf + 4, sizeof buf - 4, 0, (struct sockaddr *)&src, &sl);
            if (n >= 14 && src.sll_pkttype != PACKET_OUTGOING && is_syslink(buf + 4, n))
                sendto(udp, buf, 4 + n, 0, (struct sockaddr *)&game, sizeof game);
        }
        if (FD_ISSET(udp, &rs)) {
            socklen_t fl = sizeof from;
            n = (int)recvfrom(udp, buf, sizeof buf, 0, (struct sockaddr *)&from, &fl);
            if (n > 4 + 14 && from.sin_addr.s_addr == htonl(INADDR_LOOPBACK) && from.sin_port == game.sin_port &&
                !memcmp(buf, "XBLC", 4) && is_syslink(buf + 4, n - 4))
                send(raw, buf + 4, (size_t)(n - 4), 0);
            memcpy(buf, "XBLC", 4);
        }
    }
}
