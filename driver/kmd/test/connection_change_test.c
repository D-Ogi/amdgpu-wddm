/* Host control of connection_change.h: the queue of DxgkDdiQueryConnectionChange
 * (docs/design/set-timings-from-vidpn.md, "The connection change queue"). The queue is plain C, so each rule runs
 * here with made-up targets.
 *
 * The cases: the identifiers start above the seed, are never 0 and increase with each change, also over a start
 * reset; the query returns the oldest change first and then nothing; a monitor change equal to the last one of its
 * target is not queued (two disconnected states are equal whatever their link type); the queue never holds status 9
 * or a TargetStatus value; a target identifier above 24 bits and a target past the table are refused; a full ring
 * first removes the oldest link change, then refuses a monitor change and forgets the last monitor state of that
 * target; a link change keeps its identifier for TargetState when the ring has no room; a start reset empties the
 * ring and forgets the last states of each target. */
#include <stdio.h>
#include "connection_change.h"

#define CHECK(x) do { checks++; if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); failures++; } } while (0)

/* D3DKMDT_VIDEO_OUTPUT_TECHNOLOGY values that the test passes through (d3dkmdt.h): HDMI 5, DP external 10. */
#define TECH_HDMI 5ul
#define TECH_DP_EXTERNAL 10ul

static unsigned long checks, failures;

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

    printf("connection_change: %lu checks, %lu failures\n", checks, failures);
    return failures ? 1 : 0;
}
