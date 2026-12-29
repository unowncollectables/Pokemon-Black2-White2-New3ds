/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PBW2_NET_SOC_H
#define PBW2_NET_SOC_H

#include <3ds/types.h>
#include <stdbool.h>
#include <stddef.h>

/* The 3DS's own TCP/IP sockets (soc:U), spoken to directly.
 *
 * Why not libctru's socket()/connect()/send(): the game links the
 * GameSpy SDK, whose gsPlatformSocket.c defines the BSD names
 * (socket, connect, send, recv, sendto, recvfrom, bind, shutdown,
 * setsockopt, closesocket, inet_addr) as wrappers over the DS stack.
 * libctru's soc objects define the same names, so pulling one of them
 * into the link (even socInit, whose devoptab references soc_sendto)
 * would either fail with duplicate symbols or, worse, have our calls
 * land in the DS wrappers. This layer sends the soc:U IPC commands
 * itself (the command layout follows libctru's soc sources, zlib) and
 * only uses names of its own.
 *
 * Sockets are soc:U handles, not file descriptors. Every function
 * returns >= 0 on success and a negative 3DS socket error otherwise
 * (or the svcSendSyncRequest result when the IPC itself failed).
 * Call from worker threads only: every call can block. */

enum {
    NETSOC_TCP = 1, /* SOCK_STREAM */
    NETSOC_UDP = 2, /* SOCK_DGRAM */
};

/* Open the soc:U session with a context of `contextSize` bytes
 * (multiple of 0x1000). Returns 0 or the failing Result. */
Result NetSoc_Init(u32 contextSize);
void NetSoc_Exit(void);
bool NetSoc_Ready(void);

/* The console's IPv4 address in network byte order, 0 when it has none. */
u32 NetSoc_HostId(void);

int NetSoc_Socket(int type);
int NetSoc_Close(int sock);
int NetSoc_SetNonBlocking(int sock, bool on);
/* Non-blocking connect, bounded by timeoutMs. ipBe is in network byte
 * order, port in host order. */
int NetSoc_Connect(int sock, u32 ipBe, u16 port, int timeoutMs);
/* Start a nonblocking connection. 0 means connected, 1 means wait for
 * NETSOC_POLL_OUT and check for error/hangup, negative means failure. */
int NetSoc_ConnectStart(int sock, u32 ipBe, u16 port);
/* Waits for `events` (NETSOC_POLL_*); returns the revents, 0 on timeout. */
int NetSoc_Poll(int sock, int events, int timeoutMs);
int NetSoc_Send(int sock, const void *buf, size_t len);
int NetSoc_SendTo(int sock, const void *buf, size_t len, u32 ipBe, u16 port);
/* Waits up to timeoutMs for data, then reads what is there (0 = closed
 * by the peer or timed out; NetSoc_Poll tells them apart). */
int NetSoc_Recv(int sock, void *buf, size_t len, int timeoutMs);
/* Nonblocking sockets after poll. 0 is EOF, not a timeout. */
int NetSoc_RecvReady(int sock, void *buf, size_t len);
enum { NETSOC_WOULD_BLOCK = -6 }; /* raw soc:U EAGAIN */
/* Resolve a host name with the console's own DNS. */
int NetSoc_Resolve(const char *name, u32 *ipBe);

/* On the worker, resolve *.nintendowifi.net through server (network
 * byte order, 0 disables). Other names always use console DNS. */
int NetSoc_ResolveWfc(u32 server, const char *name, u32 *ipBe);
struct Worker;
/* As above, checking for cancellation during the custom DNS wait. */
int NetSoc_ResolveWfcWorker(u32 server, const char *name, u32 *ipBe, struct Worker *worker);

enum {
    NETSOC_POLL_IN = 0x01,
    NETSOC_POLL_HUP = 0x04,
    NETSOC_POLL_ERR = 0x08,
    NETSOC_POLL_OUT = 0x10,
    NETSOC_POLL_NVAL = 0x20,
};

/* "a.b.c.d" for a network-order address. */
void NetSoc_FormatIp(u32 ipBe, char out[16]);
/* Parse "a.b.c.d"; false when it is not one. */
bool NetSoc_ParseIp(const char *text, u32 *ipBe);

#endif
