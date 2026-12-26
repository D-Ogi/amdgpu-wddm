/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
/* Clean-room compatibility declarations for the isolated Phoenix MIT library (ADR 0022).
 * Written from documented kernel interfaces; zero files or code from Linux include/linux/. */

/* ---- types ---- */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef uint8_t u8, __u8; typedef uint16_t u16, __u16, __le16, __be16;
typedef uint32_t u32, __u32, __le32, __be32, uint, gfp_t, fmode_t, vm_fault_t, umode_t_;
typedef uint64_t u64, __u64, __le64, __be64, dma_addr_t, phys_addr_t, resource_size_t, sector_t;
typedef int8_t s8, __s8; typedef int16_t s16, __s16; typedef int32_t s32, __s32, pid_t;
typedef int64_t s64, __s64, loff_t, ktime_t; typedef unsigned short umode_t; typedef unsigned long ulong;
typedef size_t size_t_; typedef long long ssize_t;
typedef unsigned short ushort; typedef unsigned char uchar;
#ifndef NULL
#define NULL ((void *)0)
#endif
typedef __builtin_va_list va_list;
#define va_start __builtin_va_start
#define va_end __builtin_va_end
#define va_arg __builtin_va_arg
typedef struct { u8 b[16]; } guid_t, uuid_t;
typedef u32 __poll_t; typedef u32 dev_t; typedef struct { u64 pgprot; } pgprot_t;

/* ---- compiler ---- */
#define __packed __attribute__((packed))
#define __aligned(x) __attribute__((aligned(x)))
#define __maybe_unused __attribute__((unused))
#define __always_unused __attribute__((unused))
#define __must_check
#define __printf(a, b)
#define __iomem
#define __user
#define __rcu
#define __force
#define __init
#define __exit
#define __read_mostly
#define __ro_after_init
#define __counted_by(x)
#define __counted_by_le(x)
#define __counted_by_ptr(x)
#define __free(x)
#define __cold
#define noinline __attribute__((noinline))
#define noinline_for_stack noinline
#define __always_inline inline __attribute__((always_inline))
#define fallthrough __attribute__((fallthrough))
#define likely(x) (x)
#define unlikely(x) (x)
#define barrier() __asm__ __volatile__("" : : : "memory")
#define READ_ONCE(x) (*(const volatile typeof(x) *)&(x))
#define WRITE_ONCE(x, v) (*(volatile typeof(x) *)&(x) = (v))
#define typeof __typeof__
#define asm __asm__
#define offsetof(t, m) __builtin_offsetof(t, m)
#define sizeof_field(t, m) sizeof(((t *)0)->m)
#define offsetofend(t, m) (offsetof(t, m) + sizeof_field(t, m))
#define container_of(p, t, m) ((t *)((char *)(p) - offsetof(t, m)))
#define container_of_const container_of
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define BUILD_BUG_ON(c) ((void)sizeof(char[1 - 2 * !!(c)]))
#define BUILD_BUG_ON_MSG(c, m) _Static_assert(!(c), m)
#define static_assert(c, ...) _Static_assert(c, #c)
#define __stringify_1(x...) #x
#define __stringify(x...) __stringify_1(x)
#define DECLARE_FLEX_ARRAY(t, n) struct { struct { } e_##n; t n[]; }
#define __DECLARE_FLEX_ARRAY DECLARE_FLEX_ARRAY
#define struct_group(name, ...) union { struct { __VA_ARGS__ }; struct { __VA_ARGS__ } name; }
#define EXPORT_SYMBOL(x)
#define EXPORT_SYMBOL_GPL(x)
#define MODULE_FIRMWARE(x)
#define MODULE_PARM_DESC(x, y)
#define MODULE_LICENSE(x)
#define MODULE_IMPORT_NS(x)
#define module_param_named(...)
#define THIS_MODULE ((struct module *)0)
#define IS_ENABLED(x) 0
#define IS_REACHABLE(x) 0
#define IS_ERR(p) ((unsigned long long)(p) >= (unsigned long long)-4095)
#define IS_ERR_OR_NULL(p) (!(p) || IS_ERR(p))
#define PTR_ERR(p) ((long)(long long)(p))
#define ERR_PTR(e) ((void *)(long long)(e))
#define ERR_CAST(p) ((void *)(p))
#define PTR_ERR_OR_ZERO(p) (IS_ERR(p) ? PTR_ERR(p) : 0)

/* ---- errno ---- */
enum { EPERM = 1, ENOENT = 2, EIO = 5, ENXIO = 6, E2BIG = 7, EAGAIN = 11, ENOMEM = 12, EACCES = 13, EFAULT = 14, EBUSY = 16,
       EEXIST = 17, ENODEV = 19, EINVAL = 22, ENOTTY = 25, EFBIG = 27, ENOSPC = 28, EROFS = 30, EPIPE = 32, EDOM = 33, ERANGE = 34, EDEADLK = 35, ENODATA = 61, ETIME = 62, EPROTO = 71, EBADMSG = 74,
       EOVERFLOW = 75, EMSGSIZE = 90, EOPNOTSUPP = 95, ENOBUFS = 105, ETIMEDOUT = 110, EHWPOISON = 133, ERESTARTSYS = 512, ENOTSUPP = 524, EPROBE_DEFER = 517, ECANCELED = 125, ESRCH = 3, EINTR = 4, ENOSYS = 38, ENOLINK = 67, EREMOTEIO = 121, EINPROGRESS = 115, EALREADY = 114, ENOTRECOVERABLE = 131 };

/* ---- arithmetic ---- */
#define BITS_PER_LONG 32            /* LLP64: a Linux kernel has 64 here. See the report. */
#define BITS_PER_LONG_LONG 64
#define BITS_PER_BYTE 8
#define BITS_PER_TYPE(t) (sizeof(t) * 8)
#define BITS_TO_LONGS(n) (((n) + BITS_PER_LONG - 1) / BITS_PER_LONG)
#define DECLARE_BITMAP(n, b) unsigned long n[BITS_TO_LONGS(b)]
#define BIT(n) (1UL << (n))
#define BIT_ULL(n) (1ULL << (n))
#define BIT_MASK(n) (1UL << ((n) % BITS_PER_LONG))
#define BIT_WORD(n) ((n) / BITS_PER_LONG)
#define GENMASK(h, l) ((~0UL << (l)) & (~0UL >> (BITS_PER_LONG - 1 - (h))))
#define GENMASK_ULL(h, l) ((~0ULL << (l)) & (~0ULL >> (63 - (h))))
#define GENMASK_U32(h, l) ((~0U << (l)) & (~0U >> (31 - (h))))
#define FIELD_PREP(m, v) (((typeof(m))(v) << __builtin_ctzll(m)) & (m))
#define FIELD_GET(m, v) ((typeof(m))(((v) & (m)) >> __builtin_ctzll(m)))
#define lower_32_bits(n) ((u32)((n) & 0xffffffff))
#define upper_32_bits(n) ((u32)(((u64)(n)) >> 32))
#define lower_16_bits(n) ((u16)((n) & 0xffff))
#define upper_16_bits(n) ((u16)((n) >> 16))
#define min(a, b) ({ typeof(a) _a = (a); typeof(b) _b = (b); _a < _b ? _a : _b; })
#define max(a, b) ({ typeof(a) _a = (a); typeof(b) _b = (b); _a > _b ? _a : _b; })
#define min_t(t, a, b) ({ t _a = (a); t _b = (b); _a < _b ? _a : _b; })
#define max_t(t, a, b) ({ t _a = (a); t _b = (b); _a > _b ? _a : _b; })
#define min3(a, b, c) min(min(a, b), c)
#define max3(a, b, c) max(max(a, b), c)
#define clamp(v, l, h) min(max(v, l), h)
#define clamp_t(t, v, l, h) min_t(t, max_t(t, v, l), h)
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define swap(a, b) do { typeof(a) _t = (a); (a) = (b); (b) = _t; } while (0)
#define check_add_overflow(a, b, d) __builtin_add_overflow((a), (b), (d))
#define abs(x) ({ typeof(x) _x = (x); _x < 0 ? -_x : _x; })
#define ALIGN(x, a) (((x) + ((typeof(x))(a) - 1)) & ~((typeof(x))(a) - 1))
#define ALIGN_DOWN(x, a) ((x) & ~((typeof(x))(a) - 1))
#define PTR_ALIGN(p, a) ((typeof(p))ALIGN((uintptr_t)(p), (a)))
#define IS_ALIGNED(x, a) (((x) & ((typeof(x))(a) - 1)) == 0)
#define round_up(x, y) ((((x) - 1) | ((typeof(x))((y) - 1))) + 1)
#define round_down(x, y) ((x) & ~((typeof(x))((y) - 1)))
#define roundup(x, y) ((((x) + ((y) - 1)) / (y)) * (y))
#define rounddown(x, y) ((x) - ((x) % (y)))
#define DIV_ROUND_UP(n, d) (((n) + (d) - 1) / (d))
#define DIV_ROUND_UP_ULL(n, d) DIV_ROUND_UP((u64)(n), d)
#define DIV_ROUND_CLOSEST(n, d) (((n) + (d) / 2) / (d))
#define DIV_ROUND_CLOSEST_ULL(n, d) DIV_ROUND_CLOSEST((u64)(n), d)
#define DIV64_U64_ROUND_UP(n, d) DIV_ROUND_UP((u64)(n), (u64)(d))
#define do_div(n, b) ({ u32 _r = (u32)((n) % (b)); (n) /= (b); _r; })
static inline u64 div_u64(u64 a, u32 b) { return a / b; }
static inline u64 div_u64_rem(u64 a, u32 b, u32 *r) { *r = (u32)(a % b); return a / b; }
static inline u64 div64_u64(u64 a, u64 b) { return a / b; }
static inline u64 div64_u64_rem(u64 a, u64 b, u64 *r) { *r = a % b; return a / b; }
static inline s64 div_s64(s64 a, s32 b) { return a / b; }
static inline s64 div64_s64(s64 a, s64 b) { return a / b; }
static inline u64 mul_u32_u32(u32 a, u32 b) { return (u64)a * b; }
#define hweight8(x) __builtin_popcount((u8)(x))
#define hweight16(x) __builtin_popcount((u16)(x))
#define hweight32(x) __builtin_popcount((u32)(x))
#define hweight64(x) __builtin_popcountll(x)
#define hweight_long(x) __builtin_popcountl(x)
static inline int fls(u32 x) { return x ? 32 - __builtin_clz(x) : 0; }
static inline int fls64(u64 x) { return x ? 64 - __builtin_clzll(x) : 0; }
static inline int ffs(int x) { return __builtin_ffs(x); }
static inline int ffz_(unsigned long x) { return __builtin_ctzl(~x); }
#define ffz ffz_
#define __ffs(x) __builtin_ctzl(x)
#define __ffs64(x) __builtin_ctzll(x)
#define __fls(x) (BITS_PER_LONG - 1 - __builtin_clzl(x))
static inline int ilog2(u64 x) { return 63 - __builtin_clzll(x); }
static inline int order_base_2(u64 x) { return x > 1 ? 64 - __builtin_clzll(x - 1) : 0; }
static inline u64 roundup_pow_of_two(u64 x) { return 1ULL << order_base_2(x); }
static inline u64 rounddown_pow_of_two(u64 x) { return 1ULL << ilog2(x); }
static inline bool is_power_of_2(u64 x) { return x && !(x & (x - 1)); }
static inline u32 sign_extend32(u32 v, int i) { u8 s = 31 - i; return (u32)((s32)(v << s) >> s); }
#define cpu_to_le16(x) (x)
#define cpu_to_le32(x) (x)
#define cpu_to_le64(x) (x)
#define le16_to_cpu(x) (x)
#define le32_to_cpu(x) (x)
#define le64_to_cpu(x) (x)
#define cpu_to_be16(x) __builtin_bswap16(x)
#define cpu_to_be32(x) __builtin_bswap32(x)
#define cpu_to_be64(x) __builtin_bswap64(x)
#define be16_to_cpu(x) __builtin_bswap16(x)
#define be32_to_cpu(x) __builtin_bswap32(x)
#define be64_to_cpu(x) __builtin_bswap64(x)
#define le32_to_cpup(p) (*(p))
#define le16_to_cpup(p) (*(p))
#define swab32 __builtin_bswap32
#define swab16 __builtin_bswap16
#define U8_MAX 0xff
#define U16_MAX 0xffff
#define U32_MAX 0xffffffffu
#define U64_MAX 0xffffffffffffffffull
#define S64_MAX 0x7fffffffffffffffll
#define S32_MAX 0x7fffffff
#define INT_MAX 0x7fffffff
#define INT_MIN (-INT_MAX - 1)
#define UINT_MAX 0xffffffffu
#define LONG_MAX 0x7fffffffL
#define ULONG_MAX 0xffffffffUL
#define UINT64_MAX U64_MAX
#define UINT32_MAX U32_MAX
#define UINT8_MAX U8_MAX
#define UINT16_MAX U16_MAX
#define SIZE_MAX U64_MAX
#define SZ_1 1
#define SZ_64 64
#define SZ_256 256
#define SZ_1K 0x400
#define SZ_2K 0x800
#define SZ_4K 0x1000
#define SZ_8K 0x2000
#define SZ_16K 0x4000
#define SZ_32K 0x8000
#define SZ_64K 0x10000
#define SZ_128K 0x20000
#define SZ_256K 0x40000
#define SZ_512K 0x80000
#define SZ_1M 0x100000
#define SZ_2M 0x200000
#define SZ_4M 0x400000
#define SZ_8M 0x800000
#define SZ_16M 0x1000000
#define SZ_32M 0x2000000
#define SZ_64M 0x4000000
#define SZ_128M 0x8000000
#define SZ_256M 0x10000000
#define SZ_512M 0x20000000
#define SZ_1G 0x40000000
#define SZ_2G 0x80000000
#define SZ_4G 0x100000000ull
#define PAGE_SHIFT 12
#define PAGE_SIZE (1UL << PAGE_SHIFT)
#define PAGE_MASK (~(PAGE_SIZE - 1))
#define PAGE_ALIGN(x) ALIGN(x, PAGE_SIZE)
#define PFN_UP(x) (((x) + PAGE_SIZE - 1) >> PAGE_SHIFT)
#define PFN_DOWN(x) ((x) >> PAGE_SHIFT)
#define PFN_PHYS(x) ((phys_addr_t)(x) << PAGE_SHIFT)
#define HZ 1000
#define NSEC_PER_SEC 1000000000L
#define NSEC_PER_MSEC 1000000L
#define USEC_PER_SEC 1000000L
#define USEC_PER_MSEC 1000L
#define MSEC_PER_SEC 1000L
#define TASK_COMM_LEN 16
#define NAME_MAX 255
#define PATH_MAX 4096
#define MAX_JIFFY_OFFSET ((LONG_MAX >> 1) - 1)
#define MAX_SCHEDULE_TIMEOUT LONG_MAX
#define CONFIG_X86_64 1
#define CONFIG_X86 1
#define CONFIG_DRM_AMD_DC 1
#define CONFIG_DRM_AMD_DC_FP 1

/* ---- synchronisation and time: Windows has a direct counterpart ---- */
typedef struct { int counter; } atomic_t; typedef struct { s64 counter; } atomic64_t; typedef struct { int c; } refcount_t;
typedef struct { long counter; } atomic_long_t;
int atomic_read(const atomic_t *); void atomic_set(atomic_t *, int); void atomic_inc(atomic_t *); void atomic_dec(atomic_t *);
int atomic_inc_return(atomic_t *); int atomic_dec_return(atomic_t *); int atomic_dec_and_test(atomic_t *); int atomic_add_return(int, atomic_t *);
void atomic_add(int, atomic_t *); void atomic_sub(int, atomic_t *); int atomic_cmpxchg(atomic_t *, int, int); int atomic_xchg(atomic_t *, int); int atomic_inc_not_zero(atomic_t *);
bool atomic_try_cmpxchg(atomic_t *, int *, int);
s64 atomic64_read(const atomic64_t *); void atomic64_set(atomic64_t *, s64); s64 atomic64_inc_return(atomic64_t *); void atomic64_inc(atomic64_t *); void atomic64_add(s64, atomic64_t *); void atomic64_sub(s64, atomic64_t *); s64 atomic64_xchg(atomic64_t *, s64); s64 atomic64_cmpxchg(atomic64_t *, s64, s64); s64 atomic64_add_return(s64, atomic64_t *); void atomic64_dec(atomic64_t *);
#define ATOMIC_INIT(v) { (v) }
struct kref { refcount_t refcount; }; void kref_init(struct kref *); void kref_get(struct kref *); int kref_put(struct kref *, void (*)(struct kref *)); unsigned kref_read(const struct kref *); int kref_get_unless_zero(struct kref *);
struct mutex { void *w[8]; }; struct rw_semaphore { void *w[8]; }; typedef struct { uint32_t lock_word; uint32_t pad; uint64_t token; void *owner; } spinlock_t; typedef spinlock_t raw_spinlock_t, rwlock_t, seqlock_t; typedef struct { u32 s; } seqcount_t; struct lockdep_map { int x; }; struct lock_class_key { int x; };
struct semaphore { void *w[4]; };
void mutex_init(struct mutex *); void mutex_destroy(struct mutex *); void mutex_lock(struct mutex *); void mutex_unlock(struct mutex *); int mutex_trylock(struct mutex *); int mutex_is_locked(struct mutex *); int mutex_lock_interruptible(struct mutex *);
void init_rwsem(struct rw_semaphore *); void down_read(struct rw_semaphore *); void up_read(struct rw_semaphore *); void down_write(struct rw_semaphore *); void up_write(struct rw_semaphore *); int down_read_trylock(struct rw_semaphore *); int down_write_trylock(struct rw_semaphore *);
void spin_lock_init(spinlock_t *); void spin_lock(spinlock_t *); void spin_unlock(spinlock_t *); void spin_lock_irq(spinlock_t *); void spin_unlock_irq(spinlock_t *); void spin_lock_bh(spinlock_t *); void spin_unlock_bh(spinlock_t *);
unsigned long nagi_phx_spin_lock_irqsave(spinlock_t *l);
void nagi_phx_spin_unlock_irqrestore(spinlock_t *l, unsigned long f);
#define spin_lock_irqsave(l, f) do { (f) = nagi_phx_spin_lock_irqsave(l); } while (0)
#define spin_unlock_irqrestore(l, f) nagi_phx_spin_unlock_irqrestore((l), (f))
#define DEFINE_MUTEX(n) struct mutex n
#define DEFINE_SPINLOCK(n) spinlock_t n
#define lockdep_assert_held(x) ((void)0)
#define lockdep_assert_held_write(x) ((void)0)
#define guard(x) (void)
#define scoped_guard(...) if (1)
struct list_head { struct list_head *next, *prev; }; struct hlist_node { struct hlist_node *next, **pprev; }; struct hlist_head { struct hlist_node *first; }; struct llist_head { void *first; }; struct llist_node { void *next; };
#define LIST_HEAD_INIT(n) { &(n), &(n) }
#define LIST_HEAD(n) struct list_head n = LIST_HEAD_INIT(n)
void INIT_LIST_HEAD(struct list_head *); void list_add(struct list_head *, struct list_head *); void list_add_tail(struct list_head *, struct list_head *); void list_del(struct list_head *); void list_del_init(struct list_head *); int list_empty(const struct list_head *); void list_move(struct list_head *, struct list_head *); void list_move_tail(struct list_head *, struct list_head *); void list_splice(const struct list_head *, struct list_head *); void list_splice_init(struct list_head *, struct list_head *); int list_is_singular(const struct list_head *); int list_is_last(const struct list_head *, const struct list_head *);
#define list_entry container_of
#define list_first_entry(p, t, m) list_entry((p)->next, t, m)
#define list_last_entry(p, t, m) list_entry((p)->prev, t, m)
#define list_first_entry_or_null(p, t, m) (list_empty(p) ? NULL : list_first_entry(p, t, m))
#define list_next_entry(p, m) list_entry((p)->m.next, typeof(*(p)), m)
#define list_for_each(p, h) for (p = (h)->next; p != (h); p = p->next)
#define list_for_each_safe(p, n, h) for (p = (h)->next, n = p->next; p != (h); p = n, n = p->next)
#define list_for_each_entry(p, h, m) for (p = list_first_entry(h, typeof(*p), m); &p->m != (h); p = list_next_entry(p, m))
#define list_for_each_entry_reverse(p, h, m) for (p = list_last_entry(h, typeof(*p), m); &p->m != (h); p = list_entry(p->m.prev, typeof(*p), m))
#define list_for_each_entry_safe(p, n, h, m) for (p = list_first_entry(h, typeof(*p), m), n = list_next_entry(p, m); &p->m != (h); p = n, n = list_next_entry(n, m))
#define list_for_each_entry_continue_reverse(p, h, m) for (p = list_entry(p->m.prev, typeof(*p), m); &p->m != (h); p = list_entry(p->m.prev, typeof(*p), m))
#define DECLARE_HASHTABLE(n, b) struct hlist_head n[1 << (b)]
void set_bit(long, volatile unsigned long *); void clear_bit(long, volatile unsigned long *); int test_bit(long, const volatile unsigned long *); int test_and_set_bit(long, volatile unsigned long *); int test_and_clear_bit(long, volatile unsigned long *); void __set_bit(long, volatile unsigned long *); void __clear_bit(long, volatile unsigned long *);
void bitmap_zero(unsigned long *, unsigned); void bitmap_fill(unsigned long *, unsigned); void bitmap_copy(unsigned long *, const unsigned long *, unsigned); int bitmap_weight(const unsigned long *, unsigned); void bitmap_or(unsigned long *, const unsigned long *, const unsigned long *, unsigned); int bitmap_empty(const unsigned long *, unsigned); void bitmap_xor(unsigned long *, const unsigned long *, const unsigned long *, unsigned); unsigned long find_first_bit(const unsigned long *, unsigned long); unsigned long find_next_bit(const unsigned long *, unsigned long, unsigned long); unsigned long find_first_zero_bit(const unsigned long *, unsigned long); void bitmap_from_u64(unsigned long *, u64); void bitmap_to_arr32(u32 *, const unsigned long *, unsigned); void bitmap_from_arr32(unsigned long *, const u32 *, unsigned); void bitmap_andnot(unsigned long *, const unsigned long *, const unsigned long *, unsigned); void bitmap_and(unsigned long *, const unsigned long *, const unsigned long *, unsigned); bool bitmap_equal(const unsigned long *, const unsigned long *, unsigned); void bitmap_set(unsigned long *, unsigned, unsigned); void bitmap_clear(unsigned long *, unsigned, unsigned); int bitmap_full(const unsigned long *, unsigned);
#define for_each_set_bit(b, a, s) for ((b) = find_first_bit(a, s); (b) < (s); (b) = find_next_bit(a, s, (b) + 1))
void udelay(unsigned long); void mdelay(unsigned long); void msleep(unsigned); void usleep_range(unsigned long, unsigned long); void ndelay(unsigned long); void cpu_relax(void); void fsleep(unsigned long); void cond_resched(void); void schedule(void);
unsigned long nagi_phx_int_jiffies(void);
#define jiffies (nagi_phx_int_jiffies())
unsigned long msecs_to_jiffies(unsigned); unsigned long usecs_to_jiffies(unsigned); unsigned jiffies_to_msecs(unsigned long); unsigned jiffies_to_usecs(unsigned long); u64 nsecs_to_jiffies(u64); u64 get_jiffies_64(void);
#define time_after(a, b) ((long)((b) - (a)) < 0)
#define time_before(a, b) time_after(b, a)
#define time_after_eq(a, b) ((long)((a) - (b)) >= 0)
ktime_t ktime_get(void); u64 ktime_get_ns(void); s64 ktime_to_ns(ktime_t); s64 ktime_to_us(ktime_t); s64 ktime_to_ms(ktime_t); ktime_t ktime_sub(ktime_t, ktime_t); ktime_t ktime_add(ktime_t, ktime_t); ktime_t ktime_add_us(ktime_t, u64); ktime_t ktime_get_real(void); s64 ktime_us_delta(ktime_t, ktime_t); s64 ktime_ms_delta(ktime_t, ktime_t); ktime_t ktime_set(s64, unsigned long); u64 ktime_get_raw_ns(void); int ktime_compare(ktime_t, ktime_t); u64 ktime_get_real_seconds(void); ktime_t ktime_get_raw(void); u64 ktime_get_boottime_ns(void); u64 rdtsc_ordered(void); s64 ktime_get_seconds(void);
typedef struct { spinlock_t lock; struct list_head head; } wait_queue_head_t; struct completion { u32 done; wait_queue_head_t w; };
void init_waitqueue_head(wait_queue_head_t *); void wake_up(wait_queue_head_t *); void wake_up_all(wait_queue_head_t *); void init_completion(struct completion *); void complete(struct completion *); void complete_all(struct completion *); unsigned long wait_for_completion_timeout(struct completion *, unsigned long); void reinit_completion(struct completion *); void wait_for_completion(struct completion *);
struct work_struct { void (*func)(struct work_struct *); struct list_head e; void *owner; }; struct timer_list { void *w[4]; void (*function)(struct timer_list *); unsigned long expires; }; struct delayed_work { struct work_struct work; struct timer_list timer; }; struct workqueue_struct; struct hrtimer { void *w[8]; }; struct tasklet_struct { int x; }; struct kthread_work { void *w[4]; }; struct kthread_worker; struct irq_work { void *w[4]; };
typedef void (*work_func_t)(struct work_struct *);
#define INIT_WORK(w, f) ((w)->func = (f))
#define INIT_DELAYED_WORK(w, f) ((w)->work.func = (f))
bool schedule_work(struct work_struct *); bool schedule_delayed_work(struct delayed_work *, unsigned long); bool mod_delayed_work(struct workqueue_struct *, struct delayed_work *, unsigned long); bool cancel_delayed_work_sync(struct delayed_work *); bool cancel_delayed_work(struct delayed_work *); bool cancel_work_sync(struct work_struct *); bool flush_work(struct work_struct *); bool flush_delayed_work(struct delayed_work *); bool queue_work(struct workqueue_struct *, struct work_struct *); bool queue_delayed_work(struct workqueue_struct *, struct delayed_work *, unsigned long); void flush_workqueue(struct workqueue_struct *); struct workqueue_struct *alloc_workqueue(const char *, unsigned, int, ...); void destroy_workqueue(struct workqueue_struct *); struct workqueue_struct *alloc_ordered_workqueue(const char *, unsigned, ...); struct workqueue_struct *create_singlethread_workqueue(const char *);
extern struct workqueue_struct *system_wq, *system_unbound_wq, *system_highpri_wq, *system_dfl_wq, *system_percpu_wq;
#define mb()  __asm__ __volatile__("mfence" : : : "memory")
#define rmb() __asm__ __volatile__("lfence" : : : "memory")
#define wmb() __asm__ __volatile__("sfence" : : : "memory")
#define smp_mb()  __asm__ __volatile__("mfence" : : : "memory")
#define smp_rmb() barrier()
#define smp_wmb() barrier()
#define smp_load_acquire(p) __atomic_load_n((p), __ATOMIC_ACQUIRE)
#define smp_store_release(p, v) __atomic_store_n((p), (v), __ATOMIC_RELEASE)
#define cmpxchg(p, o, n) __sync_val_compare_and_swap(p, o, n)
#define cmpxchg64 cmpxchg
#define xchg(p, v) __sync_lock_test_and_set(p, v)
#define in_interrupt() 0
#define in_task() 1
#define preemptible() 1
#define might_sleep() ((void)0)
#define preempt_disable() ((void)0)
#define preempt_enable() ((void)0)
#define rcu_read_lock() ((void)0)
#define rcu_read_unlock() ((void)0)
#define rcu_dereference(p) (p)
#define rcu_assign_pointer(p, v) ((p) = (v))
#define local_irq_save(f) ((f) = 0)
#define local_irq_restore(f) ((void)(f))
struct rcu_head { void *w[2]; }; struct srcu_struct { int x; };

/* ---- memory ---- */
#define GFP_KERNEL 1u
#define GFP_ATOMIC 2u
#define GFP_NOWAIT 4u
#define GFP_NOFS 8u
#define __GFP_ZERO 16u
#define __GFP_NOWARN 32u
void *kmalloc(size_t, gfp_t); void *kzalloc(size_t, gfp_t); void *kcalloc(size_t, size_t, gfp_t); void *kmalloc_array(size_t, size_t, gfp_t); void *krealloc(const void *, size_t, gfp_t); void kfree(const void *); void *kvmalloc(size_t, gfp_t); void *kvzalloc(size_t, gfp_t); void *kvcalloc(size_t, size_t, gfp_t); void kvfree(const void *); void *vmalloc(size_t); void *vzalloc(size_t); void vfree(const void *); void *kmemdup(const void *, size_t, gfp_t); char *kstrdup(const char *, gfp_t); char *kasprintf(gfp_t, const char *, ...); void *kvmalloc_array(size_t, size_t, gfp_t); void *kmemdup_array(const void *, size_t, size_t, gfp_t); void *devm_kzalloc(void *, size_t, gfp_t);
#define kzalloc_obj(x, ...) ((typeof(x) *)kzalloc(sizeof(x), GFP_KERNEL))
#define kmalloc_obj(x, ...) ((typeof(x) *)kmalloc(sizeof(x), GFP_KERNEL))
#define kzalloc_objs(x, n, ...) ((typeof(x) *)kcalloc(n, sizeof(x), GFP_KERNEL))
#define kmalloc_objs(x, n, ...) ((typeof(x) *)kcalloc(n, sizeof(x), GFP_KERNEL))
#define kvzalloc_obj(x, ...) ((typeof(x) *)kvzalloc(sizeof(x), GFP_KERNEL))
#define kvzalloc_objs(x, n, ...) ((typeof(x) *)kvcalloc(n, sizeof(x), GFP_KERNEL))
#define kvmalloc_objs(x, n, ...) ((typeof(x) *)kvcalloc(n, sizeof(x), GFP_KERNEL))
#define kzalloc_flex(x, m, n, ...) ((typeof(x) *)kzalloc(sizeof(x) + sizeof((x).m[0]) * (n), GFP_KERNEL))
#define struct_size(p, m, n) (sizeof(*(p)) + sizeof((p)->m[0]) * (n))
#define array_size(a, b) ((size_t)(a) * (b))
#define flex_array_size(p, m, n) (sizeof((p)->m[0]) * (n))
void *memset(void *, int, size_t); void *memcpy(void *, const void *, size_t); void *memmove(void *, const void *, size_t); int memcmp(const void *, const void *, size_t); void memset_io(volatile void *, int, size_t); void memcpy_toio(volatile void *, const void *, size_t); void memcpy_fromio(void *, const volatile void *, size_t); void memset32(u32 *, u32, size_t); void memset64(u64 *, u64, size_t); void *memchr_inv(const void *, int, size_t);
size_t strlen(const char *); int strcmp(const char *, const char *); int strncmp(const char *, const char *, size_t); char *strcpy(char *, const char *); char *strncpy(char *, const char *, size_t); char *strstr(const char *, const char *); char *strchr(const char *, int); ssize_t strscpy(char *, const char *, ...); char *strcat(char *, const char *); char *strsep(char **, const char *); char *strrchr(const char *, int); size_t strnlen(const char *, size_t); char *strim(char *); char *skip_spaces(const char *); int strcasecmp(const char *, const char *); int sysfs_streq(const char *, const char *); size_t strlcat(char *, const char *, size_t);
int snprintf(char *, size_t, const char *, ...); int scnprintf(char *, size_t, const char *, ...); int sprintf(char *, const char *, ...); int vsnprintf(char *, size_t, const char *, va_list); int sysfs_emit(char *, const char *, ...); int sysfs_emit_at(char *, int, const char *, ...); int kstrtol(const char *, unsigned, long *); int kstrtoul(const char *, unsigned, unsigned long *); int kstrtouint(const char *, unsigned, unsigned *); int kstrtoint(const char *, unsigned, int *); int kstrtoull(const char *, unsigned, u64 *); int kstrtobool(const char *, bool *); int kstrtou32(const char *, unsigned, u32 *); int kstrtou8(const char *, unsigned, u8 *); int kstrtou64(const char *, unsigned, u64 *); int kstrtos64(const char *, unsigned, s64 *); int kstrtou16(const char *, unsigned, u16 *); int sscanf(const char *, const char *, ...);
unsigned readl(const volatile void *); u64 readq(const volatile void *); void writel(u32, volatile void *); void writeq(u64, volatile void *); void writeb(u8, volatile void *); u8 readb(const volatile void *); u16 readw(const volatile void *); void writew(u16, volatile void *); void *ioremap(phys_addr_t, size_t); void iounmap(volatile void *); void *ioremap_wc(phys_addr_t, size_t); void outl(u32, unsigned long); u32 inl(unsigned long);
struct page; struct sg_table { void *sgl; unsigned nents, orig_nents; }; struct scatterlist; struct vm_area_struct; struct vm_fault; struct mm_struct; struct task_struct { char comm[16]; pid_t pid, tgid; struct task_struct *group_leader; struct mm_struct *mm; }; extern struct task_struct *current; struct file { void *private_data; }; struct inode; struct seq_file; struct dentry; struct bus_type; struct module; struct cred;
struct vm_operations_struct; struct file_operations { struct module *owner; void *open, *read, *write, *llseek, *release, *unlocked_ioctl, *mmap, *poll; }; struct poll_table_struct; struct dma_buf; struct dma_buf_attachment; struct dma_buf_ops; struct iosys_map { union { void *vaddr_iomem; void *vaddr; }; bool is_iomem; };
u64 virt_to_phys(const volatile void *); struct page *virt_to_page(const void *); u64 page_to_phys(struct page *); unsigned long page_to_pfn(struct page *); struct page *alloc_page(gfp_t); void __free_page(struct page *);
/* ---- device ---- */
struct list_head; struct kset; struct kobj_type; struct kobject { const char *name; struct kobject *parent; struct kset *kset; void *sd; const struct kobj_type *ktype; struct list_head entry; }; struct attribute { const char *name; umode_t mode; }; struct attribute_group { const char *name; struct attribute **attrs; const void *bin_attrs; void *is_visible, *is_bin_visible; }; struct bin_attribute { struct attribute attr; size_t size; void *read, *write, *mmap, *private; }; struct kset { struct kobject kobj; }; struct kobj_type; struct kobj_attribute { struct attribute attr; };
struct device { struct kobject kobj; struct device *parent; void *driver_data; void *type; struct bus_type *bus; }; struct device_attribute { struct attribute attr; ssize_t (*show)(struct device *, struct device_attribute *, char *); ssize_t (*store)(struct device *, struct device_attribute *, const char *, size_t); }; struct device_driver; struct class; struct device_node; struct fwnode_handle; struct cdev { int x; }; struct miscdevice;
struct resource { u64 start, end; unsigned long flags; const char *name; };
struct pci_bus { unsigned number; struct pci_bus *parent; struct pci_dev *self; }; struct pci_dev { struct device dev; struct pci_bus *bus; unsigned devfn; u16 vendor, device, subsystem_vendor, subsystem_device; u8 revision; unsigned irq; bool is_virtfn; struct resource resource[7]; int saved_config_space; u32 cfg_size; void *sysdata; unsigned int current_state; bool pasid_enabled; bool msi_enabled, msix_enabled; int tlb_flush_err; int rlc_safe_mode_err; int gfxoff_ctrl_err; int mes_fw_ver_err; int vcn_dpm_err; bool gfxhub_gart_enabled; struct mutex mes_ring_mutex; }; struct pci_device_id; struct pci_driver; struct pci_saved_state; typedef unsigned pci_channel_state_t; typedef unsigned pci_ers_result_t; typedef struct { int event; } pm_message_t; struct dev_pm_ops; struct dev_pm_domain { int x[4]; }; typedef u32 pci_power_t; enum pci_bus_speed { PCI_SPEED_UNKNOWN = 0xff }; enum pcie_link_width { PCIE_LNK_WIDTH_UNKNOWN = 0xff };
#define to_pci_dev(d) container_of(d, struct pci_dev, dev)
int pci_read_config_dword(const struct pci_dev *, int, u32 *); int pci_write_config_dword(const struct pci_dev *, int, u32); int pci_read_config_word(const struct pci_dev *, int, u16 *); int pci_read_config_byte(const struct pci_dev *, int, u8 *); void pci_set_master(struct pci_dev *); void pci_clear_master(struct pci_dev *); int pci_save_state(struct pci_dev *); void pci_restore_state(struct pci_dev *); int pcie_capability_read_word(struct pci_dev *, int, u16 *); void pci_disable_device(struct pci_dev *); int pci_enable_device(struct pci_dev *); bool pci_device_is_present(struct pci_dev *); u64 pci_resource_start_(struct pci_dev *, int); u64 pci_resource_len_(struct pci_dev *, int); struct pci_dev *pci_upstream_bridge(struct pci_dev *); int pcie_get_speed_cap(struct pci_dev *); int pcie_get_width_cap(struct pci_dev *); int pcie_capability_clear_and_set_word(struct pci_dev *, int, u16, u16); int pcie_capability_write_word(struct pci_dev *, int, u16); bool pcie_aspm_enabled(struct pci_dev *); bool pci_is_thunderbolt_attached(struct pci_dev *); int pci_find_ext_capability(struct pci_dev *, int); struct pci_dev *pci_get_domain_bus_and_slot(int, unsigned, unsigned); void pci_dev_put(struct pci_dev *); int pci_domain_nr(struct pci_bus *); int pci_dev_id(struct pci_dev *); int pcie_capability_set_word(struct pci_dev *, int, u16); int pcie_capability_clear_word(struct pci_dev *, int, u16); bool pci_is_root_bus(struct pci_bus *); struct pci_dev *pcie_find_root_port(struct pci_dev *); int pci_pcie_type(struct pci_dev *); 
#define pci_resource_start pci_resource_start_
#define pci_resource_len pci_resource_len_
#define PCI_DEVFN(s, f) (((s) << 3) | (f))
#define PCI_SLOT(d) ((d) >> 3)
#define PCI_FUNC(d) ((d) & 7)
struct firmware { size_t size; const u8 *data; void *priv; }; int request_firmware(const struct firmware **, const char *, struct device *); void release_firmware(const struct firmware *); int firmware_request_nowarn(const struct firmware **, const char *, struct device *);
struct notifier_block { void *notifier_call; void *next; int priority; }; struct mmu_interval_notifier { void *w[8]; }; struct mmu_notifier_range; struct hmm_range; struct mmu_notifier { int x; };
struct rb_node { void *w[3]; }; struct rb_root { struct rb_node *rb_node; }; struct rb_root_cached { struct rb_root rb_root; struct rb_node *rb_leftmost; }; struct xarray { void *w[2]; }; struct idr { void *w[4]; }; struct ida { void *w[2]; }; struct interval_tree_node { struct rb_node rb; unsigned long start, last; }; struct kfifo { void *w[4]; }; struct radix_tree_root { void *w[2]; };
#define DEFINE_XARRAY_FLAGS(n, f) struct xarray n
#define DEFINE_XARRAY(n) struct xarray n
#define DEFINE_IDA(n) struct ida n
#define DECLARE_KFIFO(n, t, s) struct { t buf[s]; unsigned in, out; } n
#define DECLARE_KFIFO_PTR(n, t) struct { t *buf; unsigned in, out; } n
void *xa_load(struct xarray *, unsigned long); void *xa_store(struct xarray *, unsigned long, void *, gfp_t); void *xa_erase(struct xarray *, unsigned long); void xa_init(struct xarray *); void xa_init_flags(struct xarray *, gfp_t); void xa_destroy(struct xarray *); int xa_err(void *);
#define xa_for_each(x, i, e) for ((i) = 0, (e) = xa_load(x, i); (e); (i)++, (e) = xa_load(x, i))
#define xa_lock(x) ((void)0)
#define xa_unlock(x) ((void)0)
#define xa_lock_irqsave(x, f) ((f) = 0)
#define xa_unlock_irqrestore(x, f) ((void)(f))
struct i2c_msg { u16 addr, flags, len; u8 *buf; }; struct i2c_algorithm; struct i2c_adapter { struct device dev; void *algo_data; const struct i2c_algorithm *algo; char name[48]; struct module *owner; int nr, retries, timeout; const void *quirks; }; struct i2c_algo_bit_data { void *w[16]; }; struct i2c_client;
struct irq_domain; struct irq_chip; struct irq_desc; typedef int irqreturn_t; enum { IRQ_NONE, IRQ_HANDLED };
struct dma_fence_ops { const char *(*get_driver_name)(void *); const char *(*get_timeline_name)(void *); }; struct dma_fence { spinlock_t *lock; const struct dma_fence_ops *ops; u64 context, seqno; unsigned long flags; struct kref refcount; int error; struct rcu_head rcu; struct list_head cb_list; ktime_t timestamp; }; struct dma_fence_cb { struct list_head node; void *func; }; struct dma_fence_array; struct dma_fence_chain; struct dma_fence_work;
void dma_fence_put(struct dma_fence *); struct dma_fence *dma_fence_get(struct dma_fence *); long dma_fence_wait_timeout(struct dma_fence *, bool, long); long dma_fence_wait(struct dma_fence *, bool); int dma_fence_signal(struct dma_fence *); bool dma_fence_is_signaled(struct dma_fence *); void dma_fence_set_error(struct dma_fence *, int); int dma_fence_get_status(struct dma_fence *); struct dma_fence *dma_fence_get_rcu(struct dma_fence *);
struct ww_acquire_ctx { void *w[8]; }; struct ww_mutex { struct mutex base; void *ctx; }; struct ww_class; struct ww_acquire_ctx; struct mempolicy; struct dma_resv { struct ww_mutex lock; void *fences; }; struct dma_resv_iter; int dma_resv_reserve_fences(struct dma_resv *, unsigned); enum dma_resv_usage { DMA_RESV_USAGE_KERNEL, DMA_RESV_USAGE_WRITE, DMA_RESV_USAGE_READ, DMA_RESV_USAGE_BOOKKEEP }; void dma_resv_add_fence(struct dma_resv *, struct dma_fence *, enum dma_resv_usage);
void dev_printk_(const char *lvl, const void *dev, const char *fmt, ...); void printk_(const char *fmt, ...);
#define dev_err(d, f, ...) dev_printk_("e", d, f, ##__VA_ARGS__)
#define dev_warn(d, f, ...) dev_printk_("w", d, f, ##__VA_ARGS__)
#define dev_info(d, f, ...) dev_printk_("i", d, f, ##__VA_ARGS__)
#define dev_dbg(d, f, ...) dev_printk_("d", d, f, ##__VA_ARGS__)
#define dev_notice dev_info
#define dev_crit dev_err
#define dev_emerg dev_err
#define dev_alert dev_err
#define dev_err_ratelimited dev_err
#define dev_warn_ratelimited dev_warn
#define dev_info_ratelimited dev_info
#define dev_dbg_ratelimited dev_dbg
#define dev_warn_once dev_warn
#define dev_info_once dev_info
#define dev_err_once dev_err
#define dev_WARN_ONCE(d, c, ...) (!!(c))
#define dev_level_once(...) ((void)0)
#define pr_err(f, ...) printk_(f, ##__VA_ARGS__)
#define pr_warn pr_err
#define pr_info pr_err
#define pr_debug pr_err
#define pr_warn_once pr_err
#define pr_err_once pr_err
#define pr_notice pr_err
#define pr_cont pr_err
#define pr_err_ratelimited pr_err
#define pr_warn_ratelimited pr_err
#define pr_info_ratelimited pr_err
#define pr_debug_ratelimited pr_err
#define printk pr_err
#define printk_ratelimited pr_err
#define KERN_ERR ""
#define KERN_INFO ""
#define KERN_CONT ""
#define KERN_DEBUG ""
#define KERN_WARNING ""
#define KERN_NOTICE ""
#define dump_stack() ((void)0)
#define WARN_ON(c) (!!(c))
#define WARN_ON_ONCE(c) (!!(c))
#define WARN(c, ...) (!!(c))
#define WARN_ONCE(c, ...) (!!(c))
#define BUG_ON(c) do { if (c) __builtin_trap(); } while (0)
#define BUG() __builtin_trap()
#define hexdump(...) ((void)0)
#define dev_name(d) ("gpu")
#define print_hex_dump(...) ((void)0)
#define DEFINE_RATELIMIT_STATE(n, i, b) struct ratelimit_state n
struct ratelimit_state { int x; }; int __ratelimit(struct ratelimit_state *);
u32 get_random_u32(void); void get_random_bytes(void *, size_t); u32 crc32_le_(u32, const u8 *, size_t); int num_online_cpus(void); int num_possible_cpus(void); int smp_processor_id(void); u64 rdtsc(void); void pm_runtime_mark_last_busy(struct device *); int pm_runtime_get_sync(struct device *); int pm_runtime_put_autosuspend(struct device *); int pm_runtime_get_if_active(struct device *); int pm_runtime_resume_and_get(struct device *);
int device_create_file(struct device *, const struct device_attribute *); void device_remove_file(struct device *, const struct device_attribute *);
#define DEVICE_ATTR(n, m, s, st) struct device_attribute dev_attr_##n = { { #n, m }, s, st }
#define DEVICE_ATTR_RO(n) struct device_attribute dev_attr_##n = { { #n, 0444 }, n##_show, NULL }
#define DEVICE_ATTR_RW(n) struct device_attribute dev_attr_##n = { { #n, 0644 }, n##_show, n##_store }
#define TRACE_EVENT(...)
#define irqs_disabled() 0
struct power_supply; int power_supply_is_system_supplied(void); struct backlight_device; struct backlight_ops; struct edid; struct videomode;   struct acpi_device; typedef void *acpi_handle; struct cec_notifier; struct component_ops; struct led_classdev; struct pwm_device; struct mfd_cell; struct platform_device; struct perf_event; struct pmu { int x; }; struct net_device;
#include "drm_compat.h"