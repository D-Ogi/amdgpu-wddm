/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Host test of driver/kmd/guard_keep_prune.h, the selection behind KeepLog's bounded directory.
 *
 * The property: after every name in the Logs directory has been offered, in any order, the files that stay are exactly
 * the BC250_KEEP_FILES newest ring files of ours, and nothing that is not a ring file of ours is ever named for
 * deletion. The order the file system enumerates in is not ours to choose, so the model offers the same set
 * ascending, descending and shuffled with a seeded generator, and checks the answer against the set it generated.
 *
 * What the host cannot drive is in guard.c: ZwQueryDirectoryFile, ZwDeleteFile and the two passes over the real
 * directory. What it can drive is the whole decision. */
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include "guard_keep_prune.h"

static unsigned checks, bad;
#define CHECK(x) do { ++checks; if (!(x)) { ++bad; printf("FAIL line %u: %s\n", __LINE__, #x); } } while (0)

#define NAMES 500u

static BC250_KEEP_PRUNE table;                  /* 25 KB: never on the stack, in the driver or here */
static wchar_t names[NAMES][BC250_KEEP_NAME];   /* generated oldest first, so the index is the age */
static unsigned order[NAMES];

static unsigned length(const wchar_t* text)
{
    unsigned n = 0;
    while (text[n] != 0) ++n;
    return n;
}

/* ring-<date>-<time>-<ms>-<label>.log, ascending in time with the index. One second per step, so the hour, minute
 * and second fields all roll over inside the set and a comparison that is not purely ordinal shows up. */
static void generate(void)
{
    unsigned i;
    for (i = 0; i < NAMES; ++i) {
        unsigned second = i % 60u, minute = (i / 60u) % 60u, hour = (i / 3600u) % 24u, day = 7u + i / 86400u;
        swprintf(names[i], BC250_KEEP_NAME, L"ring-202610%02u-%02u%02u%02u-%03u-%ls.log",
                 day, hour, minute, second, i % 1000u, (i % 2u) ? L"start" : L"stop");
        order[i] = i;
    }
}

static void offer_in_order(void)
{
    unsigned i;
    Bc250KeepPruneBegin(&table);
    for (i = 0; i < NAMES; ++i) CHECK(Bc250KeepPruneOffer(&table, names[order[i]], length(names[order[i]])) == 1);
}

/* Every name older than the limit goes, every newer one stays, and the count agrees. */
static void check_selection(unsigned offered)
{
    unsigned i, going = (offered > BC250_KEEP_FILES) ? offered - BC250_KEEP_FILES : 0u;
    CHECK(table.Offered == offered);
    CHECK(Bc250KeepPruneGoing(&table) == going);
    CHECK((Bc250KeepPruneLimit(&table) != 0) == (going != 0));
    for (i = 0; i < offered; ++i) {
        int goes = Bc250KeepPruneGoes(&table, names[i], length(names[i]));
        CHECK(goes == (int)(i < going));
    }
    if (going != 0) {
        /* The limit is the oldest name that stays, the heap property holds, and the slots match the newest set 1-to-1. */
        unsigned char seen[BC250_KEEP_FILES];
        unsigned j;
        memset(seen, 0, sizeof(seen));
        CHECK(Bc250KeepCompare(Bc250KeepPruneLimit(&table), names[going]) == 0);
        CHECK(table.Count == BC250_KEEP_FILES);
        for (i = 0; i < BC250_KEEP_FILES; ++i) {
            unsigned slot = table.Mode ? table.Heap[i] : ((table.Head + i) % BC250_KEEP_FILES);
            int matched = 0;
            CHECK(slot < BC250_KEEP_FILES);
            if (table.Mode) {
                unsigned left = (i << 1) + 1u;
                unsigned right = left + 1u;
                if (left < BC250_KEEP_FILES) CHECK(Bc250KeepCompare(table.Newest[slot], table.Newest[table.Heap[left]]) <= 0);
                if (right < BC250_KEEP_FILES) CHECK(Bc250KeepCompare(table.Newest[slot], table.Newest[table.Heap[right]]) <= 0);
            } else {
                CHECK(Bc250KeepCompare(table.Newest[slot], names[going + i]) == 0);
            }
            for (j = 0; j < BC250_KEEP_FILES; ++j) {
                if (Bc250KeepCompare(table.Newest[slot], names[going + j]) == 0) {
                    CHECK(seen[j] == 0);
                    seen[j] = 1;
                    matched = 1;
                    break;
                }
            }
            CHECK(matched == 1);
        }
    } else {
        CHECK(table.Count == offered);
    }
}

/* xorshift32: the same shuffle on every machine, so a failure is reproducible. */
static unsigned long seed;
static unsigned long next_random(void)
{
    seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
    return seed;
}

int main(void)
{
    unsigned i, j, run, counted;
    wchar_t long_name[BC250_KEEP_NAME + 8];

    generate();

    /* Ascending, which is what NTFS gives: the insertion lands at the end every time. */
    offer_in_order();
    check_selection(NAMES);

    /* Descending: every name after the first BC250_KEEP_FILES is older than the oldest held, so the fast path
     * refuses them all, and the table must still hold the newest ones. */
    for (i = 0; i < NAMES; ++i) order[i] = NAMES - 1u - i;
    offer_in_order();
    check_selection(NAMES);

    /* Shuffled, five seeded runs. */
    for (run = 0; run < 5u; ++run) {
        seed = 0x1D872B41ul + run;
        for (i = 0; i < NAMES; ++i) order[i] = i;
        for (i = NAMES - 1u; i > 0; --i) {
            j = (unsigned)(next_random() % (i + 1u));
            { unsigned t = order[i]; order[i] = order[j]; order[j] = t; }
        }
        offer_in_order();
        check_selection(NAMES);
    }

    /* Under the limit, at the limit, one over it. */
    for (counted = 0; counted < 3u; ++counted) {
        unsigned offered = BC250_KEEP_FILES - 1u + counted;
        Bc250KeepPruneBegin(&table);
        for (i = 0; i < offered; ++i) CHECK(Bc250KeepPruneOffer(&table, names[i], length(names[i])) == 1);
        check_selection(offered);
    }

    /* Empty directory and single-file directory: nothing to delete. */
    Bc250KeepPruneBegin(&table);
    CHECK(table.Offered == 0 && table.Count == 0);
    CHECK(Bc250KeepPruneLimit(&table) == 0);
    CHECK(Bc250KeepPruneGoing(&table) == 0);
    CHECK(Bc250KeepPruneOffer(&table, names[0], length(names[0])) == 1);
    CHECK(table.Offered == 1 && table.Count == 1 && table.Mode == 0);
    CHECK(Bc250KeepPruneLimit(&table) == 0);
    CHECK(Bc250KeepPruneGoing(&table) == 0);
    CHECK(Bc250KeepPruneGoes(&table, names[0], length(names[0])) == 0);

    /* Embedded NUL in counted name: Bc250KeepCompareLen must stay reflexive and match Bc250KeepCompare. */
    {
        static const wchar_t embedded_nul[] = L"ring-\0a.log";
        const unsigned embedded_len = (unsigned)(sizeof(embedded_nul) / sizeof(embedded_nul[0]) - 1u);
        CHECK(Bc250KeepCompareLen(embedded_nul, embedded_len, L"ring-") == 0);
        CHECK(Bc250KeepCompareLen(embedded_nul, embedded_len, L"ring-a") < 0);
        CHECK(Bc250KeepCompareLen(L"ring-a", 6u, embedded_nul) > 0);
    }

    /* What is not a ring file of ours is ignored, and never deleted, whatever the limit is. The pattern the driver
     * gives the file system already filters most of this; the predicate is the second check, because a pattern is
     * matched against the short name as well. */
    offer_in_order();
    for (i = 0; i < BC250_KEEP_NAME + 7u; ++i) long_name[i] = L'r';
    long_name[BC250_KEEP_NAME + 7u] = 0;
    {
        static const wchar_t* strangers[] = {
            L"", L".log", L"ring-", L"ring", L"ring.log", L"ring-x.txt", L"notring-20261007-000000-000.log",
            L"RING-20261007-000000-000-start.log", L"ring-20261007-000000-000-start.LOG"
        };
        unsigned before = table.Offered, ignored = table.Ignored;
        for (i = 0; i < sizeof(strangers) / sizeof(strangers[0]); ++i) {
            CHECK(Bc250KeepPruneOffer(&table, strangers[i], length(strangers[i])) == 0);
            CHECK(Bc250KeepPruneGoes(&table, strangers[i], length(strangers[i])) == 0);
        }
        CHECK(Bc250KeepPruneOffer(&table, long_name, length(long_name)) == 0);
        CHECK(Bc250KeepPruneGoes(&table, long_name, length(long_name)) == 0);
        CHECK(table.Offered == before);
        CHECK(table.Ignored == ignored + sizeof(strangers) / sizeof(strangers[0]) + 1u);
    }
    /* The selection is the one the ring files alone made. */
    check_selection(NAMES);

    /* A file of a driver before 0.7.216.10 carries no label and sorts by its time like any other. */
    {
        wchar_t unlabelled[BC250_KEEP_NAME];
        swprintf(unlabelled, BC250_KEEP_NAME, L"ring-20261006-235959-999.log");     /* a day before every name above */
        Bc250KeepPruneBegin(&table);
        for (i = 0; i < NAMES; ++i) CHECK(Bc250KeepPruneOffer(&table, names[i], length(names[i])) == 1);
        CHECK(Bc250KeepPruneOffer(&table, unlabelled, length(unlabelled)) == 1);
        CHECK(Bc250KeepPruneGoes(&table, unlabelled, length(unlabelled)) == 1);      /* the oldest of the lot: it goes */
        CHECK(Bc250KeepCompare(Bc250KeepPruneLimit(&table), names[NAMES - BC250_KEEP_FILES]) == 0);
    }

    /* Large directory adverse test: 12,000 chronological ring files (matching the real 11,993-file incident)
     * plus duplicate-millisecond names. */
    {
        wchar_t cur[BC250_KEEP_NAME];
        wchar_t expect_limit[BC250_KEEP_NAME];
        const unsigned large_n = 12000u;
        const unsigned expect_idx = large_n - BC250_KEEP_FILES;
        Bc250KeepPruneBegin(&table);
        for (i = 0; i < large_n; ++i) {
            unsigned second = i % 60u, minute = (i / 60u) % 60u, hour = (i / 3600u) % 24u, day = 1u + i / 86400u;
            unsigned len = (unsigned)swprintf(cur, BC250_KEEP_NAME, L"ring-202612%02u-%02u%02u%02u-%03u-stop.log",
                                              day, hour, minute, second, i % 1000u);
            if (i == expect_idx) memcpy(expect_limit, cur, sizeof(cur));
            CHECK(Bc250KeepPruneOffer(&table, cur, len) == 1);
        }
        CHECK(table.Offered == large_n);
        CHECK(table.Count == BC250_KEEP_FILES);
        CHECK(table.Mode == 0u);
        CHECK(table.Head == 0u);
        CHECK(Bc250KeepPruneGoing(&table) == expect_idx);
        CHECK(Bc250KeepCompare(Bc250KeepPruneLimit(&table), expect_limit) == 0);
        /* Advance Head past 0 in Mode 0, then force wrapped-ring -> Mode 1 promotion with an interior entry
         * and duplicate ties in Mode 1. */
        {
            wchar_t advance[BC250_KEEP_NAME];
            wchar_t expect_after_wrap[BC250_KEEP_NAME];
            wchar_t interior[BC250_KEEP_NAME];
            wchar_t dup_tie[BC250_KEEP_NAME];
            unsigned advance_n = 37u;
            unsigned len;
            for (i = 0; i < advance_n; ++i) {
                unsigned idx = large_n + i;
                unsigned second = idx % 60u, minute = (idx / 60u) % 60u, hour = (idx / 3600u) % 24u, day = 1u + idx / 86400u;
                len = (unsigned)swprintf(advance, BC250_KEEP_NAME, L"ring-202612%02u-%02u%02u%02u-%03u-stop.log",
                                         day, hour, minute, second, idx % 1000u);
                CHECK(Bc250KeepPruneOffer(&table, advance, len) == 1);
            }
            CHECK(table.Mode == 0u && table.Head == advance_n);
            /* Offer an entry strictly between current oldest (large_n + 37 - 200) and newest (large_n + 36):
             * this promotes the wrapped ring (Head == 37) to Mode 1 and evicts the old oldest. */
            len = (unsigned)swprintf(interior, BC250_KEEP_NAME, L"ring-20261201-031900-000-mid.log");
            CHECK(Bc250KeepPruneOffer(&table, interior, len) == 1);
            CHECK(table.Mode == 1u);
            /* Offer duplicate ties equal to an interior name and to the current limit while in Mode 1. */
            len = (unsigned)swprintf(dup_tie, BC250_KEEP_NAME, L"ring-20261201-031900-000-mid.log");
            CHECK(Bc250KeepPruneOffer(&table, dup_tie, len) == 1);
            CHECK(Bc250KeepPruneOffer(&table, dup_tie, len) == 1);
            CHECK(Bc250KeepPruneOffer(&table, Bc250KeepPruneLimit(&table), length(Bc250KeepPruneLimit(&table))) == 1);
            CHECK(table.Mode == 1u && table.Count == BC250_KEEP_FILES);
            /* Expected oldest after 37 ascending + 3 interior > oldest offers is entry (large_n + 37 + 3 - 200). */
            {
                unsigned exp_i = large_n + advance_n + 3u - BC250_KEEP_FILES;
                unsigned second = exp_i % 60u, minute = (exp_i / 60u) % 60u, hour = (exp_i / 3600u) % 24u, day = 1u + exp_i / 86400u;
                swprintf(expect_after_wrap, BC250_KEEP_NAME, L"ring-202612%02u-%02u%02u%02u-%03u-stop.log",
                         day, hour, minute, second, exp_i % 1000u);
                CHECK(Bc250KeepCompare(Bc250KeepPruneLimit(&table), expect_after_wrap) == 0);
                CHECK(Bc250KeepPruneGoes(&table, expect_limit, length(expect_limit)) == 1);
                CHECK(Bc250KeepPruneGoes(&table, expect_after_wrap, length(expect_after_wrap)) == 0);
                CHECK(Bc250KeepPruneGoes(&table, interior, length(interior)) == 0);
            }
            for (i = 0; i < BC250_KEEP_FILES; ++i) {
                unsigned slot = table.Heap[i];
                unsigned left = (i << 1) + 1u, right = left + 1u;
                CHECK(slot < BC250_KEEP_FILES);
                if (left < BC250_KEEP_FILES) CHECK(Bc250KeepCompare(table.Newest[slot], table.Newest[table.Heap[left]]) <= 0);
                if (right < BC250_KEEP_FILES) CHECK(Bc250KeepCompare(table.Newest[slot], table.Newest[table.Heap[right]]) <= 0);
            }
        }
    }

    printf("keep prune: %u checks, %u failures\n", checks, bad);
    return bad ? 1 : 0;
}
