/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Include only from phoenix_dcn314_scanout_test.c. */
#define BC250_PHX_DCN314_HOST_TRIAL 1
#include "phoenix_dcn314_trial.h"

#define TRIAL_BASE 0x400000000ULL
#define TRIAL_LOCAL (TRIAL_BASE + 0x04000000ULL)
#define TRIAL_LINEAR_BYTES 16384000ULL
#define TRIAL_TILE_BYTES 17039360ULL
static char trial_handle, trial_other;
static BC250_PHX_HOST_BO_LEDGER trial_ledger;
static NagiPhxInventory trial_inventory;
static PHX_TRIAL_VIEW trial_view;

static void
trial_setup(unsigned layout)
{
    PHX_TRIAL_VIEW *v = &trial_view;
    unsigned i;
    const PHX_TRIAL_FIELDS expected = {4, 256, 2, 4};
    memset(v, 0, sizeof(*v));
    memset(&trial_inventory, 0, sizeof(trial_inventory));
    Bc250PhxHostBoLedgerInit(&trial_ledger);
    trial_inventory.vram_start = TRIAL_BASE;
    trial_inventory.vram_size = 0x10000000ULL;
    v->Proof = PHX_TRIAL_READY;
    v->Top = 65536;
    v->Epoch = v->PinEpoch = 9;
    v->Layout = layout;
    v->Width = 1600;
    v->Height = 2560;
    v->Pitch = layout == PHX_TRIAL_RX ? 6656 : 6400;
    v->Adapter = v->Pattern = expected;
    for (i = 0; i < 2; ++i) {
        v->Sample[i].Gb = 0x242;
        v->Sample[i].Hubp = 0x21002;
        v->Sample[i].GbRead = v->Sample[i].HubpRead = 1;
    }
    for (i = 0; i < 3; ++i) {
        v->OldPitch[i] = 6400;
        v->Old[i].Start = TRIAL_BASE;
        v->Old[i].Size = TRIAL_LINEAR_BYTES;
    }
    v->Bo.handle = &trial_handle;
    v->Bo.gpu_mc_addr = TRIAL_LOCAL;
    v->Bo.size = (uint64_t)v->Pitch * v->Height;
    v->Bo.cpu_va = (void *)(uintptr_t)0x40000000;
    v->End = TRIAL_LOCAL - TRIAL_BASE + v->Bo.size;
    CHECK(Bc250PhxHostBoLedgerTrackAlloc(&trial_ledger, &trial_inventory, v->Bo.size,
          65536, BC250_PHX_DMA_DOMAIN_VRAM, &v->Bo) == BC250_PHX_HOST_OK);
}

#define TRIAL_OK() PhxTrialAdmit(&trial_view, &trial_inventory, &trial_ledger)
#define TRIAL_BAD(change) do { trial_setup(PHX_TRIAL_RX); change; CHECK(!TRIAL_OK()); } while (0)

static void
test_trial_config(void)
{
    unsigned i, bit;
    PHX_TRIAL_VIEW *v = &trial_view;
    trial_setup(PHX_TRIAL_LINEAR);
    memset(v->Sample, 0, sizeof(v->Sample));
    CHECK(TRIAL_OK());
    trial_setup(PHX_TRIAL_RX);
    CHECK(TRIAL_OK());
    for (i = 0; i < 2; ++i) {
        TRIAL_BAD(v->Sample[i].GbRead = 0);
        TRIAL_BAD(v->Sample[i].HubpRead = 0);
        TRIAL_BAD(v->Sample[i].Pipe = 1);
        for (bit = 1; bit; bit <<= 1) {
            TRIAL_BAD(v->Sample[i].Gb ^= bit);
            TRIAL_BAD(v->Sample[i].Hubp ^= bit);
        }
    }
    TRIAL_BAD(v->Sample[0].Gb = v->Sample[1].Gb = 0);
    TRIAL_BAD(v->Sample[0].Hubp = v->Sample[1].Hubp = 0);
    TRIAL_BAD(v->Sample[0].Gb = v->Sample[1].Gb = 0x262);
    TRIAL_BAD(v->Sample[0].Gb = v->Sample[1].Gb = 0x182;
              v->Sample[0].Hubp = v->Sample[1].Hubp = 0x12002;
              v->Adapter.Frags = v->Pattern.Frags = 4;
              v->Adapter.Packers = v->Pattern.Packers = 2);
    for (bit = 1; bit; bit <<= 1) {
        TRIAL_BAD(v->Sample[0].Hubp ^= bit; v->Sample[1].Hubp ^= bit);
        TRIAL_BAD(v->Sample[0].Gb ^= bit; v->Sample[1].Gb ^= bit);
    }
    TRIAL_BAD(v->Adapter.Pipes = 2);
    TRIAL_BAD(v->Adapter.Interleave = 512);
    TRIAL_BAD(v->Adapter.Frags = 4);
    TRIAL_BAD(v->Adapter.Packers = 2);
    TRIAL_BAD(v->Pattern.Pipes = 2);
    TRIAL_BAD(v->Pattern.Interleave = 512);
    TRIAL_BAD(v->Pattern.Frags = 4);
    TRIAL_BAD(v->Pattern.Packers = 2);
}

static void
test_trial_ranges(void)
{
    unsigned i;
    PHX_TRIAL_VIEW *v = &trial_view;
    NagiPhxInventory *inv = &trial_inventory;
    BC250_PHX_HOST_BO_ENTRY *e = trial_ledger.Entries;
    NagiPhxDmaBo other;
    trial_setup(PHX_TRIAL_RX);
    other = v->Bo;
    other.handle = &trial_other;
    other.gpu_mc_addr = TRIAL_BASE;
    other.cpu_va = (void *)(uintptr_t)0x50000000;
    other.size = TRIAL_LINEAR_BYTES;
    CHECK(Bc250PhxHostBoLedgerTrackAlloc(&trial_ledger, inv, other.size, 65536,
          BC250_PHX_DMA_DOMAIN_VRAM, &other) == BC250_PHX_HOST_OK);
    CHECK(!TRIAL_OK());
    e[1].Bo.gpu_mc_addr += TRIAL_LINEAR_BYTES - 4096;
    CHECK(!TRIAL_OK());
    e[1].Bo.gpu_mc_addr += 4096;
    CHECK(TRIAL_OK());
    e[1].Bo.cpu_va = v->Bo.cpu_va;
    CHECK(!TRIAL_OK());
    e[1].Bo.cpu_va = other.cpu_va;
    e[1].Bo.gpu_mc_addr = TRIAL_LOCAL + TRIAL_TILE_BYTES - 4096;
    CHECK(!TRIAL_OK());
    TRIAL_BAD(inv->vram_size = v->End + 65536; v->End += TRIAL_TILE_BYTES;
              for (i = 0; i < 3; ++i) v->Old[i].Start = TRIAL_BASE + inv->vram_size);
    for (i = 0; i < 3; ++i) {
        TRIAL_BAD(v->Old[i].Start += 65536);
        TRIAL_BAD(--v->Old[i].Size);
        TRIAL_BAD(v->OldPitch[i] = 6656);
        TRIAL_BAD(v->Old[i].Start = UINT64_MAX - 8);
    }
    trial_setup(PHX_TRIAL_RX);
    for (i = 0; i < 3; ++i) {
        v->OldPitch[i] = 6656;
        v->Old[i].Size = TRIAL_TILE_BYTES;
        v->Old[i].Start = TRIAL_LOCAL - TRIAL_TILE_BYTES;
    }
    CHECK(TRIAL_OK());
    for (i = 0; i < 3; ++i) ++v->Old[i].Start;
    CHECK(!TRIAL_OK());
    trial_setup(PHX_TRIAL_RX);
    for (i = 0; i < 3; ++i) v->Old[i].Start = TRIAL_LOCAL - TRIAL_LINEAR_BYTES + 256;
    CHECK(!TRIAL_OK());
    for (i = 0; i < 3; ++i) v->Old[i].Start = TRIAL_LOCAL + TRIAL_TILE_BYTES;
    v->End += TRIAL_LINEAR_BYTES;
    CHECK(TRIAL_OK());
    for (i = 0; i < 3; ++i) v->Old[i].Start -= 256;
    CHECK(!TRIAL_OK());
    trial_setup(PHX_TRIAL_RX);
    inv->reserved_range_count = 1;
    inv->reserved_ranges[0].start = TRIAL_BASE;
    inv->reserved_ranges[0].size = TRIAL_LINEAR_BYTES;
    CHECK(!TRIAL_OK());
    v->GopSlot = 1;
    CHECK(TRIAL_OK());
    ++inv->reserved_ranges[0].size;
    CHECK(!TRIAL_OK());
    TRIAL_BAD(v->GopSlot = 1);
    TRIAL_BAD(v->Layout = 0);
    TRIAL_BAD(v->Pitch = 6400);
    TRIAL_BAD(v->Width = 1664);
    TRIAL_BAD(v->Height = 1600);
    TRIAL_BAD(v->Vmid = 1);
    TRIAL_BAD(v->OriginY = 1);
    TRIAL_BAD(v->OriginX = 1);
    TRIAL_BAD(v->Bo.size = e->Bo.size = TRIAL_LINEAR_BYTES);
    TRIAL_BAD(v->Bo.gpu_mc_addr = e->Bo.gpu_mc_addr = TRIAL_LOCAL - 4096);
    TRIAL_BAD(--v->End);
    TRIAL_BAD(v->End += TRIAL_BASE);
    TRIAL_BAD(inv->vram_size = v->End + v->Top);
    TRIAL_BAD(v->Top = UINT64_MAX);
    TRIAL_BAD(++v->Epoch);
    TRIAL_BAD(v->Epoch = v->PinEpoch = 0);
    TRIAL_BAD(e->State = BC250_PHX_BO_SLOT_QUARANTINED);
    TRIAL_BAD(e->Bo.handle = &trial_other);
    TRIAL_BAD(e->Bo.cpu_va = NULL);
    TRIAL_BAD(e->Bo.in_system = 1);
    TRIAL_BAD(--e->Bo.size);
    TRIAL_BAD(++e->Bo.phys_addr);
    TRIAL_BAD(e->Bo.gpu_mc_addr += 65536);
    TRIAL_BAD(e->Domain = BC250_PHX_DMA_DOMAIN_GTT);
    TRIAL_BAD(e[1] = e[0]; ++trial_ledger.LiveCount);
    TRIAL_BAD(e[1] = e[0]; ++trial_ledger.LiveCount; e[1].Bo.handle = &trial_other);
    TRIAL_BAD(++trial_ledger.LiveCount);
    TRIAL_BAD(trial_ledger.QuarantineMode = 1);
    TRIAL_BAD(inv->reserved_range_count = 1; inv->reserved_ranges[0].start = TRIAL_LOCAL;
              inv->reserved_ranges[0].size = TRIAL_TILE_BYTES);
    TRIAL_BAD(inv->reserved_range_count = NAGI_PHX_MAX_RESERVED + 1);
}

#define TRIAL_START(t) PhxTrialBegin(t, &trial_view, &trial_inventory, &trial_ledger)
#define TRIAL_RETURN(t, r) PhxTrialRelease(t, &trial_view, &trial_inventory, &trial_ledger, r)
static void
test_trial_return(void)
{
    PHX_TRIAL_STATE t;
    PHX_TRIAL_VIEW *v = &trial_view;
    unsigned mask, bit, latched;
    const PHX_TRIAL_RETURN ok = {TRIAL_BASE, TRIAL_BASE, 9, PHX_TRIAL_RESTORED, 0, 0, 0};
    trial_setup(PHX_TRIAL_RX);
    memset(&t, 0, sizeof(t));
    CHECK(!TRIAL_START(NULL));
    CHECK(!PhxTrialAdmit(NULL, &trial_inventory, &trial_ledger));
    CHECK(!PhxTrialAdmit(v, NULL, &trial_ledger));
    CHECK(!PhxTrialAdmit(v, &trial_inventory, NULL));
    for (bit = 1; bit; bit <<= 1) {
        v->Proof = PHX_TRIAL_READY ^ bit;
        CHECK(!TRIAL_START(&t));
        CHECK(t.Phase == PhxTrialIdle);
    }
    v->Proof = PHX_TRIAL_READY;
    for (latched = 0; latched <= 1; ++latched) {
        for (bit = 1; bit <= PHX_TRIAL_STOP; bit <<= 1) {
            memset(&t, 0, sizeof(t));
            CHECK(TRIAL_START(&t));
            CHECK(!TRIAL_START(&t));
            CHECK(!TRIAL_RETURN(&t, &ok));
            if (latched) CHECK(PhxTrialLatch(&t));
            CHECK(!PhxTrialAddressOnly(&t, PHX_TRIAL_LINEAR, PHX_TRIAL_LINEAR));
            PhxTrialRestore(&t, bit);
            CHECK(t.Phase == PhxTrialReturning && t.Conflict == bit);
            CHECK(!PhxTrialLatch(&t));
            CHECK(!PhxTrialAddressOnly(&t, PHX_TRIAL_LINEAR, PHX_TRIAL_LINEAR));
            CHECK(TRIAL_RETURN(&t, &ok));
            CHECK(!TRIAL_RETURN(&t, &ok));
            CHECK(!TRIAL_START(&t));
        }
    }
    trial_setup(PHX_TRIAL_LINEAR);
    memset(&t, 0, sizeof(t));
    CHECK(PhxTrialAddressOnly(&t, PHX_TRIAL_LINEAR, PHX_TRIAL_LINEAR));
    CHECK(!PhxTrialAddressOnly(&t, PHX_TRIAL_LINEAR, PHX_TRIAL_RX));
    CHECK(!PhxTrialAddressOnly(&t, PHX_TRIAL_RX, PHX_TRIAL_LINEAR));
    CHECK(!PhxTrialAddressOnly(&t, 0, 0));
    CHECK(TRIAL_START(&t));
    CHECK(PhxTrialLatch(&t));
    PhxTrialRestore(&t, 0);
    CHECK(TRIAL_RETURN(&t, &ok));
    trial_setup(PHX_TRIAL_RX);
    for (mask = 0; mask < 2048; ++mask) {
        PHX_TRIAL_RETURN r = ok;
        PHX_TRIAL_VIEW saved = *v;
        memset(&t, 0, sizeof(t));
        CHECK(TRIAL_START(&t));
        PhxTrialRestore(&t, 0);
        if (mask & 1) r.Primary = TRIAL_LOCAL;
        if (mask & 2) r.Earliest = TRIAL_LOCAL;
        if (mask & 4) r.Pending = 1;
        if (mask & 8) r.Locked = 1;
        if (mask & 16) r.Vmid = 1;
        if (mask & 32) r.Proof ^= PHX_TRIAL_VBLANK;
        if (mask & 64) r.Proof ^= PHX_TRIAL_FULL_GOP;
        if (mask & 128) r.Proof ^= PHX_TRIAL_DRAINED;
        if (mask & 256) ++v->Epoch;
        if (mask & 512) ++v->PinEpoch;
        if (mask & 1024) v->Proof ^= PHX_TRIAL_PINNED;
        CHECK(TRIAL_RETURN(&t, &r) == (mask == 0));
        *v = saved;
        if (mask) {
            CHECK(t.Phase == PhxTrialHeld && !TRIAL_RETURN(&t, &ok));
            CHECK(!PhxTrialAddressOnly(&t, PHX_TRIAL_LINEAR, PHX_TRIAL_LINEAR));
            CHECK(!TRIAL_START(&t));
        }
    }
}

#define TRIAL_HOLD(change) do { \
    trial_setup(PHX_TRIAL_RX); memset(&t, 0, sizeof(t)); r = ok; \
    CHECK(TRIAL_START(&t)); PhxTrialRestore(&t, 0); change; \
    CHECK(!TRIAL_RETURN(&t, &r) && t.Phase == PhxTrialHeld); \
} while (0)
static void
test_trial_identity(void)
{
    PHX_TRIAL_STATE t;
    PHX_TRIAL_VIEW *v = &trial_view;
    NagiPhxDmaBo *b = &trial_ledger.Entries[0].Bo;
    const PHX_TRIAL_RETURN ok = {TRIAL_BASE, TRIAL_BASE, 9, PHX_TRIAL_RESTORED, 0, 0, 0};
    PHX_TRIAL_RETURN r;
    unsigned bit;
    for (bit = 1; bit; bit <<= 1) {
        TRIAL_HOLD(r.Proof ^= bit);
    }
    TRIAL_HOLD(++r.Epoch);
    TRIAL_HOLD(++v->Epoch; ++v->PinEpoch; ++r.Epoch);
    TRIAL_HOLD(v->Bo.handle = &trial_other);
    TRIAL_HOLD(v->Bo.handle = b->handle = &trial_other);
    TRIAL_HOLD(v->Bo.cpu_va = b->cpu_va = (void *)(uintptr_t)0x50000000);
    TRIAL_HOLD(v->Bo.gpu_mc_addr = b->gpu_mc_addr = TRIAL_LOCAL - 65536);
    TRIAL_HOLD(trial_ledger.Entries[0].State = BC250_PHX_BO_SLOT_QUARANTINED);
    TRIAL_HOLD(++v->End);
    TRIAL_HOLD(trial_ledger.QuarantineMode = 1);
    TRIAL_HOLD(v->Old[0].Start += 65536; v->Old[1] = v->Old[2] = v->Old[0]);
    trial_setup(PHX_TRIAL_RX);
    memset(&t, 0, sizeof(t));
    CHECK(TRIAL_START(&t));
    PhxTrialRestore(&t, PHX_TRIAL_STOP);
    CHECK(!TRIAL_RETURN(&t, NULL) && t.Phase == PhxTrialHeld);
}
