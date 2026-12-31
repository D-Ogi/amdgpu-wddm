/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Host control of connection_change.h: the queue of DxgkDdiQueryConnectionChange
 * (docs/archive/design/set-timings-from-vidpn.md, "The connection change queue"). The queue is plain C, so each rule
 * runs here with made-up targets.
 *
 * The cases: the identifiers start above the seed, are never 0 and increase with each change, also over a start
 * reset; the query returns the oldest change first and then nothing; a monitor change equal to the last one of its
 * target is not queued (two disconnected states are equal whatever their link type); the queue never holds status 9
 * or a TargetStatus value; a target identifier above 24 bits and a target past the table are refused; a full ring
 * first removes the oldest link change, then refuses a monitor change and forgets the last monitor state of that
 * target; a link change keeps its identifier for TargetState when the ring has no room; a start reset empties the
 * ring and forgets the last states of each target. */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "connection_change.h"
#include "set_timings.h"
#include "display_backend.h"
#include "display_lifecycle.h"
#include "log_rate.h"

#define CHECK(x) do { checks++; if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); failures++; } } while (0)

/* D3DKMDT_VIDEO_OUTPUT_TECHNOLOGY values that the test passes through (d3dkmdt.h): HDMI 5, DP external 10. */
#define TECH_HDMI 5ul
#define TECH_DP_EXTERNAL 10ul

static unsigned long checks, failures;

/* ---- host harness for actual connection_change.c DDIs --------------------------------------------------- */
typedef unsigned long ULONG;
typedef long LONG, NTSTATUS;
typedef unsigned int UINT;
typedef unsigned char BOOLEAN, KIRQL;
typedef unsigned long long ULONGLONG;
typedef void* HANDLE;
typedef ULONG D3DKMDT_VIDEO_OUTPUT_TECHNOLOGY;
typedef ULONG DXGK_CONNECTION_STATUS;
#define TRUE 1
#define FALSE 0
#define PASSIVE_LEVEL 0
#ifndef _In_
#define _In_
#endif
#ifndef _Inout_
#define _Inout_
#endif
#ifndef _Out_
#define _Out_
#endif
#ifndef _Out_opt_
#define _Out_opt_
#endif
#define CONST const
#define NT_SUCCESS(s) ((NTSTATUS)(s) >= 0)
#define STATUS_SUCCESS ((NTSTATUS)0)
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000DL)
#define STATUS_INVALID_DEVICE_STATE ((NTSTATUS)0xC0000184L)
#define STATUS_NOT_SUPPORTED ((NTSTATUS)0xC00000BBL)
#define STATUS_ALREADY_COMPLETE ((NTSTATUS)0x000000FFL)
#define D3DKMDT_VOT_OTHER 0ul
#define BC250_CHILD_UID 0x250001ul
#define RtlZeroMemory(p, n) memset((p), 0, (n))
#define GuardLog(...) ((void)0)

typedef struct { ULONG Type; ULONG TargetId; } DXGKARG_DISPLAYDETECTCONTROL;
typedef struct {
    ULONGLONG ConnectionChangeId;
    ULONG TargetId;
    DXGK_CONNECTION_STATUS ConnectionStatus;
    struct { D3DKMDT_VIDEO_OUTPUT_TECHNOLOGY LinkTargetType; } MonitorConnect;
} DXGK_CONNECTION_CHANGE;
typedef struct { DXGK_CONNECTION_CHANGE ConnectionChange; } DXGKARG_QUERYCONNECTIONCHANGE;
typedef struct {
    int Lock;
    WDDM_CONNECTION_QUEUE Queue;
    BOOLEAN Reporting;
    ULONG PathState[BC250_DISPLAY_MAX_TARGETS];
    volatile LONG ModelActive;
    volatile LONG FirstSetTimingsLogged;
    volatile LONG CallsSetTimings;
    volatile LONG CallsDetectControl;
    volatile LONG CallsQueryChange;
} BC250_CONNECTION_CHANGE_STATE;
typedef struct _BC250_DEVICE {
    BC250_DISPLAY_BACKEND DisplayBackend;
    const BC250_DCN_CAPS* DcnCaps;
    BC250_CONNECTION_CHANGE_STATE ConnectionChange;
    struct {
        HANDLE DeviceHandle;
        NTSTATUS (*DxgkCbIndicateConnectorChange)(HANDLE);
    } Dxgk;
} BC250_DEVICE;

static int cc_lock_held, cc_irql;
static unsigned cc_notifies, cc_polls;
static BOOLEAN cc_connected;
static ULONG cc_link_type;
static ULONGLONG cc_time = 10000ull;

static void KeInitializeSpinLock(int* l) { *l = 0; }
static void KeAcquireSpinLock(int* l, KIRQL* old) { CHECK(!cc_lock_held); *l = 1; cc_lock_held = 1; *old = (KIRQL)cc_irql; }
static void KeReleaseSpinLock(int* l, KIRQL old) { CHECK(cc_lock_held && *l == 1); *l = 0; cc_lock_held = 0; cc_irql = old; }
static KIRQL KeGetCurrentIrql(void) { return (KIRQL)cc_irql; }
static ULONGLONG KeQueryInterruptTime(void) { return cc_time; }
static LONG InterlockedIncrement(volatile LONG* p) { return ++*p; }
static LONG InterlockedExchange(volatile LONG* p, LONG v) { LONG old = *p; *p = v; return old; }
static LONG InterlockedCompareExchange(volatile LONG* p, LONG v, LONG e) { LONG old = *p; if (old == e) *p = v; return old; }
static BOOLEAN ConnectorChildConnected(BC250_DEVICE* d) { (void)d; CHECK(!cc_lock_held); return cc_connected; }
static ULONG ConnectorSnapshotLinkType(BC250_DEVICE* d) { (void)d; CHECK(!cc_lock_held); return cc_link_type; }
static NTSTATUS ConnectorPollHpd(BC250_DEVICE* d) { (void)d; CHECK(!cc_lock_held); cc_polls++; return STATUS_SUCCESS; }
static NTSTATUS MockIndicateConnectorChange(HANDLE h) { (void)h; CHECK(!cc_lock_held); cc_notifies++; return STATUS_SUCCESS; }

#define D3DKMDT_VOT_DISPLAYPORT_EXTERNAL TECH_DP_EXTERNAL
static BOOLEAN TestExternalConnected(const BC250_DEVICE* d, ULONG ch) { (void)d; (void)ch; return FALSE; }
static void TestSetExternalHpd(BC250_DEVICE* d, BOOLEAN en, ULONG ch) { (void)d; (void)en; (void)ch; }
typedef struct { BOOLEAN (*ExternalConnected)(const BC250_DEVICE*, ULONG); void (*SetExternalHpd)(BC250_DEVICE*, BOOLEAN, ULONG); } BC250_DISPLAY_OPS;
static const BC250_DISPLAY_OPS g_test_display_ops = { TestExternalConnected, TestSetExternalHpd };
static const BC250_DISPLAY_OPS* Bc250DisplayOpsOf(const BC250_DEVICE* d) { (void)d; return &g_test_display_ops; }

#include "connection_change_actual.inc"

static void test_detect_control_enablehpd(void)
{
    static BC250_DEVICE dev;
    DXGKARG_DISPLAYDETECTCONTROL ctrl;
    DXGKARG_QUERYCONNECTIONCHANGE q;

    memset(&dev, 0, sizeof(dev));
    dev.DisplayBackend = BC250_DISPLAY_BACKEND_DCN_2_01;
    dev.DcnCaps = &Bc250DcnCaps201;
    dev.Dxgk.DeviceHandle = &dev;
    dev.Dxgk.DxgkCbIndicateConnectorChange = MockIndicateConnectorChange;
    ConnectionChangeInitialize(&dev);
    ConnectionChangeStartReset(&dev);

    /* Normal boot with no monitor and empty queue: ENABLEHPD notifies 0 times. */
    cc_notifies = 0; cc_connected = FALSE; cc_link_type = TECH_HDMI;
    memset(&ctrl, 0, sizeof(ctrl));
    ctrl.Type = WDDM_DDCT_ENABLEHPD; ctrl.TargetId = BC250_CHILD_UID;
    CHECK(Bc250DisplayDetectControl(&dev, &ctrl) == STATUS_SUCCESS);
    CHECK(cc_notifies == 0 && ConnectionChangeModelActive(&dev));

    /* Normal boot with connected monitor and empty queue: ENABLEHPD queues Connected and notifies ONCE. */
    ConnectionChangeStartReset(&dev);
    cc_notifies = 0; cc_connected = TRUE; cc_link_type = TECH_HDMI;
    CHECK(Bc250DisplayDetectControl(&dev, &ctrl) == STATUS_SUCCESS);
    CHECK(cc_notifies == 1);
    CHECK(Bc250QueryConnectionChange(&dev, &q) == STATUS_SUCCESS &&
          q.ConnectionChange.ConnectionStatus == WDDM_CONNECTION_MONITOR_CONNECTED);
    CHECK(Bc250QueryConnectionChange(&dev, &q) == STATUS_ALREADY_COMPLETE);

    /* DISABLEHPD -> unplug queued while Reporting==FALSE -> ENABLEHPD with connected==FALSE
     * must notify so the queued disconnect is not stranded! */
    ctrl.Type = WDDM_DDCT_DISABLEHPD;
    CHECK(Bc250DisplayDetectControl(&dev, &ctrl) == STATUS_SUCCESS);
    cc_notifies = 0;
    CHECK(ConnectionChangeReportMonitor(&dev, BC250_CHILD_UID, FALSE, 0) == STATUS_SUCCESS);
    CHECK(cc_notifies == 0 && dev.ConnectionChange.Queue.Count == 1);
    cc_connected = FALSE;
    ctrl.Type = WDDM_DDCT_ENABLEHPD;
    CHECK(Bc250DisplayDetectControl(&dev, &ctrl) == STATUS_SUCCESS);
    CHECK(cc_notifies == 1);
    CHECK(Bc250QueryConnectionChange(&dev, &q) == STATUS_SUCCESS &&
          q.ConnectionChange.ConnectionStatus == WDDM_CONNECTION_MONITOR_DISCONNECTED);
    CHECK(Bc250QueryConnectionChange(&dev, &q) == STATUS_ALREADY_COMPLETE);

    /* DISABLEHPD -> connect queued while Reporting==FALSE -> ENABLEHPD with connected==TRUE
     * (WDDM_CONNECTION_EQUAL) must still notify so the queued connect is not stranded! */
    ctrl.Type = WDDM_DDCT_DISABLEHPD;
    CHECK(Bc250DisplayDetectControl(&dev, &ctrl) == STATUS_SUCCESS);
    cc_notifies = 0;
    CHECK(ConnectionChangeReportMonitor(&dev, BC250_CHILD_UID, TRUE, TECH_DP_EXTERNAL) == STATUS_SUCCESS);
    CHECK(cc_notifies == 0 && dev.ConnectionChange.Queue.Count == 1);
    cc_connected = TRUE; cc_link_type = TECH_DP_EXTERNAL;
    ctrl.Type = WDDM_DDCT_ENABLEHPD;
    CHECK(Bc250DisplayDetectControl(&dev, &ctrl) == STATUS_SUCCESS);
    CHECK(cc_notifies == 1);
    CHECK(Bc250QueryConnectionChange(&dev, &q) == STATUS_SUCCESS &&
          q.ConnectionChange.ConnectionStatus == WDDM_CONNECTION_MONITOR_CONNECTED &&
          q.ConnectionChange.MonitorConnect.LinkTargetType == TECH_DP_EXTERNAL);
    CHECK(Bc250QueryConnectionChange(&dev, &q) == STATUS_ALREADY_COMPLETE);

    /* Unknown children must not poll the wire or occupy a queue slot. */
    {
        const ULONG bad[] = {0, BC250_CHILD_UID - 1, BC250_CHILD_UID + 1, 0x1000000ul, 0x01250001ul, 0xfffffffful};
        unsigned i;
        cc_polls = cc_notifies = 0;
        ctrl.Type = WDDM_DDCT_POLLONE;
        for (i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
            ctrl.TargetId = bad[i];
            CHECK(Bc250DisplayDetectControl(&dev, &ctrl) == STATUS_INVALID_PARAMETER);
            CHECK(ConnectionChangeReportMonitor(&dev, bad[i], TRUE, TECH_HDMI) == STATUS_INVALID_PARAMETER);
            CHECK(!cc_notifies && !cc_polls && !dev.ConnectionChange.Queue.Count);
        }
        dev.DcnCaps = NULL;
        ctrl.TargetId = BC250_CHILD_UID;
        CHECK(Bc250DisplayDetectControl(&dev, &ctrl) == STATUS_NOT_SUPPORTED && !cc_polls);
        CHECK(Bc250QueryConnectionChange(&dev, &q) == STATUS_NOT_SUPPORTED);
        CHECK(ConnectionChangeReportMonitor(&dev, BC250_CHILD_UID, TRUE, TECH_HDMI) == STATUS_INVALID_PARAMETER);
        CHECK(!cc_notifies && !dev.ConnectionChange.Queue.Count);
    }

    /* An adapter without a display refuses each entry with STATUS_NOT_SUPPORTED, 0 polls and 0 notifies. */
    cc_notifies = 0; cc_polls = 0;
    dev.DisplayBackend = BC250_DISPLAY_BACKEND_NONE;
    ctrl.Type = WDDM_DDCT_ENABLEHPD; ctrl.TargetId = BC250_CHILD_UID;
    CHECK(Bc250DisplayDetectControl(&dev, &ctrl) == STATUS_NOT_SUPPORTED);
    ctrl.Type = WDDM_DDCT_POLLALL;
    CHECK(Bc250DisplayDetectControl(&dev, &ctrl) == STATUS_NOT_SUPPORTED);
    CHECK(Bc250QueryConnectionChange(&dev, &q) == STATUS_NOT_SUPPORTED);
    CHECK(cc_notifies == 0 && cc_polls == 0);

    /* DCN 3.1.4 has a display, so it reports the monitor. ConnectorPollHpd reads DCN 2.01 registers, so a poll request
     * succeeds there with 0 polls, and the same request on DCN 2.01 polls one time. */
    ConnectionChangeStartReset(&dev);
    dev.DisplayBackend = BC250_DISPLAY_BACKEND_DCN_3_1_4;
    cc_notifies = 0; cc_polls = 0; cc_connected = TRUE; cc_link_type = TECH_DP_EXTERNAL;
    ctrl.Type = WDDM_DDCT_ENABLEHPD;
    CHECK(Bc250DisplayDetectControl(&dev, &ctrl) == STATUS_SUCCESS && cc_notifies == 1);
    CHECK(Bc250QueryConnectionChange(&dev, &q) == STATUS_SUCCESS &&
          q.ConnectionChange.ConnectionStatus == WDDM_CONNECTION_MONITOR_CONNECTED &&
          q.ConnectionChange.MonitorConnect.LinkTargetType == TECH_DP_EXTERNAL);
    CHECK(Bc250QueryConnectionChange(&dev, &q) == STATUS_ALREADY_COMPLETE);
    ctrl.Type = WDDM_DDCT_POLLONE;
    CHECK(Bc250DisplayDetectControl(&dev, &ctrl) == STATUS_SUCCESS && cc_polls == 0);
    ctrl.Type = WDDM_DDCT_POLLALL;
    CHECK(Bc250DisplayDetectControl(&dev, &ctrl) == STATUS_SUCCESS && cc_polls == 0);
    dev.DisplayBackend = BC250_DISPLAY_BACKEND_DCN_2_01;
    dev.DcnCaps = &Bc250DcnCaps201;
    CHECK(Bc250DisplayDetectControl(&dev, &ctrl) == STATUS_SUCCESS && cc_polls == 1);
}

static int all_rising(WDDM_CONNECTION_QUEUE* q, unsigned long long* last, unsigned long* popped)
{
    WDDM_CONNECTION_CHANGE c;
    int ok = 1;
    *popped = 0;
    while (WddmConnectionPop(q, &c)) {
        if (c.Id == 0 || c.Id <= *last) ok = 0;
        if (c.Status == WDDM_CONNECTION_MONITOR_UNKNOWN) ok = 0;
        if (c.Status >= WDDM_CONNECTION_TARGET_DISCONNECTED && c.Status <= WDDM_CONNECTION_TARGET_JOINED) ok = 0;
        *last = c.Id;
        (*popped)++;
    }
    return ok;
}

int main(void)
{
    static WDDM_CONNECTION_QUEUE q;
    WDDM_CONNECTION_CHANGE c, d, first, link;
    unsigned long long last = 0, before;
    unsigned long popped, i;

    /* ---- identifiers: above the seed, never 0, rising ------------------------------------------------------- */
    WddmConnectionInit(&q, 0);
    CHECK(WddmConnectionAppendMonitor(&q, 1, 1, TECH_HDMI, &c) == WDDM_CONNECTION_QUEUED);
    CHECK(c.Id == 1 && c.TargetId == 1 && c.Status == WDDM_CONNECTION_MONITOR_CONNECTED &&
          c.LinkTargetType == TECH_HDMI);
    WddmConnectionInit(&q, 5000000ull);
    CHECK(WddmConnectionAppendMonitor(&q, 1, 1, TECH_HDMI, &first) == WDDM_CONNECTION_QUEUED);
    CHECK(first.Id == 5000001ull);
    CHECK(WddmConnectionAppendLink(&q, 1, 1, &link) == WDDM_CONNECTION_QUEUED);
    CHECK(link.Id > first.Id && link.Status == WDDM_CONNECTION_LINK_SUCCEEDED && link.TargetId == 1);
    CHECK(WddmConnectionAppendLink(&q, 1, 0, &c) == WDDM_CONNECTION_QUEUED);
    CHECK(c.Id > link.Id && c.Status == WDDM_CONNECTION_LINK_FAILED);

    /* ---- the query: oldest first, all fields, then nothing -------------------------------------------------- */
    CHECK(WddmConnectionPop(&q, &d) && d.Id == first.Id && d.Status == WDDM_CONNECTION_MONITOR_CONNECTED &&
          d.LinkTargetType == TECH_HDMI && d.TargetId == 1);
    CHECK(WddmConnectionPop(&q, &d) && d.Id == link.Id && d.Status == WDDM_CONNECTION_LINK_SUCCEEDED);
    CHECK(WddmConnectionPop(&q, &d) && d.Id == c.Id && d.Status == WDDM_CONNECTION_LINK_FAILED);
    CHECK(!WddmConnectionPop(&q, &d));
    CHECK(!WddmConnectionPop(&q, &d));

    /* ---- the last link change of each target, for TargetState ----------------------------------------------- */
    CHECK(WddmConnectionLastLink(&q, 1, &d) && d.Id == c.Id && d.Status == WDDM_CONNECTION_LINK_FAILED);
    CHECK(!WddmConnectionLastLink(&q, 2, &d));
    CHECK(WddmConnectionAppendLink(&q, 2, 1, &d) == WDDM_CONNECTION_QUEUED);
    CHECK(WddmConnectionLastLink(&q, 2, &link) && link.Id == d.Id && link.TargetId == 2);
    CHECK(WddmConnectionLastLink(&q, 1, &d) && d.Id == c.Id);
    (void)WddmConnectionPop(&q, &d);

    /* ---- the duplicate rule: an equal monitor state is not queued ------------------------------------------- */
    CHECK(WddmConnectionAppendMonitor(&q, 1, 1, TECH_HDMI, &d) == WDDM_CONNECTION_EQUAL);
    CHECK(!WddmConnectionPop(&q, &d));
    CHECK(WddmConnectionAppendMonitor(&q, 1, 0, TECH_HDMI, &d) == WDDM_CONNECTION_QUEUED);
    CHECK(d.Status == WDDM_CONNECTION_MONITOR_DISCONNECTED);
    CHECK(WddmConnectionAppendMonitor(&q, 1, 0, TECH_HDMI, &d) == WDDM_CONNECTION_EQUAL);
    /* Two disconnected states are equal whatever their link type. */
    CHECK(WddmConnectionAppendMonitor(&q, 1, 0, TECH_DP_EXTERNAL, &d) == WDDM_CONNECTION_EQUAL);
    CHECK(WddmConnectionAppendMonitor(&q, 1, 1, TECH_DP_EXTERNAL, &d) == WDDM_CONNECTION_QUEUED);
    CHECK(d.Status == WDDM_CONNECTION_MONITOR_CONNECTED && d.LinkTargetType == TECH_DP_EXTERNAL);
    /* A connected monitor on another link type is a new monitor. */
    CHECK(WddmConnectionAppendMonitor(&q, 1, 1, TECH_HDMI, &d) == WDDM_CONNECTION_QUEUED);
    /* A second target has its own last state. */
    CHECK(WddmConnectionAppendMonitor(&q, 7, 1, TECH_HDMI, &d) == WDDM_CONNECTION_QUEUED);
    CHECK(all_rising(&q, &last, &popped) && popped == 4);

    /* ---- refused targets ------------------------------------------------------------------------------------ */
    CHECK(WddmConnectionAppendMonitor(&q, 0x1000000ul, 1, TECH_HDMI, &d) == WDDM_CONNECTION_INVALID);
    CHECK(WddmConnectionAppendLink(&q, 0x1000000ul, 1, &d) == WDDM_CONNECTION_INVALID);
    CHECK(WddmConnectionAppendMonitor(&q, WDDM_CONNECTION_TARGET_ID_MAX, 1, TECH_HDMI, &d) == WDDM_CONNECTION_QUEUED);
    (void)WddmConnectionPop(&q, &d);
    WddmConnectionInit(&q, 10);
    for (i = 0; i < WDDM_CONNECTION_TARGETS; i++)
        CHECK(WddmConnectionAppendLink(&q, 100 + i, 1, &d) == WDDM_CONNECTION_QUEUED);
    CHECK(WddmConnectionAppendLink(&q, 100 + WDDM_CONNECTION_TARGETS, 1, &d) == WDDM_CONNECTION_INVALID);
    CHECK(WddmConnectionAppendMonitor(&q, 100 + WDDM_CONNECTION_TARGETS, 1, TECH_HDMI, &d) ==
          WDDM_CONNECTION_INVALID);
    last = 0;
    CHECK(all_rising(&q, &last, &popped) && popped == WDDM_CONNECTION_TARGETS);

    /* ---- overflow: a full ring of monitor changes refuses the next one and forgets the last state ----------- */
    WddmConnectionInit(&q, 20);
    for (i = 0; i < WDDM_CONNECTION_RING; i++)
        CHECK(WddmConnectionAppendMonitor(&q, 3, (i & 1) ? 0 : 1, TECH_HDMI, &d) == WDDM_CONNECTION_QUEUED);
    /* The last i is odd, so the last queued state is "disconnected". The next change, "connected", has no room. */
    CHECK(WddmConnectionAppendMonitor(&q, 3, 1, TECH_HDMI, &d) == WDDM_CONNECTION_REFUSED);
    CHECK(q.Refused == 1);
    CHECK(WddmConnectionPop(&q, &d));
    /* The refusal forgot the last state: the same "disconnected" state goes in again, so that the next report
     * (ENABLEHPD, POLLALL or the worker) gives dxgkrnl the present state. */
    CHECK(WddmConnectionAppendMonitor(&q, 3, 0, TECH_HDMI, &d) == WDDM_CONNECTION_QUEUED);
    last = 0;
    CHECK(all_rising(&q, &last, &popped) && popped == WDDM_CONNECTION_RING);

    /* ---- overflow: the oldest link change goes first ---------------------------------------------------------- */
    WddmConnectionInit(&q, 30);
    CHECK(WddmConnectionAppendLink(&q, 4, 1, &link) == WDDM_CONNECTION_QUEUED);
    for (i = 1; i < WDDM_CONNECTION_RING; i++)
        CHECK(WddmConnectionAppendMonitor(&q, 4, (i & 1) ? 1 : 0, TECH_HDMI, &d) == WDDM_CONNECTION_QUEUED);
    before = d.Id;
    /* The last i is odd, so the last queued state is "connected", and the next change is "disconnected". */
    CHECK(WddmConnectionAppendMonitor(&q, 4, 0, TECH_HDMI, &c) == WDDM_CONNECTION_QUEUED);
    CHECK(c.Id > before && q.Dropped == 1 && q.Refused == 0);
    CHECK(WddmConnectionPop(&q, &d) && d.Id != link.Id && d.Status != WDDM_CONNECTION_LINK_SUCCEEDED);
    /* The dropped change is still the last link change of the target, for TargetState. */
    CHECK(WddmConnectionLastLink(&q, 4, &d) && d.Id == link.Id);
    last = 0;
    CHECK(all_rising(&q, &last, &popped) && popped == WDDM_CONNECTION_RING - 1);

    /* ---- a link change with no room keeps its identifier for TargetState -------------------------------------- */
    WddmConnectionInit(&q, 40);
    for (i = 0; i < WDDM_CONNECTION_RING; i++)
        CHECK(WddmConnectionAppendMonitor(&q, 5, (i & 1) ? 0 : 1, TECH_HDMI, &d) == WDDM_CONNECTION_QUEUED);
    before = d.Id;
    CHECK(WddmConnectionAppendLink(&q, 5, 1, &link) == WDDM_CONNECTION_REFUSED);
    CHECK(link.Id > before && link.Status == WDDM_CONNECTION_LINK_SUCCEEDED && q.Dropped == 1);
    CHECK(WddmConnectionLastLink(&q, 5, &d) && d.Id == link.Id);
    last = 0;
    CHECK(all_rising(&q, &last, &popped) && popped == WDDM_CONNECTION_RING);

    /* ---- a start reset: the counter goes on, the ring and the last states are empty --------------------------- */
    WddmConnectionInit(&q, 50);
    CHECK(WddmConnectionAppendMonitor(&q, 6, 1, TECH_HDMI, &first) == WDDM_CONNECTION_QUEUED);
    CHECK(WddmConnectionAppendLink(&q, 6, 1, &link) == WDDM_CONNECTION_QUEUED);
    WddmConnectionStartReset(&q);
    CHECK(!WddmConnectionPop(&q, &d));
    CHECK(!WddmConnectionLastLink(&q, 6, &d));
    /* The first ENABLEHPD of the new start reports the unchanged monitor again. */
    CHECK(WddmConnectionAppendMonitor(&q, 6, 1, TECH_HDMI, &c) == WDDM_CONNECTION_QUEUED);
    CHECK(c.Id > link.Id);
    CHECK(WddmConnectionAppendLink(&q, 6, 1, &d) == WDDM_CONNECTION_QUEUED && d.Id > c.Id);
    CHECK(q.Refused == 0 && q.Dropped == 0);
    last = link.Id;
    CHECK(all_rising(&q, &last, &popped) && popped == 2);

    test_detect_control_enablehpd();
    /* Per-target PathState[] isolation and fresh-start reset. */
    {
        BC250_DEVICE dev;
        memset(&dev, 0, sizeof(dev));
        dev.DisplayBackend = BC250_DISPLAY_BACKEND_DCN_2_01;
        dev.DcnCaps = &Bc250DcnCaps201;
        ConnectionChangeInitialize(&dev);
        CHECK(!ConnectionChangePathActiveForTarget(&dev, BC250_CHILD_UID));
        ConnectionChangePathSetActiveForTarget(&dev, BC250_CHILD_UID, TRUE);
        CHECK(ConnectionChangePathActiveForTarget(&dev, BC250_CHILD_UID));
        CHECK(dev.ConnectionChange.PathState[0] == 2ul && dev.ConnectionChange.PathState[1] == 0ul);
        dev.ConnectionChange.PathState[1] = 2ul;
        dev.ConnectionChange.PathState[2] = 1ul;
        ConnectionChangeStartReset(&dev);
        CHECK(!ConnectionChangePathActiveForTarget(&dev, BC250_CHILD_UID));
        CHECK(dev.ConnectionChange.PathState[0] == 0ul && dev.ConnectionChange.PathState[1] == 0ul &&
              dev.ConnectionChange.PathState[2] == 0ul && dev.ConnectionChange.PathState[3] == 0ul);
    }
    printf("connection_change: %lu checks, %lu failures\n", checks, failures);
    return failures ? 1 : 0;
}
