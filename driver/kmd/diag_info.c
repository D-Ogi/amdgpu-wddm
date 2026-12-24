/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* diag_info.c - the black box of DxgkDdiCollectDiagnosticInfo, built from a plain snapshot (diag_info.h).
 *
 * docs/design/collect-diagnostic-info.md is the design. Plain C: no WDK type, no kernel call, no CRT call, no lock
 * and no allocation, so that the kernel build and the host test (driver/kmd/test/diag_info_test.c) compile this
 * file as it is. The box goes into the OS buffer one field at a time, never as a struct copy, so no padding byte
 * and no stack byte goes out, and no byte at or after the size it reports is written.
 */
#include "diag_info.h"
#include "power_phase.h"
#include "display_start.h"

/* ---- strings --------------------------------------------------------------------------------------------------- */

/* A string in a fixed buffer of the OS. Begin zero-fills it, and an append stops one byte before the end: so the
 * string always ends with a zero, and every byte after it is zero. */
typedef struct DIAG_TEXT {
    char* Text;
    unsigned long Room;
    unsigned long Used;
} DIAG_TEXT;

/* The one character rule of both strings (dispmprt ns page, BucketingString and DescriptionString): the codes
 * 0x21-0x7E, and an underscore for a space and for every other code. */
static char DiagChar(unsigned long Code)
{
    return (Code >= 0x21u && Code <= 0x7Eu) ? (char)Code : '_';
}

static void DiagTextBegin(DIAG_TEXT* Text, char* Buffer, unsigned long Room)
{
    unsigned long i;

    Text->Text = Buffer;
    Text->Room = Room;
    Text->Used = 0;
    for (i = 0; i < Room; i++) Buffer[i] = 0;
}

static void DiagAppendCode(DIAG_TEXT* Text, unsigned long Code)
{
    if (Text->Used + 1 < Text->Room) Text->Text[Text->Used++] = DiagChar(Code);
}

static void DiagAppend(DIAG_TEXT* Text, const char* Ascii)
{
    while (*Ascii) DiagAppendCode(Text, (unsigned char)*Ascii++);
}

static void DiagAppendWide(DIAG_TEXT* Text, const unsigned short* Wide)
{
    while (*Wide) DiagAppendCode(Text, *Wide++);
}

static unsigned long DiagWideLength(const unsigned short* Wide)
{
    unsigned long n = 0;

    while (Wide[n]) n++;
    return n;
}

static void DiagAppendDecimal(DIAG_TEXT* Text, unsigned long Value)
{
    char digits[10];
    int n = 0;

    do {
        digits[n++] = (char)('0' + Value % 10u);
        Value /= 10u;
    } while (Value != 0 && n < 10);
    while (n > 0) DiagAppendCode(Text, (unsigned char)digits[--n]);
}

static void DiagAppendHex(DIAG_TEXT* Text, unsigned long Value)
{
    static const char hex[] = "0123456789ABCDEF";
    int shift;

    DiagAppend(Text, "0x");
    for (shift = 28; shift >= 0; shift -= 4) DiagAppendCode(Text, (unsigned char)hex[(Value >> shift) & 0xFu]);
}

/* ---- names ------------------------------------------------------------------------------------------------------ */

static const char* DiagPhaseName(unsigned long Phase)
{
    switch (Phase) {
    case BC250_POWER_ACTIVE: return "active";
    case BC250_POWER_SUSPENDING: return "suspending";
    case BC250_POWER_SUSPENDED: return "suspended";
    case BC250_POWER_RESTORING: return "restoring";
    case BC250_POWER_FAILED: return "failed";
    case BC250_POWER_SUSPENDED_UNSAVED: return "suspended_unsaved";
    default: return "unknown";
    }
}

static const char* DiagOwnerName(unsigned long Owner)
{
    return Owner == BC250_DIAG_OWNER_CURRENT ? "current" : "none";
}

/* The start record that belongs to the caller: the image's record only for the device object that owns the image. */
static const BC250_START_RECORD_VIEW* DiagStart(const BC250_DIAG_SNAPSHOT* Snapshot)
{
    static const BC250_START_RECORD_VIEW none = { BC250_START_RESULT_NONE, 0, BC250_DISPLAY_START_UNKNOWN, 0, 0 };

    return Snapshot->Owner == BC250_DIAG_OWNER_CURRENT ? &Snapshot->Start : &none;
}

/* The black screen class: the first one that applies, in the order of the design. */
static void DiagBlackClass(const BC250_DIAG_SNAPSHOT* Snapshot, DIAG_TEXT* Bucket)
{
    const BC250_DIAG_ADAPTER* a = &Snapshot->Adapter;
    const BC250_DIAG_DISPLAY* d = &Snapshot->Display;

    if (!Snapshot->HaveAdapter) DiagAppend(Bucket, "no_adapter");
    else if (!a->Started) DiagAppend(Bucket, "not_started");
    else if (a->PowerPhase != BC250_POWER_ACTIVE) {
        DiagAppend(Bucket, "power_");
        DiagAppend(Bucket, DiagPhaseName(a->PowerPhase));
    }
    else if (d->DisplayStart == BC250_DISPLAY_START_NO_POST && !d->ConnectorEnabled) DiagAppend(Bucket, "no_output");
    else if (d->StartHold) DiagAppend(Bucket, "start_hold");
    else if (!d->SourceVisible) DiagAppend(Bucket, "source_hidden");
    else if (d->Blanked) DiagAppend(Bucket, "pipe_blanked");
    else if (!d->CommitSeen) DiagAppend(Bucket, "no_commit");
    else if (!d->PresentSeen) DiagAppend(Bucket, "no_present");
    else DiagAppend(Bucket, "display_active");
}

/* The bucketing string (stable between versions: names and states only) and the description (instance values). */
static void DiagStrings(const BC250_DIAG_SNAPSHOT* Snapshot, unsigned long Type, DIAG_TEXT* Bucket,
                        DIAG_TEXT* Description)
{
    const BC250_START_RECORD_VIEW* start = DiagStart(Snapshot);
    const BC250_ADD_RECORD_VIEW* add = &Snapshot->Add;

    DiagAppend(Bucket, "bc250kmd_");
    DiagAppend(Description, "kmd=0.");
    DiagAppendDecimal(Description, (Snapshot->KmdVersion >> 16) & 0xFFFFu);
    DiagAppend(Description, ".");
    DiagAppendDecimal(Description, Snapshot->KmdVersion & 0xFFFFu);

    switch (Type) {
    case BC250_DIAG_TYPE_ADDDEVICE:
        DiagAppend(Bucket, "add_");
        if (add->Result == BC250_ADD_RESULT_REFUSED && add->Step) DiagAppendWide(Bucket, add->Step);
        else if (add->Result == BC250_ADD_RESULT_REFUSED) DiagAppend(Bucket, "refused");
        else if (add->Result == BC250_ADD_RESULT_ADDED) DiagAppend(Bucket, "added");
        else DiagAppend(Bucket, "no_record");
        DiagAppend(Description, ",add=");
        DiagAppend(Description, Bc250AddResultName(add->Result));
        DiagAppend(Description, ",status=");
        DiagAppendHex(Description, (unsigned long)add->Status);
        break;

    case BC250_DIAG_TYPE_STARTDEVICE:
        DiagAppend(Bucket, "start_");
        if ((start->Result == BC250_START_RESULT_FAILED || start->Result == BC250_START_RESULT_GUARD) && start->Step) {
            DiagAppendWide(Bucket, start->Step);
            /* The sub-step only when the whole string fits: never a string that ends in a part of a name. */
            if (start->SubStep && Bucket->Used + 1 + DiagWideLength(start->SubStep) < Bucket->Room) {
                DiagAppend(Bucket, "_");
                DiagAppendWide(Bucket, start->SubStep);
            }
        }
        else if (start->Result == BC250_START_RESULT_NONE) DiagAppend(Bucket, "no_record");
        else DiagAppend(Bucket, Bc250StartResultName(start->Result));
        DiagAppend(Description, ",start=");
        DiagAppend(Description, Bc250StartResultName(start->Result));
        DiagAppend(Description, ",status=");
        DiagAppendHex(Description, (unsigned long)start->Status);
        DiagAppend(Description, ",stage=");
        DiagAppendDecimal(Description, Snapshot->Owner == BC250_DIAG_OWNER_CURRENT ? Snapshot->LastStage : 0u);
        DiagAppend(Description, ",display=");
        DiagAppend(Description, Bc250DisplayStartText(start->DisplayStart));
        break;

    case BC250_DIAG_TYPE_BLACKSCREEN:
        DiagAppend(Bucket, "black_");
        DiagBlackClass(Snapshot, Bucket);
        if (Snapshot->HaveAdapter) {
            const BC250_DIAG_DISPLAY* d = &Snapshot->Display;
            DiagAppend(Description, ",phase=");
            DiagAppend(Description, DiagPhaseName(Snapshot->Adapter.PowerPhase));
            DiagAppend(Description, ",display=");
            DiagAppend(Description, Bc250DisplayStartText(d->DisplayStart));
            DiagAppend(Description, ",visible=");
            DiagAppendDecimal(Description, d->SourceVisible ? 1u : 0u);
            DiagAppend(Description, ",blanked=");
            DiagAppendDecimal(Description, d->Blanked ? 1u : 0u);
            DiagAppend(Description, ",commit=");
            DiagAppendDecimal(Description, d->CommitSeen ? 1u : 0u);
            DiagAppend(Description, ",present=");
            DiagAppendDecimal(Description, d->PresentSeen ? 1u : 0u);
            DiagAppend(Description, ",flips=");
            DiagAppendDecimal(Description, d->FlipsHardware);
            DiagAppend(Description, ",call=");
            DiagAppendDecimal(Description, Snapshot->Call);
            return;
        }
        DiagAppend(Description, ",adapter=none");
        break;

    default:
        DiagAppend(Bucket, "unsupported_type");
        DiagAppend(Description, ",type=");
        DiagAppendDecimal(Description, Type);
        DiagAppend(Description, ",call=");
        DiagAppendDecimal(Description, Snapshot->Call);
        return;
    }
    DiagAppend(Description, ",owner=");
    DiagAppend(Description, DiagOwnerName(Snapshot->Owner));
    DiagAppend(Description, ",call=");
    DiagAppendDecimal(Description, Snapshot->Call);
}

/* ---- the box ------------------------------------------------------------------------------------------------- */

static void DiagPut16(unsigned char* At, unsigned long Value)
{
    At[0] = (unsigned char)(Value & 0xFFu);
    At[1] = (unsigned char)((Value >> 8) & 0xFFu);
}

static void DiagPut32(unsigned char* At, unsigned long Value)
{
    At[0] = (unsigned char)(Value & 0xFFu);
    At[1] = (unsigned char)((Value >> 8) & 0xFFu);
    At[2] = (unsigned char)((Value >> 16) & 0xFFu);
    At[3] = (unsigned char)((Value >> 24) & 0xFFu);
}

/* A step name: at most 31 characters of the same rule as the strings, then zeros to BC250_DIAG_NAME_BYTES. */
static void DiagPutName(unsigned char* At, const unsigned short* Name)
{
    unsigned long i = 0;

    if (Name)
        for (; i + 1 < BC250_DIAG_NAME_BYTES && Name[i]; i++) At[i] = (unsigned char)DiagChar(Name[i]);
    for (; i < BC250_DIAG_NAME_BYTES; i++) At[i] = 0;
}

static unsigned long DiagPayloadBytes(unsigned long Id)
{
    switch (Id) {
    case BC250_DIAG_SECTION_IMAGE: return BC250_DIAG_IMAGE_BYTES;
    case BC250_DIAG_SECTION_ADD: return BC250_DIAG_ADD_BYTES;
    case BC250_DIAG_SECTION_START: return BC250_DIAG_START_BYTES;
    case BC250_DIAG_SECTION_ADAPTER: return BC250_DIAG_ADAPTER_BYTES;
    default: return BC250_DIAG_DISPLAY_BYTES;
    }
}

static int DiagPresent(const BC250_DIAG_SNAPSHOT* Snapshot, unsigned long Id)
{
    switch (Id) {
    case BC250_DIAG_SECTION_IMAGE: return 1;
    case BC250_DIAG_SECTION_ADD: return Snapshot->Add.Result != BC250_ADD_RESULT_NONE;
    case BC250_DIAG_SECTION_START: return DiagStart(Snapshot)->Result != BC250_START_RESULT_NONE;
    default: return Snapshot->HaveAdapter != 0;
    }
}

static unsigned long DiagBit(unsigned long Value, unsigned long Bit)
{
    return Value ? Bit : 0u;
}

static void DiagPutPayload(const BC250_DIAG_SNAPSHOT* Snapshot, unsigned long Id, unsigned char* At)
{
    const BC250_START_RECORD_VIEW* start = DiagStart(Snapshot);
    const BC250_DIAG_ADAPTER* a = &Snapshot->Adapter;
    const BC250_DIAG_DISPLAY* d = &Snapshot->Display;

    switch (Id) {
    case BC250_DIAG_SECTION_IMAGE:
        DiagPut32(At, Snapshot->InterfaceVersion);
        DiagPut32(At + 4, Snapshot->Flavour);
        DiagPut32(At + 8, Snapshot->Call);
        DiagPut32(At + 12, Snapshot->Owner);
        break;
    case BC250_DIAG_SECTION_ADD:
        DiagPut32(At, Snapshot->Add.Result);
        DiagPut32(At + 4, (unsigned long)Snapshot->Add.Status);
        DiagPutName(At + 8, Snapshot->Add.Step);
        break;
    case BC250_DIAG_SECTION_START:
        DiagPut32(At, Snapshot->LastStage);
        DiagPut32(At + 4, start->Result);
        DiagPut32(At + 8, (unsigned long)start->Status);
        DiagPut32(At + 12, start->DisplayStart);
        DiagPutName(At + 16, start->Step);
        DiagPutName(At + 16 + BC250_DIAG_NAME_BYTES, start->SubStep);
        break;
    case BC250_DIAG_SECTION_ADAPTER:
        DiagPut32(At, a->PciId);
        DiagPut32(At + 4, a->WddmLevel);
        DiagPut32(At + 8, a->WddmLevelSource);
        DiagPut32(At + 12, DiagBit(a->Started, BC250_DIAG_ADAPTER_STARTED) | DiagBit(a->StopDone, BC250_DIAG_ADAPTER_STOP_DONE) |
                           DiagBit(a->FullWddm, BC250_DIAG_ADAPTER_FULL_WDDM) |
                           DiagBit(a->StopUnconfirmed, BC250_DIAG_ADAPTER_STOP_UNCONFIRMED));
        DiagPut32(At + 16, a->PowerPhase);
        DiagPut32(At + 20, a->DownFailed);
        DiagPut32(At + 24, a->InterruptCount);
        break;
    default:
        DiagPut32(At, d->DisplayStart);
        DiagPut32(At + 4, DiagBit(d->SourceVisible, BC250_DIAG_DISPLAY_SOURCE_VISIBLE) |
                          DiagBit(d->StartHold, BC250_DIAG_DISPLAY_START_HOLD) |
                          DiagBit(d->ModeActive, BC250_DIAG_DISPLAY_MODE_ACTIVE) |
                          DiagBit(d->PresentSeen, BC250_DIAG_DISPLAY_PRESENT_SEEN) |
                          DiagBit(d->CommitSeen, BC250_DIAG_DISPLAY_COMMIT_SEEN) |
                          DiagBit(d->Blanked, BC250_DIAG_DISPLAY_BLANKED) |
                          DiagBit(d->Diverged, BC250_DIAG_DISPLAY_DIVERGED) |
                          DiagBit(d->FlipEnabled, BC250_DIAG_DISPLAY_FLIP_ENABLED) |
                          DiagBit(d->InheritedValid, BC250_DIAG_DISPLAY_INHERITED_VALID) |
                          DiagBit(d->RuntimeValid, BC250_DIAG_DISPLAY_RUNTIME_VALID) |
                          DiagBit(d->RuntimeChanged, BC250_DIAG_DISPLAY_RUNTIME_CHANGED) |
                          DiagBit(d->ConnectorEnabled, BC250_DIAG_DISPLAY_CONNECTOR_ON));
        DiagPut32(At + 8, d->PostWidth);
        DiagPut32(At + 12, d->PostHeight);
        DiagPut32(At + 16, d->PostPitch);
        DiagPut32(At + 20, d->PostFormat);
        DiagPut32(At + 24, d->CommittedFormat);
        DiagPut32(At + 28, d->CommittedWidth);
        DiagPut32(At + 32, d->CommittedHeight);
        DiagPut32(At + 36, d->VisibilityCalls);
        DiagPut32(At + 40, d->FlipsHardware);
        DiagPut32(At + 44, d->FlipRefused);
        DiagPut32(At + 48, d->LockTimeouts);
        DiagPut32(At + 52, d->VsyncTicks);
        break;
    }
}

long Bc250DiagBuild(const BC250_DIAG_SNAPSHOT* Snapshot, unsigned long Type, void* Buffer, unsigned long BufferBytes,
                    unsigned long* BytesOut, char* Bucket, char* Description)
{
    /* The order of importance of each type (the design's table): the first sections survive a small buffer. */
    static const unsigned char orderAdd[5] = { BC250_DIAG_SECTION_IMAGE, BC250_DIAG_SECTION_ADD, BC250_DIAG_SECTION_START,
                                               BC250_DIAG_SECTION_ADAPTER, BC250_DIAG_SECTION_DISPLAY };
    static const unsigned char orderStart[5] = { BC250_DIAG_SECTION_IMAGE, BC250_DIAG_SECTION_START,
                                                 BC250_DIAG_SECTION_ADAPTER, BC250_DIAG_SECTION_DISPLAY,
                                                 BC250_DIAG_SECTION_ADD };
    static const unsigned char orderBlack[5] = { BC250_DIAG_SECTION_IMAGE, BC250_DIAG_SECTION_DISPLAY,
                                                 BC250_DIAG_SECTION_ADAPTER, BC250_DIAG_SECTION_START,
                                                 BC250_DIAG_SECTION_ADD };
    const unsigned char* order;
    unsigned char* box = (unsigned char*)Buffer;
    unsigned long room, at, i, need, written = 0, dropped = 0;
    int stopped = 0;
    DIAG_TEXT bucket, description;

    *BytesOut = 0;
    DiagTextBegin(&bucket, Bucket, BC250_DIAG_BUCKET_CHARS);
    DiagTextBegin(&description, Description, BC250_DIAG_DESCRIPTION_CHARS);
    DiagStrings(Snapshot, Type, &bucket, &description);
    if (Type < BC250_DIAG_TYPE_ADDDEVICE || Type > BC250_DIAG_TYPE_BLACKSCREEN) return BC250_DIAG_STATUS_NOT_SUPPORTED;

    room = box ? BufferBytes : 0;   /* a NULL buffer is a buffer of 0 bytes */
    if (room < BC250_DIAG_HEADER_BYTES) return BC250_DIAG_STATUS_SUCCESS;
    order = Type == BC250_DIAG_TYPE_ADDDEVICE ? orderAdd : Type == BC250_DIAG_TYPE_STARTDEVICE ? orderStart : orderBlack;

    at = BC250_DIAG_HEADER_BYTES;
    for (i = 0; i < 5; i++) {
        if (!DiagPresent(Snapshot, order[i])) continue;
        need = BC250_DIAG_SECTION_HEADER_BYTES + DiagPayloadBytes(order[i]);
        /* Whole sections only: the first one that does not fit ends the box, and it and all after it are dropped. */
        if (stopped || at + need > room) { stopped = 1; dropped++; continue; }
        DiagPut16(box + at, order[i]);
        DiagPut16(box + at + 2, BC250_DIAG_SECTION_VERSION);
        DiagPut32(box + at + 4, DiagPayloadBytes(order[i]));
        DiagPutPayload(Snapshot, order[i], box + at + BC250_DIAG_SECTION_HEADER_BYTES);
        at += need;
        written++;
    }

    DiagPut32(box, BC250_DIAG_MAGIC);
    DiagPut16(box + 4, BC250_DIAG_FORMAT);
    DiagPut16(box + 6, BC250_DIAG_HEADER_BYTES);
    DiagPut32(box + 8, at);
    DiagPut32(box + 12, Type);
    DiagPut32(box + 16, (Snapshot->Flags & (BC250_DIAG_FLAG_HADAPTER_NULL | BC250_DIAG_FLAG_HADAPTER_UNUSED |
                                            BC250_DIAG_FLAG_PDO_NULL)) |
                        (Snapshot->HaveAdapter ? BC250_DIAG_FLAG_ADAPTER : 0u));
    DiagPut16(box + 20, written);
    DiagPut16(box + 22, dropped);
    DiagPut32(box + 24, Snapshot->KmdVersion);
    DiagPut32(box + 28, 0);
    *BytesOut = at;
    return BC250_DIAG_STATUS_SUCCESS;
}
