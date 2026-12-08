/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The DS wireless manager (WM) API that the game's local-wireless helper
 * (src/wifi/device/wih.c) drives: the C-Gear's background search, the
 * Union Room, the Entralink link and the trade and battle desks.
 *
 * Setting cgear_radio (SYSTEM "C-Gear wireless", default ON): a DS radio
 * with nobody in range. Every call starts, and its result reaches the
 * callback a frame later, as it would from the DS's ARM7: the radio
 * initialises, scans find no one, a parent's beacons go out and no child
 * answers. The C-Gear runs its search quietly and finds nobody, as a real
 * DS does alone in a room. The shape is the SoulSilver port's
 * (soulsilver3ds/platform/wm_uds.c, whose stand-in half is pspoke's
 * services/wm_absent.c, GPL-3.0); the calls are B2W2's (WM_StartScanEx,
 * data sharing).
 *
 * Setting off: WM_Initialize fails at once with WM_ERRCODE_FAILED, which
 * the game reports as a wireless error (the behaviour before this file,
 * whose void stubs returned whatever r0 held and so failed the same way).
 *
 * Results are delivered by PbW2_WmPump on the game thread, right after
 * the V-blank handler (os_host.c OS_WaitIrq), where the DS's WM FIFO
 * interrupt would have run them. Nothing here touches the save.
 *
 * The WM driver calls underneath WCM (WM_Init, WM_Enable, WM_PowerOn,
 * WM_Finish, WM_StartDCF, ...) are net_bottom.c's, unchanged: Wi-Fi
 * Connection does not go through this stand-in. WM_StartScanEx is shared;
 * WCM never reaches it because its WM_Enable fails first. */
#include "nitro/wm.h"

#include "config.h"
#include "log.h"
#include "stub_log.h"

#include <string.h>

extern u64 osGetTime(void);

typedef union {
    WMCallback base;
    WMStartParentCallback parent;
    WMStartScanExCallback scan;
    WMStartConnectCallback connect;
    WMStartMPCallback mp;
    WMMeasureChannelCallback measure;
    WMPortSendCallback send;
} WmResult;

typedef struct {
    WMCallbackFunc fn;
    u64 dueMs;
    u32 dueFrame;
    WmResult r;
} WmPending;

enum { WM_QUEUE = 32 };

static WmPending s_queue[WM_QUEUE];
static int s_queued;
static u32 s_frame;
static BOOL s_initialized;
static BOOL s_parent;
static WMCallbackFunc s_parentCallback;
static u64 s_nextBeaconMs;
static u16 s_beaconMs = 200;
static u16 s_tgid;
static u32 s_starts, s_scans;

/* Queue a result for fn, delivered no sooner than ms from now and never
 * in the frame that asked (the DS answers from the ARM7, never inline). */
static WmResult *post(WMCallbackFunc fn, u16 apiid, unsigned ms) {
    static WmResult s_unused;
    if (fn == NULL || s_queued == WM_QUEUE) {
        if (fn != NULL) PBW2_STUB_LOG("WIRELESS", "WM stand-in: result queue full (dropped)");
        memset(&s_unused, 0, sizeof s_unused);
        return &s_unused;
    }
    WmPending *p = &s_queue[s_queued++];
    memset(p, 0, sizeof *p);
    p->fn = fn;
    p->dueMs = osGetTime() + ms;
    p->dueFrame = s_frame + 1;
    p->r.base.apiid = apiid;
    p->r.base.errcode = WM_ERRCODE_SUCCESS;
    return &p->r;
}

static WMErrCode done(WMCallbackFunc fn, u16 apiid) {
    post(fn, apiid, 0);
    return WM_ERRCODE_OPERATING;
}

static void drop(u16 apiid) {
    int j = 0;
    for (int i = 0; i < s_queued; ++i)
        if (s_queue[i].r.base.apiid != apiid) s_queue[j++] = s_queue[i];
    s_queued = j;
}

static void stop_parent(void) {
    s_parent = FALSE;
    s_parentCallback = NULL;
}

/* Game thread, once per frame after the V-blank handler. */
void PbW2_WmPump(void) {
    ++s_frame;
    if (s_queued == 0 && !s_parent) return;
    u64 now = osGetTime();
    for (int i = 0; i < s_queued;) {
        if (s_queue[i].dueMs > now || (s32)(s_frame - s_queue[i].dueFrame) < 0) {
            ++i;
            continue;
        }
        WmPending p = s_queue[i];
        memmove(&s_queue[i], &s_queue[i + 1], (size_t)(s_queued - i - 1) * sizeof s_queue[0]);
        --s_queued;
        p.fn(&p.r); /* may post more; they are due next frame at the earliest */
    }
    if (s_parent && s_parentCallback != NULL && now >= s_nextBeaconMs) {
        WMStartParentCallback b;
        memset(&b, 0, sizeof b);
        b.apiid = WM_APIID_START_PARENT;
        b.errcode = WM_ERRCODE_SUCCESS;
        b.state = WM_STATECODE_BEACON_SENT;
        s_nextBeaconMs = now + s_beaconMs;
        s_parentCallback(&b);
    }
}

WMErrCode WM_Initialize(void *wmBuf, WMCallbackFunc callback, u16 dmaNo) {
    (void)wmBuf;
    (void)dmaNo;
    if (!PbW2_ConfigGetBool("cgear_radio", true)) {
        Log_Line("WIRELESS", "WM_Initialize refused (setting cgear_radio off): the game shows its wireless error");
        return WM_ERRCODE_FAILED;
    }
    if (!s_initialized) {
        ++s_starts;
        Log_Line("WIRELESS", "WM stand-in on (start %lu): radio on, nobody in range (setting cgear_radio)",
                 (unsigned long)s_starts);
    }
    s_initialized = TRUE;
    return done(callback, WM_APIID_INITIALIZE);
}

WMErrCode WM_InitializeForListening(void *wmBuf, WMCallbackFunc callback, u16 dmaNo, BOOL extra) {
    (void)extra;
    return WM_Initialize(wmBuf, callback, dmaNo);
}

WMErrCode WM_Reset(WMCallbackFunc callback) {
    stop_parent();
    drop(WM_APIID_START_SCAN_EX);
    return done(callback, WM_APIID_RESET);
}

WMErrCode WM_End(WMCallbackFunc callback) {
    stop_parent();
    s_queued = 0;
    if (s_initialized)
        Log_Line("WIRELESS", "WM stand-in off (game ended the session; %lu scans)", (unsigned long)s_scans);
    s_initialized = FALSE;
    s_scans = 0;
    return done(callback, WM_APIID_END);
}

WMErrCode WM_SetIndCallback(WMCallbackFunc callback) {
    (void)callback;
    return WM_ERRCODE_SUCCESS;
}

WMErrCode WM_SetPortCallback(u16 port, WMCallbackFunc callback, void *arg) {
    (void)port;
    (void)callback;
    (void)arg;
    return WM_ERRCODE_SUCCESS;
}

WMErrCode WM_SetLifeTime(WMCallbackFunc callback, u16 tableNumber, u16 camLifeTime, u16 frameLifeTime,
                         u16 mpLifeTime) {
    (void)tableNumber;
    (void)camLifeTime;
    (void)frameLifeTime;
    (void)mpLifeTime;
    return done(callback, WM_APIID_SET_LIFETIME);
}

WMErrCode WM_SetParentParameter(WMCallbackFunc callback, const WMParentParam *param) {
    if (param != NULL && param->beaconPeriod != 0) s_beaconMs = param->beaconPeriod;
    return done(callback, WM_APIID_SET_P_PARAM);
}

WMErrCode WM_SetGameInfo(WMCallbackFunc callback, const u16 *userGameInfo, u16 gameInfoSize, u32 ggid, u16 tgid,
                         u8 attr) {
    (void)userGameInfo;
    (void)gameInfoSize;
    (void)ggid;
    (void)tgid;
    (void)attr;
    return done(callback, WM_APIID_SET_GAMEINFO);
}

WMErrCode WM_StartParent(WMCallbackFunc callback) {
    WmResult *r = post(callback, WM_APIID_START_PARENT, 0);
    r->parent.state = WM_STATECODE_PARENT_START;
    s_parent = TRUE;
    s_parentCallback = callback;
    s_nextBeaconMs = osGetTime() + s_beaconMs;
    return WM_ERRCODE_OPERATING;
}

WMErrCode WM_EndParent(WMCallbackFunc callback) {
    stop_parent();
    return done(callback, WM_APIID_END_PARENT);
}

/* Nobody is connected, so the send reaches no one; the send itself is
 * reported done. */
WMErrCode WM_SetMPDataToPortEx(WMCallbackFunc callback, void *arg, const u16 *sendData, u16 sendDataSize,
                               u16 destBitmap, u16 port, u16 prio) {
    (void)prio;
    WmResult *r = post(callback, WM_APIID_PORT_SEND, 0);
    r->send.state = WM_STATECODE_PORT_SEND;
    r->send.port = port;
    r->send.destBitmap = destBitmap;
    r->send.sentBitmap = 0;
    r->send.data = sendData;
    r->send.length = sendDataSize;
    r->send.callback = callback;
    r->send.arg = arg;
    return WM_ERRCODE_OPERATING;
}

WMErrCode WM_StartMP(WMCallbackFunc callback, u16 *recvBuf, u16 recvBufSize, u16 *sendBuf, u16 sendBufSize,
                     u16 mpFreq) {
    (void)recvBufSize;
    (void)sendBuf;
    (void)sendBufSize;
    (void)mpFreq;
    WmResult *r = post(callback, WM_APIID_START_MP, 0);
    r->mp.state = WM_STATECODE_MP_START;
    r->mp.recvBuf = (WMMpRecvBuf *)recvBuf;
    return WM_ERRCODE_OPERATING;
}

WMErrCode WM_EndMP(WMCallbackFunc callback) {
    return done(callback, WM_APIID_END_MP);
}

/* Sizes in the range the SDK computes for a small parent; the stand-in
 * never writes these buffers. */
int WM_GetMPReceiveBufferSize(void) {
    return 0x400;
}

int WM_GetMPSendBufferSize(void) {
    return 0x220;
}

/* A scan of one channel that finds no parent, after the dwell time the
 * game asked for (the DS reports each channel as it finishes it). */
WMErrCode WM_StartScanEx(WMCallbackFunc callback, const WMScanExParam *param) {
    unsigned ms = (param != NULL && param->maxChannelTime != 0) ? param->maxChannelTime : 40;
    WmResult *r = post(callback, WM_APIID_START_SCAN_EX, ms);
    r->scan.state = WM_STATECODE_PARENT_NOT_FOUND;
    r->scan.channelList = param != NULL ? param->channelList : 0;
    r->scan.bssDescCount = 0;
    ++s_scans;
    return WM_ERRCODE_OPERATING;
}

WMErrCode WM_EndScan(WMCallbackFunc callback) {
    drop(WM_APIID_START_SCAN_EX);
    return done(callback, WM_APIID_END_SCAN);
}

/* Never reached (scans find nobody); fails the way a vanished parent does. */
WMErrCode WM_StartConnectEx(WMCallbackFunc callback, const WMBssDesc *bssDesc, const u8 *ssid, BOOL powerSave,
                            u16 authMode) {
    (void)bssDesc;
    (void)ssid;
    (void)powerSave;
    (void)authMode;
    post(callback, WM_APIID_START_CONNECT, 0)->base.errcode = WM_ERRCODE_FAILED;
    return WM_ERRCODE_OPERATING;
}

WMErrCode WM_Disconnect(WMCallbackFunc callback, u16 aid) {
    (void)aid;
    return done(callback, WM_APIID_DISCONNECT);
}

/* Every channel idle. */
WMErrCode WM_MeasureChannel(WMCallbackFunc callback, u16 ccaMode, u16 edThreshold, u16 channel, u16 measureTime) {
    (void)ccaMode;
    (void)edThreshold;
    WmResult *r = post(callback, WM_APIID_MEASURE_CHANNEL, measureTime);
    r->measure.channel = channel;
    r->measure.ccaBusyRatio = 0;
    return WM_ERRCODE_OPERATING;
}

/* Data sharing between connected consoles: with nobody connected there
 * is never a set to read. */
WMErrCode WM_StartDataSharing(WMDataSharingInfo *dsi, u16 port, u16 aidBitmap, u16 dataLength, BOOL doubleMode) {
    (void)port;
    (void)aidBitmap;
    (void)dataLength;
    (void)doubleMode;
    if (dsi != NULL) memset(dsi, 0, sizeof *dsi);
    return WM_ERRCODE_SUCCESS;
}

WMErrCode WM_EndDataSharing(WMDataSharingInfo *dsi) {
    (void)dsi;
    return WM_ERRCODE_SUCCESS;
}

WMErrCode WM_StepDataSharing(WMDataSharingInfo *dsi, const u16 *data, WMDataSet *dataSet) {
    (void)dsi;
    (void)data;
    (void)dataSet;
    return WM_ERRCODE_NO_CHILD;
}

u16 *WM_GetSharedDataAddress(WMDataSharingInfo *dsi, WMDataSet *dataSet, u16 aid) {
    (void)dsi;
    (void)dataSet;
    (void)aid;
    return NULL;
}

/* Channels 1, 7 and 13, as a DS reports them; 0x8000 is the SDK's
 * "not initialised". */
u16 WM_GetAllowedChannel(void) {
    return s_initialized ? 0x1041 : 0x8000;
}

u16 WM_GetDispersionScanPeriod(void) {
    return 40;
}

u16 WM_GetDispersionBeaconPeriod(void) {
    return 200;
}

u16 WM_GetNextTgid(void) {
    return ++s_tgid;
}

/* Signal strength, 0 (none) to 3: nobody is connected. */
WMLinkLevel WM_GetLinkLevel(void) {
    return WM_LINK_LEVEL_0;
}
