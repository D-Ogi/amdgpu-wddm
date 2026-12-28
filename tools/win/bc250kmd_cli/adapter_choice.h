// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#pragma once

// The caller enumerates present display devices bound to the driver service,
// including devices without an active display interface. Keep one row per
// device. Only started devices with a valid LUID are ready.
#define BC250_PICK_MAX 16u
#define BC250_PICK_MISSING   ((NTSTATUS)0xC000000E)
#define BC250_PICK_OFFLINE   ((NTSTATUS)0xC00000A3)
#define BC250_PICK_AMBIGUOUS ((NTSTATUS)0xC0000035)
#define BC250_PICK_CHANGED   ((NTSTATUS)0xC00002B6)
#define BC250_PICK_INCOMPLETE ((NTSTATUS)0xC0000001)

typedef struct {
    WCHAR Instance[200];
    LUID Id;
    ULONG Problem;
    int Ready;
} BC250_PICK_ROW;

typedef struct {
    BC250_PICK_ROW Rows[BC250_PICK_MAX];
    unsigned Count;
} BC250_PICK_LIST;

// A binding is local to the caller. A stale binding must be replaced
// explicitly, even if a later call sees a single remaining adapter.
typedef struct {
    LUID Id;
    ULONGLONG Generation;
    int Invalid;
} BC250_PICK_BINDING;

static int SameLuid(LUID a, LUID b)
{
    return a.HighPart == b.HighPart && a.LowPart == b.LowPart;
}

static int SameDeviceSet(const BC250_PICK_LIST *a, const BC250_PICK_LIST *b)
{
    unsigned used = 0;
    if (a->Count != b->Count || a->Count > BC250_PICK_MAX) return 0;
    for (unsigned i = 0; i < a->Count; ++i) {
        const BC250_PICK_ROW *x = &a->Rows[i];
        unsigned j;
        for (j = 0; j < b->Count; ++j) {
            const BC250_PICK_ROW *y = &b->Rows[j];
            if (used & (1u << j)) continue;
            if (!_wcsicmp(x->Instance, y->Instance) && SameLuid(x->Id, y->Id) &&
                x->Ready == y->Ready && x->Problem == y->Problem) break;
        }
        if (j == b->Count) return 0;
        used |= 1u << j;
    }
    return 1;
}

// RefreshSelectionLocked supplies a nonzero generation.
// No hardware-id fallback. A broken second device still blocks automatic
// selection. Do not retain an earlier selection on a failed explicit bind.
static NTSTATUS PickAdapter(const BC250_PICK_LIST *list, ULONGLONG generation,
                            const LUID *requested, BC250_PICK_BINDING *binding, unsigned *index)
{
    unsigned match = BC250_PICK_MAX;
    *index = BC250_PICK_MAX;
    if (requested) binding->Invalid = 1;
    else if (binding->Invalid || (binding->Generation && binding->Generation != generation)) {
        binding->Invalid = 1;
        return BC250_PICK_CHANGED;
    }
    if (list->Count > BC250_PICK_MAX) return BC250_PICK_INCOMPLETE;
    if (!list->Count) return BC250_PICK_MISSING;
    if (!requested && !binding->Generation && list->Count != 1) return BC250_PICK_AMBIGUOUS;
    for (unsigned i = 0; i < list->Count; ++i) {
        const BC250_PICK_ROW *row = &list->Rows[i];
        if (requested && (!row->Ready || !SameLuid(*requested, row->Id))) continue;
        if (!requested && binding->Generation && !SameLuid(binding->Id, row->Id)) continue;
        if (match != BC250_PICK_MAX) return BC250_PICK_AMBIGUOUS;
        match = i;
    }
    if (match == BC250_PICK_MAX) return BC250_PICK_MISSING;
    if (!list->Rows[match].Ready) return BC250_PICK_OFFLINE;
    if (requested) {
        binding->Generation = generation;
        binding->Id = list->Rows[match].Id;
        binding->Invalid = 0;
    }
    *index = match;
    return 0;
}

static int ParseAdapterLuid(const WCHAR *text, LUID *id)
{
    ULONG parts[2] = {0, 0};
    if (!text || wcslen(text) != 17 || text[8] != L'-') return 0;
    for (unsigned i = 0; i < 17; ++i) {
        WCHAR c = text[i];
        ULONG digit;
        if (i == 8) continue;
        if (c >= L'0' && c <= L'9') digit = c - L'0';
        else if (c >= L'a' && c <= L'f') digit = c - L'a' + 10;
        else if (c >= L'A' && c <= L'F') digit = c - L'A' + 10;
        else return 0;
        parts[i / 9] = (parts[i / 9] << 4) | digit;
    }
    id->HighPart = (LONG)parts[0];
    id->LowPart = parts[1];
    return 1;
}
