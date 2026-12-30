/* Part of kernel.h: types, reports, flows of execution, locks, RCU, work, memory, module, keys, user pages. */
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/types.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef unsigned long long u64;
typedef long long s64;
typedef u16 __u16;
typedef u32 __u32;
typedef u64 __u64;
typedef unsigned short umode_t;
typedef unsigned int gfp_t;
typedef unsigned int fmode_t;
typedef u32 compat_uint_t;
#define loff_t s64

#define KERNEL_VERSION(a, b, c) (((a) << 16) + ((b) << 8) + (c))
#ifndef LINUX_VERSION_CODE
#define LINUX_VERSION_CODE KERNEL_VERSION(6, 1, 0)
#endif
#define FROM(a, b) (LINUX_VERSION_CODE >= KERNEL_VERSION(a, b, 0))

/* what the driver's Makefile finds out about each kernel line */
#define MODULE 1
#define NM_HAS_GETATTR_REQUEST_MASK 1
#define NM_HAS_KSTAT_ATTRIBUTES 1
#define NM_HAS_KSTAT_ATTRIBUTES_MASK 1
#if !FROM(6, 5)
#define NM_HAS_ITERATE 1
#endif
#if FROM(6, 1)
#define NM_HAS_VM_FLAGS_CLEAR 1
#endif
#define CONFIG_COMPAT 1
#define CONFIG_SMP 1
#define CONFIG_FS_ENCRYPTION 1
#define BITS_PER_LONG 64

#define __rcu
#define __user
#define __init
#define __exit
#define __packed __attribute__((packed))
#ifndef __always_inline
#define __always_inline inline __attribute__((always_inline))
#endif
#undef __aligned
#define __aligned(x) __attribute__((aligned(x)))
#define __no_sanitize_undefined
#define likely(x) (x)
#define unlikely(x) (x)
#define typeof __typeof__
#define fallthrough __attribute__((fallthrough))
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define ALIGN(x, a) (((x) + (a) - 1) & ~((typeof(x))(a) - 1))
#define BUILD_BUG_ON(x) ((void)sizeof(char[1 - 2 * !!(x)]))
#define IS_ENABLED(x) (x)
#define container_of(p, t, m) ((t *)((char *)(p) - offsetof(t, m)))
#define max(a, b) ({ typeof(a) x_ = (a); typeof(b) y_ = (b); x_ > y_ ? x_ : y_; })
#define min(a, b) ({ typeof(a) x_ = (a); typeof(b) y_ = (b); x_ < y_ ? x_ : y_; })
#define swap(a, b) do { typeof(a) s_ = (a); (a) = (b); (b) = s_; } while (0)
#define READ_ONCE(x) (*(volatile typeof(x) *)&(x))
#define WRITE_ONCE(x, v) ((void)(*(volatile typeof(x) *)&(x) = (v)))
#define smp_load_acquire(p) (*(p))
#define smp_store_release(p, v) ((void)(*(p) = (v)))
#define smp_mb() ((void)0)
#define smp_rmb() ((void)0)
#define smp_wmb() ((void)0)
#define cmpxchg(p, o, n) ({ typeof(*(p)) c_ = *(p); if (c_ == (o)) *(p) = (n); c_; })
#define xchg(p, n) ({ typeof(*(p)) c_ = *(p); *(p) = (n); c_; })
#define CONCAT2(a, b) a##b
#define CONCAT(a, b) CONCAT2(a, b)
#define __UNIQUE_ID(x) CONCAT(CONCAT(id_, x), __COUNTER__)
#define IS_ERR(p) ((uintptr_t)(p) >= (uintptr_t)-4095)
#define IS_ERR_OR_NULL(p) (!(p) || IS_ERR(p))
#define PTR_ERR(p) ((long)(intptr_t)(p))
#define ERR_PTR(e) ((void *)(intptr_t)(e))
#define ERR_CAST(p) ((void *)(p))
#define PTR_ERR_OR_ZERO(p) (IS_ERR(p) ? PTR_ERR(p) : 0)
#define EXPORT_SYMBOL(x)
#define EXPORT_SYMBOL_GPL(x)
#define ENOIOCTLCMD 515
#define PAGE_SHIFT 12
#define PAGE_SIZE 4096UL
#define PAGE_MASK (~(PAGE_SIZE - 1))
#undef PATH_MAX
#define PATH_MAX 4096
#undef NAME_MAX
#define NAME_MAX 255

/* ---- reports: a report makes the case end with 1, whatever the case itself expects ---- */
static int wrong;

static void fault(const char *f, ...)
{
    va_list v;
    va_start(v, f);
    printf("the kernel would complain: ");
    vprintf(f, v);
    printf("\n");
    va_end(v);
    fflush(stdout);
    wrong = 1;
}

/* the kernel could not go on after this */
#define fatal(...) do { fault(__VA_ARGS__); _Exit(1); } while (0)
/* a mistake in the case or in the model, not in the driver */
#define case_error(...) do { printf("the case itself is wrong: "); printf(__VA_ARGS__); printf("\n"); fflush(stdout); _Exit(2); } while (0)

#define KERN_DEBUG ""
#define KERN_INFO ""
#define KERN_WARNING ""
#define KERN_ERR ""
static char kernel_log[1 << 16];

static int printk(const char *f, ...)
{
    size_t n = strlen(kernel_log);
    va_list v;
    va_start(v, f);
    if (n < sizeof(kernel_log) - 1) vsnprintf(kernel_log + n, sizeof(kernel_log) - n, f, v);
    va_end(v);
    return 0;
}
#define WARN_ON(x) ({ bool w_ = !!(x); if (w_) fault("warning: %s (%s)", #x, __func__); w_; })
#define WARN_ON_ONCE WARN_ON

/* ---- tasks and flows. A task is who calls (uid, folder it stands in, process id); a flow is a call that can stop
 * in the middle while another one runs. One flow runs at a time and hands over only at a named place or when it has
 * to wait, so every run of a case is the same. ---- */
typedef struct { uid_t val; } kuid_t;
typedef struct { gid_t val; } kgid_t;
struct cred { kuid_t fsuid; kgid_t fsgid; };
struct vfsmount;
struct dentry;
struct file;
struct path { struct vfsmount *mnt; struct dentry *dentry; };
struct lock;
struct task_struct {
    int pid;
    struct cred cred;
    bool compat, killed;
    struct path pwd;
    int rcu_depth, spins, in_driver;
    const char *driver_op;
    struct { struct lock *lock; int class; } held[32];
    int nheld;
    struct file *closing; /* fput() waits for the end of the call */
    struct task_struct *next;
};
struct flow {
    struct flow *next, *resumer;
    void (*fn)(void *);
    void *arg;
    struct task_struct *task;
    bool done, (*ready)(void *);
    void *ready_arg;
    const char *waits, *stop_at;
    pthread_t thread;
};
static struct task_struct task_shell = { .pid = 500 }, task_worker = { .pid = 20 }, *all_tasks = &task_shell;
static struct flow main_flow, *all_flows, *baton = &main_flow;
static __thread struct flow *flow = &main_flow;
static __thread struct task_struct *current = &task_shell;
static __thread bool in_softirq;
static pthread_mutex_t baton_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t baton_moved = PTHREAD_COND_INITIALIZER;

static void hand_over(struct flow *to)
{
    struct flow *me = flow;
    pthread_mutex_lock(&baton_lock);
    baton = to;
    pthread_cond_broadcast(&baton_moved);
    while (!me->done && baton != me) pthread_cond_wait(&baton_moved, &baton_lock);
    pthread_mutex_unlock(&baton_lock);
}

static void *flow_main(void *p)
{
    flow = p;
    current = flow->task;
    pthread_mutex_lock(&baton_lock);
    while (baton != flow) pthread_cond_wait(&baton_moved, &baton_lock);
    pthread_mutex_unlock(&baton_lock);
    flow->fn(flow->arg);
    flow->done = true;
    hand_over(flow->resumer);
    return NULL;
}

static void run_flow(struct flow *f)
{
    f->resumer = flow;
    hand_over(f);
}

/* a flow that can go on, @first before the others */
static struct flow *runnable(struct flow *first)
{
    if (first && !first->done && (!first->ready || first->ready(first->ready_arg))) return first;
    for (struct flow *f = all_flows; f; f = f->next) {
        struct flow *up = flow;
        while (up && up != f) up = up->resumer;
        if (!up && !f->done && (!f->ready || f->ready(f->ready_arg))) return f;
    }
    return NULL;
}

static void run_others(struct flow *first, const char *what)
{
    struct flow *f = runnable(first);
    if (!f) {
        printf("nobody can go on: process %d waits for %s\n", current->pid, what);
        for (f = all_flows; f; f = f->next)
            if (!f->done && f != flow) printf("    process %d waits for %s\n", f->task->pid, f->waits ? f->waits : "its turn");
        fatal("a deadlock");
    }
    run_flow(f);
}

/* waits as the kernel does: others run until @ready says yes; nobody left who could make it so is a deadlock */
static void wait_until(bool (*ready)(void *), void *arg, const char *what)
{
    while (!ready(arg)) {
        flow->ready = ready;
        flow->ready_arg = arg;
        flow->waits = what;
        if (flow->resumer) hand_over(flow->resumer);
        else run_others(NULL, what);
    }
    flow->ready = NULL;
    flow->waits = NULL;
}

/* a place where a flow started by start_until() can stop */
static void point(const char *where)
{
    if (!flow->stop_at || strcmp(flow->stop_at, where)) return;
    flow->stop_at = NULL;
    hand_over(flow->resumer);
}

/* ---- locks: a second take by the same task, a wrong order between two kinds of lock (as lockdep, by class) and a
 * sleeping call in atomic context are reported ---- */
struct lock { struct task_struct *owner; int readers; const char *name; };
static const char *lock_class[128];
static int lock_classes;
static const char *lock_order[128][128]; /* [a][b]: b was taken while a was held, in this function */

static void might_sleep_in(const char *who)
{
    if (current->spins || current->rcu_depth || in_softirq)
        fault("%s may sleep, but %s", who, current->spins ? "a spinlock is held" : in_softirq ? "this is an RCU callback" : "this is inside rcu_read_lock()");
}
#define might_sleep() might_sleep_in(__func__)

static int class_of(const char *name)
{
    int i = 0;
    while (i < lock_classes && strcmp(lock_class[i], name)) i++;
    if (i == lock_classes) {
        if (i == (int)ARRAY_SIZE(lock_class)) case_error("too many lock classes");
        lock_class[lock_classes++] = strdup(name);
    }
    return i;
}

static bool order_known(int from, int to, bool *seen)
{
    if (lock_order[from][to]) return true;
    seen[from] = true;
    for (int i = 0; i < lock_classes; i++)
        if (lock_order[from][i] && !seen[i] && order_known(i, to, seen)) return true;
    return false;
}

struct lock_wait { struct lock *lock; bool shared; };
static bool lock_free_now(void *p)
{
    struct lock_wait *w = p;
    return !w->lock->owner && (w->shared || !w->lock->readers);
}

static bool lock_held(struct lock *l)
{
    for (int i = 0; i < current->nheld; i++) if (current->held[i].lock == l) return true;
    return false;
}

static bool lock_take(struct lock *l, const char *name, bool shared, bool try, const char *who)
{
    struct lock_wait w = { l, shared };
    int class = class_of(name);

    if (try && (lock_held(l) || !lock_free_now(&w))) return false;
    if (lock_held(l)) fatal("%s takes the lock %s a second time", who, name);
    for (int i = 0; !try && i < current->nheld; i++) {
        int h = current->held[i].class;
        bool seen[128] = { false };
        if (h == class) fault("%s takes a second lock of the kind %s", who, name);
        else if (order_known(class, h, seen)) fault("%s takes %s while it holds %s; elsewhere the order is the other way round", who, name, lock_class[h]);
        if (!lock_order[h][class]) lock_order[h][class] = who;
    }
    if (!lock_free_now(&w)) wait_until(lock_free_now, &w, name);
    if (shared) l->readers++;
    else l->owner = current;
    if (current->nheld == (int)ARRAY_SIZE(current->held)) case_error("too many locks held");
    current->held[current->nheld].lock = l;
    current->held[current->nheld++].class = class;
    return true;
}

static void lock_give(struct lock *l, bool shared, const char *who)
{
    int i = current->nheld - 1;
    while (i >= 0 && current->held[i].lock != l) i--;
    if (i < 0 || (shared ? !l->readers : l->owner != current)) fatal("%s gives back a lock it does not hold", who);
    current->nheld--;
    memmove(&current->held[i], &current->held[i + 1], (current->nheld - i) * sizeof(current->held[0]));
    if (shared) l->readers--;
    else l->owner = NULL;
}

typedef struct { struct lock lock; } spinlock_t;
struct mutex { struct lock lock; };
struct rw_semaphore { struct lock lock; };
#define DEFINE_SPINLOCK(n) spinlock_t n = { { .name = #n } }
#define DEFINE_MUTEX(n) struct mutex n = { { .name = #n } }
#define spin_lock_init(l) ((l)->lock = (struct lock){ .name = #l })
#define mutex_init(l) ((l)->lock = (struct lock){ .name = #l })
#define init_rwsem(l) ((l)->lock = (struct lock){ .name = #l })
#define spin_lock(l) ((void)lock_take(&(l)->lock, (l)->lock.name, false, false, __func__), (void)current->spins++)
#define spin_unlock(l) ((void)current->spins--, lock_give(&(l)->lock, false, __func__))
#define mutex_lock(l) (point("mutex_lock"), might_sleep(), (void)lock_take(&(l)->lock, (l)->lock.name, false, false, __func__))
#define mutex_trylock(l) ((int)lock_take(&(l)->lock, (l)->lock.name, false, true, __func__))
#define mutex_unlock(l) lock_give(&(l)->lock, false, __func__)
#define down_read(l) (might_sleep(), (void)lock_take(&(l)->lock, (l)->lock.name, true, false, __func__))
#define up_read(l) lock_give(&(l)->lock, true, __func__)
#define down_write(l) (might_sleep(), (void)lock_take(&(l)->lock, (l)->lock.name, false, false, __func__))
#define up_write(l) lock_give(&(l)->lock, false, __func__)
#define lockdep_is_held(l) lock_held(&(l)->lock)
#define lockdep_assert_held(l) ((void)WARN_ON(!lockdep_is_held(l)))

typedef struct { int counter; } atomic_t;
#define ATOMIC_INIT(i) { (i) }
#define atomic_read(a) READ_ONCE((a)->counter)
#define atomic_set(a, i) ((void)((a)->counter = (i)))
#define atomic_inc(a) ((void)(a)->counter++)
#define atomic_dec(a) ((void)(a)->counter--)
#define atomic_dec_and_test(a) (--(a)->counter == 0)
#define atomic_inc_not_zero(a) ((a)->counter ? ((a)->counter++, 1) : 0)
struct static_key_false { int on; };
#define DEFINE_STATIC_KEY_FALSE(n) struct static_key_false n
#define static_branch_unlikely(k) ((k)->on)
#define static_branch_likely(k) ((k)->on)
#define static_branch_enable(k) (might_sleep(), (void)((k)->on = 1))
#define static_branch_disable(k) (might_sleep(), (void)((k)->on = 0))
typedef struct { unsigned int sequence; } seqcount_t;
#define raw_seqcount_begin(s) (READ_ONCE((s)->sequence) & ~1U)
#define read_seqcount_begin raw_seqcount_begin
#define read_seqcount_retry(s, v) (READ_ONCE((s)->sequence) != (v))

/* ---- lists (include/linux/list.h, rculist.h, hashtable.h, hash.h) ---- */
struct list_head { struct list_head *next, *prev; };
#define LIST_HEAD_INIT(n) { &(n), &(n) }
#define LIST_HEAD(n) struct list_head n = LIST_HEAD_INIT(n)
#define LIST_POISON ((void *)0xdead000000000100UL)
static inline void INIT_LIST_HEAD(struct list_head *l) { l->next = l->prev = l; }
static inline bool list_empty(const struct list_head *h) { return h->next == h; }
static inline void list_add(struct list_head *n, struct list_head *h) { n->next = h->next; n->prev = h; h->next->prev = n; h->next = n; }
static inline void list_add_tail(struct list_head *n, struct list_head *h) { list_add(n, h->prev); }
static inline void list_unlink(struct list_head *e) { e->prev->next = e->next; e->next->prev = e->prev; }
static inline void list_del(struct list_head *e) { list_unlink(e); e->next = LIST_POISON; e->prev = LIST_POISON; }
static inline void list_del_init(struct list_head *e) { list_unlink(e); INIT_LIST_HEAD(e); }
static inline void list_move(struct list_head *e, struct list_head *h) { list_unlink(e); list_add(e, h); }
static inline void list_move_tail(struct list_head *e, struct list_head *h) { list_unlink(e); list_add_tail(e, h); }
#define list_add_tail_rcu list_add_tail
#define list_add_rcu list_add
#define list_del_rcu list_del
#define list_entry(p, t, m) container_of(p, t, m)
#define list_for_each_entry(p, h, m) for (p = list_entry((h)->next, typeof(*p), m); &p->m != (h); p = list_entry(p->m.next, typeof(*p), m))
#define list_for_each_entry_rcu list_for_each_entry
#define list_for_each_entry_safe(p, n, h, m) \
    for (p = list_entry((h)->next, typeof(*p), m), n = list_entry(p->m.next, typeof(*p), m); &p->m != (h); p = n, n = list_entry(n->m.next, typeof(*n), m))
struct hlist_node { struct hlist_node *next, **pprev; };
struct hlist_head { struct hlist_node *first; };
#define HLIST_HEAD(n) struct hlist_head n = { NULL }
static inline void hlist_add_head(struct hlist_node *n, struct hlist_head *h)
{
    n->next = h->first;
    if (h->first) h->first->pprev = &n->next;
    h->first = n;
    n->pprev = &h->first;
}
static inline void hlist_unlink(struct hlist_node *n) { *n->pprev = n->next; if (n->next) n->next->pprev = n->pprev; }
static inline void hlist_del(struct hlist_node *n) { hlist_unlink(n); n->next = LIST_POISON; n->pprev = LIST_POISON; }
static inline void hlist_del_init_rcu(struct hlist_node *n) { if (n->pprev) { hlist_unlink(n); n->pprev = NULL; } }
#define hlist_entry_safe(p, t, m) ({ typeof(p) q_ = (p); q_ ? container_of(q_, t, m) : NULL; })
#define hlist_for_each_entry(p, h, m) for (p = hlist_entry_safe((h)->first, typeof(*p), m); p; p = hlist_entry_safe(p->m.next, typeof(*p), m))
#define hlist_for_each_entry_safe(p, n, h, m) \
    for (p = hlist_entry_safe((h)->first, typeof(*p), m); p && ({ n = p->m.next; 1; }); p = hlist_entry_safe(n, typeof(*p), m))
#define DEFINE_HASHTABLE(n, b) struct hlist_head n[1 << (b)]
#define HASH_SIZE(n) ARRAY_SIZE(n)
#define hash_slot(ht, k) (sizeof(k) <= 4 ? ((u32)((u32)(k) * 0x61C88647U) >> (32 - __builtin_ctzl(HASH_SIZE(ht)))) : \
    (u32)((u64)(k) * 0x61C8864680B583EBULL >> (64 - __builtin_ctzl(HASH_SIZE(ht)))))
#define hash_add(ht, n, k) hlist_add_head(n, &ht[hash_slot(ht, k)])
#define hash_add_rcu hash_add
#define hash_del(n) hlist_del_init_rcu(n)
#define hash_del_rcu hash_del
#define hash_for_each_possible(ht, p, m, k) hlist_for_each_entry(p, &ht[hash_slot(ht, k)], m)
#define hash_for_each_possible_rcu hash_for_each_possible
#define hash_for_each_safe(ht, b, t, p, m) for ((b) = 0; (b) < (int)HASH_SIZE(ht); (b)++) hlist_for_each_entry_safe(p, t, &ht[b], m)

/* ---- memory (mm/slub.c): new memory is filled with 0xa5, freed memory with 0x6b and never used again; with
 * AddressSanitizer a use after free stops the case at once, without it a late write is found at the end ---- */
#define GFP_ATOMIC 0xa20U
#define GFP_KERNEL 0xcc0U
#define __GFP_ZERO 0x100U
#define __GFP_DIRECT_RECLAIM 0x400U
struct block { void *p; size_t size; const char *file; int line; bool driver, freed; struct block *next; };
static struct block *blocks[4096];
static int fail_alloc_at; /* the n-th allocation of the driver from now on fails */
#ifdef __SANITIZE_ADDRESS__
#define HAS_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define HAS_ASAN 1
#endif
#endif

static struct block **block_slot(const void *p)
{
    struct block **b = &blocks[((uintptr_t)p >> 4) % ARRAY_SIZE(blocks)];
    while (*b && (*b)->p != p) b = &(*b)->next;
    return b;
}

static void *k_alloc(size_t size, gfp_t gfp, const char *file, int line, const char *who)
{
    bool driver = strstr(file, "nomount.c") != NULL;
    struct block **slot;
    void *p;

    if (gfp & __GFP_DIRECT_RECLAIM) might_sleep_in(who);
    if (driver) point("kmalloc");
    if (driver && fail_alloc_at && !--fail_alloc_at) return NULL;
    p = malloc(size ? size : 1);
    memset(p, gfp & __GFP_ZERO ? 0 : 0xa5, size);
    slot = block_slot(p);
    if (!*slot) *slot = calloc(1, sizeof(**slot));
    **slot = (struct block){ .p = p, .size = size, .file = file, .line = line, .driver = driver, .next = (*slot)->next };
    return p;
}

static void k_free(const void *p, const char *who)
{
    struct block *b;
    if (!p) return;
    b = *block_slot(p);
    if (!b) fatal("%s frees memory that no kmalloc gave out", who);
    if (b->freed) fatal("%s frees memory a second time (%s:%d)", who, b->file, b->line);
    b->freed = true;
    memset((void *)p, 0x6b, b->size);
#ifdef HAS_ASAN
    free((void *)p);
#endif
}
#define kmalloc(s, g) k_alloc(s, g, __FILE__, __LINE__, __func__)
#define kzalloc(s, g) k_alloc(s, (g) | __GFP_ZERO, __FILE__, __LINE__, __func__)
#define kmalloc_array(n, s, g) kmalloc((size_t)(n) * (s), g)
#define kcalloc(n, s, g) kzalloc((size_t)(n) * (s), g)
#define kvmalloc kmalloc
#define kvzalloc kzalloc
#define kfree(p) k_free(p, __func__)
#define kvfree kfree
#define kmemdup(s, n, g) ({ const void *d_ = (s); size_t l_ = (n); void *m_ = kmalloc(l_, g); if (m_) memcpy(m_, d_, l_); m_; })
#define kmemdup_nul(s, n, g) ({ const char *d_ = (s); size_t l_ = (n); char *m_ = kmalloc(l_ + 1, g); if (m_) { memcpy(m_, d_, l_); m_[l_] = 0; } m_; })
#define kstrdup(s, g) ({ const char *e_ = (s); kmemdup_nul(e_, strlen(e_), g); })

/* what the driver has not given back, and writes to memory it had given back */
static void check_memory(void)
{
    for (size_t i = 0; i < ARRAY_SIZE(blocks); i++)
        for (struct block *b = blocks[i]; b; b = b->next) {
            if (b->driver && !b->freed) fault("%zu bytes from %s:%d are never freed", b->size, strrchr(b->file, '/') + 1, b->line);
#ifndef HAS_ASAN
            for (size_t n = 0; b->freed && n < b->size; n++)
                if (((u8 *)b->p)[n] != 0x6b) { fault("memory from %s:%d is written after it was freed", b->file, b->line); break; }
#endif
        }
}

/* ---- RCU (kernel/rcu/tree.c). synchronize_rcu() waits for readers and runs no callback; callbacks run in
 * rcu_barrier() or when the case calls rcu_run() ---- */
struct rcu_head { struct rcu_head *next; void (*func)(struct rcu_head *); bool driver; };
static struct rcu_head *rcu_first, **rcu_last = &rcu_first;

static bool no_readers(void *unused)
{
    for (struct flow *f = all_flows; f; f = f->next) if (!f->done && f != flow && f->task->rcu_depth) return false;
    return true;
}

static void queue_rcu(struct rcu_head *h, void (*func)(struct rcu_head *), bool driver)
{
    h->func = func;
    h->driver = driver;
    h->next = NULL;
    *rcu_last = h;
    rcu_last = &h->next;
}
#define call_rcu(h, f) queue_rcu(h, f, true) /* the driver's; the model calls queue_rcu() */

static void kfree_rcu_cb(struct rcu_head *h)
{
    struct { struct rcu_head rcu; void *p; } *q = (void *)h;
    kfree(q->p);
    free(q);
}

/* the object keeps its content until the grace period is over, so the waiting entry is not stored in it */
static void kfree_rcu_p(void *p)
{
    struct { struct rcu_head rcu; void *p; } *q = calloc(1, sizeof(*q));
    q->p = p;
    queue_rcu(&q->rcu, kfree_rcu_cb, false);
}
#define kfree_rcu(p, f) do { typeof(p) k_ = (p); if (k_) { (void)&k_->f; kfree_rcu_p(k_); } } while (0)

static void synchronize_rcu(void)
{
    might_sleep();
    wait_until(no_readers, NULL, "a grace period");
}

/* one round: the callbacks that wait now */
static bool rcu_run(void)
{
    struct rcu_head *h = rcu_first, *next;
    if (!h) return false;
    wait_until(no_readers, NULL, "a grace period");
    rcu_first = NULL;
    rcu_last = &rcu_first;
    in_softirq = true;
    for (; h; h = next) { next = h->next; h->func(h); }
    in_softirq = false;
    return true;
}
static void rcu_barrier(void) { might_sleep(); rcu_run(); }

#define rcu_read_lock() (point("rcu_read_lock"), (void)current->rcu_depth++)
#define rcu_read_unlock() ((void)current->rcu_depth--)
#define rcu_check(p, c) ({ if (!(c)) fault("%s reads %s without rcu_read_lock()", __func__, #p); (p); })
#define rcu_dereference(p) rcu_check(p, current->rcu_depth || in_softirq)
#define rcu_dereference_check(p, c) rcu_check(p, current->rcu_depth || in_softirq || (c))
#define rcu_dereference_protected(p, c) rcu_check(p, c)
#define rcu_dereference_raw(p) (p)
#define rcu_access_pointer(p) (p)
#define rcu_assign_pointer(p, v) ((void)((p) = (v)))
#define RCU_INIT_POINTER(p, v) ((void)((p) = (v)))

/* ---- work queue (kernel/workqueue.c): work runs in flush_work() or when the case calls work_run() ---- */
struct work_struct { void (*func)(struct work_struct *); bool pending, running; struct work_struct *next; };
#define DECLARE_WORK(n, f) struct work_struct n = { .func = f }
static struct work_struct *work_queue;
static void close_files(void);

static bool schedule_work(struct work_struct *w)
{
    if (w->pending) return false;
    w->pending = true;
    w->next = work_queue;
    work_queue = w;
    return true;
}

static bool work_run(void)
{
    struct work_struct *w = work_queue;
    struct task_struct *caller = current;
    if (!w) return false;
    work_queue = w->next;
    w->pending = false;
    w->running = true;
    current = &task_worker;
    w->func(w);
    close_files();
    current = caller;
    w->running = false;
    return true;
}

static bool work_idle(void *w) { return !((struct work_struct *)w)->running; }
static bool flush_work(struct work_struct *w)
{
    bool waited = w->pending || w->running;
    might_sleep();
    while (w->pending) work_run();
    wait_until(work_idle, w, "the work item");
    return waited;
}

/* ---- module, kobject, keys (kernel/module/main.c, security/keys/key.c) ---- */
struct kobject { struct kobject *parent; unsigned int state_in_sysfs:1; };
struct module { const char *name; struct { struct kobject kobj; } mkobj; int refs; bool live; int pinned; /* of refs: taken by the driver itself */ };
static struct kobject module_folder;
static struct module this_module = { "nomount", { { &module_folder, 1 } }, 0, false, 0 };
#define THIS_MODULE (&this_module)
#define kobject_del(k) ((void)((k)->state_in_sysfs = 0))
#define kobject_add(k, p, ...) ((k)->parent = (p), (k)->state_in_sysfs = 1, 0)
#define MODULE_LICENSE(x) extern int module_info
#define MODULE_VERSION(x) extern int module_info
#define MODULE_AUTHOR(x) extern int module_info
#define MODULE_DESCRIPTION(x) extern int module_info
#define MODULE_IMPORT_NS(x) extern int module_info
#define fs_initcall(f) static int (*driver_init)(void) = f
#define module_exit(f) static void (*driver_exit)(void) = f

/* try_module_get(): no new user once the module is on its way out */
static bool module_get(struct module *m)
{
    if (m && !m->live) return false;
    if (m) m->refs++;
    return true;
}
static bool __attribute__((unused)) try_module_get(struct module *m)
{
    if (!module_get(m)) return false;
    if (m) m->pinned++;
    return true;
}
static void module_put(struct module *m)
{
    if (m && --m->refs < 0) fatal("the module's use count falls below zero");
}

struct key;
struct key_preparsed_payload { const void *data; size_t datalen; };
struct key_type {
    const char *name;
    int (*preparse)(struct key_preparsed_payload *);
    void (*free_preparse)(struct key_preparsed_payload *);
    int (*instantiate)(struct key *, struct key_preparsed_payload *);
};
static struct key_type *key_types[4];

static int register_key_type(struct key_type *t)
{
    int free = -1;
    for (int i = 0; i < (int)ARRAY_SIZE(key_types); i++) {
        if (key_types[i] && !strcmp(key_types[i]->name, t->name)) return -EEXIST;
        if (!key_types[i]) free = i;
    }
    key_types[free] = t;
    return 0;
}
static void unregister_key_type(struct key_type *t)
{
    for (int i = 0; i < (int)ARRAY_SIZE(key_types); i++) if (key_types[i] == t) key_types[i] = NULL;
}

/* ---- user memory (mm/gup.c, mm/highmem.c): one area whose pages the driver can pin ---- */
#define USER_PAGES 260
struct page { char *address; int refs; };
static char user_area[USER_PAGES * PAGE_SIZE] __aligned(PAGE_SIZE);
static struct page user_page[USER_PAGES];
static int user_pages_mapped = USER_PAGES; /* a case can make the tail of the area unmapped */
#define FOLL_WRITE 1
#define VM_MAP 4
#define PAGE_KERNEL 0
#define offset_in_page(a) ((unsigned long)(a) & ~PAGE_MASK)
#define compound_head(p) (p)
#define set_page_dirty_lock(p) ((void)(p))

static int get_user_pages_fast(unsigned long start, int n, unsigned int flags, struct page **pages)
{
    long first = (long)(start - (unsigned long)user_area) >> PAGE_SHIFT;
    int i;
    for (i = 0; i < n && first >= 0 && first + i < user_pages_mapped; i++) {
        pages[i] = &user_page[first + i];
        pages[i]->address = user_area + (first + i) * PAGE_SIZE;
        pages[i]->refs++;
    }
    return i ? i : -EFAULT;
}
static void put_page(struct page *p) { if (--p->refs < 0) fatal("put_page() without a reference"); }
static void *kmap(struct page *p) { return p->address; }
#define kunmap(p) ((void)(p))
#define vmap(p, n, f, q) ((void *)(p)[0]->address)
#define vunmap(a) ((void)(a))
#define user_ok(p) ((uintptr_t)(p) >= PAGE_SIZE)
#define put_user(v, p) ({ typeof(p) u_ = (p); int e_ = user_ok(u_) ? 0 : -EFAULT; if (!e_) *u_ = (v); e_; })
#define copy_to_user(d, s, n) (user_ok(d) ? (memcpy(d, s, n), 0UL) : (unsigned long)(n))
#define copy_from_user(d, s, n) (user_ok(s) ? (memcpy(d, s, n), 0UL) : (unsigned long)(n))
static void get_random_bytes(void *p, size_t n) { memset(p, 0x5a, n); }
#define CAP_SYS_ADMIN 21
#define capable(c) (current->cred.fsuid.val == 0)
#define current_cred() (&current->cred)
#define current_fsuid() (current->cred.fsuid)
#define fatal_signal_pending(t) ((t)->killed)
#define in_compat_syscall() (current->compat)
