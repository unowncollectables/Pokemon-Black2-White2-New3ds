/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Online check (setting net_check, SYSTEM tab, default OFF).
 *
 * Wireless stage W1 (docs/WIRELESS.md). Before any of the game's own
 * Wi-Fi code is pointed at the 3DS's network, this answers the
 * questions the later stages depend on, on the owner's console, with
 * one log block per launch:
 *   - is the console on Wi-Fi (ac:u), and does soc:U open for this
 *     build (the .3dsx and the CIA have different service lists);
 *   - does the console have an address;
 *   - what the console's own DNS answers for the WFC host names (a
 *     console whose DNS points at a community server resolves them);
 *   - what the community WFC DNS answers (the SoulSilver port's
 *     default, or wifi_dns=a.b.c.d from config.txt; wifi_dns=off
 *     skips it): the redirect later stages will use, so the player
 *     does not have to change the console's DNS;
 *   - whether conntest answers over HTTP (the DS's own first step) and
 *     whether the login server accepts a TCP connection on 443.
 *
 * Off = no thread, no service opened, no memory taken. On = one
 * low-priority worker that runs once at launch, closes everything and
 * ends. It never touches the save, the game's memory or the game's
 * network code; it only reads config.txt and writes log lines. */
#include "net_check.h"
#include "config.h"
#include "log.h"
#include "net_soc.h"
#include "workers.h"
#include <3ds.h>
#include <stdio.h>
#include <string.h>

/* soc:U context. libctru's examples use 1 MiB; the check opens at most
 * two sockets at a time, and the memory is freed when it ends. */
#define NET_CHECK_SOC_SIZE 0x40000

/* The community Wi-Fi Connection DNS the SoulSilver port uses by
 * default (Poke Classic Network; ss3ds_net.c DEFAULT_DNS). It answers
 * the WFC host names with the revival servers. config.txt
 * wifi_dns=a.b.c.d picks another, wifi_dns=off skips this part. */
#define NET_CHECK_DEFAULT_DNS "178.62.43.212"

static const char *const kHosts[] = {
    "conntest.nintendowifi.net",      "nas.nintendowifi.net",     "dls1.nintendowifi.net",
    "gamestats2.gs.nintendowifi.net", "gpcm.gs.nintendowifi.net",
};
enum { HOST_COUNT = sizeof kHosts / sizeof kHosts[0] };

/* wifi_dns from config.txt, read on the main thread at start. */
static u32 s_dnsServer;

static u64 ms_now(void) {
    return osGetTime();
}

/* One DNS A query over UDP to `server`. Returns 0 and the first
 * address, or a negative step code. */
static int dns_query(u32 server, const char *name, u32 *ipBe) {
    u8 pkt[512];
    size_t n = 0;
    u16 id = (u16)(svcGetSystemTick() ^ 0x5157);
    pkt[n++] = (u8)(id >> 8);
    pkt[n++] = (u8)id;
    pkt[n++] = 0x01; /* recursion desired */
    pkt[n++] = 0x00;
    pkt[n++] = 0;
    pkt[n++] = 1; /* one question */
    memset(pkt + n, 0, 6);
    n += 6;
    for (const char *label = name; *label;) {
        const char *dot = strchr(label, '.');
        size_t len = dot ? (size_t)(dot - label) : strlen(label);
        if (len == 0 || len > 63 || n + len + 6 > sizeof pkt)
            return -10;
        pkt[n++] = (u8)len;
        memcpy(pkt + n, label, len);
        n += len;
        label += len + (dot ? 1 : 0);
    }
    pkt[n++] = 0;
    pkt[n++] = 0;
    pkt[n++] = 1; /* type A */
    pkt[n++] = 0;
    pkt[n++] = 1; /* class IN */

    int sock = NetSoc_Socket(NETSOC_UDP);
    if (sock < 0)
        return -11;
    int ret = -12;
    if (NetSoc_SendTo(sock, pkt, n, server, 53) == (int)n) {
        int got = NetSoc_Recv(sock, pkt, sizeof pkt, 3000);
        ret = -13;
        if (got >= 12 && pkt[0] == (u8)(id >> 8) && pkt[1] == (u8)id) {
            unsigned answers = (unsigned)pkt[6] << 8 | pkt[7];
            size_t p = 12;
            /* Skip the question: its name, then type and class. */
            while (p < (size_t)got && pkt[p])
                p += (pkt[p] & 0xC0) ? 1 : (size_t)pkt[p] + 1;
            p += 5;
            ret = answers ? -14 : -15;
            for (unsigned a = 0; a < answers && p + 12 <= (size_t)got; ++a) {
                if (pkt[p] & 0xC0) {
                    p += 2;
                } else {
                    while (p < (size_t)got && pkt[p])
                        p += (size_t)pkt[p] + 1;
                    p += 1;
                }
                if (p + 10 > (size_t)got)
                    break;
                unsigned type = (unsigned)pkt[p] << 8 | pkt[p + 1];
                unsigned rdlen = (unsigned)pkt[p + 8] << 8 | pkt[p + 9];
                p += 10;
                if (p + rdlen > (size_t)got)
                    break;
                if (type == 1 && rdlen == 4) {
                    memcpy(ipBe, pkt + p, 4);
                    ret = 0;
                    break;
                }
                p += rdlen;
            }
        }
    }
    NetSoc_Close(sock);
    return ret;
}

/* GET / from conntest. Returns the HTTP status, or a negative step. */
static int http_conntest(u32 ip, bool *nintendoHeader) {
    int sock = NetSoc_Socket(NETSOC_TCP);
    if (sock < 0)
        return -20;
    int ret = NetSoc_Connect(sock, ip, 80, 5000);
    if (ret < 0) {
        NetSoc_Close(sock);
        return -21;
    }
    static const char req[] = "GET / HTTP/1.0\r\nHost: conntest.nintendowifi.net\r\nConnection: close\r\n\r\n";
    if (NetSoc_Send(sock, req, sizeof req - 1) != (int)(sizeof req - 1)) {
        NetSoc_Close(sock);
        return -22;
    }
    char resp[1024];
    size_t have = 0;
    u64 deadline = ms_now() + 5000;
    while (have < sizeof resp - 1 && ms_now() < deadline) {
        int got = NetSoc_Recv(sock, resp + have, sizeof resp - 1 - have, 1000);
        if (got < 0)
            break;
        if (got == 0) {
            if (NetSoc_Poll(sock, NETSOC_POLL_IN, 0) != 0)
                break; /* closed */
            continue;
        }
        have += (size_t)got;
        resp[have] = 0;
        if (strstr(resp, "\r\n\r\n"))
            break; /* headers are enough */
    }
    resp[have] = 0;
    NetSoc_Close(sock);
    int status = -23;
    if (have > 12 && !strncmp(resp, "HTTP/1.", 7)) {
        status = 0;
        for (int i = 9; i < 12; ++i)
            status = status * 10 + (resp[i] - '0');
    }
    *nintendoHeader = strstr(resp, "X-Organization: Nintendo") != NULL;
    return status;
}

static void NetCheck_Thread(void *arg) {
    Worker *worker = arg;
    Log_Line("NET", "online check: start (setting net_check; nothing here touches the save)");

    Result rc = acInit();
    u32 wifi = 0;
    if (R_SUCCEEDED(rc)) {
        rc = ACU_GetWifiStatus(&wifi);
        acExit();
    }
    if (R_FAILED(rc)) {
        Log_Line("NET", "online check: ac:u refused (0x%08lx); stop", (unsigned long)rc);
        return;
    }
    if (wifi == 0) {
        Log_Line("NET", "online check: console not connected to Wi-Fi (turn wireless on and pick a saved "
                        "connection in System Settings); stop");
        return;
    }
    Log_Line("NET", "online check: Wi-Fi connected (ac status %lu)", (unsigned long)wifi);

    rc = NetSoc_Init(NET_CHECK_SOC_SIZE);
    if (R_FAILED(rc)) {
        Log_Line("NET", "online check: soc:U did not open (0x%08lx); this build cannot reach the network; stop",
                 (unsigned long)rc);
        return;
    }
    u32 me = NetSoc_HostId();
    Log_Line("NET", "online check: soc:U open, console %s an address", me ? "has" : "has NO");

    u32 resolved[HOST_COUNT] = { 0 };
    unsigned ok = 0;
    for (unsigned i = 0; i < HOST_COUNT && Worker_Run(worker); ++i) {
        u64 t0 = ms_now();
        int r = NetSoc_Resolve(kHosts[i], &resolved[i]);
        char ip[16] = "-";
        if (r == 0) {
            NetSoc_FormatIp(resolved[i], ip);
            ++ok;
        }
        Log_Line("NET", "online check: console DNS %s -> %s (%d, %llu ms)", kHosts[i], ip, r,
                 (unsigned long long)(ms_now() - t0));
    }

    u32 dnsServer = s_dnsServer;
    unsigned okOverride = 0;
    u32 viaDns[HOST_COUNT] = { 0 };
    if (dnsServer) {
        for (unsigned i = 0; i < HOST_COUNT && Worker_Run(worker); ++i) {
            u32 addr = 0;
            u64 t0 = ms_now();
            int r = dns_query(dnsServer, kHosts[i], &addr);
            char ip[16] = "-";
            if (r == 0) {
                NetSoc_FormatIp(addr, ip);
                ++okOverride;
                viaDns[i] = addr;
            }
            Log_Line("NET", "online check: wifi_dns %s -> %s (%d, %llu ms)", kHosts[i], ip, r,
                     (unsigned long long)(ms_now() - t0));
        }
    }

    /* The redirect's answers when there are any, as later stages will use. */
    u32 conntestIp = viaDns[0] ? viaDns[0] : resolved[0];
    u32 nasIp = viaDns[1] ? viaDns[1] : resolved[1];
    int conntest = -1;
    bool nintendoHeader = false;
    if (conntestIp && Worker_Run(worker)) {
        u64 t0 = ms_now();
        conntest = http_conntest(conntestIp, &nintendoHeader);
        Log_Line("NET", "online check: conntest HTTP %d%s (%llu ms)", conntest,
                 nintendoHeader ? ", X-Organization: Nintendo" : "", (unsigned long long)(ms_now() - t0));
    }

    int nas = -1;
    if (nasIp && Worker_Run(worker)) {
        int sock = NetSoc_Socket(NETSOC_TCP);
        u64 t0 = ms_now();
        nas = sock < 0 ? sock : NetSoc_Connect(sock, nasIp, 443, 5000);
        NetSoc_Close(sock);
        Log_Line("NET", "online check: nas port 443 %s (%d, %llu ms)", nas == 0 ? "accepts" : "refused", nas,
                 (unsigned long long)(ms_now() - t0));
    }

    NetSoc_Exit();
    Log_Line("NET", "online check: done: wifi=up address=%s dns=%u/%u wifi_dns=%s%u conntest=%d%s nas443=%s",
             me ? "yes" : "no", ok, (unsigned)HOST_COUNT, dnsServer ? "" : "off/", okOverride, conntest,
             nintendoHeader ? "(nintendo)" : "", nas == 0 ? "ok" : "no");
}

void NetCheck_Start(void) {
    if (!PbW2_ConfigGetBool("net_check", false))
        return;
    /* Config is read here, on the main thread, never from the worker. */
    char dnsText[32];
    if (!PbW2_ConfigGetStr("wifi_dns", dnsText, sizeof dnsText) || !dnsText[0])
        snprintf(dnsText, sizeof dnsText, "%s", NET_CHECK_DEFAULT_DNS);
    s_dnsServer = 0;
    if (strcmp(dnsText, "off") && !NetSoc_ParseIp(dnsText, &s_dnsServer)) {
        Log_Line("NET", "online check: wifi_dns='%s' is not an a.b.c.d address; ignored", dnsText);
        s_dnsServer = 0;
    }
    /* Lowest priority, core 0: every step blocks in soc:U, so it costs
     * the game nothing but a few IPC wake-ups. */
    if (!Workers_Start("netcheck", NetCheck_Thread, 0x3F, 0, NULL)) {
        Log_Line("NET", "online check: no worker available; skipped");
    }
}
