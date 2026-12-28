/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
/*
 * Bucket A: Core OS / Kernel Primitives (46 symbols, owner: phoenix_os_svc).
 *
 * Enforces stated IRQL and wait contracts (ADR 0021 line 72, ADR 0022):
 *   - kmalloc/kzalloc/kcalloc: PASSIVE_LEVEL (thread-scoped), no wait; kfree: <= DISPATCH_LEVEL (owner header, zero scope).
 *   - memset32/memcpy_fromio/memcpy_toio: <= DIRQL, no wait, zero global scope.
 *   - atomics, bitmaps, dev_printk_, printk_, drm_printf: <= DIRQL, no wait, ZERO global scope.
 *   - ktime_get_boottime_ns, nagi_phx_int_jiffies: PASSIVE_LEVEL; udelay: PASSIVE_LEVEL entry (or <= 50 us total inside PASSIVE-originated spin_lock, never arbitrary DPC).
 *   - mutex_*: PASSIVE_LEVEL (may wait); spin_lock/spin_unlock: PASSIVE_LEVEL entry pair (nested spin_lock and paired spin_unlock run at DISPATCH_LEVEL strictly inside that hold, never arbitrary DPC or DIRQL).
 *   - workitems: schedule_* <= DISPATCH_LEVEL (w->owner, ZERO global scope); cancel_*_sync PASSIVE_LEVEL (drains pending).
 */
#include "nagi_phx_internal.h"

typedef struct NagiPhxAllocHeader {
    NagiPhxAdapter *owner;
    size_t          bytes;
} NagiPhxAllocHeader;

/* ---- Freestanding string helpers (zero CRT import) ---- */
size_t nagi_phx_strlen(const char *s)
{
    const volatile char *p = s;
    size_t n = 0;
    if (!p) {
        return 0;
    }
    while (p[n] != '\0') {
        n++;
    }
    return n;
}

int nagi_phx_strcmp(const char *a, const char *b)
{
    if (!a || !b) {
        return (a == b) ? 0 : (a ? 1 : -1);
    }
    while (*a && (*a == *b)) {
        a++;
        b++;
    }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

int nagi_phx_strncmp(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        unsigned char ca = a ? (unsigned char)a[i] : 0u;
        unsigned char cb = b ? (unsigned char)b[i] : 0u;
        if (ca != cb || ca == 0u) {
            return (int)ca - (int)cb;
        }
    }
    return 0;
}

size_t strlen(const char *s) { return nagi_phx_strlen(s); }
int strcmp(const char *a, const char *b) { return nagi_phx_strcmp(a, b); }
int strncmp(const char *a, const char *b, size_t n) { return nagi_phx_strncmp(a, b, n); }

/* ---- Memory allocation (per-adapter owner header so kfree always frees to exact owner) ---- */
void *nagi_phx_alloc_for(NagiPhxAdapter *a, size_t size, const char *sym)
{
    NagiPhxAllocHeader *hdr;
    size_t total;
    if (!a || a->magic != NAGI_PHX_ADAPTER_MAGIC || !a->ops.alloc_zero) {
        nagi_phx_record_trap(a, sym, NAGI_PHX_ERR_TRAP);
        return NULL;
    }
    if (nagi_phx_require_irql(a, sym, NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return NULL;
    }
    if (size == 0u) {
        size = 16u;
    }
    if (size > (size_t)0x10000000u) {
        return NULL;
    }
    total = sizeof(NagiPhxAllocHeader) + size;
    hdr = (NagiPhxAllocHeader *)a->ops.alloc_zero(a->ops.ctx, total);
    if (!hdr) {
        return NULL;
    }
    hdr->owner = a;
    hdr->bytes = size;
    (void)__atomic_add_fetch(&a->active_allocs, 1u, __ATOMIC_ACQ_REL);
    return (void *)(hdr + 1);
}

static void *phx_alloc_impl(size_t size, const char *sym)
{
    return nagi_phx_alloc_for(nagi_phx_scope_current(), size, sym);
}

void *kmalloc(size_t size, gfp_t flags)
{
    (void)flags;
    return phx_alloc_impl(size, "kmalloc");
}

void *kzalloc(size_t size, gfp_t flags)
{
    (void)flags;
    return phx_alloc_impl(size, "kzalloc");
}

void *kcalloc(size_t n, size_t size, gfp_t flags)
{
    (void)flags;
    if (n != 0u && size > ((size_t)0x10000000u / n)) {
        return NULL; /* checked multiply overflow */
    }
    return phx_alloc_impl(n * size, "kcalloc");
}

void kfree(const void *ptr)
{
    NagiPhxAllocHeader *hdr;
    NagiPhxAdapter *owner;
    if (!ptr) {
        return;
    }
    hdr = ((NagiPhxAllocHeader *)(uintptr_t)ptr) - 1;
    owner = hdr->owner;
    if (!owner || owner->magic != NAGI_PHX_ADAPTER_MAGIC || !owner->ops.free_mem) {
        nagi_phx_record_trap(NULL, "kfree", NAGI_PHX_ERR_TRAP);
        return;
    }
    if (nagi_phx_require_irql(owner, "kfree", NAGI_PHX_IRQL_DISPATCH) != NAGI_PHX_OK) {
        return;
    }
    if (__atomic_load_n(&owner->active_allocs, __ATOMIC_ACQUIRE) > 0u) {
        (void)__atomic_sub_fetch(&owner->active_allocs, 1u, __ATOMIC_ACQ_REL);
    }
    hdr->owner = NULL;
    owner->ops.free_mem(owner->ops.ctx, hdr);
}

void *kvmalloc(size_t size, gfp_t flags)
{
    (void)flags;
    return phx_alloc_impl(size, "kvmalloc");
}

void kvfree(const void *ptr)
{
    kfree(ptr);
}

/* ---- IO memory copy/fill (<= DIRQL, no wait) ---- */
void memset_io(volatile void *s, int c, size_t count)
{
    volatile u8 *dst = (volatile u8 *)s;
    u8 val = (u8)c;
    if (!dst) {
        return;
    }
    for (size_t i = 0u; i < count; i++) {
        dst[i] = val;
    }
}

void memset32(u32 *s, u32 v, size_t count)
{
    if (!s) {
        return;
    }
    for (size_t i = 0; i < count; i++) {
        s[i] = v;
    }
}

void memcpy_fromio(void *to, const volatile void *from, size_t count)
{
    u8 *dst = (u8 *)to;
    const volatile u8 *src = (const volatile u8 *)from;
    if (!dst || !src) {
        return;
    }
    for (size_t i = 0; i < count; i++) {
        dst[i] = src[i];
    }
}

void memcpy_toio(volatile void *to, const void *from, size_t count)
{
    volatile u8 *dst = (volatile u8 *)to;
    const u8 *src = (const u8 *)from;
    if (!dst || !src) {
        return;
    }
    for (size_t i = 0; i < count; i++) {
        dst[i] = src[i];
    }
}

/* ---- Atomics (<= DIRQL, no wait) ---- */
int atomic_read(const atomic_t *v)
{
    return v ? __atomic_load_n(&v->counter, __ATOMIC_ACQUIRE) : 0;
}

void atomic_set(atomic_t *v, int i)
{
    if (v) {
        __atomic_store_n(&v->counter, i, __ATOMIC_RELEASE);
    }
}

void atomic_inc(atomic_t *v)
{
    if (v) {
        (void)__atomic_add_fetch(&v->counter, 1, __ATOMIC_ACQ_REL);
    }
}

void atomic_dec(atomic_t *v)
{
    if (v) {
        (void)__atomic_sub_fetch(&v->counter, 1, __ATOMIC_ACQ_REL);
    }
}

int atomic_dec_and_test(atomic_t *v)
{
    if (!v) {
        return 0;
    }
    return (__atomic_sub_fetch(&v->counter, 1, __ATOMIC_ACQ_REL) == 0) ? 1 : 0;
}

int atomic_fetch_inc(atomic_t *v)
{
    if (!v) {
        return 0;
    }
    return __atomic_fetch_add(&v->counter, 1, __ATOMIC_ACQ_REL);
}

s64 atomic64_read(const atomic64_t *v)
{
    return v ? __atomic_load_n(&v->counter, __ATOMIC_ACQUIRE) : 0;
}

void atomic64_set(atomic64_t *v, s64 i)
{
    if (v) {
        __atomic_store_n(&v->counter, i, __ATOMIC_RELEASE);
    }
}

void atomic64_inc(atomic64_t *v)
{
    if (v) {
        (void)__atomic_add_fetch(&v->counter, 1, __ATOMIC_ACQ_REL);
    }
}

/* ---- Bitmaps (<= DIRQL, no wait, LLP64 32-bit unsigned long safe) ---- */
void set_bit(long nr, volatile unsigned long *addr)
{
    if (!addr || nr < 0) {
        return;
    }
    unsigned long idx = (unsigned long)nr / BITS_PER_LONG;
    unsigned long bit = 1UL << ((unsigned long)nr % BITS_PER_LONG);
    __atomic_fetch_or(&addr[idx], bit, __ATOMIC_ACQ_REL);
}

int test_bit(long nr, const volatile unsigned long *addr)
{
    if (!addr || nr < 0) {
        return 0;
    }
    unsigned long idx = (unsigned long)nr / BITS_PER_LONG;
    unsigned long bit = 1UL << ((unsigned long)nr % BITS_PER_LONG);
    return (addr[idx] & bit) ? 1 : 0;
}

unsigned long find_first_bit(const unsigned long *addr, unsigned long size)
{
    if (!addr) {
        return size;
    }
    for (unsigned long i = 0; i < size; i++) {
        if ((addr[i / BITS_PER_LONG] & (1UL << (i % BITS_PER_LONG))) != 0UL) {
            return i;
        }
    }
    return size;
}

unsigned long find_next_bit(const unsigned long *addr, unsigned long size, unsigned long offset)
{
    if (!addr || offset >= size) {
        return size;
    }
    for (unsigned long i = offset; i < size; i++) {
        if ((addr[i / BITS_PER_LONG] & (1UL << (i % BITS_PER_LONG))) != 0UL) {
            return i;
        }
    }
    return size;
}

void bitmap_zero(unsigned long *dst, unsigned nbits)
{
    if (!dst) {
        return;
    }
    unsigned words = BITS_TO_LONGS(nbits);
    for (unsigned i = 0; i < words; i++) {
        dst[i] = 0UL;
    }
}

int bitmap_empty(const unsigned long *src, unsigned nbits)
{
    if (!src) {
        return 1;
    }
    for (unsigned i = 0; i < nbits; i++) {
        if ((src[i / BITS_PER_LONG] & (1UL << (i % BITS_PER_LONG))) != 0UL) {
            return 0;
        }
    }
    return 1;
}

int bitmap_full(const unsigned long *src, unsigned nbits)
{
    if (!src) {
        return 0;
    }
    for (unsigned i = 0; i < nbits; i++) {
        if ((src[i / BITS_PER_LONG] & (1UL << (i % BITS_PER_LONG))) == 0UL) {
            return 0;
        }
    }
    return 1;
}

bool bitmap_intersects(const unsigned long *src1, const unsigned long *src2, unsigned nbits)
{
    if (!src1 || !src2) {
        return false;
    }
    for (unsigned i = 0; i < nbits; i++) {
        unsigned long mask = 1UL << (i % BITS_PER_LONG);
        unsigned w = i / BITS_PER_LONG;
        if ((src1[w] & src2[w] & mask) != 0UL) {
            return true;
        }
    }
    return false;
}

void bitmap_from_arr32(unsigned long *bitmap, const u32 *buf, unsigned nbits)
{
    if (!bitmap || !buf) {
        return;
    }
    bitmap_zero(bitmap, nbits);
    for (unsigned i = 0; i < nbits; i++) {
        if ((buf[i / 32u] & (1u << (i % 32u))) != 0u) {
            bitmap[i / BITS_PER_LONG] |= (1UL << (i % BITS_PER_LONG));
        }
    }
}

void bitmap_to_arr32(u32 *buf, const unsigned long *bitmap, unsigned nbits)
{
    if (!buf || !bitmap) {
        return;
    }
    unsigned dwords = (nbits + 31u) / 32u;
    for (unsigned d = 0; d < dwords; d++) {
        buf[d] = 0u;
    }
    for (unsigned i = 0; i < nbits; i++) {
        if ((bitmap[i / BITS_PER_LONG] & (1UL << (i % BITS_PER_LONG))) != 0UL) {
            buf[i / 32u] |= (1u << (i % 32u));
        }
    }
}

/* ---- Locks (IRQL checked!) ---- */
void mutex_init(struct mutex *lock)
{
    if (lock) {
        memset(lock, 0, sizeof(*lock));
    }
}

void mutex_destroy(struct mutex *lock)
{
    if (lock) {
        __atomic_store_n((uintptr_t *)&lock->w[0], 0u, __ATOMIC_RELEASE);
    }
}

void nagi_phx_mutex_lock_for(NagiPhxAdapter *a, struct mutex *lock)
{
    bool irql_ok = (nagi_phx_require_irql(a, "mutex_lock", NAGI_PHX_IRQL_PASSIVE) == NAGI_PHX_OK);
    if (!lock) {
        (void)nagi_phx_record_trap(a, "mutex_lock", NAGI_PHX_ERR_INVALID);
        return;
    }
    if (!irql_ok) {
        /* M7: never leave caller unlocked inside a critical section if on_trap returns;
         * acquire non-sleeping if uncontended (or record trap and spin-acquire bounded). */
        uint32_t spins = 0u;
        while (__atomic_exchange_n((uintptr_t *)&lock->w[0], 1u, __ATOMIC_ACQUIRE) != 0u) {
            if (++spins > 10000u) {
                (void)nagi_phx_record_trap(a, "mutex_lock", NAGI_PHX_ERR_BUSY);
                return;
            }
            __asm__ __volatile__("pause" : : : "memory");
        }
        return;
    }
    while (__atomic_exchange_n((uintptr_t *)&lock->w[0], 1u, __ATOMIC_ACQUIRE) != 0u) {
        if (a && a->ops.sleep_ms) {
            a->ops.sleep_ms(a->ops.ctx, 1u);
        } else {
            __asm__ __volatile__("pause" : : : "memory");
        }
    }
}

void nagi_phx_mutex_unlock_for(NagiPhxAdapter *a, struct mutex *lock)
{
    (void)nagi_phx_require_irql(a, "mutex_unlock", NAGI_PHX_IRQL_PASSIVE);
    if (lock) {
        __atomic_store_n((uintptr_t *)&lock->w[0], 0u, __ATOMIC_RELEASE);
    }
}

void mutex_lock(struct mutex *lock)
{
    nagi_phx_mutex_lock_for(nagi_phx_scope_current(), lock);
}

void mutex_unlock(struct mutex *lock)
{
    nagi_phx_mutex_unlock_for(nagi_phx_scope_current(), lock);
}

void spin_lock_init(spinlock_t *lock)
{
    if (lock) {
        void *saved_owner = lock->owner;
        memset(lock, 0, sizeof(*lock));
        lock->owner = saved_owner ? saved_owner : (void *)nagi_phx_scope_current();
    }
}

static NagiPhxAdapter *adapter_from_spinlock(spinlock_t *lock, bool allow_scope)
{
    if (lock && lock->owner) {
        NagiPhxAdapter *a = (NagiPhxAdapter *)lock->owner;
        if (a->magic == NAGI_PHX_ADAPTER_MAGIC) {
            return a;
        }
    }
    return allow_scope ? nagi_phx_scope_current() : NULL;
}

/* Host-backed IRQL-raising spinlocks (never raw atomic busy-spins without IRQL elevation).
 * Spinlock-held poll loops are bounded locally (patch 0002) without mutating adev->usec_timeout. */
void spin_lock(spinlock_t *lock)
{
    NagiPhxAdapter *a = adapter_from_spinlock(lock, true);
    uint32_t prev_irql;
    if (!a || !lock || !a->ops.lock_acquire) {
        (void)nagi_phx_record_trap(a, "spin_lock", NAGI_PHX_ERR_TRAP);
        return;
    }
    prev_irql = nagi_phx_current_irql(a);
    /* PASSIVE entry contract (or nested under an active PASSIVE-originated Phoenix spin_lock):
     * validate active thread-scope ownership and IRQL BEFORE acquiring lock_word so spin_unlock()
     * can never see spinlock_depth == 0 and leak the lock or DISPATCH_LEVEL. */
    if (prev_irql >= NAGI_PHX_IRQL_DIRQL ||
        nagi_phx_scope_current() != a ||
        (prev_irql >= NAGI_PHX_IRQL_DISPATCH && nagi_phx_scope_spinlock_depth(a) == 0u)) {
        (void)nagi_phx_record_trap(a, "spin_lock", NAGI_PHX_ERR_IRQL);
        return;
    }
    {
        uint64_t tok = a->ops.lock_acquire(a->ops.ctx, &lock->lock_word, false);
        lock->owner = a;
        lock->token = tok;
        nagi_phx_scope_spinlock_enter(a, prev_irql);
    }
}

void spin_unlock(spinlock_t *lock)
{
    NagiPhxAdapter *a = adapter_from_spinlock(lock, false);
    uint64_t tok;
    if (!a || !lock || !a->ops.lock_release) {
        (void)nagi_phx_record_trap(a, "spin_unlock", NAGI_PHX_ERR_TRAP);
        return;
    }
    /* Enforce symmetric PASSIVE-originated spin_lock hold contract: refuse DIRQL ISRs,
     * arbitrary DISPATCH_LEVEL DPCs, and post-trap unowned unlock attempts before touching
     * lock->token or calling ops.lock_release. */
    if (nagi_phx_current_irql(a) >= NAGI_PHX_IRQL_DIRQL ||
        nagi_phx_scope_spinlock_depth(a) == 0u) {
        (void)nagi_phx_record_trap(a, "spin_unlock", NAGI_PHX_ERR_IRQL);
        return;
    }
    nagi_phx_scope_spinlock_leave(a);
    tok = lock->token;
    lock->token = 0ULL;
    a->ops.lock_release(a->ops.ctx, &lock->lock_word, tok, false);
}

/* DIRQL-safe interrupt-synchronized spinlock (uses lock->owner directly, ZERO global scope touch). */
unsigned long nagi_phx_spin_lock_irqsave(spinlock_t *lock)
{
    NagiPhxAdapter *a = adapter_from_spinlock(lock, false);
    uint64_t tok;
    if (!a || !lock || !a->ops.lock_acquire) {
        (void)nagi_phx_record_trap(a, "nagi_phx_spin_lock_irqsave", NAGI_PHX_ERR_TRAP);
        return 0UL;
    }
    tok = a->ops.lock_acquire(a->ops.ctx, &lock->lock_word, true);
    lock->token = tok;
    return (unsigned long)tok;
}

void nagi_phx_spin_unlock_irqrestore(spinlock_t *lock, unsigned long flags)
{
    NagiPhxAdapter *a = adapter_from_spinlock(lock, false);
    uint64_t tok;
    (void)flags;
    if (!a || !lock || !a->ops.lock_release) {
        (void)nagi_phx_record_trap(a, "nagi_phx_spin_unlock_irqrestore", NAGI_PHX_ERR_TRAP);
        return;
    }
    tok = lock->token;
    lock->token = 0ULL;
    a->ops.lock_release(a->ops.ctx, &lock->lock_word, tok, true);
}

/* ---- Workitems (host IRQL-raised works_lock + in-flight submission guard, zero UAF/TOCTOU) ---- */
static uint64_t works_lock_acquire(NagiPhxAdapter *a)
{
    return a->ops.lock_acquire(a->ops.ctx, &a->works_lock, false);
}

static void works_lock_release(NagiPhxAdapter *a, uint64_t tok)
{
    a->ops.lock_release(a->ops.ctx, &a->works_lock, tok, false);
}

/* Reap OTHER completed (DONE) workitem slots at PASSIVE_LEVEL before self_slot becomes DONE.
 * Strict DAG (ACTIVE -> DONE): a DONE slot never calls cancel_work_sync, so reaping other DONE
 * slots cannot deadlock, prevents PIO_WORKITEM/arg reuse before host return, and recycles slots
 * across arbitrarily many recurring workitems without exhausting NAGI_PHX_MAX_WORKITEMS. */
static void reap_other_done_slots(NagiPhxAdapter *owner, const NagiPhxWorkItem *self_slot)
{
    uint64_t tok;
    if (!owner || nagi_phx_current_irql(owner) != NAGI_PHX_IRQL_PASSIVE) {
        return;
    }
    tok = works_lock_acquire(owner);
    owner->works_cancelling++;
    works_lock_release(owner, tok);
    for (;;) {
        NagiPhxWorkItem *victim = NULL;
        tok = works_lock_acquire(owner);
        for (uint32_t i = 0u; i < NAGI_PHX_MAX_WORKITEMS; i++) {
            NagiPhxWorkItem *cand = &owner->works[i];
            if (cand != self_slot &&
                cand->state == NAGI_PHX_WORK_DONE &&
                !cand->cancelling && !cand->submit_in_flight) {
                cand->cancelling = true;
                cand->state = NAGI_PHX_WORK_ACTIVE;
                victim = cand;
                break;
            }
        }
        works_lock_release(owner, tok);
        if (!victim) {
            break;
        }
        if (owner->ops.cancel_work_sync) {
            (void)owner->ops.cancel_work_sync(owner->ops.ctx, victim);
        }
        tok = works_lock_acquire(owner);
        victim->key = NULL;
        victim->work = NULL;
        victim->cancelling = false;
        victim->ever_scheduled = false;
        victim->state = NAGI_PHX_WORK_FREE;
        works_lock_release(owner, tok);
    }
    tok = works_lock_acquire(owner);
    if (owner->works_cancelling > 0u) {
        owner->works_cancelling--;
    }
    works_lock_release(owner, tok);
}

static void work_trampoline(void *arg);

/* Caller holds works_lock until the new key and its submission pin are visible. */
static NagiPhxWorkItem *reserve_work_locked(NagiPhxAdapter *a, struct work_struct *w,
                                            bool *prev_ever_scheduled)
{
    for (uint32_t i = 0; i < NAGI_PHX_MAX_WORKITEMS; i++) {
        if (a->works[i].state == NAGI_PHX_WORK_FREE &&
            !a->works[i].cancelling && !a->works[i].submit_in_flight) {
            *prev_ever_scheduled = a->works[i].ever_scheduled;
            a->works[i].owner = a;
            a->works[i].key = (void *)w;
            a->works[i].work = w;
            a->works[i].cancelling = false;
            a->works[i].submit_in_flight = true;
            a->works[i].ever_scheduled = true;
            a->works[i].state = NAGI_PHX_WORK_QUEUED;
            a->works_submitting++;
            a->works[i].retry_delay_ms = 0u;
            return &a->works[i];
        }
    }
    return NULL;
}

static bool submit_reserved_work(NagiPhxAdapter *a, NagiPhxWorkItem *claimed,
                                 bool prev_ever_scheduled, uint32_t delay_ms)
{
    uint64_t tok;
    bool ok;
    ok = a->ops.schedule_work(a->ops.ctx, work_trampoline, claimed, delay_ms);
    tok = works_lock_acquire(a);
    claimed->submit_in_flight = false;
    if (a->works_submitting > 0u) {
        a->works_submitting--;
    }
    if (!ok && !claimed->cancelling) {
        claimed->work = NULL;
        claimed->key = NULL;
        claimed->ever_scheduled = prev_ever_scheduled;
        claimed->state = NAGI_PHX_WORK_FREE;
    }
    works_lock_release(a, tok);
    return ok;
}

static void work_trampoline(void *arg)
{
    NagiPhxWorkItem *slot = (NagiPhxWorkItem *)arg;
    NagiPhxAdapter *owner;
    struct work_struct *w;
    NagiPhxWorkItem *retry = NULL;
    bool previous = false;
    uint32_t delay = 0u;
    uint64_t tok;
    if (!slot || !slot->owner || slot->owner->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return;
    }
    owner = slot->owner;
    tok = works_lock_acquire(owner);
    w = slot->work;
    slot->state = NAGI_PHX_WORK_ACTIVE;
    works_lock_release(owner, tok);

    if (w && w->func) {
        if (nagi_phx_scope_enter(owner) == NAGI_PHX_OK) {
            w->func(w);
            nagi_phx_scope_leave(owner);
        }
    }

    reap_other_done_slots(owner, slot);

    tok = works_lock_acquire(owner);
    /* Mark DONE (not FREE) and preserve slot->key so cancel_work_sync(w) or a later worker's
     * reap_other_done_slots() synchronizes host worker return before this slot arg is reused. */
    if (!slot->cancelling) {
        /* The callback returned. Claim a different slot before cancellation
         * can observe a gap. The old host argument stays pinned until return. */
        delay = slot->retry_delay_ms;
        if (delay && !owner->works_draining) {
            retry = reserve_work_locked(owner, w, &previous);
        }
        slot->work = NULL;
        slot->state = NAGI_PHX_WORK_DONE;
    }
    works_lock_release(owner, tok);
    if (retry) {
        (void)submit_reserved_work(owner, retry, previous, delay);
    }
}

static bool track_work(NagiPhxAdapter *a, struct work_struct *w, uint32_t delay_ms)
{
    NagiPhxWorkItem *claimed = NULL;
    bool prev_ever_scheduled = false;
    uint64_t tok;
    if (!a) {
        (void)nagi_phx_record_trap(NULL, "schedule_work", NAGI_PHX_ERR_TRAP);
        return false;
    }
    if (!w) {
        (void)nagi_phx_record_trap(a, "schedule_work", NAGI_PHX_ERR_INVALID);
        return false;
    }
    if (nagi_phx_require_irql(a, "schedule_work", NAGI_PHX_IRQL_DISPATCH) != NAGI_PHX_OK) {
        return false;
    }
    /* ADR 0022: never silently return true when schedule_work or cancel_work_sync is absent! */
    if (!a->ops.schedule_work || !a->ops.cancel_work_sync) {
        (void)nagi_phx_record_trap(a, "schedule_work", NAGI_PHX_ERR_NOTSUPP);
        return false;
    }
    /* Strictly non-blocking (may_wait = false): never calls cancel_work_sync inside schedule_work
     * and never re-submits a DONE slot arg before its host worker return has been synchronized. */
    tok = works_lock_acquire(a);
    if (a->works_draining) {
        works_lock_release(a, tok);
        return false;
    }
    for (uint32_t i = 0; i < NAGI_PHX_MAX_WORKITEMS; i++) {
        if (a->works[i].state != NAGI_PHX_WORK_FREE && a->works[i].key == (void *)w) {
            if (a->works[i].state != NAGI_PHX_WORK_DONE ||
                a->works[i].cancelling || a->works[i].submit_in_flight) {
                /* Only the unified VCN idle check asks to run again when
                 * its fence is still pending. Keep the active key visible. */
                NagiPhxWorkItem *slot = &a->works[i];
                if (delay_ms && w == &a->adev.vcn.inst[0].idle_work.work &&
                    slot->state == NAGI_PHX_WORK_ACTIVE && !slot->cancelling &&
                    !slot->retry_delay_ms) {
                    slot->retry_delay_ms = delay_ms;
                    works_lock_release(a, tok);
                    return true;
                }
                works_lock_release(a, tok);
                return false; /* already queued, running, submitting, or cancelling */
            }
        }
    }
    claimed = reserve_work_locked(a, w, &prev_ever_scheduled);
    works_lock_release(a, tok);
    return claimed && submit_reserved_work(a, claimed, prev_ever_scheduled, delay_ms);
}

static bool cancel_work_common(NagiPhxAdapter *a, struct work_struct *w, const char *sym)
{
    bool was_pending = false;
    uint32_t saved_depth = 0u;
    uint64_t tok;
    if (!a) {
        (void)nagi_phx_record_trap(NULL, sym, NAGI_PHX_ERR_TRAP);
        return false;
    }
    if (!w) {
        (void)nagi_phx_record_trap(a, sym, NAGI_PHX_ERR_INVALID);
        return false;
    }
    if (nagi_phx_require_irql(a, sym, NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return false;
    }
    /* Pin adapter against adapter_destroy/drain_all_works for the entire duration of cancel_work_common,
     * including while waiting on another thread's concurrent cancel (eliminates UAF on teardown). */
    tok = works_lock_acquire(a);
    a->works_cancelling++;
    works_lock_release(a, tok);

    /* Claim and synchronize EVERY matching QUEUED, ACTIVE, or DONE slot until none remain. */
    for (;;) {
        bool already_cancelling = false;
        NagiPhxWorkItem *found_slot = NULL;
        tok = works_lock_acquire(a);
        for (uint32_t i = 0; i < NAGI_PHX_MAX_WORKITEMS; i++) {
            if (a->works[i].state != NAGI_PHX_WORK_FREE && a->works[i].key == (void *)w) {
                if (a->works[i].cancelling) {
                    already_cancelling = true;
                } else {
                    if (a->works[i].state == NAGI_PHX_WORK_QUEUED) {
                        was_pending = true;
                    }
                    found_slot = &a->works[i];
                    a->works[i].cancelling = true;
                    a->works[i].state = NAGI_PHX_WORK_ACTIVE;
                }
                break;
            }
        }
        works_lock_release(a, tok);
        if (already_cancelling) {
            saved_depth = nagi_phx_scope_release_if_held(a);
            if (a->ops.sleep_ms) {
                a->ops.sleep_ms(a->ops.ctx, 1u);
            } else {
                __asm__ __volatile__("pause" : : : "memory");
            }
            if (saved_depth > 0u) {
                nagi_phx_scope_reenter_count(a, saved_depth);
            }
            continue;
        }
        if (!found_slot) {
            break;
        }
        /* Wait for any in-flight schedule_work() submission on this slot to finish (eliminates TOCTOU). */
        for (;;) {
            bool in_flight;
            tok = works_lock_acquire(a);
            in_flight = found_slot->submit_in_flight;
            works_lock_release(a, tok);
            if (!in_flight) {
                break;
            }
            if (a->ops.sleep_ms) {
                a->ops.sleep_ms(a->ops.ctx, 1u);
            } else {
                __asm__ __volatile__("pause" : : : "memory");
            }
        }
        if (a->ops.cancel_work_sync) {
            saved_depth = nagi_phx_scope_release_if_held(a);
            if (a->ops.cancel_work_sync(a->ops.ctx, found_slot)) {
                was_pending = true;
            }
            if (saved_depth > 0u) {
                nagi_phx_scope_reenter_count(a, saved_depth);
            }
        }
        tok = works_lock_acquire(a);
        found_slot->key = NULL;
        found_slot->work = NULL;
        found_slot->cancelling = false;
        found_slot->ever_scheduled = false;
        found_slot->state = NAGI_PHX_WORK_FREE;
        works_lock_release(a, tok);
    }

    tok = works_lock_acquire(a);
    if (a->works_cancelling > 0u) {
        a->works_cancelling--;
    }
    works_lock_release(a, tok);
    return was_pending;
}

void nagi_phx_reopen_works(NagiPhxAdapter *a)
{
    uint64_t tok;
    if (!a || a->magic != NAGI_PHX_ADAPTER_MAGIC ||
        !a->ops.lock_acquire || !a->ops.lock_release) {
        return;
    }
    tok = works_lock_acquire(a);
    a->works_draining = false;
    works_lock_release(a, tok);
}

void nagi_phx_drain_all_works(NagiPhxAdapter *a)
{
    uint64_t tok;
    if (!a || a->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return;
    }
    /* Block new submissions and wait for any in-flight schedule_work() calls before cancelling. */
    tok = works_lock_acquire(a);
    a->works_draining = true;
    works_lock_release(a, tok);
    for (;;) {
        uint32_t inflight;
        tok = works_lock_acquire(a);
        inflight = a->works_submitting;
        works_lock_release(a, tok);
        if (inflight == 0u) {
            break;
        }
        if (a->ops.sleep_ms) {
            a->ops.sleep_ms(a->ops.ctx, 1u);
        } else {
            __asm__ __volatile__("pause" : : : "memory");
        }
    }
    /* Cancel EVERY slot that was ever scheduled (including DONE slots whose worker may still be
     * returning from work_trampoline/ops.lock_release), guaranteeing zero UAF on adapter_destroy. */
    for (uint32_t i = 0; i < NAGI_PHX_MAX_WORKITEMS; i++) {
        for (;;) {
            NagiPhxWorkItem *slot = NULL;
            bool wait_cancel = false;
            tok = works_lock_acquire(a);
            if (a->works[i].ever_scheduled || a->works[i].state != NAGI_PHX_WORK_FREE) {
                if (a->works[i].cancelling) {
                    wait_cancel = true;
                } else {
                    a->works[i].cancelling = true;
                    a->works[i].state = NAGI_PHX_WORK_ACTIVE;
                    a->works_cancelling++;
                    slot = &a->works[i];
                }
            }
            works_lock_release(a, tok);
            if (wait_cancel) {
                if (a->ops.sleep_ms) {
                    a->ops.sleep_ms(a->ops.ctx, 1u);
                } else {
                    __asm__ __volatile__("pause" : : : "memory");
                }
                continue;
            }
            if (slot) {
                if (a->ops.cancel_work_sync) {
                    uint32_t saved_depth = nagi_phx_scope_release_if_held(a);
                    (void)a->ops.cancel_work_sync(a->ops.ctx, slot);
                    if (saved_depth > 0u) {
                        nagi_phx_scope_reenter_count(a, saved_depth);
                    }
                }
                tok = works_lock_acquire(a);
                slot->key = NULL;
                slot->work = NULL;
                slot->cancelling = false;
                slot->ever_scheduled = false;
                slot->state = NAGI_PHX_WORK_FREE;
                if (a->works_cancelling > 0u) {
                    a->works_cancelling--;
                }
                works_lock_release(a, tok);
            }
            break;
        }
    }
    /* Wait for any concurrent cancel_work_common() threads to finish before adapter_destroy frees memory. */
    for (;;) {
        uint32_t cancelling;
        tok = works_lock_acquire(a);
        cancelling = a->works_cancelling;
        works_lock_release(a, tok);
        if (cancelling == 0u) {
            break;
        }
        if (a->ops.sleep_ms) {
            a->ops.sleep_ms(a->ops.ctx, 1u);
        } else {
            __asm__ __volatile__("pause" : : : "memory");
        }
    }
}

static NagiPhxAdapter *adapter_from_work(const struct work_struct *w, bool allow_scope)
{
    if (w && w->owner) {
        NagiPhxAdapter *a = (NagiPhxAdapter *)w->owner;
        if (a->magic == NAGI_PHX_ADAPTER_MAGIC) {
            return a;
        }
    }
    return allow_scope ? nagi_phx_scope_current() : NULL;
}

bool schedule_work(struct work_struct *work)
{
    /* DPC-safe (<= DISPATCH_LEVEL, ZERO thread-scope dependency): resolves adapter via work->owner. */
    return track_work(adapter_from_work(work, false), work, 0u);
}

bool schedule_delayed_work(struct delayed_work *dwork, unsigned long delay)
{
    if (!dwork) {
        return false;
    }
    return track_work(adapter_from_work(&dwork->work, false), &dwork->work, (uint32_t)delay);
}

bool cancel_work_sync(struct work_struct *work)
{
    return cancel_work_common(adapter_from_work(work, true), work, "cancel_work_sync");
}

bool cancel_delayed_work_sync(struct delayed_work *dwork)
{
    if (!dwork) {
        return false;
    }
    return cancel_work_common(adapter_from_work(&dwork->work, true), &dwork->work, "cancel_delayed_work_sync");
}

static void check_workitem_noop(struct work_struct *w)
{
    (void)w;
}

int nagi_phx_check_workitem_reclaim(NagiPhxAdapter *adapter, uint32_t iterations)
{
    struct work_struct w;
    uint32_t before_traps;
    int rc = NAGI_PHX_OK;
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC || iterations == 0u) {
        return NAGI_PHX_ERR_INVALID;
    }
    rc = nagi_phx_require_irql(adapter, "nagi_phx_check_workitem_reclaim", NAGI_PHX_IRQL_PASSIVE);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    before_traps = __atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE);
    rc = nagi_phx_scope_enter(adapter);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    memset(&w, 0, sizeof(w));
    w.func = check_workitem_noop;
    w.owner = adapter;
    /* Phase 1: schedule + cancel_work_sync each iteration (verifies reclaim + async cancel). */
    for (uint32_t i = 0u; i < iterations; i++) {
        if (!schedule_work(&w)) {
            rc = (__atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE) != before_traps)
                     ? __atomic_load_n(&adapter->last_error, __ATOMIC_ACQUIRE)
                     : NAGI_PHX_ERR_NOMEM;
            break;
        }
        /* Always synchronize & reclaim stack workitem before next iteration or return (zero stack UAF). */
        (void)cancel_work_sync(&w);
    }
    /* Phase 2: recurring re-queue of the same work_struct WITHOUT intermediate cancel_work_sync.
     * On synchronous hosts this proves DONE -> QUEUED single-slot reuse (> 32 iterations on 32 slots);
     * on asynchronous deferred hosts the second schedule_work deduplicates cleanly (returns false). */
    if (rc == NAGI_PHX_OK) {
        for (uint32_t i = 0u; i < iterations; i++) {
            bool queued = schedule_work(&w);
            if (!queued && i == 0u) {
                rc = (__atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE) != before_traps)
                         ? __atomic_load_n(&adapter->last_error, __ATOMIC_ACQUIRE)
                         : NAGI_PHX_ERR_NOMEM;
                break;
            }
        }
    }
    (void)cancel_work_sync(&w);
    nagi_phx_scope_leave(adapter);
    if (__atomic_load_n(&adapter->trap_count, __ATOMIC_ACQUIRE) != before_traps) {
        return __atomic_load_n(&adapter->last_error, __ATOMIC_ACQUIRE);
    }
    return rc;
}

/* ---- Calibrated host time & delays ---- */
u64 ktime_get_boottime_ns(void)
{
    NagiPhxAdapter *a = nagi_phx_scope_current();
    if (nagi_phx_require_irql(a, "ktime_get_boottime_ns", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return 0ULL;
    }
    if (!a || !a->ops.monotonic_ns) {
        (void)nagi_phx_record_trap(a, "ktime_get_boottime_ns", NAGI_PHX_ERR_NOTSUPP);
        return 0ULL;
    }
    return a->ops.monotonic_ns(a->ops.ctx);
}

unsigned long nagi_phx_int_jiffies(void)
{
    u64 ns = ktime_get_boottime_ns();
    return (unsigned long)(ns / 1000000ULL);
}

unsigned long msecs_to_jiffies(unsigned m)
{
    return (unsigned long)m;
}

void udelay(unsigned long usecs)
{
    NagiPhxAdapter *a = nagi_phx_scope_current();
    uint32_t irql = nagi_phx_current_irql(a);
    if (!a || irql >= NAGI_PHX_IRQL_DIRQL) {
        (void)nagi_phx_record_trap(a, "udelay", NAGI_PHX_ERR_IRQL);
        return;
    }
    if (irql >= NAGI_PHX_IRQL_DISPATCH) {
        if (usecs > 50UL || !nagi_phx_scope_account_dispatch_stall((uint32_t)usecs)) {
            (void)nagi_phx_record_trap(a, "udelay", NAGI_PHX_ERR_IRQL);
            return;
        }
        if (!a->ops.stall_us) {
            (void)nagi_phx_record_trap(a, "udelay", NAGI_PHX_ERR_NOTSUPP);
            return;
        }
        a->ops.stall_us(a->ops.ctx, (uint32_t)usecs);
        return;
    }
    /* PASSIVE_LEVEL: strictly non-waiting (matches catalog may_wait=false) while
     * honoring WDK KeStallExecutionProcessor <= 50 us per call. */
    if (!a->ops.stall_us) {
        (void)nagi_phx_record_trap(a, "udelay", NAGI_PHX_ERR_NOTSUPP);
        return;
    }
    while (usecs > 0UL) {
        uint32_t chunk = (usecs > 50UL) ? 50u : (uint32_t)usecs;
        a->ops.stall_us(a->ops.ctx, chunk);
        usecs -= chunk;
    }
}

void mdelay(unsigned long msecs)
{
    /* WDK forbids > 50 us KeStallExecutionProcessor: mdelay is PASSIVE-only and sleeps when sleep_ms exists. */
    NagiPhxAdapter *a = nagi_phx_scope_current();
    if (nagi_phx_require_irql(a, "mdelay", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return;
    }
    if (a->ops.sleep_ms) {
        a->ops.sleep_ms(a->ops.ctx, (uint32_t)msecs);
        return;
    }
    if (!a->ops.stall_us) {
        (void)nagi_phx_record_trap(a, "mdelay", NAGI_PHX_ERR_NOTSUPP);
        return;
    }
    for (unsigned long i = 0; i < msecs; i++) {
        for (uint32_t slice = 0u; slice < 20u; slice++) {
            a->ops.stall_us(a->ops.ctx, 50u);
        }
    }
}

void msleep(unsigned msecs)
{
    NagiPhxAdapter *a = nagi_phx_scope_current();
    if (nagi_phx_require_irql(a, "msleep", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return;
    }
    if (!a || !a->ops.sleep_ms) {
        (void)nagi_phx_record_trap(a, "msleep", NAGI_PHX_ERR_NOTSUPP);
        return;
    }
    a->ops.sleep_ms(a->ops.ctx, msecs);
}

void usleep_range(unsigned long min_us, unsigned long max_us)
{
    NagiPhxAdapter *a = nagi_phx_scope_current();
    (void)max_us;
    if (nagi_phx_require_irql(a, "usleep_range", NAGI_PHX_IRQL_PASSIVE) != NAGI_PHX_OK) {
        return;
    }
    if (!a || !a->ops.sleep_ms) {
        (void)nagi_phx_record_trap(a, "usleep_range", NAGI_PHX_ERR_NOTSUPP);
        return;
    }
    /* Overflow-safe ceiling division for 32-bit unsigned long on LLP64. */
    uint32_t ms = (uint32_t)((min_us / 1000UL) + ((min_us % 1000UL) ? 1UL : 0UL));
    a->ops.sleep_ms(a->ops.ctx, ms ? ms : 1u);
}

/* ---- Bounded logging (<= DIRQL, no secrets, stateless ratelimit, ZERO global scope) ---- */
void printk_(const char *fmt, ...)
{
    /* No device/adapter parameter in Linux printk: never touch g_phx_scope at DIRQL. */
    (void)fmt;
}

void dev_printk_(const char *lvl, const void *dev, const char *fmt, ...)
{
    /* adev->dev points directly to NagiPhxAdapter (set in adapter_create): zero global scope lookup! */
    NagiPhxAdapter *a = NULL;
    uint32_t level = (lvl && lvl[0] == 'e') ? 3u : (lvl && lvl[0] == 'w') ? 2u : 1u;
    char buf[128];
    va_list ap;
    if (dev) {
        const NagiPhxAdapter *cand = (const NagiPhxAdapter *)dev;
        if (cand->magic == NAGI_PHX_ADAPTER_MAGIC) {
            a = (NagiPhxAdapter *)(uintptr_t)dev;
        }
    }
    if (!a || !fmt) {
        return;
    }
    va_start(ap, fmt);
    (void)vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    nagi_phx_log(a, level, buf);
}

void drm_printf(struct drm_printer *p, const char *fmt, ...)
{
    /* No device/adapter parameter in drm_printf: never touch g_phx_scope at DIRQL. */
    (void)p;
    (void)fmt;
}

/* Bounded freestanding vsnprintf/snprintf/sprintf (no CRT dependency; respects full caller size, M7). */
int vsnprintf(char *buf, size_t size, const char *fmt, va_list ap)
{
    size_t pos = 0u;
    size_t total = 0u;
    if (!fmt) {
        if (buf && size > 0u) {
            buf[0] = '\0';
        }
        return 0;
    }
    if (buf && size > 0u) {
        buf[0] = '\0';
    }
    for (const char *p = fmt; *p; p++) {
        if (*p == '%' && p[1] != '\0') {
            bool is_long = false;
            bool is_longlong = false;
            bool is_size_t = false;
            bool is_short = false;
            bool is_char = false;
            bool has_prec = false;
            size_t prec = 0u;
            p++;
            /* Skip optional flags/width digits (e.g. %08x, %-16s). */
            while (*p == '0' || *p == '-' || *p == '+' || *p == ' ' || *p == '#' ||
                   (*p >= '1' && *p <= '9')) {
                p++;
            }
            /* Parse optional precision (e.g. %.8s). */
            if (*p == '.') {
                has_prec = true;
                p++;
                while (*p >= '0' && *p <= '9') {
                    if (prec < 4096u) {
                        prec = prec * 10u + (size_t)(*p - '0');
                    }
                    p++;
                }
            }
            if (*p == 'l') {
                is_long = true;
                p++;
                if (*p == 'l') {
                    is_longlong = true;
                    p++;
                }
            } else if (*p == 'z') {
                is_size_t = true;
                p++;
            } else if (*p == 'h') {
                p++;
                if (*p == 'h') {
                    is_char = true;
                    p++;
                } else {
                    is_short = true;
                }
            }
            if (*p == 's') {
                const char *s = va_arg(ap, const char *);
                size_t emitted = 0u;
                if (!s) {
                    s = "";
                }
                while (*s && (!has_prec || emitted < prec)) {
                    if (buf && size > 0u && (pos + 1u) < size) {
                        buf[pos++] = *s;
                    }
                    total++;
                    emitted++;
                    s++;
                }
            } else if (*p == 'c') {
                char ch = (char)va_arg(ap, int);
                if (buf && size > 0u && (pos + 1u) < size) {
                    buf[pos++] = ch;
                }
                total++;
            } else if (*p == 'd' || *p == 'i' || *p == 'u') {
                uint64_t uval;
                if (*p == 'd' || *p == 'i') {
                    int64_t sval = is_longlong ? va_arg(ap, long long)
                                               : (is_size_t ? (int64_t)va_arg(ap, ssize_t)
                                                            : (is_long ? (int64_t)va_arg(ap, long)
                                                                       : (int64_t)va_arg(ap, int)));
                    if (is_char) {
                        sval = (int8_t)sval;
                    } else if (is_short) {
                        sval = (int16_t)sval;
                    }
                    if (sval < 0) {
                        if (buf && size > 0u && (pos + 1u) < size) {
                            buf[pos++] = '-';
                        }
                        total++;
                        uval = (uint64_t)(-(sval + 1)) + 1ULL;
                    } else {
                        uval = (uint64_t)sval;
                    }
                } else {
                    uval = is_longlong ? va_arg(ap, unsigned long long)
                                       : (is_size_t ? (uint64_t)va_arg(ap, size_t)
                                                    : (is_long ? (uint64_t)va_arg(ap, unsigned long)
                                                               : (uint64_t)va_arg(ap, unsigned int)));
                    if (is_char) {
                        uval &= 0xFFULL;
                    } else if (is_short) {
                        uval &= 0xFFFFULL;
                    }
                }
                char rev[24];
                size_t n = 0u;
                if (uval == 0ULL) {
                    rev[n++] = '0';
                } else {
                    while (uval > 0ULL && n < sizeof(rev)) {
                        rev[n++] = (char)('0' + (uval % 10ULL));
                        uval /= 10ULL;
                    }
                }
                while (n > 0u) {
                    if (buf && size > 0u && (pos + 1u) < size) {
                        buf[pos++] = rev[n - 1u];
                    }
                    n--;
                    total++;
                }
            } else if (*p == 'x' || *p == 'X' || *p == 'p') {
                uint64_t uval;
                const char *hex;
                if (*p == 'p') {
                    uval = (uint64_t)(uintptr_t)va_arg(ap, void *);
                    hex = "0123456789abcdef";
                    if (buf && size > 0u && (pos + 1u) < size) buf[pos++] = '0';
                    total++;
                    if (buf && size > 0u && (pos + 1u) < size) buf[pos++] = 'x';
                    total++;
                } else {
                    uval = is_longlong ? va_arg(ap, unsigned long long)
                                       : (is_size_t ? (uint64_t)va_arg(ap, size_t)
                                                    : (is_long ? (uint64_t)va_arg(ap, unsigned long)
                                                               : (uint64_t)va_arg(ap, unsigned int)));
                    if (is_char) {
                        uval &= 0xFFULL;
                    } else if (is_short) {
                        uval &= 0xFFFFULL;
                    }
                    hex = (*p == 'X') ? "0123456789ABCDEF" : "0123456789abcdef";
                }
                char rev[24];
                size_t n = 0u;
                if (uval == 0ULL) {
                    rev[n++] = '0';
                } else {
                    while (uval > 0ULL && n < sizeof(rev)) {
                        rev[n++] = hex[uval & 0xFu];
                        uval >>= 4;
                    }
                }
                while (n > 0u) {
                    if (buf && size > 0u && (pos + 1u) < size) {
                        buf[pos++] = rev[n - 1u];
                    }
                    n--;
                    total++;
                }
            } else if (*p == '%') {
                if (buf && size > 0u && (pos + 1u) < size) {
                    buf[pos++] = '%';
                }
                total++;
            } else {
                /* Fail closed on unknown format specifier so va_arg never desyncs. */
                break;
            }
        } else {
            if (buf && size > 0u && (pos + 1u) < size) {
                buf[pos++] = *p;
            }
            total++;
        }
    }
    if (buf && size > 0u) {
        buf[pos] = '\0';
    }
    return (int)total;
}

int snprintf(char *buf, size_t size, const char *fmt, ...)
{
    va_list ap;
    int ret;
    va_start(ap, fmt);
    ret = vsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return ret;
}

int sprintf(char *buf, const char *fmt, ...)
{
    enum { PHX_SPRINTF_CAP = 16u };
    va_list ap;
    int ret;
    if (!buf || !fmt) {
        return 0;
    }
    va_start(ap, fmt);
    ret = vsnprintf(buf, PHX_SPRINTF_CAP, fmt, ap);
    va_end(ap);
    return (ret < (int)(PHX_SPRINTF_CAP - 1u)) ? ret : (int)(PHX_SPRINTF_CAP - 1u);
}

int printk_ratelimit(void)
{
    return 1;
}

int __ratelimit(struct ratelimit_state *rs)
{
    /* Deliberately stateless so smu_cmn.c static _rs never mutates across adapters (ADR 0022). */
    (void)rs;
    return 1;
}

/* Public negative-test boundary helper for IRQL guard verification. */
int nagi_phx_check_sleep_irql(NagiPhxAdapter *adapter, uint32_t msec)
{
    int rc;
    if (!adapter || adapter->magic != NAGI_PHX_ADAPTER_MAGIC) {
        return NAGI_PHX_ERR_INVALID;
    }
    adapter->trapped = false;
    adapter->last_error = NAGI_PHX_OK;
    rc = nagi_phx_require_irql(adapter, "msleep", NAGI_PHX_IRQL_PASSIVE);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    rc = nagi_phx_scope_enter(adapter);
    if (rc != NAGI_PHX_OK) {
        return rc;
    }
    msleep(msec);
    nagi_phx_scope_leave(adapter);
    return adapter->trapped ? adapter->last_error : NAGI_PHX_OK;
}
