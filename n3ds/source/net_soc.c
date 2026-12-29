/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Raw soc:U client. net_soc.h says why this does not use libctru's
 * socket functions. The IPC command numbers and buffer layouts follow
 * libctru's source/services/soc/ (zlib licence, credited in
 * n3ds/THIRD_PARTY.md). */
#include "net_soc.h"
#include "net_dns.h"
#include "workers.h"
#include <3ds.h>
#include <malloc.h>
#include <stdio.h>
#include <string.h>

enum {
    SOC_AF_INET = 2,
    SOC_F_GETFL = 3,
    SOC_F_SETFL = 4,
    SOC_O_NONBLOCK = 0x4, /* the 3DS's value, not newlib's */
    /* Below this size libctru sends and receives through static
     * buffers (commands 0xA and 0x8); the probe never needs more. */
    SOC_SMALL_IO = 0x2000,
};

static Handle s_soc;
static Handle s_mem;
static void *s_context;

struct SocPollFd {
    int fd;
    int events;
    int revents;
};

/* Every soc:U reply is [1] = IPC result, [2] = the call's own value. */
static int reply_value(Result ipc, const u32 *cmdbuf) {
    if (R_FAILED(ipc))
        return (int)ipc;
    if ((int)cmdbuf[1] != 0)
        return (int)cmdbuf[1];
    return (int)cmdbuf[2];
}

static void sockaddr_in_3ds(u8 out[8], u32 ipBe, u16 port) {
    out[0] = 8; /* length */
    out[1] = SOC_AF_INET;
    out[2] = (u8)(port >> 8);
    out[3] = (u8)port;
    memcpy(&out[4], &ipBe, 4);
}

static Result soc_initialize(u32 size) {
    u32 *cmdbuf = getThreadCommandBuffer();
    cmdbuf[0] = IPC_MakeHeader(0x1, 1, 4);
    cmdbuf[1] = size;
    cmdbuf[2] = IPC_Desc_CurProcessId();
    cmdbuf[4] = IPC_Desc_SharedHandles(1);
    cmdbuf[5] = s_mem;
    Result ret = svcSendSyncRequest(s_soc);
    return R_FAILED(ret) ? ret : (Result)cmdbuf[1];
}

Result NetSoc_Init(u32 contextSize) {
    if (s_soc)
        return 0;
    s_context = memalign(0x1000, contextSize);
    if (!s_context)
        return -1;
    Result ret = svcCreateMemoryBlock(&s_mem, (u32)s_context, contextSize, 0, 3);
    if (R_SUCCEEDED(ret))
        ret = srvGetServiceHandle(&s_soc, "soc:U");
    if (R_SUCCEEDED(ret))
        ret = soc_initialize(contextSize);
    if (R_FAILED(ret)) {
        if (s_soc)
            svcCloseHandle(s_soc);
        if (s_mem)
            svcCloseHandle(s_mem);
        s_soc = s_mem = 0;
        free(s_context);
        s_context = NULL;
    }
    return ret;
}

void NetSoc_Exit(void) {
    if (!s_soc)
        return;
    /* Same order as libctru's socExit: drop our view of the shared
     * block, then ask soc:U to shut the context down (which closes
     * any socket still open), then free the memory it no longer maps. */
    svcCloseHandle(s_mem);
    u32 *cmdbuf = getThreadCommandBuffer();
    cmdbuf[0] = IPC_MakeHeader(0x19, 0, 0);
    svcSendSyncRequest(s_soc);
    svcCloseHandle(s_soc);
    s_soc = s_mem = 0;
    free(s_context);
    s_context = NULL;
}

bool NetSoc_Ready(void) {
    return s_soc != 0;
}

u32 NetSoc_HostId(void) {
    if (!s_soc)
        return 0;
    u32 *cmdbuf = getThreadCommandBuffer();
    cmdbuf[0] = IPC_MakeHeader(0x16, 0, 0);
    Result ret = svcSendSyncRequest(s_soc);
    if (R_FAILED(ret) || cmdbuf[1] != 0)
        return 0;
    return cmdbuf[2];
}

int NetSoc_Socket(int type) {
    if (!s_soc)
        return -1;
    u32 *cmdbuf = getThreadCommandBuffer();
    cmdbuf[0] = IPC_MakeHeader(0x2, 3, 2);
    cmdbuf[1] = SOC_AF_INET;
    cmdbuf[2] = (u32)type;
    cmdbuf[3] = 0; /* the 3DS wants protocol 0 */
    cmdbuf[4] = IPC_Desc_CurProcessId();
    return reply_value(svcSendSyncRequest(s_soc), cmdbuf);
}

int NetSoc_Close(int sock) {
    if (!s_soc || sock < 0)
        return -1;
    u32 *cmdbuf = getThreadCommandBuffer();
    cmdbuf[0] = IPC_MakeHeader(0xB, 1, 2);
    cmdbuf[1] = (u32)sock;
    cmdbuf[2] = IPC_Desc_CurProcessId();
    return reply_value(svcSendSyncRequest(s_soc), cmdbuf);
}

static int soc_fcntl(int sock, int cmd, int arg) {
    u32 *cmdbuf = getThreadCommandBuffer();
    cmdbuf[0] = IPC_MakeHeader(0x13, 3, 2);
    cmdbuf[1] = (u32)sock;
    cmdbuf[2] = (u32)cmd;
    cmdbuf[3] = (u32)arg;
    cmdbuf[4] = IPC_Desc_CurProcessId();
    return reply_value(svcSendSyncRequest(s_soc), cmdbuf);
}

int NetSoc_SetNonBlocking(int sock, bool on) {
    if (!s_soc)
        return -1;
    int flags = soc_fcntl(sock, SOC_F_GETFL, 0);
    if (flags < 0)
        return flags;
    flags = on ? (flags | SOC_O_NONBLOCK) : (flags & ~SOC_O_NONBLOCK);
    return soc_fcntl(sock, SOC_F_SETFL, flags);
}

int NetSoc_Poll(int sock, int events, int timeoutMs) {
    if (!s_soc)
        return -1;
    struct SocPollFd fd = { sock, events, 0 };
    u32 *cmdbuf = getThreadCommandBuffer();
    cmdbuf[0] = IPC_MakeHeader(0x14, 2, 4);
    cmdbuf[1] = 1;
    cmdbuf[2] = (u32)timeoutMs;
    cmdbuf[3] = IPC_Desc_CurProcessId();
    cmdbuf[5] = IPC_Desc_StaticBuffer(sizeof fd, 10);
    cmdbuf[6] = (u32)&fd;
    u32 *staticbufs = getThreadStaticBuffers();
    u32 saved0 = staticbufs[0], saved1 = staticbufs[1];
    staticbufs[0] = IPC_Desc_StaticBuffer(sizeof fd, 0);
    staticbufs[1] = (u32)&fd;
    Result ipc = svcSendSyncRequest(s_soc);
    staticbufs[0] = saved0;
    staticbufs[1] = saved1;
    int ret = reply_value(ipc, cmdbuf);
    if (ret < 0)
        return ret;
    return ret == 0 ? 0 : fd.revents;
}

static int soc_connect_start(int sock, u32 ipBe, u16 port) {
    if (!s_soc)
        return -1;
    int ret = NetSoc_SetNonBlocking(sock, true);
    if (ret < 0)
        return ret;
    u8 addr[8];
    sockaddr_in_3ds(addr, ipBe, port);
    u32 *cmdbuf = getThreadCommandBuffer();
    cmdbuf[0] = IPC_MakeHeader(0x6, 2, 4);
    cmdbuf[1] = (u32)sock;
    cmdbuf[2] = sizeof addr;
    cmdbuf[3] = IPC_Desc_CurProcessId();
    cmdbuf[5] = IPC_Desc_StaticBuffer(sizeof addr, 0);
    cmdbuf[6] = (u32)addr;
    Result ipc = svcSendSyncRequest(s_soc);
    if (R_FAILED(ipc))
        return (int)ipc;
    if ((int)cmdbuf[1] != 0)
        return (int)cmdbuf[1];
    return (int)cmdbuf[2];
}

int NetSoc_ConnectStart(int sock, u32 ipBe, u16 port) {
    /* soc:U index 26 maps to EINPROGRESS in libctru's soc_common.
     * An immediate refusal must not be turned into a successful poll. */
    int result = soc_connect_start(sock, ipBe, port);
    if (result == -26)
        return 1;
    return result > 0 ? -1 : result;
}

int NetSoc_Connect(int sock, u32 ipBe, u16 port, int timeoutMs) {
    int ret = NetSoc_ConnectStart(sock, ipBe, port);
    if (ret <= 0)
        return ret;
    int revents = NetSoc_Poll(sock, NETSOC_POLL_OUT, timeoutMs);
    if (revents < 0)
        return revents;
    if (revents == 0)
        return -2; /* timed out */
    if (!(revents & NETSOC_POLL_OUT) || (revents & (NETSOC_POLL_ERR | NETSOC_POLL_HUP | NETSOC_POLL_NVAL)))
        return -3;
    return 0;
}

static int soc_sendto(int sock, const void *buf, size_t len, const u8 *addr, u32 addrLen) {
    if (!s_soc)
        return -1;
    if (len >= SOC_SMALL_IO)
        len = SOC_SMALL_IO - 1;
    u8 empty[8] = { 0 };
    u32 *cmdbuf = getThreadCommandBuffer();
    cmdbuf[0] = IPC_MakeHeader(0xA, 4, 6);
    cmdbuf[1] = (u32)sock;
    cmdbuf[2] = (u32)len;
    cmdbuf[3] = 0;
    cmdbuf[4] = addrLen;
    cmdbuf[5] = IPC_Desc_CurProcessId();
    cmdbuf[7] = IPC_Desc_StaticBuffer(len, 2);
    cmdbuf[8] = (u32)buf;
    cmdbuf[9] = IPC_Desc_StaticBuffer(addrLen, 1);
    cmdbuf[10] = (u32)(addr ? addr : empty);
    return reply_value(svcSendSyncRequest(s_soc), cmdbuf);
}

int NetSoc_Send(int sock, const void *buf, size_t len) {
    return soc_sendto(sock, buf, len, NULL, 0);
}

int NetSoc_SendTo(int sock, const void *buf, size_t len, u32 ipBe, u16 port) {
    u8 addr[8];
    sockaddr_in_3ds(addr, ipBe, port);
    return soc_sendto(sock, buf, len, addr, sizeof addr);
}

int NetSoc_Recv(int sock, void *buf, size_t len, int timeoutMs) {
    if (!s_soc)
        return -1;
    int revents = NetSoc_Poll(sock, NETSOC_POLL_IN, timeoutMs);
    if (revents <= 0)
        return revents;
    return NetSoc_RecvReady(sock, buf, len);
}

int NetSoc_RecvReady(int sock, void *buf, size_t len) {
    if (!s_soc)
        return -1;
    if (len >= SOC_SMALL_IO)
        len = SOC_SMALL_IO - 1;
    u8 addr[0x1C];
    u32 *cmdbuf = getThreadCommandBuffer();
    cmdbuf[0] = IPC_MakeHeader(0x8, 4, 2);
    cmdbuf[1] = (u32)sock;
    cmdbuf[2] = (u32)len;
    cmdbuf[3] = 0;
    cmdbuf[4] = 0; /* no source address wanted */
    cmdbuf[5] = IPC_Desc_CurProcessId();
    u32 *staticbufs = getThreadStaticBuffers();
    u32 saved[4] = { staticbufs[0], staticbufs[1], staticbufs[2], staticbufs[3] };
    staticbufs[0] = IPC_Desc_StaticBuffer(len, 0);
    staticbufs[1] = (u32)buf;
    staticbufs[2] = IPC_Desc_StaticBuffer(0, 0);
    staticbufs[3] = (u32)addr;
    Result ipc = svcSendSyncRequest(s_soc);
    memcpy(staticbufs, saved, sizeof saved);
    return reply_value(ipc, cmdbuf);
}

int NetSoc_Resolve(const char *name, u32 *ipBe) {
    if (!s_soc)
        return -1;
    /* gethostbyname's reply: [4] = address count, addresses from
     * 0x1908, 16 bytes apart (libctru's soc_gethostbyname.c). */
    static u8 out[0x1A88];
    static LightLock lock = 1; /* unlocked LightLock */
    size_t nameLen = strlen(name) + 1;
    LightLock_Lock(&lock);
    u32 *cmdbuf = getThreadCommandBuffer();
    cmdbuf[0] = IPC_MakeHeader(0xD, 2, 2);
    cmdbuf[1] = nameLen;
    cmdbuf[2] = sizeof out;
    cmdbuf[3] = (nameLen << 14) | 0xC02;
    cmdbuf[4] = (u32)name;
    u32 *staticbufs = getThreadStaticBuffers();
    u32 saved0 = staticbufs[0], saved1 = staticbufs[1];
    staticbufs[0] = IPC_Desc_StaticBuffer(sizeof out, 0);
    staticbufs[1] = (u32)out;
    Result ipc = svcSendSyncRequest(s_soc);
    staticbufs[0] = saved0;
    staticbufs[1] = saved1;
    int ret = reply_value(ipc, cmdbuf);
    if (ret >= 0) {
        u32 count;
        memcpy(&count, out + 4, sizeof count);
        if (count == 0) {
            ret = -4;
        } else {
            memcpy(ipBe, out + 0x1908, 4);
            ret = 0;
        }
    }
    LightLock_Unlock(&lock);
    return ret;
}

int NetSoc_ResolveWfc(u32 server, const char *name, u32 *ipBe) {
    return NetSoc_ResolveWfcWorker(server, name, ipBe, NULL);
}

int NetSoc_ResolveWfcWorker(u32 server, const char *name, u32 *ipBe, Worker *worker) {
    if (!name || !*name || !ipBe)
        return DNS_BAD_NAME;
    if (!server || !dns_wfc_host(name))
        return NetSoc_Resolve(name, ipBe);

    u8 query[DNS_PACKET], reply[DNS_PACKET + 1];
    int n = dns_question(query, name, (u16)(svcGetSystemTick() ^ 0x5157));
    if (n < 0)
        return n;
    int sock = NetSoc_Socket(NETSOC_UDP);
    if (sock < 0)
        return DNS_SOCKET;
    int result = DNS_SEND;
    if (soc_connect_start(sock, server, 53) == 0 && NetSoc_Send(sock, query, n) == n) {
        /* The extra byte distinguishes oversized packets from full replies. */
        int got = 0;
        int slice = worker ? 100 : 3000;
        for (int left = 3000; left > 0; left -= slice) {
            if (worker && !Worker_Run(worker)) {
                got = -1;
                break;
            }
            int events = NetSoc_Poll(sock, NETSOC_POLL_IN, slice);
            if (!events)
                continue;
            got = events > 0 && (events & NETSOC_POLL_IN)
                      ? NetSoc_RecvReady(sock, reply, sizeof reply) : -1;
            break;
        }
        if (got <= 0) {
            result = got ? DNS_RECEIVE : DNS_TIMEOUT;
        } else {
            uint32_t address;
            result = dns_answer(query, reply, (size_t)got, &address);
            if (!result)
                *ipBe = address;
        }
    }
    NetSoc_Close(sock);
    return result;
}

void NetSoc_FormatIp(u32 ipBe, char out[16]) {
    const u8 *b = (const u8 *)&ipBe;
    snprintf(out, 16, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
}

bool NetSoc_ParseIp(const char *text, u32 *ipBe) {
    u8 b[4];
    for (int i = 0; i < 4; ++i) {
        if (*text < '0' || *text > '9')
            return false;
        unsigned v = 0;
        int digits = 0;
        while (*text >= '0' && *text <= '9' && digits < 4) {
            v = v * 10 + (unsigned)(*text++ - '0');
            ++digits;
        }
        if (v > 255 || digits > 3)
            return false;
        b[i] = (u8)v;
        if (i < 3 && *text++ != '.')
            return false;
    }
    if (*text)
        return false;
    memcpy(ipBe, b, 4);
    return true;
}
