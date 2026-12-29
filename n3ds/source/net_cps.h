/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PBW2_NET_CPS_H
#define PBW2_NET_CPS_H

#include "nitrowifi/cps.h"

struct Worker;

/* One plain TCP stream on a dedicated worker. No fields are added to
 * the DS socket or thread. The caller owns the storage through End. */
typedef struct NetCpsSession {
    OSThread thread;
    CPSSoc socket;
    struct Worker *worker;
    u32 server;
    int fd;
    int dnsResult;
    u64 deadline;
    u8 buffer[1024];
} NetCpsSession;

BOOL NetCps_Begin(NetCpsSession *session, struct Worker *worker, u32 server);
void NetCps_End(NetCpsSession *session);
int NetCps_Lookup(NetCpsSession *session, const char *name, u32 *ipBe);
int NetCps_Probe(NetCpsSession *session, u32 ipBe, u16 port, const char *request, char *reply, u32 capacity);

/* CPS calls these only for an explicitly attached socket. */
BOOL NetCps_Attached(const CPSSoc *soc);
CPSInAddr NetCps_Resolve(const char *name);
u32 NetCps_Connect(CPSSoc *soc);
u32 NetCps_Write(CPSSoc *soc, const u8 *first, u32 n, const u8 *second, u32 m);
u8 *NetCps_Read(CPSSoc *soc, u32 *len);
void NetCps_Consume(CPSSoc *soc, u32 len);
s32 NetCps_Length(CPSSoc *soc);
void NetCps_Close(CPSSoc *soc);

#endif
