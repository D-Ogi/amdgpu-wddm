/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Host control of set_timings.h: the decision of one path of DxgkDdiSetTimingsFromVidPn
 * (docs/archive/design/set-timings-from-vidpn.md, "The DDI adapter" and "The mapping of the path fields"). The decision
 * is plain C, so each row of the mapping table runs here with a made-up outcome of the commit interface.
 *
 * The oracle is what dxgkrnl 26100.9974 does after a successful call (read in the binary, design page "What dxgkrnl
 * checks after each call" and "The visibility after the call"): TargetState must have an identifier other than 0
 * and a status of 12, 13 or 14, and a REMOVED path must report 14; with PreserveInherited, a result other than 14
 * with GlitchCause 255 turns the source invisible. The design adds: no path reports 12, each path with a request
 * gets a new identifier also when nothing is written, and a write never reports glitch cause 255 by default. */
#include <stdio.h>
#include "set_timings.h"

#define CHECK(x) do { checks++; if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); failures++; } } while (0)

#define TARGET 3ul
#define TECH_HDMI 5ul

static unsigned long checks, failures;

/* dxgkrnl turns the source invisible after the call unless the inherited path reports 14 with cause 255. */
static int dxg_keeps_visible(int Preserve, const WDDM_CONNECTION_CHANGE* State, WDDM_TIMING_GLITCH Glitch)
{
    if (!Preserve) return 1;
    return State->Status == WDDM_CONNECTION_LINK_SUCCEEDED && Glitch.Cause == WDDM_GLITCH_CAUSE_NONE;
}

static WDDM_TIMING_OUTCOME outcome(unsigned long Result)
{
    WDDM_TIMING_OUTCOME o;
    o.Result = Result;
    o.HasGlitch = 0;
    o.GlitchCause = 0;
    o.GlitchEffect = 0;
    o.GlitchDuration = 0;
    o.PlaneCapsChanged = 0;
    return o;
}

static WDDM_TIMING_OUTCOME outcome_glitch(unsigned char Cause, unsigned char Effect, unsigned char Duration)
{
    WDDM_TIMING_OUTCOME o = outcome(WDDM_TIMING_WRITTEN);
    o.HasGlitch = 1;
    o.GlitchCause = Cause;
    o.GlitchEffect = Effect;
    o.GlitchDuration = Duration;
    return o;
}

/* One path through the steps of the adapter. Every state must pass the checks of dxgkrnl, and none reports 12. */
typedef struct _PATH_RESULT {
    unsigned long Request;
    WDDM_CONNECTION_CHANGE State;
    WDDM_TIMING_GLITCH Glitch;
    unsigned long RecheckMpo;
    int Visible;
} PATH_RESULT;

static PATH_RESULT path(WDDM_CONNECTION_QUEUE* q, unsigned long Update, int Active, int WasActive, int Preserve,
                        WDDM_TIMING_OUTCOME o)
{
    PATH_RESULT r;
    r.Request = WddmTimingRequest(Update, Active, WasActive, Preserve);
    (void)WddmTimingTargetState(q, TARGET, r.Request, &o, &r.State);
    r.Glitch = WddmTimingGlitch(r.Request, &o);
    r.RecheckMpo = WddmTimingRecheckMpo(&o);
    r.Visible = dxg_keeps_visible(Preserve, &r.State, r.Glitch);
    CHECK(WddmTimingStateValid(Update, TARGET, &r.State));
    CHECK(r.State.Status != WDDM_CONNECTION_LINK_STARTED);
    return r;
}

static int seamless(WDDM_TIMING_GLITCH g)
{
    return g.Cause == WDDM_GLITCH_CAUSE_NONE && g.Effect == WDDM_GLITCH_EFFECT_SEAMLESS &&
           g.Duration == WDDM_GLITCH_DURATION_NONE;
}

static int glitch_is(WDDM_TIMING_GLITCH g, unsigned char Cause, unsigned char Effect, unsigned char Duration)
{
    return g.Cause == Cause && g.Effect == Effect && g.Duration == Duration;
}

int main(void)
{
    static WDDM_CONNECTION_QUEUE q;
    WDDM_CONNECTION_CHANGE s, m;
    PATH_RESULT a, b, c;
    unsigned long long last;
    unsigned long before;

    /* ---- the named values are those of the WDK (d3dkmddi.h:9102-9145) ------------------------------------- */
    CHECK(WDDM_PATH_UPDATE_UNMODIFIED == 0 && WDDM_PATH_UPDATE_ADDED == 1 && WDDM_PATH_UPDATE_MODIFIED == 2 &&
          WDDM_PATH_UPDATE_REMOVED == 3);
    CHECK(WDDM_GLITCH_CAUSE_DRIVER_ERROR == 0 && WDDM_GLITCH_CAUSE_TIMING_CHANGE == 1 &&
          WDDM_GLITCH_CAUSE_PIPELINE_CHANGE == 2 && WDDM_GLITCH_CAUSE_MEMORY_TIMING == 3 &&
          WDDM_GLITCH_CAUSE_ENCODER_RECONFIG == 4 && WDDM_GLITCH_CAUSE_MODIFIED_WIRE_USAGE == 5 &&
          WDDM_GLITCH_CAUSE_METADATA_CHANGE == 6 && WDDM_GLITCH_CAUSE_NONE == 255);
    CHECK(WDDM_GLITCH_EFFECT_SYNC_LOSS == 0 && WDDM_GLITCH_EFFECT_GARBAGE_CONTENT == 1 &&
          WDDM_GLITCH_EFFECT_STALE_CONTENT == 2 && WDDM_GLITCH_EFFECT_BLACK_CONTENT == 3 &&
          WDDM_GLITCH_EFFECT_DEGRADED_CONTENT == 4 && WDDM_GLITCH_EFFECT_SEAMLESS == 255);
    CHECK(WDDM_GLITCH_DURATION_INDEFINITE == 0 && WDDM_GLITCH_DURATION_MULTI_FRAME == 1 &&
          WDDM_GLITCH_DURATION_SINGLE_FRAME == 2 && WDDM_GLITCH_DURATION_MULTI_LINE == 3 &&
          WDDM_GLITCH_DURATION_SINGLE_LINE == 4 && WDDM_GLITCH_DURATION_NONE == 255);

    /* ---- the request of a path ------------------------------------------------------------------------------- */
    CHECK(WddmTimingRequest(WDDM_PATH_UPDATE_UNMODIFIED, 1, 1, 0) == WDDM_TIMING_REQUEST_NONE);
    CHECK(WddmTimingRequest(WDDM_PATH_UPDATE_UNMODIFIED, 0, 0, 0) == WDDM_TIMING_REQUEST_NONE);
    CHECK(WddmTimingRequest(WDDM_PATH_UPDATE_UNMODIFIED, 0, 1, 0) == WDDM_TIMING_REQUEST_POWER_OFF);
    CHECK(WddmTimingRequest(WDDM_PATH_UPDATE_UNMODIFIED, 1, 0, 0) == WDDM_TIMING_REQUEST_POWER_ON);
    CHECK(WddmTimingRequest(WDDM_PATH_UPDATE_ADDED, 1, 0, 0) == WDDM_TIMING_REQUEST_SET);
    CHECK(WddmTimingRequest(WDDM_PATH_UPDATE_MODIFIED, 1, 1, 0) == WDDM_TIMING_REQUEST_SET);
    CHECK(WddmTimingRequest(WDDM_PATH_UPDATE_ADDED, 1, 0, 1) == WDDM_TIMING_REQUEST_KEEP);
    CHECK(WddmTimingRequest(WDDM_PATH_UPDATE_REMOVED, 0, 1, 0) == WDDM_TIMING_REQUEST_DETACH);
    CHECK(WddmTimingRequest(WDDM_PATH_UPDATE_REMOVED, 1, 1, 1) == WDDM_TIMING_REQUEST_DETACH);
    CHECK(WddmTimingRequest(4, 1, 1, 0) == WDDM_TIMING_REQUEST_INVALID);
    CHECK(WddmTimingRequest(0xFFFFFFFFul, 1, 1, 0) == WDDM_TIMING_REQUEST_INVALID);

    /* ---- the oracle refuses what dxgkrnl refuses --------------------------------------------------------------- */
    s.Id = 7; s.TargetId = TARGET; s.Status = WDDM_CONNECTION_LINK_SUCCEEDED; s.LinkTargetType = 0;
    CHECK(WddmTimingStateValid(WDDM_PATH_UPDATE_MODIFIED, TARGET, &s));
    CHECK(!WddmTimingStateValid(WDDM_PATH_UPDATE_MODIFIED, TARGET + 1, &s));
    s.Id = 0;
    CHECK(!WddmTimingStateValid(WDDM_PATH_UPDATE_MODIFIED, TARGET, &s));
    s.Id = 7; s.Status = WDDM_CONNECTION_MONITOR_CONNECTED;
    CHECK(!WddmTimingStateValid(WDDM_PATH_UPDATE_MODIFIED, TARGET, &s));
    s.Status = WDDM_CONNECTION_LINK_STARTED;
    CHECK(WddmTimingStateValid(WDDM_PATH_UPDATE_MODIFIED, TARGET, &s));
    s.Status = WDDM_CONNECTION_LINK_FAILED;
    CHECK(WddmTimingStateValid(WDDM_PATH_UPDATE_MODIFIED, TARGET, &s));
    CHECK(!WddmTimingStateValid(WDDM_PATH_UPDATE_REMOVED, TARGET, &s));

    /* ---- connector route ------------------------------------------------------------------------------------- */
    WddmConnectionInit(&q, 1000);
    /* The first call keeps the adopted firmware link: no write, 14 and cause 255, so the source stays visible. */
    a = path(&q, WDDM_PATH_UPDATE_ADDED, 1, 0, 1, outcome(WDDM_TIMING_NO_WRITE));
    CHECK(a.Request == WDDM_TIMING_REQUEST_KEEP && a.State.Status == WDDM_CONNECTION_LINK_SUCCEEDED);
    CHECK(a.State.Id > 1000 && seamless(a.Glitch) && a.Visible && a.RecheckMpo == 0);
    last = a.State.Id;
    /* A mode change writes: the glitch values of the commit go out unchanged. */
    b = path(&q, WDDM_PATH_UPDATE_MODIFIED, 1, 1, 0,
             outcome_glitch(WDDM_GLITCH_CAUSE_ENCODER_RECONFIG, WDDM_GLITCH_EFFECT_BLACK_CONTENT,
                            WDDM_GLITCH_DURATION_MULTI_FRAME));
    CHECK(b.Request == WDDM_TIMING_REQUEST_SET && b.State.Status == WDDM_CONNECTION_LINK_SUCCEEDED);
    CHECK(b.State.Id > last);
    CHECK(glitch_is(b.Glitch, WDDM_GLITCH_CAUSE_ENCODER_RECONFIG, WDDM_GLITCH_EFFECT_BLACK_CONTENT,
                    WDDM_GLITCH_DURATION_MULTI_FRAME));
    last = b.State.Id;
    /* A format-only change: a write with no values of the commit gets the values that dxgkrnl itself gives a
     * changed path of a CommitVidPn driver, and the plane capabilities changed. */
    {
        WDDM_TIMING_OUTCOME o = outcome(WDDM_TIMING_WRITTEN);
        o.PlaneCapsChanged = 1;
        c = path(&q, WDDM_PATH_UPDATE_MODIFIED, 1, 1, 0, o);
    }
    CHECK(c.State.Status == WDDM_CONNECTION_LINK_SUCCEEDED && c.State.Id > last && c.RecheckMpo == 1);
    CHECK(glitch_is(c.Glitch, WDDM_GLITCH_CAUSE_TIMING_CHANGE, WDDM_GLITCH_EFFECT_SYNC_LOSS,
                    WDDM_GLITCH_DURATION_MULTI_FRAME));
    last = c.State.Id;
    /* An unchanged path is a copy of the last link change, with the same identifier. */
    a = path(&q, WDDM_PATH_UPDATE_UNMODIFIED, 1, 1, 0, outcome(WDDM_TIMING_NO_WRITE));
    CHECK(a.Request == WDDM_TIMING_REQUEST_NONE && a.State.Id == last && a.State.Status == c.State.Status);
    CHECK(seamless(a.Glitch) && a.RecheckMpo == 0);
    /* A power-off writes nothing today, but it is a request: a new identifier. */
    a = path(&q, WDDM_PATH_UPDATE_UNMODIFIED, 0, 1, 0, outcome(WDDM_TIMING_NO_WRITE));
    CHECK(a.Request == WDDM_TIMING_REQUEST_POWER_OFF && a.State.Id > last);
    CHECK(a.State.Status == WDDM_CONNECTION_LINK_SUCCEEDED && seamless(a.Glitch));
    last = a.State.Id;
    /* A power-on of a detached link with a sink writes. */
    a = path(&q, WDDM_PATH_UPDATE_UNMODIFIED, 1, 0, 0, outcome(WDDM_TIMING_WRITTEN));
    CHECK(a.Request == WDDM_TIMING_REQUEST_POWER_ON && a.State.Id > last);
    CHECK(a.State.Status == WDDM_CONNECTION_LINK_SUCCEEDED && a.Glitch.Cause != WDDM_GLITCH_CAUSE_NONE);
    last = a.State.Id;
    /* A failed Apply that replays the old mode, and one that leaves the link off: 13 and a driver error. */
    a = path(&q, WDDM_PATH_UPDATE_MODIFIED, 1, 1, 0, outcome(WDDM_TIMING_FAILED_RECOVERED));
    CHECK(a.State.Status == WDDM_CONNECTION_LINK_FAILED && a.State.Id > last);
    CHECK(glitch_is(a.Glitch, WDDM_GLITCH_CAUSE_DRIVER_ERROR, WDDM_GLITCH_EFFECT_SYNC_LOSS,
                    WDDM_GLITCH_DURATION_MULTI_FRAME));
    last = a.State.Id;
    a = path(&q, WDDM_PATH_UPDATE_MODIFIED, 1, 1, 0, outcome(WDDM_TIMING_FAILED_OFF));
    CHECK(a.State.Status == WDDM_CONNECTION_LINK_FAILED && a.State.Id > last);
    CHECK(glitch_is(a.Glitch, WDDM_GLITCH_CAUSE_DRIVER_ERROR, WDDM_GLITCH_EFFECT_BLACK_CONTENT,
                    WDDM_GLITCH_DURATION_INDEFINITE));
    last = a.State.Id;
    /* Incomplete commit (change is on the wire, committed state not settled): status 13, glitch of the change
     * when HasGlitch is set, DRIVER_ERROR otherwise; REMOVED still reports 14. */
    {
        WDDM_TIMING_OUTCOME o = outcome(WDDM_TIMING_INCOMPLETE);
        o.HasGlitch = 1;
        o.GlitchCause = WDDM_GLITCH_CAUSE_TIMING_CHANGE;
        o.GlitchEffect = WDDM_GLITCH_EFFECT_SYNC_LOSS;
        o.GlitchDuration = WDDM_GLITCH_DURATION_MULTI_FRAME;
        a = path(&q, WDDM_PATH_UPDATE_MODIFIED, 1, 1, 0, o);
        CHECK(a.State.Status == WDDM_CONNECTION_LINK_FAILED && a.State.Id > last);
        CHECK(glitch_is(a.Glitch, WDDM_GLITCH_CAUSE_TIMING_CHANGE, WDDM_GLITCH_EFFECT_SYNC_LOSS,
                        WDDM_GLITCH_DURATION_MULTI_FRAME));
        last = a.State.Id;
        a = path(&q, WDDM_PATH_UPDATE_MODIFIED, 1, 1, 0, outcome(WDDM_TIMING_INCOMPLETE));
        CHECK(a.State.Status == WDDM_CONNECTION_LINK_FAILED && a.State.Id > last);
        CHECK(glitch_is(a.Glitch, WDDM_GLITCH_CAUSE_DRIVER_ERROR, WDDM_GLITCH_EFFECT_BLACK_CONTENT,
                        WDDM_GLITCH_DURATION_INDEFINITE));
        last = a.State.Id;
        o.GlitchEffect = WDDM_GLITCH_EFFECT_BLACK_CONTENT;
        o.GlitchDuration = WDDM_GLITCH_DURATION_INDEFINITE;
        a = path(&q, WDDM_PATH_UPDATE_REMOVED, 0, 1, 0, o);
        CHECK(a.State.Status == WDDM_CONNECTION_LINK_SUCCEEDED && a.State.Id > last);
        CHECK(glitch_is(a.Glitch, WDDM_GLITCH_CAUSE_TIMING_CHANGE, WDDM_GLITCH_EFFECT_BLACK_CONTENT,
                        WDDM_GLITCH_DURATION_INDEFINITE));
        last = a.State.Id;
    }
    /* A removed path reports 14, also when the detach failed. */
    a = path(&q, WDDM_PATH_UPDATE_REMOVED, 0, 1, 0, outcome(WDDM_TIMING_WRITTEN));
    CHECK(a.Request == WDDM_TIMING_REQUEST_DETACH && a.State.Status == WDDM_CONNECTION_LINK_SUCCEEDED);
    CHECK(a.State.Id > last);
    CHECK(glitch_is(a.Glitch, WDDM_GLITCH_CAUSE_TIMING_CHANGE, WDDM_GLITCH_EFFECT_BLACK_CONTENT,
                    WDDM_GLITCH_DURATION_INDEFINITE));
    last = a.State.Id;
    a = path(&q, WDDM_PATH_UPDATE_REMOVED, 0, 1, 0, outcome(WDDM_TIMING_FAILED_OFF));
    CHECK(a.State.Status == WDDM_CONNECTION_LINK_SUCCEEDED && a.State.Id > last);
    last = a.State.Id;
    /* The first call with an exact-compare commit that writes the same timing: the source goes invisible.
     * This is the case that "keep" by the rule of InheritedTarget prevents (design, item 5 of the interface). */
    a = path(&q, WDDM_PATH_UPDATE_ADDED, 1, 0, 1, outcome(WDDM_TIMING_WRITTEN));
    CHECK(a.Request == WDDM_TIMING_REQUEST_KEEP && !a.Visible && a.State.Id > last);
    last = a.State.Id;

    /* ---- static inherited route ------------------------------------------------------------------------------ */
    WddmConnectionInit(&q, 2000);
    a = path(&q, WDDM_PATH_UPDATE_ADDED, 1, 0, 1, outcome(WDDM_TIMING_NO_WRITE));
    CHECK(a.State.Status == WDDM_CONNECTION_LINK_SUCCEEDED && seamless(a.Glitch) && a.Visible);
    last = a.State.Id;
    /* The inherited tuple again: no write, still a request with a new identifier. */
    a = path(&q, WDDM_PATH_UPDATE_MODIFIED, 1, 1, 0, outcome(WDDM_TIMING_NO_WRITE));
    CHECK(a.State.Status == WDDM_CONNECTION_LINK_SUCCEEDED && a.State.Id > last && seamless(a.Glitch));
    last = a.State.Id;
    /* Any other tuple is refused: 13, nothing changed on the screen. */
    a = path(&q, WDDM_PATH_UPDATE_MODIFIED, 1, 1, 0, outcome(WDDM_TIMING_REFUSED));
    CHECK(a.State.Status == WDDM_CONNECTION_LINK_FAILED && a.State.Id > last && seamless(a.Glitch));
    last = a.State.Id;
    a = path(&q, WDDM_PATH_UPDATE_UNMODIFIED, 0, 1, 0, outcome(WDDM_TIMING_NO_WRITE));
    CHECK(a.State.Status == WDDM_CONNECTION_LINK_SUCCEEDED && a.State.Id > last);
    last = a.State.Id;
    a = path(&q, WDDM_PATH_UPDATE_REMOVED, 0, 1, 0, outcome(WDDM_TIMING_NO_WRITE));
    CHECK(a.State.Status == WDDM_CONNECTION_LINK_SUCCEEDED && a.State.Id > last);

    /* ---- kept stream ----------------------------------------------------------------------------------------- */
    WddmConnectionInit(&q, 3000);
    /* "keep" at the firmware size writes nothing and keeps the source visible. */
    a = path(&q, WDDM_PATH_UPDATE_ADDED, 1, 0, 1, outcome(WDDM_TIMING_NO_WRITE));
    CHECK(a.State.Status == WDDM_CONNECTION_LINK_SUCCEEDED && seamless(a.Glitch) && a.Visible);
    last = a.State.Id;
    /* "keep" at another size writes the scaler: the glitch is reported, and dxgkrnl turns the source invisible. */
    a = path(&q, WDDM_PATH_UPDATE_ADDED, 1, 0, 1,
             outcome_glitch(WDDM_GLITCH_CAUSE_PIPELINE_CHANGE, WDDM_GLITCH_EFFECT_STALE_CONTENT,
                            WDDM_GLITCH_DURATION_SINGLE_FRAME));
    CHECK(a.State.Status == WDDM_CONNECTION_LINK_SUCCEEDED && a.State.Id > last && !a.Visible);
    CHECK(glitch_is(a.Glitch, WDDM_GLITCH_CAUSE_PIPELINE_CHANGE, WDDM_GLITCH_EFFECT_STALE_CONTENT,
                    WDDM_GLITCH_DURATION_SINGLE_FRAME));
    last = a.State.Id;
    /* A size of the mode list: a scaler write. A wire format that differs from the firmware output: refused. */
    a = path(&q, WDDM_PATH_UPDATE_MODIFIED, 1, 1, 0, outcome(WDDM_TIMING_WRITTEN));
    CHECK(a.State.Status == WDDM_CONNECTION_LINK_SUCCEEDED && a.State.Id > last && !seamless(a.Glitch));
    last = a.State.Id;
    a = path(&q, WDDM_PATH_UPDATE_MODIFIED, 1, 1, 0, outcome(WDDM_TIMING_REFUSED));
    CHECK(a.State.Status == WDDM_CONNECTION_LINK_FAILED && a.State.Id > last && seamless(a.Glitch));

    /* ---- no firmware display ----------------------------------------------------------------------------------- */
    WddmConnectionInit(&q, 4000);
    a = path(&q, WDDM_PATH_UPDATE_ADDED, 1, 0, 0, outcome(WDDM_TIMING_REFUSED));
    CHECK(a.State.Status == WDDM_CONNECTION_LINK_FAILED && seamless(a.Glitch));
    last = a.State.Id;
    a = path(&q, WDDM_PATH_UPDATE_REMOVED, 0, 0, 0, outcome(WDDM_TIMING_NO_WRITE));
    CHECK(a.State.Status == WDDM_CONNECTION_LINK_SUCCEEDED && a.State.Id > last);

    /* ---- an invalid update value reports 13 ---------------------------------------------------------------------- */
    a = path(&q, 5, 1, 1, 0, outcome(WDDM_TIMING_NO_WRITE));
    CHECK(a.Request == WDDM_TIMING_REQUEST_INVALID && a.State.Status == WDDM_CONNECTION_LINK_FAILED);

    /* ---- over a stop and a start: identifiers go on, an unchanged path is not a copy from the old start --------- */
    WddmConnectionInit(&q, 5000);
    a = path(&q, WDDM_PATH_UPDATE_ADDED, 1, 0, 1, outcome(WDDM_TIMING_NO_WRITE));
    last = a.State.Id;
    WddmConnectionStartReset(&q);
    b = path(&q, WDDM_PATH_UPDATE_UNMODIFIED, 1, 1, 0, outcome(WDDM_TIMING_NO_WRITE));
    CHECK(b.Request == WDDM_TIMING_REQUEST_NONE && b.State.Id > last);
    CHECK(b.State.Status == WDDM_CONNECTION_LINK_SUCCEEDED);
    c = path(&q, WDDM_PATH_UPDATE_UNMODIFIED, 1, 1, 0, outcome(WDDM_TIMING_NO_WRITE));
    CHECK(c.State.Id == b.State.Id);

    /* ---- ConnectionStatusChanges: monitor changes only, not link changes ----------------------------------------- */
    before = q.MonitorQueued;
    a = path(&q, WDDM_PATH_UPDATE_MODIFIED, 1, 1, 0, outcome(WDDM_TIMING_WRITTEN));
    CHECK(!WddmTimingStatusChanges(&q, before));
    CHECK(WddmConnectionAppendMonitor(&q, TARGET, 1, TECH_HDMI, &m) == WDDM_CONNECTION_QUEUED);
    CHECK(WddmTimingStatusChanges(&q, before));
    before = q.MonitorQueued;
    CHECK(WddmConnectionAppendMonitor(&q, TARGET, 1, TECH_HDMI, &m) == WDDM_CONNECTION_EQUAL);
    CHECK(!WddmTimingStatusChanges(&q, before));

    printf("set_timings: %lu checks, %lu failures\n", checks, failures);
    return failures ? 1 : 0;
}
