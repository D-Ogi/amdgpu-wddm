/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* The queue of connection changes of the WDDM 2.2 model: DxgkDdiQueryConnectionChange reads it, and the TargetState of
 * DxgkDdiSetTimingsFromVidPn copies from it (docs/archive/design/set-timings-from-vidpn.md, "The connection change
 * queue"). Plain C without WDK types, no lock and no kernel call, so the rules are tested on the development PC
 * (driver/kmd/test/connection_change_test.c, the 'connection-change' gates of tools/quality/quick.ps1). The caller
 * holds its queue lock around each function. The queue is for every display core: it knows targets by their
 * identifier and holds no hardware state.
 *
 * The contract, from the sources in the order they win:
 *   - WDK 10.0.26100 shared/d3dkmddi.h:8961-8976 (DXGK_CONNECTION_STATUS) and 9012-9033 (DXGK_CONNECTION_CHANGE): a
 *     64-bit ConnectionChangeId, TargetId:24, ConnectionStatus:4, and for a monitor change
 *     MonitorConnect.LinkTargetType. The C build has no enumerators of these types, so the values are named here.
 *   - DxgkDdiQueryConnectionChange (d3dkmddi.md): the driver returns the oldest change first, and
 *     STATUS_ALREADY_COMPLETE when no change is left. ConnectionChangeId is unique on the adapter and increases
 *     with each change. MonitorStatusUnknown is for analog targets only.
 *   - DXGK_SET_TIMING_PATH_INFO.TargetState (d3dkmddi.md:28364): an unchanged target state is a copy of the last
 *     one, with the same identifier; "any update to an active path requires that a LinkConfiguration* change be
 *     reported". So a link change always takes a new identifier, also when the ring has no room for it.
 *
 * The rules of this queue (design decisions):
 *   - One 64-bit counter gives monitor changes and link changes their identifiers. The first one is Seed + 1 and is
 *     never 0. A start does not set the counter back, so dxgkrnl never sees an identifier again.
 *   - A monitor change equal to the last queued monitor state of its target is not queued. Two disconnected states
 *     are equal whatever their LinkTargetType.
 *   - A start empties the ring and forgets the last states of each target, so the first ENABLEHPD of the new start
 *     queues the monitor again.
 *   - A full ring first removes its oldest link change: TargetState already returned it. If the ring has no link
 *     change, a new monitor change is refused and the last monitor state of its target is forgotten, so the next
 *     report (ENABLEHPD, POLLALL or the hot plug worker) queues the present state. A link change with no room keeps
 *     its identifier as the last link change of the target, for TargetState.
 *   - The queue never holds MonitorStatusUnknown and has no TargetStatus producer. A display core with targets
 *     that come and go adds that producer here. */
#pragma once

/* DXGK_CONNECTION_STATUS (d3dkmddi.h:8961-8976). */
#define WDDM_CONNECTION_UNINITIALIZED         0ul
#define WDDM_CONNECTION_TARGET_DISCONNECTED   4ul
#define WDDM_CONNECTION_TARGET_CONNECTED      5ul
#define WDDM_CONNECTION_TARGET_JOINED         6ul
#define WDDM_CONNECTION_MONITOR_DISCONNECTED  8ul
#define WDDM_CONNECTION_MONITOR_UNKNOWN       9ul
#define WDDM_CONNECTION_MONITOR_CONNECTED     10ul
#define WDDM_CONNECTION_LINK_STARTED          12ul
#define WDDM_CONNECTION_LINK_FAILED           13ul
#define WDDM_CONNECTION_LINK_SUCCEEDED        14ul

/* DXGK_CONNECTION_CHANGE.TargetId is a 24-bit field. */
#define WDDM_CONNECTION_TARGET_ID_MAX 0xFFFFFFul

/* Capacities. The table holds more targets than any display core reports today; the ring holds two changes of each
 * target (a disconnect and a connect). */
#define WDDM_CONNECTION_TARGETS 16ul
#define WDDM_CONNECTION_RING    (2ul * WDDM_CONNECTION_TARGETS)

/* The results of an append. */
#define WDDM_CONNECTION_QUEUED   0  /* in the ring, with a new identifier */
#define WDDM_CONNECTION_EQUAL    1  /* a monitor state equal to the last one of the target: not queued */
#define WDDM_CONNECTION_REFUSED  2  /* no room: a monitor change is lost, a link change keeps its identifier */
#define WDDM_CONNECTION_INVALID  3  /* the target identifier is above 24 bits, or the target table is full */

typedef struct _WDDM_CONNECTION_CHANGE {
    unsigned long long Id;          /* ConnectionChangeId, never 0 */
    unsigned long TargetId;         /* at most WDDM_CONNECTION_TARGET_ID_MAX */
    unsigned long Status;           /* WDDM_CONNECTION_* status */
    unsigned long LinkTargetType;   /* D3DKMDT_VIDEO_OUTPUT_TECHNOLOGY of a monitor change, 0 for a link change */
} WDDM_CONNECTION_CHANGE;

typedef struct _WDDM_CONNECTION_TARGET {
    unsigned long TargetId;
    unsigned char Used;
    unsigned char HasMonitor;       /* MonitorStatus and MonitorType are the last queued monitor state */
    unsigned char HasLink;          /* Link is the last link change, queued or not */
    unsigned long MonitorStatus;
    unsigned long MonitorType;
    WDDM_CONNECTION_CHANGE Link;
} WDDM_CONNECTION_TARGET;

typedef struct _WDDM_CONNECTION_QUEUE {
    WDDM_CONNECTION_CHANGE Ring[WDDM_CONNECTION_RING];  /* Ring[0] is the oldest change */
    unsigned long Count;
    unsigned long long Seed;
    unsigned long long NextId;
    unsigned long Refused;          /* monitor changes lost for want of room, since the start */
    unsigned long Dropped;          /* link changes not in the ring for want of room, since the start */
    unsigned long MonitorQueued;    /* monitor changes queued, never reset (ConnectionStatusChanges) */
    WDDM_CONNECTION_TARGET Targets[WDDM_CONNECTION_TARGETS];
} WDDM_CONNECTION_QUEUE;

static __inline void WddmConnectionForget(WDDM_CONNECTION_TARGET* Target)
{
    Target->HasMonitor = 0;
    Target->HasLink = 0;
}

/* A start: the ring is empty and each target has no last state. The counter keeps its value, and the targets keep
 * their records (the driver reports the same targets in each start). */
static __inline void WddmConnectionStartReset(WDDM_CONNECTION_QUEUE* Queue)
{
    unsigned long i;
    Queue->Count = 0;
    for (i = 0; i < WDDM_CONNECTION_TARGETS; i++) WddmConnectionForget(&Queue->Targets[i]);
    Queue->Refused = 0;
    Queue->Dropped = 0;
}

/* Seed: a value that no earlier instance of the driver in this boot has used as an identifier (the interrupt time
 * at AddDevice). The first identifier is Seed + 1. */
static __inline void WddmConnectionInit(WDDM_CONNECTION_QUEUE* Queue, unsigned long long Seed)
{
    unsigned long i;
    Queue->Seed = Seed;
    Queue->NextId = Seed + 1;
    if (Queue->NextId == 0) Queue->NextId = 1;
    Queue->MonitorQueued = 0;
    for (i = 0; i < WDDM_CONNECTION_TARGETS; i++) Queue->Targets[i].Used = 0;
    WddmConnectionStartReset(Queue);
}

static __inline unsigned long long WddmConnectionTakeId(WDDM_CONNECTION_QUEUE* Queue)
{
    unsigned long long id = Queue->NextId++;
    if (Queue->NextId == 0) Queue->NextId = 1;
    return id;
}

/* The record of a target, made on first use. NULL: the identifier is above 24 bits or the table is full. */
static __inline WDDM_CONNECTION_TARGET* WddmConnectionTarget(WDDM_CONNECTION_QUEUE* Queue, unsigned long TargetId)
{
    unsigned long i;
    WDDM_CONNECTION_TARGET* slot = 0;
    if (TargetId > WDDM_CONNECTION_TARGET_ID_MAX) return 0;
    for (i = 0; i < WDDM_CONNECTION_TARGETS; i++) {
        WDDM_CONNECTION_TARGET* t = &Queue->Targets[i];
        if (t->Used && t->TargetId == TargetId) return t;
        if (!t->Used && !slot) slot = t;
    }
    if (slot) {
        slot->Used = 1;
        slot->TargetId = TargetId;
        slot->HasMonitor = 0;
        slot->HasLink = 0;
    }
    return slot;
}

static __inline void WddmConnectionRemoveAt(WDDM_CONNECTION_QUEUE* Queue, unsigned long Index)
{
    unsigned long i;
    for (i = Index; i + 1 < Queue->Count; i++) Queue->Ring[i] = Queue->Ring[i + 1];
    Queue->Count--;
}

/* Makes room for one change. Returns 0 when the ring is full of monitor changes. */
static __inline int WddmConnectionRoom(WDDM_CONNECTION_QUEUE* Queue)
{
    unsigned long i;
    if (Queue->Count < WDDM_CONNECTION_RING) return 1;
    for (i = 0; i < Queue->Count; i++) {
        if (Queue->Ring[i].Status >= WDDM_CONNECTION_LINK_STARTED) {
            WddmConnectionRemoveAt(Queue, i);
            Queue->Dropped++;
            return 1;
        }
    }
    return 0;
}

/* A monitor arrival (Connected != 0) or removal on a target. LinkTargetType is the
 * D3DKMDT_VIDEO_OUTPUT_TECHNOLOGY of the link. *Change gets the queued change, or Id 0 when nothing was queued. */
static __inline int WddmConnectionAppendMonitor(WDDM_CONNECTION_QUEUE* Queue, unsigned long TargetId, int Connected,
                                                unsigned long LinkTargetType, WDDM_CONNECTION_CHANGE* Change)
{
    WDDM_CONNECTION_TARGET* t = WddmConnectionTarget(Queue, TargetId);
    unsigned long status = Connected ? WDDM_CONNECTION_MONITOR_CONNECTED : WDDM_CONNECTION_MONITOR_DISCONNECTED;
    Change->Id = 0;
    Change->TargetId = TargetId;
    Change->Status = status;
    Change->LinkTargetType = LinkTargetType;
    if (!t) return WDDM_CONNECTION_INVALID;
    if (t->HasMonitor && t->MonitorStatus == status &&
        (status == WDDM_CONNECTION_MONITOR_DISCONNECTED || t->MonitorType == LinkTargetType))
        return WDDM_CONNECTION_EQUAL;
    if (!WddmConnectionRoom(Queue)) {
        t->HasMonitor = 0;
        Queue->Refused++;
        return WDDM_CONNECTION_REFUSED;
    }
    Change->Id = WddmConnectionTakeId(Queue);
    Queue->Ring[Queue->Count++] = *Change;
    t->HasMonitor = 1;
    t->MonitorStatus = status;
    t->MonitorType = LinkTargetType;
    Queue->MonitorQueued++;
    return WDDM_CONNECTION_QUEUED;
}

/* The result of a link configuration on a target: LinkConfigurationSucceeded or LinkConfigurationFailed. The queue
 * never reports LinkConfigurationStarted. *Change gets the change with its new identifier, also when the result is
 * WDDM_CONNECTION_REFUSED, because TargetState must carry it. */
static __inline int WddmConnectionAppendLink(WDDM_CONNECTION_QUEUE* Queue, unsigned long TargetId, int Succeeded,
                                             WDDM_CONNECTION_CHANGE* Change)
{
    WDDM_CONNECTION_TARGET* t = WddmConnectionTarget(Queue, TargetId);
    Change->Id = 0;
    Change->TargetId = TargetId;
    Change->Status = Succeeded ? WDDM_CONNECTION_LINK_SUCCEEDED : WDDM_CONNECTION_LINK_FAILED;
    Change->LinkTargetType = 0;
    if (!t) return WDDM_CONNECTION_INVALID;
    Change->Id = WddmConnectionTakeId(Queue);
    t->HasLink = 1;
    t->Link = *Change;
    if (!WddmConnectionRoom(Queue)) {
        Queue->Dropped++;
        return WDDM_CONNECTION_REFUSED;
    }
    Queue->Ring[Queue->Count++] = *Change;
    return WDDM_CONNECTION_QUEUED;
}

/* The query: copies the oldest change and removes it. Returns 0 when the ring is empty (STATUS_ALREADY_COMPLETE). */
static __inline int WddmConnectionPop(WDDM_CONNECTION_QUEUE* Queue, WDDM_CONNECTION_CHANGE* Change)
{
    if (Queue->Count == 0) return 0;
    *Change = Queue->Ring[0];
    WddmConnectionRemoveAt(Queue, 0);
    return 1;
}

/* The last link change of a target since the start, for an unchanged TargetState. Returns 0 when there is none. */
static __inline int WddmConnectionLastLink(const WDDM_CONNECTION_QUEUE* Queue, unsigned long TargetId,
                                           WDDM_CONNECTION_CHANGE* Change)
{
    unsigned long i;
    for (i = 0; i < WDDM_CONNECTION_TARGETS; i++) {
        const WDDM_CONNECTION_TARGET* t = &Queue->Targets[i];
        if (t->Used && t->TargetId == TargetId && t->HasLink) {
            *Change = t->Link;
            return 1;
        }
    }
    return 0;
}
