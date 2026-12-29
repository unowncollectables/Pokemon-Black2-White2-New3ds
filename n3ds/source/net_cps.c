/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Scoped NitroWiFi TCP transport for the 3DS startup worker. No network
 * service, login, or game state is created here. The existing check owns
 * the soc:U session and the list of hosts it will contact. */
#include "net_cps.h"
#include "net_soc.h"
#include "workers.h"
#include <string.h>

extern BOOL PbW2_EnterServiceThread(OSThread *thread);
extern void PbW2_LeaveServiceThread(OSThread *thread);
static __thread NetCpsSession *s_active;

BOOL NetCps_Begin(NetCpsSession *s, Worker *worker, u32 server) {
    if (!s || s_active || !Worker_Run(worker) || !NetSoc_Ready())
        return FALSE;
    if (!PbW2_EnterServiceThread(&s->thread))
        return FALSE;
    memset(s, 0, sizeof *s);
    s->fd = -1;
    s->server = server;
    s->worker = worker;
    s->socket.rcvbuf.data = s->buffer;
    s->socket.rcvbuf.size = sizeof s->buffer;
    s_active = s;
    CPS_SocRegister(&s->socket);
    CPS_SocUse();
    return TRUE;
}

BOOL NetCps_Attached(const CPSSoc *soc) {
    return s_active && soc == &s_active->socket;
}

void NetCps_Close(CPSSoc *soc) {
    int fd = s_active->fd;
    s_active->fd = -1;
    soc->state = CPS_STT_CLOSED;
    soc->rcvbuf_len = 0;
    if (fd >= 0)
        NetSoc_Close(fd);
}

void NetCps_End(NetCpsSession *s) {
    if (!s || s != s_active)
        return;
    CPS_SocRelease();
    CPS_SocUnRegister();
    s_active = NULL;
    PbW2_LeaveServiceThread(&s->thread);
}

CPSInAddr NetCps_Resolve(const char *name) {
    u32 addr = 0;
    NetCpsSession *s = s_active;
    s->dnsResult = -1;
    if (!name || !*name || !Worker_Run(s->worker))
        return 0;
    if (NetSoc_ParseIp(name, &addr))
        s->dnsResult = 0;
    else
        s->dnsResult = NetSoc_ResolveWfcWorker(s->server, name, &addr, s->worker);
    /* CPS stores 192.0.2.1 as 0xc0000201. soc:U uses network order. */
    return s->dnsResult == 0 ? __builtin_bswap32(addr) : 0;
}

int NetCps_Lookup(NetCpsSession *s, const char *name, u32 *ipBe) {
    if (!s || s != s_active || !ipBe)
        return -1;
    CPSInAddr address = CPS_Resolve(name);
    if (!s->dnsResult && address)
        *ipBe = __builtin_bswap32(address);
    return s->dnsResult ? s->dnsResult : (address ? 0 : -1);
}

/* A single monotonic budget covers all fragments and would-block retries.
 * Keep each TCP wait well below the worker shutdown budget. */
static void start_budget(void) {
    s_active->deadline = svcGetSystemTick() + 5ULL * SYSCLOCK_ARM11;
}

static int wait_ready(int event, bool block) {
    NetCpsSession *s = s_active;
    do {
        if (!Worker_Run(s->worker) || (block && svcGetSystemTick() >= s->deadline))
            return -1;
        int flags = NetSoc_Poll(s->fd, event, block ? 100 : 0);
        if (!Worker_Run(s->worker) || flags < 0 || (flags & (NETSOC_POLL_ERR | NETSOC_POLL_NVAL)))
            return -1;
        /* Data may still be readable on a half-closed stream. */
        if ((flags & NETSOC_POLL_HUP) && !(event == NETSOC_POLL_IN && (flags & event)))
            return -1;
        if (flags & event)
            return 1;
    } while (block);
    return 0;
}

u32 NetCps_Connect(CPSSoc *soc) {
    NetCpsSession *s = s_active;
    if (s->fd >= 0 || !soc->remote_ip || !soc->remote_port || !Worker_Run(s->worker))
        return 1;
    s->fd = NetSoc_Socket(NETSOC_TCP);
    if (s->fd < 0)
        return 1;
    start_budget();
    int result = NetSoc_ConnectStart(s->fd, __builtin_bswap32(soc->remote_ip), soc->remote_port);
    if (result < 0 || (result && wait_ready(NETSOC_POLL_OUT, true) != 1)) {
        NetCps_Close(soc);
        return 1;
    }
    soc->state = CPS_STT_ESTABLISHED;
    return 0;
}

static bool send_piece(const u8 *data, u32 len) {
    while (len) {
        if (wait_ready(NETSOC_POLL_OUT, true) != 1)
            return false;
        int n = NetSoc_Send(s_active->fd, data, len);
        if (n == NETSOC_WOULD_BLOCK)
            continue;
        if (n <= 0 || (u32)n > len)
            return false;
        data += n;
        len -= n;
    }
    return true;
}

u32 NetCps_Write(CPSSoc *soc, const u8 *first, u32 n, const u8 *second, u32 m) {
    if (soc->state != CPS_STT_ESTABLISHED || (n && !first) || (m && !second) || n + m < n)
        return 0;
    if (!send_piece(first, n) || !send_piece(second, m)) {
        /* A partially sent command cannot safely be replayed. */
        NetCps_Close(soc);
        return 0;
    }
    return n + m;
}

static s32 fill(CPSSoc *soc, bool block) {
    if (soc->rcvbuf_len)
        return (s32)soc->rcvbuf_len;
    if (soc->state != CPS_STT_ESTABLISHED)
        return -1;
    for (;;) {
        int ready = wait_ready(NETSOC_POLL_IN, block);
        if (!ready)
            return 0;
        if (ready < 0)
            break;
        int n = NetSoc_RecvReady(s_active->fd, soc->rcvbuf.data, soc->rcvbuf.size);
        if (n == NETSOC_WOULD_BLOCK) {
            if (!block)
                return 0;
            continue;
        }
        if (n <= 0 || (u32)n > soc->rcvbuf.size)
            break;
        soc->rcvbuf_len = (u32)n;
        return n;
    }
    NetCps_Close(soc);
    return -1;
}

s32 NetCps_Length(CPSSoc *soc) {
    return fill(soc, false);
}

u8 *NetCps_Read(CPSSoc *soc, u32 *len) {
    *len = 0;
    if (fill(soc, true) <= 0)
        return NULL;
    *len = soc->rcvbuf_len;
    return soc->rcvbuf.data;
}

void NetCps_Consume(CPSSoc *soc, u32 len) {
    if (len >= soc->rcvbuf_len) {
        soc->rcvbuf_len = 0;
    } else if (len) {
        soc->rcvbuf_len -= len;
        memmove(soc->rcvbuf.data, soc->rcvbuf.data + len, soc->rcvbuf_len);
    }
}

/* Run the existing conntest GET or the connect-only NAS check through
 * the public CPS API. No request is sent on the NAS connection. */
int NetCps_Probe(NetCpsSession *s, u32 ipBe, u16 port, const char *request, char *reply, u32 capacity) {
    if (!s || s != s_active || (request && (!reply || capacity < 2)))
        return -20;
    CPS_SocBind(0, port, __builtin_bswap32(ipBe));
    if (CPS_TcpConnect())
        return -21;
    int result = 0;
    if (request) {
        u32 len = strlen(request);
        if (CPS_SocWrite((u8 *)request, len) != len) {
            result = -22;
        } else {
            u32 have = 0;
            result = -23;
            while (have < capacity - 1) {
                u32 n;
                const u8 *data = CPS_SocRead(&n);
                if (!data || !n)
                    break;
                if (n > capacity - 1 - have)
                    n = capacity - 1 - have;
                memcpy(reply + have, data, n);
                CPS_SocConsume(n);
                have += n;
                reply[have] = 0;
                if (strstr(reply, "\r\n\r\n")) {
                    result = (int)have;
                    break;
                }
            }
        }
    }
    CPS_TcpShutdown();
    CPS_TcpClose();
    return result;
}
