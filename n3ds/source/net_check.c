/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Online check (setting net_check, SYSTEM tab, default on).
 *
 * Wireless stages W1 and W2 (docs/WIRELESS.md). One launch check:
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
 * ends. The optional CPS test uses a private socket on that worker,
 * with the same hosts and no login, game session or save access. */
#include "net_check.h"
#include "config.h"
#include "log.h"
#include "net_soc.h"
#include "workers.h"
struct NetCpsSession;
#if defined(PBW2_LINK_GAME)
#include "net_cps.h"
#endif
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
static bool s_testCps;

/* Only publish string literals. Settings can be open while the worker runs. */
static const char *s_status;
static void test_status(const char *message) {
    if (s_testCps)
        __atomic_store_n(&s_status, message, __ATOMIC_RELEASE);
}

const char *NetCheck_TestStatus(void) {
    return __atomic_load_n(&s_status, __ATOMIC_ACQUIRE);
}

static u64 ms_now(void) {
    return osGetTime();
}

/* GET / from conntest. Returns bytes received or a negative step. */
static int direct_get(u32 ip, const char *req, char *resp, size_t capacity) {
    int sock = NetSoc_Socket(NETSOC_TCP);
    if (sock < 0)
        return -20;
    int ret = NetSoc_Connect(sock, ip, 80, 5000);
    if (ret < 0) {
        NetSoc_Close(sock);
        return -21;
    }
    size_t length = strlen(req);
    if (NetSoc_Send(sock, req, length) != (int)length) {
        NetSoc_Close(sock);
        return -22;
    }
    size_t have = 0;
    u64 deadline = ms_now() + 5000;
    while (have < capacity - 1 && ms_now() < deadline) {
        int got = NetSoc_Recv(sock, resp + have, capacity - 1 - have, 1000);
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
    return (int)have;
}

static int http_conntest(u32 ip, bool *nintendoHeader, struct NetCpsSession *session) {
    static const char req[] = "GET / HTTP/1.0\r\nHost: conntest.nintendowifi.net\r\nConnection: close\r\n\r\n";
    char resp[1024];
    int have;
#if defined(PBW2_LINK_GAME)
    if (session)
        have = NetCps_Probe(session, ip, 80, req, resp, sizeof resp);
    else
#else
    (void)session;
#endif
        have = direct_get(ip, req, resp, sizeof resp);
    if (have < 0)
        return have;
    int status = -23;
    if (have >= 13 && !strncmp(resp, "HTTP/1.", 7) && (resp[7] == '0' || resp[7] == '1') && resp[8] == ' ' &&
        resp[9] >= '1' && resp[9] <= '5' && resp[10] >= '0' && resp[10] <= '9' &&
        resp[11] >= '0' && resp[11] <= '9' && (resp[12] == ' ' || resp[12] == '\r')) {
        status = 0;
        for (int i = 9; i < 12; ++i)
            status = status * 10 + (resp[i] - '0');
    }
    const char *headersEnd = strstr(resp, "\r\n\r\n");
    const char *organization = strstr(resp, "\r\nX-Organization: Nintendo\r\n");
    *nintendoHeader = headersEnd && organization && organization < headersEnd;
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
        test_status("Wi-Fi status unavailable. Check console settings.");
        Log_Line("NET", "online check: ac:u refused (0x%08lx); stop", (unsigned long)rc);
        return;
    }
    if (wifi == 0) {
        test_status("No Wi-Fi connection. Connect and launch again.");
        Log_Line("NET", "online check: console not connected to Wi-Fi (turn wireless on and pick a saved "
                        "connection in System Settings); stop");
        return;
    }
    Log_Line("NET", "online check: Wi-Fi connected (ac status %lu)", (unsigned long)wifi);

    rc = NetSoc_Init(NET_CHECK_SOC_SIZE);
    if (R_FAILED(rc)) {
        test_status("3DS socket service unavailable.");
        Log_Line("NET", "online check: soc:U did not open (0x%08lx); this build cannot reach the network; stop",
                 (unsigned long)rc);
        return;
    }
    u32 me = NetSoc_HostId();
    Log_Line("NET", "online check: soc:U open, console %s an address", me ? "has" : "has NO");

    struct NetCpsSession *session = NULL;
#if defined(PBW2_LINK_GAME)
    NetCpsSession storage;
    if (s_testCps) {
        if (!NetCps_Begin(&storage, worker, s_dnsServer)) {
            test_status("Could not start the WFC socket test.");
            Log_Line("NET", "online check: CPS worker unavailable; stop");
            NetSoc_Exit();
            return;
        }
        session = &storage;
        Log_Line("NET", "online check: CPS socket test active");
    }
#endif
    u32 resolved[HOST_COUNT] = { 0 };
    unsigned ok = 0;
    for (unsigned i = 0; i < HOST_COUNT && Worker_Run(worker); ++i) {
        u64 t0 = ms_now();
        int r;
#if defined(PBW2_LINK_GAME)
        if (session && !s_dnsServer)
            r = NetCps_Lookup(session, kHosts[i], &resolved[i]);
        else
#endif
            r = NetSoc_Resolve(kHosts[i], &resolved[i]);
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
            int r;
#if defined(PBW2_LINK_GAME)
            if (session)
                r = NetCps_Lookup(session, kHosts[i], &addr);
            else
#endif
                r = NetSoc_ResolveWfc(dnsServer, kHosts[i], &addr);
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
    bool requireOverride = session && dnsServer;
    u32 conntestIp = (requireOverride || viaDns[0]) ? viaDns[0] : resolved[0];
    u32 nasIp = (requireOverride || viaDns[1]) ? viaDns[1] : resolved[1];
    int conntest = -1;
    bool nintendoHeader = false;
    if (conntestIp && Worker_Run(worker)) {
        u64 t0 = ms_now();
        conntest = http_conntest(conntestIp, &nintendoHeader, session);
        Log_Line("NET", "online check: conntest HTTP %d%s (%llu ms)", conntest,
                 nintendoHeader ? ", X-Organization: Nintendo" : "", (unsigned long long)(ms_now() - t0));
    }

    int nas = -1;
    if (nasIp && Worker_Run(worker)) {
        u64 t0 = ms_now();
#if defined(PBW2_LINK_GAME)
        if (session)
            nas = NetCps_Probe(session, nasIp, 443, NULL, NULL, 0);
        else
#endif
        {
            int sock = NetSoc_Socket(NETSOC_TCP);
            nas = sock < 0 ? sock : NetSoc_Connect(sock, nasIp, 443, 5000);
            if (sock >= 0)
                NetSoc_Close(sock);
        }
        Log_Line("NET", "online check: nas port 443 %s (%d, %llu ms)", nas == 0 ? "accepts" : "refused", nas,
                 (unsigned long long)(ms_now() - t0));
    }

#if defined(PBW2_LINK_GAME)
    if (session) {
        NetCps_End(session);
        if (!Worker_Run(worker))
            test_status("WFC socket test stopped.");
        else if (!conntestIp || !nasIp)
            test_status("WFC name lookup failed. Check your DNS settings.");
        else if (conntest < 0)
            test_status("WFC HTTP test failed. No login attempted.");
        else if (conntest != 200 || !nintendoHeader)
            test_status("Unexpected WFC HTTP reply. Check Wi-Fi and DNS.");
        else if (nas != 0)
            test_status("HTTP passed. Login server port 443 unreachable.");
        else
            test_status("WFC DNS, HTTP and TCP passed. Login not tested.");
        Log_Line("3DS", "WFC socket test: %s", NetCheck_TestStatus());
    }
#endif
    NetSoc_Exit();
    Log_Line("NET", "online check: done: wifi=up address=%s dns=%u/%u wifi_dns=%s%u conntest=%d%s nas443=%s",
             me ? "yes" : "no", ok, (unsigned)HOST_COUNT, dnsServer ? "" : "off/", okOverride, conntest,
             nintendoHeader ? "(nintendo)" : "", nas == 0 ? "ok" : "no");
}

void NetCheck_Start(void) {
    /* Config is read here, on the main thread, never from the worker. */
#if defined(PBW2_LINK_GAME)
    s_testCps = PbW2_ConfigGetBool("wfc_socket_test", false);
#endif
    if (!PbW2_ConfigGetBool("net_check", true)) {
        test_status("Enable Online check and launch again to run this test.");
        return;
    }
    test_status("Checking WFC sockets. No login or save upload.");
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
        test_status("No worker available for the WFC socket test.");
        Log_Line("NET", "online check: no worker available; skipped");
    }
}
