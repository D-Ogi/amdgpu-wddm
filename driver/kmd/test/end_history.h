/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* end_history.h - every short history of a part with an end marker (end_marker.h), against a rule over the history.
 *
 * The test of each part gives its production code as an end_history_part. The rule here never looks at the marker. It
 * looks back over the boots: which of them died with the part in use, and which of them were clean. Without a fault the
 * part must do what the rule says at every start. With a fault in the writes of one start the part can be more careful
 * than the rule, but these things stay true:
 *   - it never runs after two deaths without a clean boot between them,
 *   - a close that got its first write to the disk and stopped after it is completed before the part runs again,
 *   - it never closes when the rule never said so.
 *
 * The including file has CHECK(x).
 */
#ifndef END_HISTORY_H
#define END_HISTORY_H

#define END_HISTORY_BOOTS 5

struct end_history_part {
    const char *name;
    void (*fresh)(void);
    /* A start of the driver, with what the boot-loop guard tells it. 1: it runs the part. */
    int (*start)(int new_boot, int starts_confirmed, int boot_confirmed);
    int (*remembers)(void);         /* the last start says that there is a death to remember */
    int (*closed)(void);            /* the part is closed durably, and nothing is left of the marker */
    void (*use)(void);              /* the part goes into use */
    void (*stop)(void);             /* and out of use, in good order */
    /* The write n of the next start fails, or every write from there on (lasts). applies: the value changes all the
     * same, as when only the flush fails. sees: the driver gets an error. A power cut lasts and nobody sees it. */
    void (*fault)(unsigned n, int lasts, int applies, int sees);
    int (*faulted)(void);           /* ends the fault. 1: it hit a write */
};

/* What happens in one boot after its start. */
enum { END_UNUSED, END_STOPPED, END_DIED, END_FATES };
struct end_history_boot { unsigned char fate, confirmed, restarted; };

static unsigned g_EndHistories, g_EndHistoryFailures;

static void EndHistoryFail(const struct end_history_part *p, const struct end_history_boot *h, unsigned at, const char *what)
{
    unsigned i;

    if (g_EndHistoryFailures++ >= 5u) return;
    printf("%s: %s at the start of boot %u of", p->name, what, at);
    for (i = 0; i <= at; i++)
        printf(" [%s%s%s]", h[i].fate == END_DIED ? "died" : h[i].fate == END_STOPPED ? "stopped" : "unused",
               h[i].confirmed ? ", confirmed" : "", h[i].restarted ? ", restarted" : "");
    printf("\n");
}

/* The deaths in use before boot b, back to the last clean boot. */
static unsigned EndHistoryDeaths(const unsigned char *died, const unsigned char *clean, unsigned b)
{
    unsigned n = 0;

    while (b-- != 0u && !clean[b]) n += died[b];
    return n;
}

/* One history. The fault hits the start number faulty, or no start (~0u). Returns the number of the starts. */
static unsigned EndHistoryRun(const struct end_history_part *p, const struct end_history_boot *h, unsigned boots,
                              unsigned faulty, unsigned n, int lasts, int applies, int sees, int *hit)
{
    unsigned char died[END_HISTORY_BOOTS] = { 0 }, clean[END_HISTORY_BOOTS] = { 0 };
    unsigned b, s, starts = 0, waiting = 0;
    int owed = 0;                   /* a start had to close the part, and the close is not complete */

    g_EndHistories++;
    *hit = 0;
    p->fresh();
    for (b = 0; b < boots; b++) {
        const unsigned deaths = EndHistoryDeaths(died, clean, b);
        const int again = b != 0u && died[b - 1u];
        const int runs = !(again && (deaths > 1u || waiting != 0u));
        int confirmed = 0, open = 0, cut = 0;

        for (s = 0; s <= h[b].restarted && !cut; s++) {
            if (waiting >= 2u) return starts;       /* the boot-loop guard refuses this start */
            if (starts == faulty) p->fault(n, lasts, applies, sees);
            open = p->start(s == 0u, waiting == 0u, confirmed);
            if (starts == faulty) {
                *hit = p->faulted();
                cut = *hit && lasts && !sees;
            }
            starts++;
            waiting++;
            if (!runs) owed = 1;
            if (cut) break;
            if (faulty == ~0u && open != runs) EndHistoryFail(p, h, b, open ? "it runs" : "it does not run");
            if (faulty == ~0u && open && p->remembers() != (deaths != 0u)) EndHistoryFail(p, h, b, "a wrong memory");
            if (faulty == ~0u && !open && !p->closed()) EndHistoryFail(p, h, b, "the close is not durable");
            if (open && deaths > 1u) EndHistoryFail(p, h, b, "it runs after two deaths");
            if (open && owed && n > 1u) EndHistoryFail(p, h, b, "it runs, but an earlier start had to close it");
            if (p->closed()) {
                if (!owed && deaths == 0u) EndHistoryFail(p, h, b, "it closed without a death");
                if (p->start(1, 1, 0) || !p->closed()) EndHistoryFail(p, h, b, "a later start opens it");
                return starts;
            }
            if (h[b].confirmed) { waiting = 0; confirmed = 1; }
            if (s < h[b].restarted && open && h[b].fate != END_UNUSED) { p->use(); p->stop(); }
        }
        if (cut) continue;                          /* the machine went down in the start, before any use */
        if (open && h[b].fate != END_UNUSED) p->use();
        if (open && h[b].fate == END_STOPPED) p->stop();
        died[b] = (unsigned char)(open && h[b].fate == END_DIED);
        clean[b] = (unsigned char)(h[b].confirmed && !died[b]);
    }
    return starts;
}

static void EndHistoryAt(struct end_history_boot *h, unsigned boots, unsigned kinds, unsigned code)
{
    unsigned b;

    for (b = 0; b < boots; b++, code /= kinds) {
        const unsigned c = code % kinds;
        h[b].fate = (unsigned char)(c % END_FATES);
        h[b].confirmed = (unsigned char)(c / END_FATES % 2u);
        h[b].restarted = (unsigned char)(c / (END_FATES * 2u));
    }
}

static unsigned EndHistoryPower(unsigned base, unsigned exponent)
{
    unsigned r = 1;

    while (exponent-- != 0u) r *= base;
    return r;
}

static void EndHistories(const struct end_history_part *p)
{
    static const struct { int lasts, applies, sees; } faults[] = {
        { 1, 0, 0 },        /* a power cut */
        { 0, 0, 1 },        /* one write refused */
        { 0, 1, 1 },        /* one write not flushed */
        { 1, 0, 1 },        /* every write refused */
        { 1, 1, 1 },        /* every write not flushed */
    };
    /* With a driver restart in a boot there are 12 kinds of boots, without one there are 6. */
    static const struct { unsigned boots, kinds; } sets[] = { { 3, 12 }, { 4, 6 } };
    struct end_history_boot h[END_HISTORY_BOOTS];
    unsigned code, set, k, start, n;
    int hit;

    g_EndHistories = g_EndHistoryFailures = 0;
    for (code = 0; code < EndHistoryPower(12u, END_HISTORY_BOOTS); code++) {
        EndHistoryAt(h, END_HISTORY_BOOTS, 12u, code);
        (void)EndHistoryRun(p, h, END_HISTORY_BOOTS, ~0u, 0, 0, 0, 0, &hit);
    }
    for (set = 0; set < sizeof(sets) / sizeof(sets[0]); set++)
        for (code = 0; code < EndHistoryPower(sets[set].kinds, sets[set].boots); code++) {
            const unsigned starts = (EndHistoryAt(h, sets[set].boots, sets[set].kinds, code),
                                     EndHistoryRun(p, h, sets[set].boots, ~0u, 0, 0, 0, 0, &hit));
            for (k = 0; k < sizeof(faults) / sizeof(faults[0]); k++)
                for (start = 0; start < starts; start++)
                    for (n = 1, hit = 1; hit; n++)
                        (void)EndHistoryRun(p, h, sets[set].boots, start, n, faults[k].lasts, faults[k].applies,
                                            faults[k].sees, &hit);
        }
    printf("%s: %u histories\n", p->name, g_EndHistories);
    CHECK(g_EndHistoryFailures == 0u && g_EndHistories > EndHistoryPower(12u, END_HISTORY_BOOTS));
}

#endif
