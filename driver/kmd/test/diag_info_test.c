/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* The black box of DxgkDdiCollectDiagnosticInfo (diag_info.c, docs/design/collect-diagnostic-info.md) on the host.
 *
 *   diag_info_test.exe [step:<name> ...] [sub:<name> ...]
 *
 * run_diag_info.ps1 builds diag_info.c as it is and passes every step and sub-step name that the start code of
 * driver/kmd names (GuardStartStep, GuardStartSubStep), so that the bucket rule is held to the real names.
 *
 * What it holds the builder to:
 *   1. every type gives the sections of its order, with the snapshot's values, read back by a parser of its own;
 *   2. the size rule: each BufferSizeIn from 0 to the full size plus one gives a whole-section prefix of that
 *      order, no byte at or after BufferSizeOut is written, and a NULL buffer is a buffer of 0 bytes;
 *   3. both strings hold only the codes 0x21-0x7E, end with a zero and are zero after it, whatever the step
 *      names hold;
 *   4. the bucket is the same for two snapshots that differ only in instance values (version, status, counters,
 *      call number), and it names each class and each real step whole;
 *   5. hAdapter NULL, a device object that is not the owner, each power phase and an unknown type have their
 *      own answers.
 * The mutations of run_diag_info.ps1 are the negative controls; each must fail here.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "diag_info.h"
#include "power_phase.h"
#include "display_start.h"

static unsigned checks, failures;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

#define CANARY 0xA5u
#define ROOM (BC250_DIAG_MAX_BYTES + 64u)

static const unsigned short StepWddmStart[] = { 'W','d','d','m','S','t','a','r','t',0 };
static const unsigned short SubGart[] = { 'g','a','r','t','-','i','n','i','t','i','a','l','i','z','e',0 };
static const unsigned short StepOwner[] = { 'A','d','a','p','t','e','r','O','w','n','e','r','C','l','a','i','m',0 };

/* ---- the snapshots --------------------------------------------------------------------------------------------- */

/* A started adapter with a lit display, an owner, a failed earlier start and a refused AddDevice record. */
static void Full(BC250_DIAG_SNAPSHOT* s)
{
    memset(s, 0, sizeof(*s));
    s->KmdVersion = 0x000700D8u;
    s->InterfaceVersion = 0xE003u;
    s->Flavour = 0;
    s->Call = 3;
    s->Flags = 0;
    s->Owner = BC250_DIAG_OWNER_CURRENT;
    s->LastStage = 91;
    s->Start.Result = BC250_START_RESULT_FAILED;
    s->Start.Status = (long)0xC0000001L;
    s->Start.DisplayStart = BC250_DISPLAY_START_INHERITED;
    s->Start.Step = StepWddmStart;
    s->Start.SubStep = SubGart;
    s->Add.Result = BC250_ADD_RESULT_REFUSED;
    s->Add.Status = (long)0xC0000184L;
    s->Add.Step = StepOwner;
    s->HaveAdapter = 1;
    s->Adapter.PciId = 0x13FE1002u;
    s->Adapter.WddmLevel = 0x2900u;
    s->Adapter.WddmLevelSource = 1;
    s->Adapter.Started = 1;
    s->Adapter.StopDone = 0;
    s->Adapter.FullWddm = 1;
    s->Adapter.StopUnconfirmed = 0;
    s->Adapter.PowerPhase = (unsigned long)BC250_POWER_ACTIVE;
    s->Adapter.DownFailed = 0x5u;
    s->Adapter.InterruptCount = 123456u;
    s->Display.DisplayStart = BC250_DISPLAY_START_INHERITED;
    s->Display.SourceVisible = 1;
    s->Display.StartHold = 0;
    s->Display.ModeActive = 1;
    s->Display.PresentSeen = 1;
    s->Display.CommitSeen = 1;
    s->Display.Blanked = 0;
    s->Display.Diverged = 1;
    s->Display.FlipEnabled = 1;
    s->Display.InheritedValid = 1;
    s->Display.RuntimeValid = 0;
    s->Display.RuntimeChanged = 1;
    s->Display.ConnectorEnabled = 1;
    s->Display.PostWidth = 1920; s->Display.PostHeight = 1080; s->Display.PostPitch = 7680; s->Display.PostFormat = 21;
    s->Display.CommittedFormat = 21; s->Display.CommittedWidth = 1920; s->Display.CommittedHeight = 1080;
    s->Display.VisibilityCalls = 7;
    s->Display.FlipsHardware = 4242;
    s->Display.FlipRefused = 2;
    s->Display.LockTimeouts = 1;
    s->Display.VsyncTicks = 99999;
}

/* hAdapter NULL and no device object: tier 1 only, and no record names the caller. */
static void Empty(BC250_DIAG_SNAPSHOT* s)
{
    memset(s, 0, sizeof(*s));
    s->KmdVersion = 0x000700D8u;
    s->InterfaceVersion = 0xE003u;
    s->Call = 1;
    s->Flags = BC250_DIAG_FLAG_HADAPTER_NULL | BC250_DIAG_FLAG_PDO_NULL;
}

/* ---- a parser of the box, written from the design and not from diag_info.c ------------------------------------ */

typedef struct {
    unsigned long Total, Type, Flags, Written, Dropped, Kmd;
    unsigned Ids[8];
    const unsigned char* Payload[8];
    unsigned long Bytes[8];
} BOX;

static unsigned long U32(const unsigned char* p) { return p[0] | (p[1] << 8) | ((unsigned long)p[2] << 16) | ((unsigned long)p[3] << 24); }
static unsigned U16(const unsigned char* p) { return (unsigned)(p[0] | (p[1] << 8)); }

static unsigned long PayloadOf(unsigned id)
{
    switch (id) {
    case 1: return 16; case 2: return 40; case 3: return 80; case 4: return 28; case 5: return 56;
    default: return 0;
    }
}

/* 1 when Bytes bytes at p are one valid box. */
static int Parse(const unsigned char* p, unsigned long Bytes, BOX* b)
{
    unsigned long at = 32;
    unsigned n = 0;
    memset(b, 0, sizeof(*b));
    if (Bytes < 32) return 0;
    if (U32(p) != 0x49444B42u || U16(p + 4) != 1 || U16(p + 6) != 32) return 0;
    b->Total = U32(p + 8); b->Type = U32(p + 12); b->Flags = U32(p + 16);
    b->Written = U16(p + 20); b->Dropped = U16(p + 22); b->Kmd = U32(p + 24);
    if (U32(p + 28) != 0 || b->Total != Bytes) return 0;
    while (at < Bytes) {
        unsigned id, version;
        unsigned long bytes;
        if (at + 8 > Bytes || n >= 8) return 0;
        id = U16(p + at); version = U16(p + at + 2); bytes = U32(p + at + 4);
        if (version != 1 || PayloadOf(id) == 0 || bytes != PayloadOf(id) || at + 8 + bytes > Bytes) return 0;
        b->Ids[n] = id; b->Payload[n] = p + at + 8; b->Bytes[n] = bytes;
        n++; at += 8 + bytes;
    }
    return at == Bytes && n == b->Written;
}

static const unsigned char* Section(const BOX* b, unsigned id)
{
    unsigned i;
    for (i = 0; i < b->Written; i++) if (b->Ids[i] == id) return b->Payload[i];
    return NULL;
}

/* The section order of each type (the design's table). */
static const unsigned* OrderOf(unsigned long type)
{
    static const unsigned add[] = { 1, 2, 3, 4, 5 }, start[] = { 1, 3, 4, 5, 2 }, black[] = { 1, 5, 4, 3, 2 };
    return type == 1 ? add : type == 2 ? start : black;
}

static int Present(const BC250_DIAG_SNAPSHOT* s, unsigned id)
{
    switch (id) {
    case 1: return 1;
    case 2: return s->Add.Result != BC250_ADD_RESULT_NONE;
    case 3: return s->Owner == BC250_DIAG_OWNER_CURRENT && s->Start.Result != BC250_START_RESULT_NONE;
    default: return s->HaveAdapter != 0;
    }
}

/* ---- the call ------------------------------------------------------------------------------------------------ */

typedef struct {
    long Status;
    unsigned long Out;
    unsigned char Buffer[ROOM];
    char Bucket[BC250_DIAG_BUCKET_CHARS];
    char Description[BC250_DIAG_DESCRIPTION_CHARS];
} ANSWER;

static void Call(const BC250_DIAG_SNAPSHOT* s, unsigned long type, unsigned long size, int nullBuffer, ANSWER* a)
{
    memset(a->Buffer, CANARY, sizeof(a->Buffer));
    memset(a->Bucket, 0xCC, sizeof(a->Bucket));
    memset(a->Description, 0xCC, sizeof(a->Description));
    a->Out = 0xDEADu;
    a->Status = Bc250DiagBuild(s, type, nullBuffer ? NULL : a->Buffer, size, &a->Out, a->Bucket, a->Description);
}

/* Rule 3: the codes 0x21-0x7E, a zero, and zeros after it. */
static int StringClean(const char* s, unsigned room)
{
    unsigned i = 0;
    while (i < room && s[i] != 0) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x21 || c > 0x7E) return 0;
        i++;
    }
    if (i == room) return 0;
    for (; i < room; i++) if (s[i] != 0) return 0;
    return 1;
}

static int Untouched(const ANSWER* a, unsigned long from)
{
    unsigned long i;
    for (i = from; i < ROOM; i++) if (a->Buffer[i] != CANARY) return 0;
    return 1;
}

static unsigned long FullSize(const BC250_DIAG_SNAPSHOT* s)
{
    unsigned long total = 32;
    unsigned id;
    for (id = 1; id <= 5; id++) if (Present(s, id)) total += 8 + PayloadOf(id);
    return total;
}

/* ---- the tests ----------------------------------------------------------------------------------------------- */

static int NameIs(const unsigned char* p, const char* text)
{
    unsigned i;
    size_t n = strlen(text);
    if (n >= 32) return 0;
    if (memcmp(p, text, n) != 0) return 0;
    for (i = (unsigned)n; i < 32; i++) if (p[i] != 0) return 0;
    return 1;
}

static void TestTypes(void)
{
    BC250_DIAG_SNAPSHOT s;
    ANSWER a;
    BOX b;
    unsigned long type;
    Full(&s);
    for (type = 1; type <= 3; type++) {
        const unsigned* order = OrderOf(type);
        const unsigned char* p;
        unsigned i;
        Call(&s, type, ROOM - 16, 0, &a);
        CHECK(a.Status == BC250_DIAG_STATUS_SUCCESS);
        CHECK(a.Out == FullSize(&s) && a.Out == BC250_DIAG_MAX_BYTES);
        CHECK(Parse(a.Buffer, a.Out, &b));
        CHECK(b.Type == type && b.Kmd == 0x000700D8u && b.Flags == BC250_DIAG_FLAG_ADAPTER);
        CHECK(b.Written == 5 && b.Dropped == 0);
        for (i = 0; i < 5; i++) CHECK(b.Ids[i] == order[i]);
        CHECK(Untouched(&a, a.Out));
        CHECK(StringClean(a.Bucket, sizeof(a.Bucket)) && StringClean(a.Description, sizeof(a.Description)));
        CHECK((p = Section(&b, 1)) != NULL && U32(p) == 0xE003u && U32(p + 4) == 0 && U32(p + 8) == 3 && U32(p + 12) == 1);
        CHECK((p = Section(&b, 2)) != NULL && U32(p) == 2 && U32(p + 4) == 0xC0000184u && NameIs(p + 8, "AdapterOwnerClaim"));
        CHECK((p = Section(&b, 3)) != NULL && U32(p) == 91 && U32(p + 4) == 3 && U32(p + 8) == 0xC0000001u &&
              U32(p + 12) == BC250_DISPLAY_START_INHERITED && NameIs(p + 16, "WddmStart") && NameIs(p + 48, "gart-initialize"));
        CHECK((p = Section(&b, 4)) != NULL && U32(p) == 0x13FE1002u && U32(p + 4) == 0x2900u && U32(p + 8) == 1 &&
              U32(p + 12) == (BC250_DIAG_ADAPTER_STARTED | BC250_DIAG_ADAPTER_FULL_WDDM) && U32(p + 16) == 0 &&
              U32(p + 20) == 5 && U32(p + 24) == 123456u);
        CHECK((p = Section(&b, 5)) != NULL && U32(p) == BC250_DISPLAY_START_INHERITED &&
              U32(p + 4) == (0x001u | 0x004u | 0x008u | 0x010u | 0x040u | 0x080u | 0x100u | 0x400u | 0x800u) &&
              U32(p + 8) == 1920 && U32(p + 12) == 1080 && U32(p + 16) == 7680 && U32(p + 20) == 21 &&
              U32(p + 24) == 21 && U32(p + 28) == 1920 && U32(p + 32) == 1080 && U32(p + 36) == 7 &&
              U32(p + 40) == 4242 && U32(p + 44) == 2 && U32(p + 48) == 1 && U32(p + 52) == 99999);
    }
    /* Each display bit on its own, so that two swapped bits cannot pass. */
    {
        static const unsigned long bits[] = { 0x001u, 0x002u, 0x004u, 0x008u, 0x010u, 0x020u, 0x040u, 0x080u, 0x100u,
                                              0x200u, 0x400u, 0x800u };
        unsigned i;
        for (i = 0; i < 12; i++) {
            const unsigned char* p;
            BC250_DIAG_DISPLAY* d = &s.Display;
            Full(&s);
            d->SourceVisible = d->StartHold = d->ModeActive = d->PresentSeen = d->CommitSeen = d->Blanked = 0;
            d->Diverged = d->FlipEnabled = d->InheritedValid = d->RuntimeValid = d->RuntimeChanged = 0;
            d->ConnectorEnabled = 0;
            switch (i) {
            case 0: d->SourceVisible = 1; break;   case 1: d->StartHold = 1; break;
            case 2: d->ModeActive = 1; break;      case 3: d->PresentSeen = 1; break;
            case 4: d->CommitSeen = 1; break;      case 5: d->Blanked = 1; break;
            case 6: d->Diverged = 1; break;        case 7: d->FlipEnabled = 1; break;
            case 8: d->InheritedValid = 1; break;  case 9: d->RuntimeValid = 1; break;
            case 10: d->RuntimeChanged = 1; break; default: d->ConnectorEnabled = 1; break;
            }
            Call(&s, 3, ROOM - 16, 0, &a);
            CHECK(Parse(a.Buffer, a.Out, &b) && (p = Section(&b, 5)) != NULL && U32(p + 4) == bits[i]);
        }
        for (i = 0; i < 4; i++) {
            const unsigned char* p;
            Full(&s);
            s.Adapter.Started = i == 0; s.Adapter.StopDone = i == 1; s.Adapter.FullWddm = i == 2;
            s.Adapter.StopUnconfirmed = i == 3;
            Call(&s, 2, ROOM - 16, 0, &a);
            CHECK(Parse(a.Buffer, a.Out, &b) && (p = Section(&b, 4)) != NULL && U32(p + 12) == (1ul << i));
        }
    }
    /* Tier 1 only: hAdapter NULL and no device object. */
    Empty(&s);
    for (type = 1; type <= 3; type++) {
        Call(&s, type, ROOM - 16, 0, &a);
        CHECK(a.Status == BC250_DIAG_STATUS_SUCCESS && a.Out == 32 + 8 + 16);
        CHECK(Parse(a.Buffer, a.Out, &b) && b.Written == 1 && b.Ids[0] == 1 && b.Dropped == 0);
        CHECK(b.Flags == (BC250_DIAG_FLAG_HADAPTER_NULL | BC250_DIAG_FLAG_PDO_NULL));
        CHECK(Untouched(&a, a.Out));
    }
    /* A device object that is not the owner: its own AddDevice record, no start record, no tier 2. */
    Full(&s);
    s.Owner = BC250_DIAG_OWNER_NONE; s.HaveAdapter = 0; s.Flags = BC250_DIAG_FLAG_HADAPTER_NULL;
    Call(&s, 1, ROOM - 16, 0, &a);
    CHECK(Parse(a.Buffer, a.Out, &b) && b.Written == 2 && b.Ids[0] == 1 && b.Ids[1] == 2);
    CHECK(!strcmp(a.Bucket, "bc250kmd_add_AdapterOwnerClaim"));
    Call(&s, 2, ROOM - 16, 0, &a);
    CHECK(Parse(a.Buffer, a.Out, &b) && b.Written == 2 && Section(&b, 3) == NULL);
    CHECK(!strcmp(a.Bucket, "bc250kmd_start_no_record"));
    Call(&s, 3, ROOM - 16, 0, &a);
    CHECK(!strcmp(a.Bucket, "bc250kmd_black_no_adapter"));
}

/* Rule 2: every size from 0 to the full size plus one, for every type and both snapshots. */
static void TestSizes(void)
{
    BC250_DIAG_SNAPSHOT s;
    ANSWER a, full;
    BOX b;
    unsigned long type, size;
    int which;
    for (which = 0; which < 2; which++) {
        if (which) Empty(&s); else Full(&s);
        for (type = 1; type <= 3; type++) {
            const unsigned* order = OrderOf(type);
            unsigned long total = FullSize(&s);
            Call(&s, type, ROOM - 16, 0, &full);
            for (size = 0; size <= total + 1; size++) {
                unsigned long expect = 0, at = 32;
                unsigned i, present = 0, fit = 0, stopped = 0;
                Call(&s, type, size, 0, &a);
                CHECK(a.Status == BC250_DIAG_STATUS_SUCCESS);
                CHECK(a.Out <= size);
                CHECK(Untouched(&a, a.Out));
                CHECK(StringClean(a.Bucket, sizeof(a.Bucket)) && StringClean(a.Description, sizeof(a.Description)));
                CHECK(!strcmp(a.Bucket, full.Bucket));      /* the strings do not depend on the size */
                /* The expected box, from the rule: the header, then whole sections in order until one does not fit. */
                if (size >= 32) {
                    expect = 32;
                    for (i = 0; i < 5; i++) {
                        if (!Present(&s, order[i])) continue;
                        present++;
                        if (!stopped && at + 8 + PayloadOf(order[i]) <= size) { at += 8 + PayloadOf(order[i]); fit++; }
                        else stopped = 1;
                    }
                    expect = at;
                }
                CHECK(a.Out == expect);
                if (expect) {
                    CHECK(Parse(a.Buffer, a.Out, &b) && b.Written == fit && b.Dropped == present - fit);
                    CHECK(memcmp(a.Buffer + 32, full.Buffer + 32, a.Out - 32) == 0);   /* a prefix of the full box */
                }
                if (failures) { printf("  (type %lu, size %lu, snapshot %d)\n", type, size, which); return; }
            }
        }
    }
    /* pBuffer NULL with a size: a buffer of 0 bytes, and the strings are still written. */
    Full(&s);
    Call(&s, 2, 4096, 1, &a);
    CHECK(a.Status == BC250_DIAG_STATUS_SUCCESS && a.Out == 0);
    CHECK(!strcmp(a.Bucket, "bc250kmd_start_WddmStart_gart-initialize"));
    CHECK(StringClean(a.Description, sizeof(a.Description)) && a.Description[0] != 0);
}

/* Rule 3 with hostile names: a space, controls, DEL and codes above 0x7F in both step names. */
static void TestCharacters(void)
{
    static const unsigned short step[] = { 'A', ' ', 'B', 0x1F, 0x7F, 0x80, 0xE9, 0x2603, '-', 'z', 0 };
    static const unsigned short sub[] = { 0x21, 0x7E, 0x20, 0x01, 0xFF, 0 };
    BC250_DIAG_SNAPSHOT s;
    ANSWER a;
    BOX b;
    const unsigned char* p = NULL;
    unsigned long type;
    Full(&s);
    s.Start.Step = step; s.Start.SubStep = sub; s.Add.Step = step;
    for (type = 0; type <= 4; type++) {
        Call(&s, type, ROOM - 16, 0, &a);
        CHECK(StringClean(a.Bucket, sizeof(a.Bucket)));
        CHECK(StringClean(a.Description, sizeof(a.Description)));
    }
    Call(&s, 2, ROOM - 16, 0, &a);
    CHECK(!strcmp(a.Bucket, "bc250kmd_start_A_B_____-z_!~___"));
    CHECK(Parse(a.Buffer, a.Out, &b) && (p = Section(&b, 3)) != NULL);
    CHECK(p && NameIs(p + 16, "A_B_____-z") && NameIs(p + 48, "!~___"));
    Call(&s, 1, ROOM - 16, 0, &a);
    CHECK(!strcmp(a.Bucket, "bc250kmd_add_A_B_____-z"));
    /* A name longer than its field is cut and still ends with a zero. */
    {
        static unsigned short longName[80];
        unsigned i;
        for (i = 0; i < 79; i++) longName[i] = (unsigned short)('a' + i % 26);
        longName[79] = 0;
        Full(&s); s.Start.Step = longName; s.Start.SubStep = NULL;
        Call(&s, 2, ROOM - 16, 0, &a);
        CHECK(StringClean(a.Bucket, sizeof(a.Bucket)) && strlen(a.Bucket) == 63);
        CHECK(Parse(a.Buffer, a.Out, &b) && (p = Section(&b, 3)) != NULL && p[16 + 31] == 0 && p[16 + 30] != 0);
    }
}

static void Bucket(BC250_DIAG_SNAPSHOT* s, unsigned long type, char* out)
{
    ANSWER a;
    Call(s, type, ROOM - 16, 0, &a);
    memcpy(out, a.Bucket, BC250_DIAG_BUCKET_CHARS);
}

/* Rule 4: the bucket, class by class, and its stability. */
static void TestBuckets(void)
{
    static const unsigned short stepGuard[] = { 'B','o','o','t','L','o','o','p','G','u','a','r','d',0 };
    BC250_DIAG_SNAPSHOT s;
    char one[BC250_DIAG_BUCKET_CHARS], two[BC250_DIAG_BUCKET_CHARS];
    unsigned long type, phase;
    ANSWER a;

    /* ADDDEVICE */
    Full(&s); Bucket(&s, 1, one); CHECK(!strcmp(one, "bc250kmd_add_AdapterOwnerClaim"));
    s.Add.Step = NULL; Bucket(&s, 1, one); CHECK(!strcmp(one, "bc250kmd_add_refused"));
    s.Add.Result = BC250_ADD_RESULT_ADDED; s.Add.Status = 0; Bucket(&s, 1, one); CHECK(!strcmp(one, "bc250kmd_add_added"));
    s.Add.Result = BC250_ADD_RESULT_NONE; Bucket(&s, 1, one); CHECK(!strcmp(one, "bc250kmd_add_no_record"));
    Empty(&s); Bucket(&s, 1, one); CHECK(!strcmp(one, "bc250kmd_add_no_record"));

    /* STARTDEVICE */
    Full(&s); Bucket(&s, 2, one); CHECK(!strcmp(one, "bc250kmd_start_WddmStart_gart-initialize"));
    s.Start.SubStep = NULL; Bucket(&s, 2, one); CHECK(!strcmp(one, "bc250kmd_start_WddmStart"));
    s.Start.Step = NULL; Bucket(&s, 2, one); CHECK(!strcmp(one, "bc250kmd_start_failed"));
    s.Start.Result = BC250_START_RESULT_GUARD; s.Start.Step = stepGuard; Bucket(&s, 2, one);
    CHECK(!strcmp(one, "bc250kmd_start_BootLoopGuard"));
    s.Start.Step = NULL; Bucket(&s, 2, one); CHECK(!strcmp(one, "bc250kmd_start_guard"));
    s.Start.Result = BC250_START_RESULT_STARTED; s.Start.Status = 0; Bucket(&s, 2, one);
    CHECK(!strcmp(one, "bc250kmd_start_started"));
    s.Start.Result = BC250_START_RESULT_ATTEMPT; Bucket(&s, 2, one); CHECK(!strcmp(one, "bc250kmd_start_attempt"));
    s.Start.Result = BC250_START_RESULT_NONE; Bucket(&s, 2, one); CHECK(!strcmp(one, "bc250kmd_start_no_record"));
    Empty(&s); Bucket(&s, 2, one); CHECK(!strcmp(one, "bc250kmd_start_no_record"));
    /* The sub-step only when the whole string fits in 63 characters: a 48-character step fits alone. */
    {
        static unsigned short step48[49], step47[48];
        static const unsigned short sub1[] = { 'x', 0 };
        unsigned i;
        for (i = 0; i < 48; i++) step48[i] = 'S';
        for (i = 0; i < 47; i++) step47[i] = 'T';
        Full(&s); s.Start.Step = step48; s.Start.SubStep = sub1; Bucket(&s, 2, one);
        CHECK(strlen(one) == 63 && !strncmp(one, "bc250kmd_start_SSSS", 19) && one[62] == 'S');
        s.Start.Step = step47; Bucket(&s, 2, one);       /* 15 + 47 + 1 + 1 = 64: still too long, the step alone */
        CHECK(strlen(one) == 62 && one[61] == 'T');
        s.Start.SubStep = NULL; Bucket(&s, 2, two); CHECK(!strcmp(one, two));
    }

    /* BLACKSCREEN, in the order of the design */
    Full(&s); s.Display.ConnectorEnabled = 0; s.Display.DisplayStart = BC250_DISPLAY_START_NO_POST;
    s.Display.SourceVisible = 0; s.Display.StartHold = 1; s.Display.Blanked = 1; s.Display.CommitSeen = 0;
    s.Display.PresentSeen = 0; s.Adapter.PowerPhase = (unsigned long)BC250_POWER_SUSPENDED; s.Adapter.Started = 0;
    s.HaveAdapter = 0; Bucket(&s, 3, one); CHECK(!strcmp(one, "bc250kmd_black_no_adapter"));
    s.HaveAdapter = 1; Bucket(&s, 3, one); CHECK(!strcmp(one, "bc250kmd_black_not_started"));
    s.Adapter.Started = 1; Bucket(&s, 3, one); CHECK(!strcmp(one, "bc250kmd_black_power_suspended"));
    s.Adapter.PowerPhase = (unsigned long)BC250_POWER_ACTIVE; Bucket(&s, 3, one); CHECK(!strcmp(one, "bc250kmd_black_no_output"));
    s.Display.ConnectorEnabled = 1; Bucket(&s, 3, one); CHECK(!strcmp(one, "bc250kmd_black_start_hold"));
    s.Display.ConnectorEnabled = 0; s.Display.DisplayStart = BC250_DISPLAY_START_INHERITED;
    Bucket(&s, 3, one); CHECK(!strcmp(one, "bc250kmd_black_start_hold"));
    s.Display.StartHold = 0; Bucket(&s, 3, one); CHECK(!strcmp(one, "bc250kmd_black_source_hidden"));
    s.Display.SourceVisible = 1; Bucket(&s, 3, one); CHECK(!strcmp(one, "bc250kmd_black_pipe_blanked"));
    s.Display.Blanked = 0; Bucket(&s, 3, one); CHECK(!strcmp(one, "bc250kmd_black_no_commit"));
    s.Display.CommitSeen = 1; Bucket(&s, 3, one); CHECK(!strcmp(one, "bc250kmd_black_no_present"));
    s.Display.PresentSeen = 1; Bucket(&s, 3, one); CHECK(!strcmp(one, "bc250kmd_black_display_active"));
    {
        static const char* names[] = { "", "suspending", "suspended", "restoring", "failed", "suspended_unsaved" };
        for (phase = 1; phase <= 6; phase++) {
            char want[64];
            Full(&s); s.Adapter.PowerPhase = phase == 6 ? 99u : phase;
            sprintf_s(want, sizeof(want), "bc250kmd_black_power_%s", phase == 6 ? "unknown" : names[phase]);
            Bucket(&s, 3, one);
            CHECK(!strcmp(one, want));
        }
    }

    /* Stability: instance values change, the bucket does not. */
    for (type = 1; type <= 3; type++) {
        Full(&s); Bucket(&s, type, one);
        s.KmdVersion = 0x000800FFu; s.Call = 77; s.Start.Status = (long)0xC000009AL; s.Add.Status = (long)0xC0000010L;
        s.LastStage = 35; s.Adapter.PciId = 0x73BF1002u; s.Adapter.InterruptCount = 1; s.Adapter.DownFailed = 0;
        s.Display.FlipsHardware = 1; s.Display.VsyncTicks = 3; s.Display.VisibilityCalls = 99;
        s.Display.CommittedWidth = 1280; s.Display.PostWidth = 1280; s.InterfaceVersion = 0xD001u; s.Flavour = 1;
        Bucket(&s, type, two);
        CHECK(!strcmp(one, two));
    }

    /* An unknown type: STATUS_NOT_SUPPORTED, no box, both strings. */
    Full(&s);
    for (type = 0; type <= 5; type += 4) {
        Call(&s, type, ROOM - 16, 0, &a);
        CHECK(a.Status == BC250_DIAG_STATUS_NOT_SUPPORTED && a.Out == 0 && Untouched(&a, 0));
        CHECK(!strcmp(a.Bucket, "bc250kmd_unsupported_type") && StringClean(a.Description, sizeof(a.Description)));
    }
    Call(&s, 0xFFFFFFFFu, ROOM - 16, 0, &a);
    CHECK(a.Status == BC250_DIAG_STATUS_NOT_SUPPORTED && a.Out == 0 && Untouched(&a, 0));
}

/* The description: the instance values, in name=value pairs. */
static void TestDescriptions(void)
{
    BC250_DIAG_SNAPSHOT s;
    ANSWER a;
    Full(&s);
    Call(&s, 1, ROOM - 16, 0, &a);
    CHECK(!strcmp(a.Description, "kmd=0.7.216,add=refused,status=0xC0000184,owner=current,call=3"));
    Call(&s, 2, ROOM - 16, 0, &a);
    CHECK(!strcmp(a.Description, "kmd=0.7.216,start=failed,status=0xC0000001,stage=91,display=inherited,owner=current,call=3"));
    Call(&s, 3, ROOM - 16, 0, &a);
    CHECK(!strcmp(a.Description,
                  "kmd=0.7.216,phase=active,display=inherited,visible=1,blanked=0,commit=1,present=1,flips=4242,call=3"));
    Empty(&s);
    Call(&s, 3, ROOM - 16, 0, &a);
    CHECK(!strcmp(a.Description, "kmd=0.7.216,adapter=none,owner=none,call=1"));
    Call(&s, 9, ROOM - 16, 0, &a);
    CHECK(!strcmp(a.Description, "kmd=0.7.216,type=9,call=1"));
    /* The largest values still fit in 127 characters, or are cut at the end with a zero. */
    Full(&s);
    s.Call = 0xFFFFFFFFu; s.Display.FlipsHardware = 0xFFFFFFFFu; s.Adapter.PowerPhase = 99;
    Call(&s, 3, ROOM - 16, 0, &a);
    CHECK(StringClean(a.Description, sizeof(a.Description)));
    CHECK(strstr(a.Description, "phase=unknown") != NULL && strstr(a.Description, "call=4294967295") != NULL);
}

/* The real step names of the start code, passed by the runner: each one is whole in its bucket. */
static void TestRealNames(int argc, char** argv)
{
    static unsigned short step[80], sub[80];
    BC250_DIAG_SNAPSHOT s;
    char one[BC250_DIAG_BUCKET_CHARS], want[160];
    int i, j, steps = 0, subs = 0;
    for (i = 1; i < argc; i++) {
        if (!strncmp(argv[i], "step:", 5)) steps++;
        else if (!strncmp(argv[i], "sub:", 4)) subs++;
    }
    CHECK(steps >= 10 && subs >= 10);       /* the runner found the names, or the test would prove nothing */
    for (i = 1; i < argc; i++) {
        const char* name;
        size_t k;
        if (strncmp(argv[i], "step:", 5)) continue;
        name = argv[i] + 5;
        for (k = 0; name[k] && k < 79; k++) step[k] = (unsigned short)(unsigned char)name[k];
        step[k] = 0;
        Full(&s); s.Start.Step = step; s.Start.SubStep = NULL;
        Bucket(&s, 2, one);
        sprintf_s(want, sizeof(want), "bc250kmd_start_%s", name);
        CHECK(!strcmp(one, want));
        for (j = 1; j < argc; j++) {
            const char* subName;
            if (strncmp(argv[j], "sub:", 4)) continue;
            subName = argv[j] + 4;
            for (k = 0; subName[k] && k < 79; k++) sub[k] = (unsigned short)(unsigned char)subName[k];
            sub[k] = 0;
            s.Start.SubStep = sub;
            Bucket(&s, 2, one);
            sprintf_s(want, sizeof(want), "bc250kmd_start_%s_%s", name, subName);
            if (strlen(want) <= 63) CHECK(!strcmp(one, want));
            else { sprintf_s(want, sizeof(want), "bc250kmd_start_%s", name); CHECK(!strcmp(one, want)); }
        }
    }
}

int main(int argc, char** argv)
{
    TestTypes();
    TestSizes();
    TestCharacters();
    TestBuckets();
    TestDescriptions();
    TestRealNames(argc, argv);
    printf("diag info: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
