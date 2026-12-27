/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/* Random private data through the real readers of the kernel driver. Any program can call D3DKMTCreateAllocation2,
 * D3DKMTCreateContextVirtual and D3DKMTSubmitCommand with its own bytes, so these records are the widest input of the
 * driver. umd_blob_test.c and gdi_admission_test.c hold the known answers. This test holds what is true for every input:
 *   - no access outside the record. The record is a heap block of its exact length, and run_private_data_random.ps1
 *     builds with the address and undefined-behaviour sanitizers.
 *   - each reader gives the answer of a model of the contract, with the same reason for a refusal. The models read the
 *     structures of driver/contract, or a table of the permitted words. They have no code of the readers. The LB7A
 *     structures are in a header of the driver, so this file states their offsets again.
 *   - a refused record leaves an empty view, and no answer depends on the old content of the view.
 *   - what the driver derives from an accepted record (CPU view, segments, placement) is what a model derives from it.
 * A record starts correct and then gets a small number of damaged words, because pure noise stops at the first magic.
 * Each rule of a model is one RULE line and counts the records that it decided. A generator that no longer reaches a
 * rule fails the test, also when a different rule gives the same answer.
 */
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sanitizer/common_interface_defs.h>
#include "umd_blob.h"
#include "bc250_umd_submit.h"
#include "gdi_admission.h"
#include "cpu_view_policy.h"

#define ROUNDS 1000000ul
#define PAGE_ROUND 4095ull

static unsigned long round_now;
#define NEED(x) do { if (!(x)) { printf("FAIL round %lu line %d: %s\n", round_now, __LINE__, #x); exit(1); } } while (0)

/* One rule of a model: when it is broken, the model gives this answer and the rule counts the record. */
#define RULES_MAX 128
static unsigned long rule_hits[RULES_MAX];
#define RULE(broken, answer) do { if (broken) { rule_hits[__COUNTER__]++; return (answer); } } while (0)

/* A sanitizer ends the program itself. The gate takes only a FAIL line as the verdict of a test. */
static void Stopped(void)
{
    printf("FAIL round %lu: a sanitizer stopped a reader\n", round_now);
    fflush(stdout);
}

static unsigned long long state = 0x9E3779B97F4A7C15ull;

static unsigned int Random(unsigned int below)
{
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return (unsigned int)((state >> 32) % below);
}

static unsigned int Pick(const unsigned int* from, unsigned int count) { return from[Random(count)]; }
#define PICK(a) Pick(a, (unsigned int)(sizeof(a) / sizeof((a)[0])))

/* A word at the edges where a reader goes wrong: small numbers, single bits, and the ends of the range. */
static unsigned int Word(void)
{
    static const unsigned int edge[] = { 0, 1, 2, 3, 4, 63, 64, 80, 192, 4095, 4096, 0xFFFFF, 0x3FFFFC, 0x400000,
        0x7FFFFFFF, 0x80000000u, 0xFFFFF000u, 0xFFFFF001u, 0xFFFFFFFCu, 0xFFFFFFFFu };

    switch (Random(3)) {
    case 0: return PICK(edge);
    case 1: return 1u << Random(32);
    default: return (Random(65536) << 16) | Random(65536);
    }
}

/* One record of the caller: Bytes of From, some words damaged, some lengths wrong, in a block of its exact length.
 * A caller can also give no buffer with a length. */
static unsigned char* Send(const void* from, unsigned int bytes, unsigned int* sent)
{
    unsigned int damage = Random(3), length = bytes;
    unsigned char* record;

    if (Random(8) == 0) length = Random(2) ? Random(bytes + 1) : bytes + Random(64);
    *sent = length;
    if (Random(256) == 0) return NULL;
    record = malloc(length ? length : 1);
    NEED(record != NULL);
    memset(record, 0, length);
    memcpy(record, from, length < bytes ? length : bytes);
    while (damage-- && length >= 8) {
        /* The first 64 bytes hold nearly all the fields, so they get most of the damage. */
        const unsigned int words = length / 4, at = Random(Random(4) && words > 16 ? 16 : words), value = Word();

        if (Random(4)) {
            memcpy(record + 4 * at, &value, 4);
        } else {
            /* A whole 64-bit field: an address of zero, or a size in the last two pages of the range. */
            const unsigned long long wide = Random(2) ? 0 : ~0ull - Random(2 * 4096);

            memcpy(record + 8 * (at / 2 % (length / 8)), &wide, 8);
        }
    }
    return record;
}

/* The part of the record that the caller gave, in a structure of the contract. The rest is zero. */
static void Take(void* structure, unsigned int size, const unsigned char* record, unsigned int length)
{
    memset(structure, 0, size);
    if (record) memcpy(structure, record, length < size ? length : size);
}

/* The answer of a blob reader: the one of the model, the same without a view, and with a text for the log. */
#define ANSWER(status, want, without_view) do { \
    NEED((status) == (want)); \
    NEED((status) == (without_view)); \
    NEED(strcmp(UmdBlobStatusText(status), "unknown") != 0); \
} while (0)

/* ---- BC2A, the allocation of a user-mode driver ---- */

static unsigned long seen_alloc, seen_scanout, seen_history, seen_on_demand, seen_two_segments;

static int AllocAnswer(const unsigned char* record, unsigned int length, struct bc250_umd_alloc_private* a)
{
    Take(a, sizeof(*a), record, length);
    RULE(!record, UMD_BLOB_TOO_SMALL);
    RULE(length < sizeof(*a), UMD_BLOB_TOO_SMALL);
    RULE(a->magic != BC250_UMD_ALLOC_MAGIC, UMD_BLOB_BAD_MAGIC);
    RULE(a->version == 0, UMD_BLOB_BAD_VERSION);
    RULE(a->size < sizeof(*a), UMD_BLOB_BAD_SIZE);
    RULE(a->size > length, UMD_BLOB_BAD_SIZE);
    RULE(a->alloc_size == 0, UMD_BLOB_BAD_SIZE);
    RULE(a->alloc_size > ~0ull - PAGE_ROUND, UMD_BLOB_BAD_SIZE);
    RULE(a->preferred_heap != AMDGPU_GEM_DOMAIN_GTT && a->preferred_heap != AMDGPU_GEM_DOMAIN_VRAM, UMD_BLOB_BAD_HEAP);
    RULE(a->flags & BC250_UMD_A_SPARSE, UMD_BLOB_BAD_FLAGS);
    RULE(a->flags & BC250_UMD_A_USERPTR, UMD_BLOB_BAD_FLAGS);
    RULE((a->flags & BC250_UMD_A_EXACT_VA) && a->requested_va == 0, UMD_BLOB_BAD_VA);
    if (a->flags & BC250_UMD_A_SCANOUT) {
        RULE(a->version < 3, UMD_BLOB_BAD_SCANOUT);
        RULE(a->preferred_heap != AMDGPU_GEM_DOMAIN_VRAM, UMD_BLOB_BAD_SCANOUT);
        RULE(a->scanout_width == 0, UMD_BLOB_BAD_SCANOUT);
        RULE(a->scanout_height == 0, UMD_BLOB_BAD_SCANOUT);
        RULE(a->scanout_pitch == 0, UMD_BLOB_BAD_SCANOUT);
        RULE(a->scanout_format == 0, UMD_BLOB_BAD_SCANOUT);
        RULE(a->scanout_height > a->alloc_size / a->scanout_pitch, UMD_BLOB_BAD_SCANOUT);
    }
    if (a->flags & BC250_UMD_A_HISTORY_BUFFER) {
        RULE(a->version < 4, UMD_BLOB_BAD_FLAGS);
        RULE(a->preferred_heap != AMDGPU_GEM_DOMAIN_GTT, UMD_BLOB_BAD_FLAGS);
        RULE(a->flags & BC250_UMD_A_SHARED, UMD_BLOB_BAD_FLAGS);
        RULE(a->gem_flags & AMDGPU_GEM_CREATE_NO_CPU_ACCESS, UMD_BLOB_BAD_FLAGS);
        RULE(a->gem_flags & AMDGPU_GEM_CREATE_CPU_GTT_USWC, UMD_BLOB_BAD_FLAGS);
    }
    return UMD_BLOB_OK;
}

/* What CreateAllocation derives from an accepted record. The GEM flags say something from version 2. */
static void AllocationUse(const struct umd_alloc_view* v, const struct bc250_umd_alloc_private* a)
{
    static const unsigned int segment[] = { 0, 1, 2, 3, 31, 32, 33 };
    const unsigned long long gem = a->version >= 2 ? a->gem_flags : 0;
    const int gtt = a->preferred_heap == AMDGPU_GEM_DOMAIN_GTT, scanout = (a->flags & BC250_UMD_A_SCANOUT) != 0;
    const int visible = scanout || !(gem & AMDGPU_GEM_CREATE_NO_CPU_ACCESS), shared = (int)Random(2);
    const int hidden = gem & (AMDGPU_GEM_CREATE_NO_CPU_ACCESS | AMDGPU_GEM_CREATE_CPU_GTT_USWC) ? 1 : 0;
    const unsigned long vram = Random(4) ? 1 : PICK(segment), aperture = Random(4) ? 2 : PICK(segment);
    const unsigned long set = Random(4), apertureSet = Random(4);
    const int both = !gtt && shared && !scanout && !(a->gem_flags & AMDGPU_GEM_CREATE_DISCARDABLE) && aperture;
    const unsigned long home = gtt ? aperture : vram;
    const int possible = home >= 1 && home <= 31 && !(both && (aperture > 31 || aperture == vram));
    struct umd_placement place;
    unsigned long class;

    if (a->version < 2 || scanout || (a->flags & BC250_UMD_A_HISTORY_BUFFER)) class = BC250_CPU_VIEW_LEGACY;
    else if (!visible) class = BC250_CPU_VIEW_GPU_ONLY;
    else class = a->flags & BC250_UMD_A_SHARED ? BC250_CPU_VIEW_LEGACY : BC250_CPU_VIEW_UMD_MAPPABLE;
    NEED(UmdBlobAllocCpuCached(v) == (a->version >= 2 && gtt && !hidden));
    NEED(UmdBlobAllocCpuVisible(v) == visible);
    NEED(UmdBlobCpuViewClass(v) == class);
    NEED(UmdBlobAllocCpuVisibleOnDemand(v, set, apertureSet) ==
        (class == BC250_CPU_VIEW_UMD_MAPPABLE && set != 0 && set == apertureSet));
    seen_on_demand += (unsigned long)UmdBlobAllocCpuVisibleOnDemand(v, 2, 2);
    memset(&place, (int)Random(256), sizeof(place));
    NEED(UmdBlobPlacement(v, vram, aperture, shared, &place) == (possible && both));
    NEED(place.preferred[0] == (possible ? home : 0) && place.preferred[1] == (possible && both ? aperture : 0));
    NEED(place.supported == (possible ? (1ull << home | (both ? 1ull << aperture : 0)) >> 1 : 0));
    seen_two_segments += (unsigned long)(possible && both);
}

static void Allocation(void)
{
    static const unsigned int flags[] = { 0, 0, BC250_UMD_A_EXACT_VA, BC250_UMD_A_SHARED, BC250_UMD_A_SCANOUT,
        BC250_UMD_A_SCANOUT, BC250_UMD_A_HISTORY_BUFFER, BC250_UMD_A_SPARSE };
    static const unsigned int gem[] = { 0, 0, AMDGPU_GEM_CREATE_NO_CPU_ACCESS, AMDGPU_GEM_CREATE_CPU_GTT_USWC,
        AMDGPU_GEM_CREATE_DISCARDABLE };
    struct bc250_umd_alloc_private a, want;
    struct umd_alloc_view v;
    unsigned int length, first;
    unsigned char* record;
    int answer, status, scanout;

    memset(&a, 0, sizeof(a));
    a.magic = BC250_UMD_ALLOC_MAGIC;
    a.version = 1u + Random(5);
    a.size = sizeof(a);
    a.flags = PICK(flags) | (Random(8) ? 0 : PICK(flags));
    a.preferred_heap = Random(2) ? AMDGPU_GEM_DOMAIN_VRAM : AMDGPU_GEM_DOMAIN_GTT;
    a.gem_flags = PICK(gem);
    a.requested_va = Random(4) ? 0x100000000ull + 65536ull * Random(1000) : 0;
    a.scanout_width = Random(64) ? 1u + Random(4096) : 0;
    a.scanout_height = Random(64) ? 1u + Random(4096) : 0;
    a.scanout_pitch = Random(8) ? 4u * a.scanout_width : Random(8) ? Word() : 0;
    a.scanout_format = Random(64) ? 21 : 0;
    a.alloc_size = Random(4) ? (unsigned long long)a.scanout_pitch * a.scanout_height + Random(2) * 4096ull - Random(2)
                             : ((unsigned long long)Word() << 32) | Word();
    record = Send(&a, sizeof(a), &length);
    answer = AllocAnswer(record, length, &want);
    if (answer != UMD_BLOB_OK) memset(&want, 0, sizeof(want));
    memset(&v, (int)Random(256), sizeof(v));
    status = UmdBlobParseAlloc(record, length, &v);
    ANSWER(status, answer, UmdBlobParseAlloc(record, length, NULL));
    Take(&first, sizeof(first), record, length < 4 ? 0 : 4);
    NEED(UmdBlobFirstWord(record, length) == first && UmdBlobIsAlloc(record, length) == (first == BC250_UMD_ALLOC_MAGIC));
    scanout = (want.flags & BC250_UMD_A_SCANOUT) != 0;
    NEED(v.bytes == want.alloc_size && v.alignment == want.phys_alignment && v.requested_va == want.requested_va);
    NEED(v.heap == want.preferred_heap && v.flags == want.flags && v.version == want.version);
    NEED(v.gem_flags == want.gem_flags && v.cache_policy_valid == (want.version >= 2));
    NEED(v.exact_va == ((want.flags & BC250_UMD_A_EXACT_VA) != 0) && v.scanout == scanout);
    NEED(v.history_buffer == ((want.flags & BC250_UMD_A_HISTORY_BUFFER) != 0));
    NEED(v.scanout_width == (scanout ? want.scanout_width : 0) && v.scanout_height == (scanout ? want.scanout_height : 0));
    NEED(v.scanout_pitch == (scanout ? want.scanout_pitch : 0) && v.scanout_format == (scanout ? want.scanout_format : 0));
    if (status == UMD_BLOB_OK) {
        AllocationUse(&v, &want);
        seen_alloc++;
    }
    seen_scanout += (unsigned long)v.scanout;
    seen_history += (unsigned long)v.history_buffer;
    free(record);
}

/* ---- BC2C, the context ---- */

static unsigned long seen_context, seen_compute;

static int ContextAnswer(const unsigned char* record, unsigned int length, unsigned int node,
    struct bc250_umd_context_private* c)
{
    Take(c, sizeof(*c), record, length);
    RULE(!record, UMD_BLOB_TOO_SMALL);
    RULE(length < 12, UMD_BLOB_TOO_SMALL);              /* magic, version and size */
    RULE(c->magic != BC250_UMD_CONTEXT_MAGIC, UMD_BLOB_BAD_MAGIC);
    RULE(c->version < 2, UMD_BLOB_BAD_VERSION);
    RULE(c->size < sizeof(*c), UMD_BLOB_BAD_SIZE);
    RULE(c->size > length, UMD_BLOB_BAD_SIZE);
    RULE(c->ip_type != AMDGPU_HW_IP_GFX && c->ip_type != AMDGPU_HW_IP_COMPUTE, UMD_BLOB_BAD_IP);
    RULE(c->ip_instance != 0, UMD_BLOB_BAD_IP);
    RULE(c->ring != 0, UMD_BLOB_BAD_IP);
    RULE(c->node_ordinal != node, UMD_BLOB_BAD_NODE);
    RULE(node != (c->ip_type == AMDGPU_HW_IP_GFX ? 0 : 2), UMD_BLOB_BAD_NODE);
    return UMD_BLOB_OK;
}

static void Context(void)
{
    struct bc250_umd_context_private c, want;
    struct umd_context_view v;
    const unsigned int ip = Random(2), node = Random(8) ? 2u * ip : Random(4);
    unsigned int length;
    unsigned char* record;
    int answer, status;

    memset(&c, 0, sizeof(c));
    c.magic = BC250_UMD_CONTEXT_MAGIC;
    c.version = 1u + Random(4);
    c.size = sizeof(c);
    c.flags = Random(8);
    c.ip_type = ip;
    c.priority = Random(4);
    c.node_ordinal = Random(8) ? 2u * ip : node;
    record = Send(&c, sizeof(c), &length);
    answer = ContextAnswer(record, length, node, &want);
    if (answer != UMD_BLOB_OK) memset(&want, 0, sizeof(want));
    memset(&v, (int)Random(256), sizeof(v));
    status = UmdBlobParseContext(record, length, node, &v);
    ANSWER(status, answer, UmdBlobParseContext(record, length, node, NULL));
    NEED(v.ip_type == want.ip_type && v.node_ordinal == want.node_ordinal && v.priority == want.priority);
    NEED(v.flags == want.flags && v.compute == (want.version >= 3 && (want.flags & BC250_UMD_C_COMPUTE)));
    seen_context += status == UMD_BLOB_OK;
    seen_compute += (unsigned long)v.compute;
    free(record);
}

/* ---- BC2S, the submission ---- */

static unsigned long seen_submit, seen_full;

static int SubmitAnswer(const unsigned char* record, unsigned int length, struct bc250_umd_submit_private* s)
{
    unsigned int i;

    Take(s, sizeof(*s), record, length);
    RULE(!record, UMD_BLOB_TOO_SMALL);
    RULE(length < offsetof(struct bc250_umd_submit_private, ib), UMD_BLOB_TOO_SMALL);
    RULE(s->magic != BC250_UMD_SUBMIT_MAGIC, UMD_BLOB_BAD_MAGIC);
    RULE(s->version == 0, UMD_BLOB_BAD_VERSION);
    RULE(s->num_ibs == 0, UMD_BLOB_BAD_SIZE);
    RULE(s->num_ibs > BC250_UMD_SUBMIT_MAX_IBS, UMD_BLOB_BAD_SIZE);
    RULE(s->size != offsetof(struct bc250_umd_submit_private, ib) + s->num_ibs * sizeof(s->ib[0]), UMD_BLOB_BAD_SIZE);
    RULE(s->size > length, UMD_BLOB_BAD_SIZE);
    RULE(s->flags & ~BC250_UMD_S_KNOWN_MASK, UMD_BLOB_BAD_FLAGS);
    RULE(s->ip_type != AMDGPU_HW_IP_GFX && s->ip_type != AMDGPU_HW_IP_COMPUTE, UMD_BLOB_BAD_IP);
    for (i = 0; i < s->num_ibs; i++) {
        RULE(s->ib[i].va_start == 0, UMD_BLOB_BAD_IB);
        RULE(s->ib[i].va_start % 4, UMD_BLOB_BAD_IB);
        RULE(s->ib[i].ib_bytes == 0, UMD_BLOB_BAD_IB);
        RULE(s->ib[i].ib_bytes % 4, UMD_BLOB_BAD_IB);
        RULE(s->ib[i].ib_bytes / 4 >= 1u << 20, UMD_BLOB_BAD_IB);       /* the 20 bits of IB_SIZE */
        RULE(s->ib[i].ip_type != s->ip_type, UMD_BLOB_BAD_IB);
        RULE(s->ib[i].ip_instance, UMD_BLOB_BAD_IB);
        RULE(s->ib[i].ring, UMD_BLOB_BAD_IB);
    }
    return UMD_BLOB_OK;
}

static void Submission(void)
{
    struct bc250_umd_submit_private s, want;
    struct umd_submit_view v;
    unsigned int length, i;
    unsigned char* record;
    int answer, status;

    memset(&s, 0, sizeof(s));
    s.magic = BC250_UMD_SUBMIT_MAGIC;
    s.version = 1u + Random(2);
    s.flags = Random(8);
    s.ip_type = Random(2);
    s.num_ibs = Random(4) ? 1u + Random(3) : 1u + Random(17);
    s.size = (unsigned int)(offsetof(struct bc250_umd_submit_private, ib) + s.num_ibs * sizeof(s.ib[0]));
    s.fence_va = 8ull * Word();
    s.fence_value = Word();
    for (i = 0; i < s.num_ibs && i < BC250_UMD_SUBMIT_MAX_IBS; i++) {
        s.ib[i].va_start = 0x100000000ull + 256ull * Random(100000);
        s.ib[i].ib_bytes = 4u * (1u + Random(0xFFFFF));
        s.ib[i].ip_type = s.ip_type;
        s.ib[i].ib_flags = Word();
    }
    record = Send(&s, s.size < sizeof(s) ? s.size : (unsigned int)sizeof(s), &length);
    answer = SubmitAnswer(record, length, &want);
    if (answer != UMD_BLOB_OK) memset(&want, 0, sizeof(want));
    memset(&v, (int)Random(256), sizeof(v));
    status = UmdBlobParseSubmit(record, length, &v);
    ANSWER(status, answer, UmdBlobParseSubmit(record, length, NULL));
    NEED(v.num_ibs == want.num_ibs && v.ip_type == want.ip_type && v.flags == want.flags);
    NEED(v.fence_va == want.fence_va && v.fence_value == want.fence_value && v.single_ib == (want.num_ibs == 1));
    NEED(v.ib_va == v.ibs[0].va && v.ib_bytes == v.ibs[0].bytes);
    for (i = 0; i < UMD_BLOB_SUBMIT_MAX_IBS; i++) {
        NEED(v.ibs[i].va == (i < want.num_ibs ? want.ib[i].va_start : 0));
        NEED(v.ibs[i].bytes == (i < want.num_ibs ? want.ib[i].ib_bytes : 0));
    }
    seen_submit += status == UMD_BLOB_OK;
    seen_full += v.num_ibs == UMD_BLOB_SUBMIT_MAX_IBS;
    free(record);
}

/* ---- E26R, the resource record, and the placement that it gives a surface ---- */

static unsigned long seen_record[5], seen_record_refused, seen_foreign, seen_class[BC250_CPU_VIEW_LB7A_CROSS_ADAPTER + 1];

/* The access words that a version permits. PRIMARY 1, CPU_READ 2, SCANOUT 4, DISPLAYABLE 0x10, CROSS_ADAPTER 0x20. */
static int RecordIsGood(const unsigned int* w, unsigned int length)
{
    if (length < 12 || w[2] > 1) return 0;
    switch (w[1]) {
    case 1: return length == 12;
    case 4: return length == 16 && w[3] == 8;
    case 2: if (length != 16) return 0; break;
    case 3: if (length != 64) return 0; break;
    default: return 0;
    }
    if (w[3] == 0x20) return w[2] == 1;
    if (w[3] == 0x14) return w[1] == 3;
    return w[3] <= 3 || w[3] == 5;
}

static void Record(void)
{
    static const unsigned int bytes[] = { 0, 12, 16, 64, 16 }, access[] = { 0, 1, 2, 3, 5, 0x14, 0x20, 4, 6, 7, 0x10, 0x11,
        0x15, 0x30 };
    BC250_GDI_ALLOCATION_POLICY p;
    unsigned int w[16], got[16], length, v = 1u + Random(4);
    unsigned long version = 77, intent = 77, class;
    unsigned char* record;
    int ours, good, gpuOnly, scanout, aperture;

    for (length = 0; length < 16; length++) w[length] = Random(4);
    w[0] = Random(16) ? BC250_SURFACE_RESOURCE_MAGIC : Word();
    w[1] = v;
    w[2] = Random(2);
    w[3] = v == 4 && Random(8) ? 8u : PICK(access);
    record = Send(w, bytes[v], &length);
    Take(got, sizeof(got), record, length);
    ours = record && length >= 4 && got[0] == BC250_SURFACE_RESOURCE_MAGIC;
    good = !ours || RecordIsGood(got, length);
    if (!ours || !good) memset(got, 0, sizeof(got));
    gpuOnly = got[1] == 4;
    scanout = !gpuOnly && (got[3] & 4) != 0;
    aperture = got[2] == 1 && !scanout;
    if (gpuOnly) class = BC250_CPU_VIEW_GPU_ONLY;
    else if (got[1] < 2) class = BC250_CPU_VIEW_LEGACY;     /* no record of ours, a refused one, or no access word */
    else if (got[3] == 0x20) class = BC250_CPU_VIEW_LB7A_CROSS_ADAPTER;
    else if (got[3] & 2) class = BC250_CPU_VIEW_LB7A_CPU_READ;
    else class = got[3] ? BC250_CPU_VIEW_LB7A_DISPLAY : BC250_CPU_VIEW_LB7A_PLAIN;
    memset(&p, 0x5A, sizeof(p));
    NEED(WddmGdiRecordPolicy(record, length, &p) == good);
    NEED(Bc250SurfaceResourceIntent(record, length, &version, &intent) == good);
    NEED(version == got[1] && intent == got[3]);
    NEED(Bc250CpuViewClassOfRecord(record, length) == class);
    seen_class[class]++;
    NEED(Bc250SurfaceResourceScanout(record, length) == scanout);
    NEED(Bc250SurfaceResourceNoCpuAccess(record, length) == gpuOnly);
    NEED(Bc250SurfaceResourceCrossAdapter(record, length) == (got[3] == 0x20));
    if (good) {
        NEED(p.Aperture == aperture && p.AccessedPhysically == !aperture);
        NEED(p.CpuVisible == (!gpuOnly && !scanout) && p.Cached == (aperture && got[3] == 2));
    }
    if (!good) seen_record_refused++;
    else if (!ours) seen_foreign++;
    else seen_record[got[1]]++;
    free(record);
}

/* ---- LB7A, the surface of GDI, the compositor and Direct3D 11 ---- */

static unsigned long seen_surface[9], seen_nv12, seen_surface_refused, seen_unread;

typedef union { BC250_GDI_PRIVATE gdi; BC250_WDDM_NV12_PRIVATE nv12; } SURFACE_RECORD;

#define AT(type, field, offset) _Static_assert(offsetof(type, field) == (offset), "LB7A offset of " #field)
AT(BC250_WDDM_ALLOCATION_PRIVATE, Magic, 0); AT(BC250_WDDM_ALLOCATION_PRIVATE, Version, 4);
AT(BC250_WDDM_ALLOCATION_PRIVATE, Width, 8); AT(BC250_WDDM_ALLOCATION_PRIVATE, Height, 12);
AT(BC250_WDDM_ALLOCATION_PRIVATE, Pitch, 16); AT(BC250_WDDM_ALLOCATION_PRIVATE, Format, 20);
AT(BC250_WDDM_ALLOCATION_PRIVATE, Size, 24);
AT(BC250_GDI_PRIVATE, Magic, 32); AT(BC250_GDI_PRIVATE, Type, 36);
AT(BC250_GDI_PRIVATE, Flags, 40); AT(BC250_GDI_PRIVATE, Reserved, 44);
AT(BC250_WDDM_NV12_PRIVATE, ChromaPitch, 32); AT(BC250_WDDM_NV12_PRIVATE, Layout, 36);
AT(BC250_WDDM_NV12_PRIVATE, SurfaceOffset, 40); AT(BC250_WDDM_NV12_PRIVATE, ChromaOffset, 48);
AT(BC250_WDDM_NV12_PRIVATE, Alignment, 56); AT(BC250_WDDM_NV12_PRIVATE, Reserved, 60);

/* Bytes of a pixel for the composed form (type 0), for a surface of GDI (types 1 to 4) and for a cross-adapter one
 * (types 7 and 8). 0: that reader does not take the D3DDDIFORMAT. */
static unsigned int PixelBytes(unsigned long format, unsigned long type)
{
    static const struct { unsigned short format; unsigned char composed, gdi, cross; } table[] = {
        { 21, 4, 4, 4 }, { 22, 4, 4, 4 }, { 23, 2, 0, 2 }, { 28, 1, 1, 1 }, { 31, 4, 0, 4 }, { 32, 4, 4, 4 },
        { 33, 4, 4, 4 }, { 35, 0, 0, 4 }, { 113, 8, 0, 8 }, { 119, 4, 0, 4 } };
    unsigned int i;

    for (i = 0; i < sizeof(table) / sizeof(table[0]); i++)
        if (table[i].format == format) return type == 0 ? table[i].composed : type >= 7 ? table[i].cross : table[i].gdi;
    return 0;
}

static unsigned long long Up(unsigned long long value, unsigned int step) { return (value + step - 1) / step * step; }

/* The one pitch and size that a surface of GDI or a cross-adapter texture can have. */
static int GdiLayout(unsigned long type, unsigned int bpp, unsigned long width, unsigned long height,
    unsigned long long* pitch, unsigned long long* size)
{
    if (type == 1) { *pitch = 4 * Up(width, 64); *size = *pitch * Up(height, 4); return bpp == 4; }
    if (type <= 4) { *pitch = Up((unsigned long long)width * bpp, 4); *size = *pitch * height; return type != 4 || bpp == 1; }
    *pitch = Up((unsigned long long)width * bpp, 128);
    *size = Up(*pitch * Up(height, 4), 4096);
    return width <= 16384 && height <= 16384;
}

/* The two planes of a version 2 record: inside the allocation, apart, with whole rows and whole colour samples. */
static int Nv12IsGood(const SURFACE_RECORD* u, unsigned int length)
{
    const BC250_WDDM_ALLOCATION_PRIVATE* s = &u->gdi.Surface;
    const unsigned __int128 luma = (unsigned __int128)s->Pitch * s->Height + u->nv12.SurfaceOffset;
    const unsigned __int128 chroma = (unsigned __int128)u->nv12.ChromaPitch * (s->Height / 2) + u->nv12.ChromaOffset;

    RULE(length != sizeof(u->nv12), 0);
    RULE(s->Version != 2, 0);
    RULE(s->Format != 0x3231564E, 0);                   /* the characters NV12 */
    RULE(u->nv12.Layout != 1, 0);
    RULE(u->nv12.Reserved != 0, 0);
    RULE(__builtin_popcount(u->nv12.Alignment) != 1, 0);
    RULE(u->nv12.Alignment > 2ul << 20, 0);
    RULE(s->Size > ~0ull - PAGE_ROUND, 0);
    RULE(s->Width == 0 || s->Height == 0, 0);
    RULE(s->Width % 2 || s->Height % 2, 0);
    RULE(s->Pitch < s->Width, 0);
    RULE(u->nv12.ChromaPitch < s->Width, 0);
    RULE(u->nv12.ChromaPitch % 2, 0);
    RULE(u->nv12.ChromaOffset % 2, 0);
    RULE(luma > s->Size, 0);
    RULE(chroma > s->Size, 0);
    RULE(luma > u->nv12.ChromaOffset && chroma > u->nv12.SurfaceOffset, 0);
    return 1;
}

/* UNREAD: not a record that a driver of ours writes. REFUSED: it is one, but it does not describe a possible surface. */
static int SurfaceAnswer(const unsigned char* record, unsigned int length, int offered, SURFACE_RECORD* u,
    unsigned long* type)
{
    const BC250_WDDM_ALLOCATION_PRIVATE* s = &u->gdi.Surface;
    unsigned long long pitch, size;
    unsigned int bpp;

    *type = 0;
    Take(u, sizeof(*u), record, length);
    RULE(!record, BC250_LB7A_UNREAD);
    RULE(length < sizeof(*s), BC250_LB7A_UNREAD);
    RULE(s->Magic != BC250_WDDM_ALLOCATION_PRIVATE_MAGIC, BC250_LB7A_UNREAD);
    RULE(s->Size == 0, BC250_LB7A_UNREAD);
    if (Nv12IsGood(u, length)) return BC250_LB7A_ADMITTED;
    if (length != sizeof(*s)) {
        RULE(length != sizeof(u->gdi), BC250_LB7A_UNREAD);
        RULE(u->gdi.Magic != BC250_GDI_PRIVATE_MAGIC, BC250_LB7A_UNREAD);
        RULE(s->Version != 1, BC250_LB7A_UNREAD);
        RULE(u->gdi.Type == 0, BC250_LB7A_UNREAD);
        RULE(u->gdi.Type > 8, BC250_LB7A_UNREAD);
        RULE(u->gdi.Flags != 0, BC250_LB7A_UNREAD);
        RULE(u->gdi.Reserved != 0, BC250_LB7A_UNREAD);
        *type = u->gdi.Type;
    }
    RULE(s->Version != 1, BC250_LB7A_REFUSED);
    RULE(s->Size > ~0ull - PAGE_ROUND, BC250_LB7A_REFUSED);
    RULE(*type == 5 || *type == 6, BC250_LB7A_REFUSED);
    RULE((*type == 2 || *type >= 7) && !offered, BC250_LB7A_REFUSED);       /* they live in the aperture */
    if (*type >= 7 && s->Format == 0) {                                     /* a buffer */
        RULE(s->Height != 1, BC250_LB7A_REFUSED);
        RULE(s->Pitch != 0, BC250_LB7A_REFUSED);
        RULE(s->Size != s->Width, BC250_LB7A_REFUSED);
        return BC250_LB7A_ADMITTED;
    }
    bpp = PixelBytes(s->Format, *type);
    RULE(bpp == 0, BC250_LB7A_REFUSED);
    RULE(s->Width == 0 || s->Height == 0, BC250_LB7A_REFUSED);
    if (*type == 0) {
        RULE(s->Pitch % bpp, BC250_LB7A_REFUSED);
        RULE(s->Pitch / bpp < s->Width, BC250_LB7A_REFUSED);
        RULE(s->Size / s->Height < s->Pitch, BC250_LB7A_REFUSED);
        return BC250_LB7A_ADMITTED;
    }
    RULE(!GdiLayout(*type, bpp, s->Width, s->Height, &pitch, &size), BC250_LB7A_REFUSED);
    RULE(pitch > 0xFFFFFFFFull, BC250_LB7A_REFUSED);                        /* more than the record can hold */
    RULE(s->Pitch != pitch, BC250_LB7A_REFUSED);
    RULE(s->Size != size, BC250_LB7A_REFUSED);
    return BC250_LB7A_ADMITTED;
}

static void Surface(void)
{
    static const unsigned int format[] = { 21, 22, 28, 31, 32, 33, 35, 113, 119, 23, 0, 0x3231564E, 5 };
    static const unsigned int wide[] = { 0x3FFFFFC0, 0x40000000, 0xFFFFFFC0u };     /* a row of 2^32 bytes and its neighbours */
    SURFACE_RECORD u, want;
    BC250_WDDM_ALLOCATION_PRIVATE* s = &u.gdi.Surface;
    BC250_GDI_ALLOCATION_POLICY p, open;
    unsigned long type = 77, openType = 77, wantType;
    unsigned long long pitch, size;
    unsigned int length, bytes = sizeof(*s);
    unsigned char* record;
    int answer;
    const int shared = (int)Random(2), cached = (int)Random(2), offered = Random(4) != 0;

    memset(&u, 0, sizeof(u));
    s->Magic = BC250_WDDM_ALLOCATION_PRIVATE_MAGIC;
    s->Version = 1;
    s->Width = 1u + Random(4096);
    s->Height = 1u + Random(2048);
    s->Format = PICK(format);
    s->Pitch = 8ul * s->Width;
    s->Size = (unsigned long long)s->Pitch * s->Height - Random(8) / 7;
    if (Random(4) == 0) {
        s->Version = 2;
        s->Format = 0x3231564E;
        if (Random(16)) { s->Width = (s->Width + 1) & ~1ul; s->Height = (s->Height + 1) & ~1ul; }
        u.nv12.ChromaPitch = Random(8) ? s->Pitch + Random(16) / 15 : s->Width - 2 * Random(2);     /* also the shortest row */
        u.nv12.Layout = 1;
        u.nv12.ChromaOffset = (unsigned long long)s->Pitch * s->Height + Random(16) / 15;
        u.nv12.Alignment = 1u << Random(23);
        s->Size = u.nv12.ChromaOffset + (unsigned long long)u.nv12.ChromaPitch * (s->Height / 2) - Random(8) / 7;
        bytes = sizeof(u.nv12);
    } else if (Random(2)) {
        u.gdi.Magic = BC250_GDI_PRIVATE_MAGIC;
        u.gdi.Type = Random(8) ? 1u + Random(8) : Random(12);
        bytes = sizeof(u.gdi);
        if (u.gdi.Type >= 7 && Random(2)) {
            s->Format = 0; s->Height = 1; s->Pitch = 0; s->Size = s->Width;
        } else {
            if (Random(16) == 0) s->Width += 16384;
            if (Random(16) == 0) s->Height += 16384;
            if (Random(256) == 0) s->Width = PICK(wide);
            GdiLayout(u.gdi.Type, PixelBytes(s->Format, u.gdi.Type), s->Width, s->Height, &pitch, &size);
            s->Pitch = (unsigned long)pitch;
            s->Size = size;
        }
    } else if (Random(8) == 0) {
        s->Pitch = (unsigned long)PixelBytes(s->Format, 0) * s->Width - Random(2);     /* the shortest row, and one byte less */
    }
    record = Send(&u, bytes, &length);
    memset(&p, 0x5A, sizeof(p));
    answer = Bc250Lb7aAdmit(record, length, shared, cached, offered, &type, &p);
    NEED(answer == SurfaceAnswer(record, length, offered, &want, &wantType) && type == wantType);
    s = &want.gdi.Surface;
    if (answer == BC250_LB7A_ADMITTED) {
        /* Type 0 is in the aperture when it is shared. Types 2, 7 and 8 are always there, types 1, 3 and 4 never. */
        const int aperture = type == 0 ? shared : type == 2 || type >= 7;

        NEED(p.Aperture == aperture && p.CpuVisible == (type == 0 || aperture));
        NEED(p.AccessedPhysically == (type == 0 && !shared));
        NEED(p.Cached == (type == 0 ? shared && cached : type == 7 ? s->Format == 0 : aperture));
        /* The open passes no hints of its own, and it must take what the create took. */
        NEED(Bc250Lb7aAdmit(record, length, 0, 0, 1, &openType, &open) == BC250_LB7A_ADMITTED && openType == type);
        if (s->Version == 2) seen_nv12++; else seen_surface[type]++;
    }
    seen_surface_refused += answer == BC250_LB7A_REFUSED;
    seen_unread += answer == BC250_LB7A_UNREAD;
    free(record);
}

/* The answers for no allocation at all, and the rule of the view on demand for each class. */
static void Fixed(void)
{
    struct umd_placement place;
    unsigned long class, set, aperture;

    NEED(UmdBlobAllocCpuVisible(NULL) && !UmdBlobAllocCpuCached(NULL));
    NEED(UmdBlobCpuViewClass(NULL) == BC250_CPU_VIEW_LEGACY);
    NEED(!UmdBlobPlacement(NULL, 1, 2, 1, NULL));
    NEED(!UmdBlobPlacement(NULL, 1, 2, 1, &place) && place.preferred[0] == 1 && !place.preferred[1] && place.supported == 1);
    for (class = 0; class < 8; class++)
        for (set = 0; set < 4; set++)
            for (aperture = 0; aperture < 4; aperture++) {
                const int deferred = class == BC250_CPU_VIEW_UMD_MAPPABLE || class == BC250_CPU_VIEW_LB7A_PLAIN;

                NEED(!Bc250CpuViewOnDemandAllowed(class, 0, set, aperture));
                NEED(Bc250CpuViewOnDemandAllowed(class, 1, set, aperture) == (deferred && aperture && set == aperture));
            }
}

int main(void)
{
    const unsigned int rules = __COUNTER__;
    unsigned long fewest = ~0ul;
    unsigned int i;

    NEED(rules <= RULES_MAX);
    __sanitizer_set_death_callback(Stopped);
    Fixed();
    for (round_now = 0; round_now < ROUNDS; round_now++) {
        Allocation();
        Context();
        Submission();
        Record();
        Surface();
    }
    /* Each rule decided a good number of records, and each kind of accepted record was seen. */
    for (i = 0; i < rules; i++) {
        if (rule_hits[i] < fewest) fewest = rule_hits[i];
        if (rule_hits[i] < 50) {
            printf("FAIL reach: rule %u of the models, in the order of this file, decided %lu records\n", i + 1, rule_hits[i]);
            exit(1);
        }
    }
#define REACHED(count) do { if ((count) < 200) { printf("FAIL reach: %s is %lu\n", #count, (unsigned long)(count)); exit(1); } } while (0)
    for (i = 1; i < 5; i++) REACHED(seen_record[i]);
    for (i = 0; i < 9; i++) if (i != 5 && i != 6) REACHED(seen_surface[i]);
    NEED(seen_surface[5] == 0 && seen_surface[6] == 0);
    for (i = 0; i < sizeof(seen_class) / sizeof(seen_class[0]); i++) if (i != BC250_CPU_VIEW_UMD_MAPPABLE) REACHED(seen_class[i]);
    REACHED(seen_scanout); REACHED(seen_history); REACHED(seen_compute); REACHED(seen_full);
    REACHED(seen_on_demand); REACHED(seen_two_segments);
    REACHED(seen_record_refused); REACHED(seen_foreign); REACHED(seen_nv12); REACHED(seen_surface_refused); REACHED(seen_unread);
    printf("private data: %lu rounds of 5 records; accepted: %lu allocations (%lu scan-out, %lu history), %lu contexts, "
           "%lu submissions, %lu NV12, %lu composed surfaces\n", ROUNDS, seen_alloc, seen_scanout, seen_history,
           seen_context, seen_submit, seen_nv12, seen_surface[0]);
    printf("%u rules of the models, the least used one decided %lu records\n", rules, fewest);
    printf("PASS\n");
    return 0;
}