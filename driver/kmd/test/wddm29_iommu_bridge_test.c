/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include <stdio.h>
#include <string.h>

#include "wddm29_iommu_bridge.h"

static unsigned g_checks = 0u;
static unsigned g_fails = 0u;

#define CHECK(cond) do { \
    g_checks++; \
    if (!(cond)) { \
        g_fails++; \
        fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #cond); \
    } \
} while (0)

static void test_exclusive_access_lifecycle(void)
{
    BC250_WDDM29_IOMMU_STATE st;
    BC250_WDDM29_IOMMU_STATE zeroSt;
    unsigned quiesce = 99u;
    unsigned needsRec = 99u;

    /* Uninitialized (zeroed) state MUST fail closed on every entry point! */
    memset(&zeroSt, 0, sizeof(zeroSt));
    CHECK(Bc250Wddm29AllowGpuWork(&zeroSt) == 0);
    CHECK(Bc250Wddm29SetAdapterStarted(&zeroSt, 1u) == BC250_WDDM29_ERR_INVALID_STATE);
    CHECK(Bc250Wddm29SetAdapterStarted(&zeroSt, 0u) == BC250_WDDM29_ERR_INVALID_STATE);
    quiesce = 77u;
    CHECK(Bc250Wddm29BeginExclusiveStart(&zeroSt, &quiesce) == BC250_WDDM29_ERR_INVALID_STATE);
    CHECK(quiesce == 0u);
    CHECK(Bc250Wddm29BeginExclusiveCommit(&zeroSt, 1) == BC250_WDDM29_ERR_INVALID_STATE);
    needsRec = 77u;
    CHECK(Bc250Wddm29EndExclusive(&zeroSt, &needsRec) == BC250_WDDM29_ERR_INVALID_STATE);
    CHECK(needsRec == 0u);
    CHECK(Bc250Wddm29CompleteRecovery(&zeroSt, 0ULL) == BC250_WDDM29_ERR_INVALID_STATE);

    /* Init & bad-input guards. */
    CHECK(Bc250Wddm29IommuInit(0, 44u) == BC250_WDDM29_ERR_NULL);
    CHECK(Bc250Wddm29IommuInit(&st, 15u) == BC250_WDDM29_ERR_INVALID);
    CHECK(Bc250Wddm29IommuInit(&st, 49u) == BC250_WDDM29_ERR_INVALID);
    CHECK(Bc250Wddm29IommuInit(&st, 44u) == BC250_WDDM29_OK);
    CHECK(st.State == BC250_WDDM29_EXCL_NORMAL);
    CHECK(st.AdapterStarted == 0u);
    CHECK(st.DomainEpoch == 1ULL);
    CHECK(Bc250Wddm29AllowGpuWork(&st) == 0); /* stopped adapter -> no GPU work */

    /* Corrupt state value rejected fail-closed. */
    st.State = 99u;
    CHECK(Bc250Wddm29AllowGpuWork(&st) == 0);
    CHECK(Bc250Wddm29SetAdapterStarted(&st, 1u) == BC250_WDDM29_ERR_INVALID_STATE);
    CHECK(Bc250Wddm29SetAdapterStarted(&st, 0u) == BC250_WDDM29_ERR_INVALID_STATE);
    CHECK(Bc250Wddm29BeginExclusiveStart(&st, &quiesce) == BC250_WDDM29_ERR_INVALID_STATE);
    st.State = BC250_WDDM29_EXCL_NORMAL;

    /* Overlap & NULL guards. */
    CHECK(Bc250Wddm29BeginExclusiveStart(0, &quiesce) == BC250_WDDM29_ERR_NULL);
    CHECK(Bc250Wddm29BeginExclusiveStart(&st, 0) == BC250_WDDM29_ERR_NULL);
    CHECK(Bc250Wddm29BeginExclusiveStart(&st, &st.State) == BC250_WDDM29_ERR_INVALID);
    CHECK(Bc250Wddm29EndExclusive(&st, &st.State) == BC250_WDDM29_ERR_INVALID);

    /* Unmatched End / Commit / CompleteRecovery in NORMAL fail closed and zero out params. */
    needsRec = 55u;
    CHECK(Bc250Wddm29EndExclusive(&st, &needsRec) == BC250_WDDM29_ERR_INVALID_STATE);
    CHECK(needsRec == 0u);
    CHECK(Bc250Wddm29BeginExclusiveCommit(&st, 1) == BC250_WDDM29_ERR_INVALID_STATE);
    CHECK(Bc250Wddm29CompleteRecovery(&st, 1ULL) == BC250_WDDM29_ERR_INVALID_STATE);

    /* Pre-StartDevice Begin/EndExclusiveAccess: zero quiesce, zero recovery! */
    CHECK(Bc250Wddm29BeginExclusiveStart(&st, &quiesce) == BC250_WDDM29_OK);
    CHECK(quiesce == 0u && st.State == BC250_WDDM29_EXCL_ACTIVE && st.BeginCount == 1ULL);
    /* Nested Begin while ACTIVE fails closed without mutating state. */
    quiesce = 55u;
    CHECK(Bc250Wddm29BeginExclusiveStart(&st, &quiesce) == BC250_WDDM29_ERR_INVALID_STATE);
    CHECK(quiesce == 0u && st.State == BC250_WDDM29_EXCL_ACTIVE && st.BeginCount == 1ULL);
    /* Cannot StartDevice or StopDevice while exclusive access is active! */
    CHECK(Bc250Wddm29SetAdapterStarted(&st, 1u) == BC250_WDDM29_ERR_BUSY);
    CHECK(Bc250Wddm29SetAdapterStarted(&st, 0u) == BC250_WDDM29_ERR_BUSY);
    /* End pre-start exclusive access with NULL OutNeedsRecovery -> NORMAL, epoch 2. */
    CHECK(Bc250Wddm29EndExclusive(&st, 0) == BC250_WDDM29_OK);
    CHECK(st.State == BC250_WDDM29_EXCL_NORMAL && st.DomainEpoch == 2ULL && st.EndCount == 1ULL);

    /* StartDevice -> AllowGpuWork == 1. */
    CHECK(Bc250Wddm29SetAdapterStarted(&st, 1u) == BC250_WDDM29_OK);
    CHECK(Bc250Wddm29AllowGpuWork(&st) == 1);

    /* Started adapter Begin -> QUIESCING -> rollback on quiesce failure restores NORMAL! */
    CHECK(Bc250Wddm29BeginExclusiveStart(&st, &quiesce) == BC250_WDDM29_OK);
    CHECK(quiesce == 1u && st.State == BC250_WDDM29_EXCL_QUIESCING);
    CHECK(Bc250Wddm29AllowGpuWork(&st) == 0);
    /* Nested Begin, premature End, and StopDevice all fail closed during QUIESCING. */
    CHECK(Bc250Wddm29BeginExclusiveStart(&st, &quiesce) == BC250_WDDM29_ERR_INVALID_STATE);
    CHECK(Bc250Wddm29EndExclusive(&st, &needsRec) == BC250_WDDM29_ERR_INVALID_STATE);
    CHECK(Bc250Wddm29SetAdapterStarted(&st, 0u) == BC250_WDDM29_ERR_BUSY);
    CHECK(Bc250Wddm29BeginExclusiveCommit(&st, 0) == BC250_WDDM29_OK);
    CHECK(st.State == BC250_WDDM29_EXCL_NORMAL && st.BeginCount == 1ULL && Bc250Wddm29AllowGpuWork(&st) == 1);

    /* Started adapter Begin -> QUIESCING -> Commit(1) -> ACTIVE -> End -> RECOVERING. */
    CHECK(Bc250Wddm29BeginExclusiveStart(&st, &quiesce) == BC250_WDDM29_OK);
    CHECK(quiesce == 1u && st.State == BC250_WDDM29_EXCL_QUIESCING);
    CHECK(Bc250Wddm29BeginExclusiveCommit(&st, 1) == BC250_WDDM29_OK);
    CHECK(st.State == BC250_WDDM29_EXCL_ACTIVE && st.BeginCount == 2ULL && Bc250Wddm29AllowGpuWork(&st) == 0);
    CHECK(Bc250Wddm29SetAdapterStarted(&st, 0u) == BC250_WDDM29_ERR_BUSY);

    CHECK(Bc250Wddm29EndExclusive(&st, &needsRec) == BC250_WDDM29_OK);
    CHECK(needsRec == 1u && st.State == BC250_WDDM29_EXCL_RECOVERING && st.DomainEpoch == 3ULL);
    CHECK(st.NeedsGartRecovery == 1u && st.NeedsTlbInvalidate == 1u && Bc250Wddm29AllowGpuWork(&st) == 0);

    /* StartDevice while RECOVERING fails closed. */
    CHECK(Bc250Wddm29SetAdapterStarted(&st, 1u) == BC250_WDDM29_ERR_INVALID_STATE);

    /* Stale epoch recovery MUST fail closed! */
    CHECK(Bc250Wddm29CompleteRecovery(&st, 2ULL) == BC250_WDDM29_ERR_INVALID_STATE);
    CHECK(Bc250Wddm29CompleteRecovery(&st, 4ULL) == BC250_WDDM29_ERR_INVALID_STATE);
    CHECK(st.State == BC250_WDDM29_EXCL_RECOVERING && Bc250Wddm29AllowGpuWork(&st) == 0);

    /* Second BeginExclusiveAccess while RECOVERING: failed quiesce rolls back to RECOVERING. */
    CHECK(Bc250Wddm29BeginExclusiveStart(&st, &quiesce) == BC250_WDDM29_OK);
    CHECK(quiesce == 1u && st.State == BC250_WDDM29_EXCL_QUIESCING);
    CHECK(Bc250Wddm29BeginExclusiveCommit(&st, 0) == BC250_WDDM29_OK);
    CHECK(st.State == BC250_WDDM29_EXCL_RECOVERING && Bc250Wddm29AllowGpuWork(&st) == 0);

    /* Second BeginExclusiveAccess while RECOVERING that commits -> epoch 4 supersedes epoch 3! */
    CHECK(Bc250Wddm29BeginExclusiveStart(&st, &quiesce) == BC250_WDDM29_OK);
    CHECK(Bc250Wddm29BeginExclusiveCommit(&st, 1) == BC250_WDDM29_OK);
    CHECK(Bc250Wddm29EndExclusive(&st, &needsRec) == BC250_WDDM29_OK);
    CHECK(needsRec == 1u && st.DomainEpoch == 4ULL && st.State == BC250_WDDM29_EXCL_RECOVERING);
    CHECK(Bc250Wddm29CompleteRecovery(&st, 3ULL) == BC250_WDDM29_ERR_INVALID_STATE); /* superseded! */
    CHECK(Bc250Wddm29CompleteRecovery(&st, 4ULL) == BC250_WDDM29_OK);
    CHECK(st.State == BC250_WDDM29_EXCL_NORMAL && st.NeedsGartRecovery == 0u && st.NeedsTlbInvalidate == 0u);
    CHECK(Bc250Wddm29AllowGpuWork(&st) == 1);

    /* DomainEpoch wrap-around skips 0! */
    st.DomainEpoch = ~(unsigned long long)0ULL;
    CHECK(Bc250Wddm29BeginExclusiveStart(&st, &quiesce) == BC250_WDDM29_OK);
    CHECK(Bc250Wddm29BeginExclusiveCommit(&st, 1) == BC250_WDDM29_OK);
    CHECK(Bc250Wddm29EndExclusive(&st, &needsRec) == BC250_WDDM29_OK);
    CHECK(st.DomainEpoch == 1ULL);
    /* StopDevice while RECOVERING clears recovery flags cleanly. */
    CHECK(Bc250Wddm29SetAdapterStarted(&st, 0u) == BC250_WDDM29_OK);
    CHECK(st.State == BC250_WDDM29_EXCL_NORMAL && st.NeedsGartRecovery == 0u && st.NeedsTlbInvalidate == 0u);
}

static void test_map_aperture2_adl(void)
{
    BC250_WDDM29_IOMMU_STATE st;
    BC250_WDDM29_APERTURE_DESC ap;
    BC250_WDDM29_ADL_RAW adl;
    BC250_WDDM29_MAP2_REQ req;
    unsigned long long pfns[6];
    unsigned long long ptes[6];
    unsigned written = 99u, next = 99u, quiesce = 0u, needsRec = 0u;
    unsigned i;

    CHECK(Bc250Wddm29IommuInit(&st, 44u) == BC250_WDDM29_OK);

    memset(&ap, 0, sizeof(ap));
    ap.SegmentId = BC250_WDDM29_SEGMENT_APERTURE;
    ap.TotalPages = 1024ULL;
    ap.DmaAddressBits = 44u;

    memset(&adl, 0, sizeof(adl));
    adl.PageCount = 8u;
    adl.FlagsValue = 1u; /* Contiguous */
    adl.Data.BasePageNumber = 0x000000007F010000ULL;

    memset(&req, 0, sizeof(req));
    req.SegmentId = BC250_WDDM29_SEGMENT_APERTURE;
    req.OffsetInPages = 10ULL;
    req.NumberOfPages = 5ULL;
    req.FlagsValue = 1u; /* CacheCoherent */
    req.AdlOffset = 2u;
    req.RawAdl = &adl;

    /* Stopped adapter returns ERR_INVALID_STATE (not ERR_EXCLUSIVE_ACTIVE). */
    CHECK(Bc250Wddm29EmitMapAperture2(&st, &ap, &req, 0u, ptes, 2u, &written, &next) == BC250_WDDM29_ERR_INVALID_STATE);

    CHECK(Bc250Wddm29SetAdapterStarted(&st, 1u) == BC250_WDDM29_OK);

    /* 1. Contiguous ADL multipass: 2 + 2 + 1 pages. */
    memset(ptes, 0xCC, sizeof(ptes));
    CHECK(Bc250Wddm29EmitMapAperture2(&st, &ap, &req, 0u, ptes, 2u, &written, &next) == BC250_WDDM29_MORE_DATA);
    CHECK(written == 2u && next == 2u);
    CHECK(ptes[0] == ((0x000000007F010002ULL << 12) | BC250_WDDM29_GART_FLAGS_COHERENT));
    CHECK(ptes[1] == ((0x000000007F010003ULL << 12) | BC250_WDDM29_GART_FLAGS_COHERENT));

    CHECK(Bc250Wddm29EmitMapAperture2(&st, &ap, &req, next, ptes, 2u, &written, &next) == BC250_WDDM29_MORE_DATA);
    CHECK(written == 2u && next == 4u);
    CHECK(ptes[0] == ((0x000000007F010004ULL << 12) | BC250_WDDM29_GART_FLAGS_COHERENT));
    CHECK(ptes[1] == ((0x000000007F010005ULL << 12) | BC250_WDDM29_GART_FLAGS_COHERENT));

    CHECK(Bc250Wddm29EmitMapAperture2(&st, &ap, &req, next, ptes, 2u, &written, &next) == BC250_WDDM29_OK);
    CHECK(written == 1u && next == 5u);
    CHECK(ptes[0] == ((0x000000007F010006ULL << 12) | BC250_WDDM29_GART_FLAGS_COHERENT));

    /* StartPage == NumberOfPages succeeds with 0 written; StartPage > NumberOfPages fails closed. */
    CHECK(Bc250Wddm29EmitMapAperture2(&st, &ap, &req, 5u, ptes, 2u, &written, &next) == BC250_WDDM29_OK);
    CHECK(written == 0u && next == 5u);
    CHECK(Bc250Wddm29EmitMapAperture2(&st, &ap, &req, 6u, ptes, 2u, &written, &next) == BC250_WDDM29_ERR_INVALID);

    /* MaxPtes == 0 returns MORE_DATA with 0 written. */
    CHECK(Bc250Wddm29EmitMapAperture2(&st, &ap, &req, 0u, 0, 0u, &written, &next) == BC250_WDDM29_MORE_DATA);
    CHECK(written == 0u && next == 0u);

    /* 64-bit OffsetInPages / NumberOfPages > 0xFFFFFFFFULL MUST fail closed (even on >4G-page aperture!). */
    req.OffsetInPages = (1ULL << 32) + 10ULL;
    CHECK(Bc250Wddm29EmitMapAperture2(&st, &ap, &req, 0u, ptes, 2u, &written, &next) == BC250_WDDM29_ERR_INVALID);
    req.OffsetInPages = 10ULL;
    req.NumberOfPages = (1ULL << 32) + 1ULL;
    CHECK(Bc250Wddm29EmitMapAperture2(&st, &ap, &req, 0u, ptes, 2u, &written, &next) == BC250_WDDM29_ERR_INVALID);
    {
        BC250_WDDM29_APERTURE_DESC apHuge = ap;
        apHuge.TotalPages = (1ULL << 33);
        CHECK(Bc250Wddm29EmitMapAperture2(&st, &apHuge, &req, 0u, ptes, 2u, &written, &next) == BC250_WDDM29_ERR_INVALID);
    }
    /* Aperture OffsetInPages + NumberOfPages overflow / OOB fails closed. */
    req.OffsetInPages = ap.TotalPages - 2ULL;
    req.NumberOfPages = 3ULL;
    CHECK(Bc250Wddm29EmitMapAperture2(&st, &ap, &req, 0u, ptes, 2u, &written, &next) == BC250_WDDM29_ERR_INVALID);
    req.OffsetInPages = ~(unsigned long long)0ULL - 1ULL;
    req.NumberOfPages = 3ULL;
    CHECK(Bc250Wddm29EmitMapAperture2(&st, &ap, &req, 0u, ptes, 2u, &written, &next) == BC250_WDDM29_ERR_INVALID);
    req.OffsetInPages = 10ULL;
    req.NumberOfPages = 5ULL;

    /* Contiguous BasePageNumber + absIndex overflow and PFN shift overflow fail closed. */
    adl.Data.BasePageNumber = ~(unsigned long long)0ULL - 2ULL;
    CHECK(Bc250Wddm29EmitMapAperture2(&st, &ap, &req, 0u, ptes, 5u, &written, &next) == BC250_WDDM29_ERR_ADDR_RANGE);
    adl.Data.BasePageNumber = ((~(unsigned long long)0ULL) >> 12) + 1ULL;
    CHECK(Bc250Wddm29EmitMapAperture2(&st, &ap, &req, 0u, ptes, 5u, &written, &next) == BC250_WDDM29_ERR_ADDR_RANGE);

    /* 2. Non-contiguous ADL with non-coherent flag (clears SNOOPED). */
    pfns[0] = 0x100ULL;
    pfns[1] = 0x00000000FFFFF000ULL >> 12;
    pfns[2] = 0x200ULL;
    pfns[3] = 0x300ULL;
    pfns[4] = 0x400ULL;
    pfns[5] = 0x500ULL;
    adl.PageCount = 6u;
    adl.FlagsValue = 0u;
    adl.Data.Pages = pfns;
    req.AdlOffset = 1u;
    req.NumberOfPages = 3ULL;
    req.FlagsValue = 0u;
    CHECK(Bc250Wddm29EmitMapAperture2(&st, &ap, &req, 0u, ptes, 6u, &written, &next) == BC250_WDDM29_OK);
    CHECK(written == 3u && next == 3u);
    for (i = 0u; i < 3u; i++) {
        CHECK(ptes[i] == ((pfns[1u + i] << 12) | BC250_WDDM29_GART_FLAGS_NONCOHERENT));
        CHECK((ptes[i] & BC250_WDDM29_PTE_SNOOPED) == 0ULL);
    }

    /* 3. Atomic refusal on PFN 0 leaves OutPtes[] UNTOUCHED! */
    pfns[2] = 0ULL;
    for (i = 0u; i < 6u; i++) ptes[i] = 0xDEADBEEFCAFEBABEULL;
    CHECK(Bc250Wddm29EmitMapAperture2(&st, &ap, &req, 0u, ptes, 6u, &written, &next) == BC250_WDDM29_ERR_ADDR_RANGE);
    CHECK(written == 0u && next == 0u);
    CHECK(ptes[0] == 0xDEADBEEFCAFEBABEULL);

    /* 4. 44-bit Phoenix ceiling rejects 45-bit IOVA (valid on 48-bit BC-250!). */
    pfns[2] = (1ULL << 44) >> 12;
    CHECK(Bc250Wddm29EmitMapAperture2(&st, &ap, &req, 0u, ptes, 6u, &written, &next) == BC250_WDDM29_ERR_ADDR_RANGE);
    {
        BC250_WDDM29_IOMMU_STATE st48;
        BC250_WDDM29_APERTURE_DESC ap48 = ap;
        CHECK(Bc250Wddm29IommuInit(&st48, 48u) == BC250_WDDM29_OK);
        CHECK(Bc250Wddm29SetAdapterStarted(&st48, 1u) == BC250_WDDM29_OK);
        ap48.DmaAddressBits = 48u;
        CHECK(Bc250Wddm29EmitMapAperture2(&st48, &ap48, &req, 0u, ptes, 6u, &written, &next) == BC250_WDDM29_OK);
        CHECK(ptes[1] == ((1ULL << 44) | BC250_WDDM29_GART_FLAGS_NONCOHERENT));
        CHECK(Bc250Wddm29EmitMapAperture2(&st, &ap48, &req, 0u, ptes, 6u, &written, &next) == BC250_WDDM29_ERR_INVALID);
    }

    /* 5. Reserved ADL flags, reserved Map flags, bad segment, span overflow, NULL Pages fail closed. */
    pfns[2] = 0x200ULL;
    adl.FlagsValue = 2u;
    CHECK(Bc250Wddm29EmitMapAperture2(&st, &ap, &req, 0u, ptes, 6u, &written, &next) == BC250_WDDM29_ERR_BAD_ADL);
    adl.FlagsValue = 0u;
    adl.Data.Pages = 0;
    CHECK(Bc250Wddm29EmitMapAperture2(&st, &ap, &req, 0u, ptes, 6u, &written, &next) == BC250_WDDM29_ERR_BAD_ADL);
    adl.Data.Pages = pfns;

    req.FlagsValue = 2u;
    CHECK(Bc250Wddm29EmitMapAperture2(&st, &ap, &req, 0u, ptes, 6u, &written, &next) == BC250_WDDM29_ERR_INVALID);
    req.FlagsValue = 1u;

    req.AdlOffset = 4u;
    CHECK(Bc250Wddm29EmitMapAperture2(&st, &ap, &req, 0u, ptes, 6u, &written, &next) == BC250_WDDM29_ERR_BAD_ADL);
    req.AdlOffset = 1u;

    req.SegmentId = 1u;
    CHECK(Bc250Wddm29EmitMapAperture2(&st, &ap, &req, 0u, ptes, 6u, &written, &next) == BC250_WDDM29_ERR_INVALID);
    req.SegmentId = BC250_WDDM29_SEGMENT_APERTURE;

    /* All overlap combinations: OutPtes/OutWritten/OutNextPage vs RawAdl and pfns[] fail closed
     * WITHOUT corrupting RawAdl or pfns[]! */
    CHECK(Bc250Wddm29EmitMapAperture2(&st, &ap, &req, 0u, pfns, 3u, &written, &next) == BC250_WDDM29_ERR_INVALID);
    CHECK(Bc250Wddm29EmitMapAperture2(&st, &ap, &req, 0u, ptes, 3u, &adl.PageCount, &next) == BC250_WDDM29_ERR_INVALID);
    CHECK(adl.PageCount == 6u);
    CHECK(Bc250Wddm29EmitMapAperture2(&st, &ap, &req, 0u, ptes, 3u, &written, &adl.FlagsValue) == BC250_WDDM29_ERR_INVALID);
    CHECK(adl.FlagsValue == 0u);
    CHECK(Bc250Wddm29EmitMapAperture2(&st, &ap, &req, 0u, ptes, 3u, (unsigned *)&pfns[0], &next) == BC250_WDDM29_ERR_INVALID);
    CHECK(pfns[0] == 0x100ULL);
    CHECK(Bc250Wddm29EmitMapAperture2(&st, &ap, &req, 0u, ptes, 3u, &written, (unsigned *)&pfns[1]) == BC250_WDDM29_ERR_INVALID);
    CHECK(pfns[1] == (0x00000000FFFFF000ULL >> 12));

    /* 6. QUIESCING, ACTIVE, and RECOVERING MUST all block MapApertureSegment2! */
    CHECK(Bc250Wddm29BeginExclusiveStart(&st, &quiesce) == BC250_WDDM29_OK);
    CHECK(Bc250Wddm29EmitMapAperture2(&st, &ap, &req, 0u, ptes, 6u, &written, &next) == BC250_WDDM29_ERR_EXCLUSIVE_ACTIVE);
    CHECK(Bc250Wddm29BeginExclusiveCommit(&st, 1) == BC250_WDDM29_OK);
    CHECK(Bc250Wddm29EmitMapAperture2(&st, &ap, &req, 0u, ptes, 6u, &written, &next) == BC250_WDDM29_ERR_EXCLUSIVE_ACTIVE);
    CHECK(Bc250Wddm29EndExclusive(&st, &needsRec) == BC250_WDDM29_OK);
    CHECK(Bc250Wddm29EmitMapAperture2(&st, &ap, &req, 0u, ptes, 6u, &written, &next) == BC250_WDDM29_ERR_EXCLUSIVE_ACTIVE);
}

static void test_unmap_aperture(void)
{
    BC250_WDDM29_IOMMU_STATE st;
    BC250_WDDM29_APERTURE_DESC ap;
    BC250_WDDM29_UNMAP_REQ req;
    unsigned long long ptes[4];
    unsigned written = 0u, next = 0u, quiesce = 0u, needsRec = 0u;

    CHECK(Bc250Wddm29IommuInit(&st, 44u) == BC250_WDDM29_OK);

    memset(&ap, 0, sizeof(ap));
    ap.SegmentId = BC250_WDDM29_SEGMENT_APERTURE;
    ap.TotalPages = 512ULL;
    ap.DmaAddressBits = 44u;
    ap.FallbackDummyPage = 0ULL;

    memset(&req, 0, sizeof(req));
    req.SegmentId = BC250_WDDM29_SEGMENT_APERTURE;
    req.OffsetInPages = 0ULL;
    req.NumberOfPages = 3ULL;
    req.DummyPage = 0ULL;

    /* Stopped adapter -> ERR_INVALID_STATE. */
    CHECK(Bc250Wddm29EmitUnmapAperture(&st, &ap, &req, 0u, ptes, 2u, &written, &next) == BC250_WDDM29_ERR_INVALID_STATE);

    CHECK(Bc250Wddm29SetAdapterStarted(&st, 1u) == BC250_WDDM29_OK);

    /* 1. DummyPage == 0 && FallbackDummyPage == 0 -> invalid 0ULL (NEVER valid PA 0!). */
    memset(ptes, 0xFF, sizeof(ptes));
    CHECK(Bc250Wddm29EmitUnmapAperture(&st, &ap, &req, 0u, ptes, 2u, &written, &next) == BC250_WDDM29_MORE_DATA);
    CHECK(written == 2u && next == 2u);
    CHECK(ptes[0] == BC250_WDDM29_GART_PTE_INVALID && ptes[1] == BC250_WDDM29_GART_PTE_INVALID);
    CHECK(Bc250Wddm29EmitUnmapAperture(&st, &ap, &req, next, ptes, 2u, &written, &next) == BC250_WDDM29_OK);
    CHECK(written == 1u && next == 3u && ptes[0] == BC250_WDDM29_GART_PTE_INVALID);

    /* MaxPtes == 0 -> MORE_DATA; StartPage == NumberOfPages -> OK (0 written). */
    CHECK(Bc250Wddm29EmitUnmapAperture(&st, &ap, &req, 0u, 0, 0u, &written, &next) == BC250_WDDM29_MORE_DATA);
    CHECK(written == 0u && next == 0u);
    CHECK(Bc250Wddm29EmitUnmapAperture(&st, &ap, &req, 3u, ptes, 4u, &written, &next) == BC250_WDDM29_OK);
    CHECK(written == 0u && next == 3u);

    /* 64-bit OffsetInPages / NumberOfPages > 0xFFFFFFFFULL fail closed. */
    req.OffsetInPages = (1ULL << 32);
    CHECK(Bc250Wddm29EmitUnmapAperture(&st, &ap, &req, 0u, ptes, 4u, &written, &next) == BC250_WDDM29_ERR_INVALID);
    req.OffsetInPages = 0ULL;
    req.NumberOfPages = (1ULL << 32) + 1ULL;
    CHECK(Bc250Wddm29EmitUnmapAperture(&st, &ap, &req, 0u, ptes, 4u, &written, &next) == BC250_WDDM29_ERR_INVALID);
    req.NumberOfPages = 3ULL;

    /* 2. DummyPage == 0 && FallbackDummyPage != 0 -> FallbackDummyPage | COHERENT. */
    ap.FallbackDummyPage = 0x0000010000001000ULL;
    CHECK(Bc250Wddm29EmitUnmapAperture(&st, &ap, &req, 0u, ptes, 4u, &written, &next) == BC250_WDDM29_OK);
    CHECK(written == 3u && ptes[0] == (0x0000010000001000ULL | BC250_WDDM29_GART_FLAGS_COHERENT));

    /* 3. Explicit OS DummyPage overrides FallbackDummyPage. */
    req.DummyPage = 0x0000020000002000ULL;
    CHECK(Bc250Wddm29EmitUnmapAperture(&st, &ap, &req, 0u, ptes, 4u, &written, &next) == BC250_WDDM29_OK);
    CHECK(written == 3u && ptes[2] == (0x0000020000002000ULL | BC250_WDDM29_GART_FLAGS_COHERENT));

    /* 4. Unaligned or > 44-bit DummyPage / FallbackDummyPage fail closed. */
    req.DummyPage = 0x0000020000002100ULL;
    CHECK(Bc250Wddm29EmitUnmapAperture(&st, &ap, &req, 0u, ptes, 4u, &written, &next) == BC250_WDDM29_ERR_ADDR_RANGE);
    req.DummyPage = (1ULL << 44);
    CHECK(Bc250Wddm29EmitUnmapAperture(&st, &ap, &req, 0u, ptes, 4u, &written, &next) == BC250_WDDM29_ERR_ADDR_RANGE);
    req.DummyPage = 0ULL;
    ap.FallbackDummyPage = (1ULL << 44);
    CHECK(Bc250Wddm29EmitUnmapAperture(&st, &ap, &req, 0u, ptes, 4u, &written, &next) == BC250_WDDM29_ERR_ADDR_RANGE);
    ap.FallbackDummyPage = 0ULL;

    /* 5. Exclusive access & RECOVERING block Unmap too. */
    CHECK(Bc250Wddm29ExclusiveBlocking(&st) == 0);
    CHECK(Bc250Wddm29BeginExclusiveStart(&st, &quiesce) == BC250_WDDM29_OK);
    CHECK(Bc250Wddm29ExclusiveBlocking(&st) == 1);
    CHECK(Bc250Wddm29EmitUnmapAperture(&st, &ap, &req, 0u, ptes, 4u, &written, &next) == BC250_WDDM29_ERR_EXCLUSIVE_ACTIVE);
    CHECK(Bc250Wddm29BeginExclusiveCommit(&st, 1) == BC250_WDDM29_OK);
    CHECK(Bc250Wddm29ExclusiveBlocking(&st) == 1);
    CHECK(Bc250Wddm29EndExclusive(&st, &needsRec) == BC250_WDDM29_OK);
    CHECK(Bc250Wddm29ExclusiveBlocking(&st) == 1);
    CHECK(Bc250Wddm29EmitUnmapAperture(&st, &ap, &req, 0u, ptes, 4u, &written, &next) == BC250_WDDM29_ERR_EXCLUSIVE_ACTIVE);
    CHECK(Bc250Wddm29CompleteRecovery(&st, st.DomainEpoch) == BC250_WDDM29_OK);
    CHECK(Bc250Wddm29ExclusiveBlocking(&st) == 0);

    /* 6. Bc250Wddm29ExclusiveBlocking edge cases: NULL/zeroed safe (0), corrupt state / sticky flags fail closed (1). */
    CHECK(Bc250Wddm29ExclusiveBlocking(NULL) == 0);
    {
        BC250_WDDM29_IOMMU_STATE z;
        memset(&z, 0, sizeof(z));
        CHECK(Bc250Wddm29ExclusiveBlocking(&z) == 0);
        z.NeedsGartRecovery = 1u;
        CHECK(Bc250Wddm29ExclusiveBlocking(&z) == 1);
        z.NeedsGartRecovery = 0u;
        z.NeedsTlbInvalidate = 1u;
        CHECK(Bc250Wddm29ExclusiveBlocking(&z) == 1);
        z.NeedsTlbInvalidate = 0u;
        z.State = 99u;
        CHECK(Bc250Wddm29ExclusiveBlocking(&z) == 1);
    }

    /* 7. Bc250Wddm29ForceStopAdapter: preserves pre-start ACTIVE window, monotonically advances DomainEpoch on started forced stop. */
    {
        BC250_WDDM29_IOMMU_STATE f;
        unsigned fq = 0u;
        CHECK(Bc250Wddm29ForceStopAdapter(NULL, 44u) == BC250_WDDM29_ERR_NULL);
        /* Uninitialized struct re-initializes cleanly. */
        memset(&f, 0, sizeof(f));
        CHECK(Bc250Wddm29ForceStopAdapter(&f, 44u) == BC250_WDDM29_OK);
        CHECK(f.State == BC250_WDDM29_EXCL_NORMAL && f.DomainEpoch == 1ULL && f.DmaAddressBits == 44u);
        /* Pre-start ACTIVE window is preserved verbatim (DomainEpoch, BeginCount, State stay intact). */
        CHECK(Bc250Wddm29BeginExclusiveStart(&f, &fq) == BC250_WDDM29_OK && fq == 0u);
        CHECK(f.State == BC250_WDDM29_EXCL_ACTIVE && f.BeginCount == 1ULL);
        CHECK(Bc250Wddm29ForceStopAdapter(&f, 44u) == BC250_WDDM29_OK);
        CHECK(f.State == BC250_WDDM29_EXCL_ACTIVE && f.AdapterStarted == 0u &&
              f.DomainEpoch == 1ULL && f.BeginCount == 1ULL && Bc250Wddm29ExclusiveBlocking(&f) == 1);
        CHECK(Bc250Wddm29EndExclusive(&f, NULL) == BC250_WDDM29_OK && f.DomainEpoch == 2ULL);
        /* Started adapter interrupted in ACTIVE advances DomainEpoch monotonically (2 -> 3) and keeps counts. */
        CHECK(Bc250Wddm29SetAdapterStarted(&f, 1u) == BC250_WDDM29_OK);
        CHECK(Bc250Wddm29BeginExclusiveStart(&f, &fq) == BC250_WDDM29_OK && fq == 1u);
        CHECK(Bc250Wddm29BeginExclusiveCommit(&f, 1) == BC250_WDDM29_OK);
        CHECK(f.BeginCount == 2ULL && f.EndCount == 1ULL && f.DomainEpoch == 2ULL);
        CHECK(Bc250Wddm29ForceStopAdapter(&f, 44u) == BC250_WDDM29_OK);
        CHECK(f.State == BC250_WDDM29_EXCL_NORMAL && f.AdapterStarted == 0u &&
              f.DomainEpoch == 3ULL && f.BeginCount == 2ULL && f.EndCount == 1ULL &&
              Bc250Wddm29ExclusiveBlocking(&f) == 0);
        /* UINT64_MAX DomainEpoch wraps safely to 1 (never 0). */
        CHECK(Bc250Wddm29SetAdapterStarted(&f, 1u) == BC250_WDDM29_OK);
        f.DomainEpoch = ~0ULL;
        CHECK(Bc250Wddm29BeginExclusiveStart(&f, &fq) == BC250_WDDM29_OK && fq == 1u);
        CHECK(Bc250Wddm29ForceStopAdapter(&f, 44u) == BC250_WDDM29_OK);
        CHECK(f.DomainEpoch == 1ULL && f.State == BC250_WDDM29_EXCL_NORMAL && f.AdapterStarted == 0u);
    }
}

int main(void)
{
    test_exclusive_access_lifecycle();
    test_map_aperture2_adl();
    test_unmap_aperture();

    printf("wddm29_iommu_bridge_test: %u checks, %u failures\n", g_checks, g_fails);
    return g_fails == 0u ? 0 : 1;
}
