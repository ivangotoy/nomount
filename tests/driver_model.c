/*
 * Host test of driver functions that need no kernel around them: nm_getattr()
 * and the uid rules of a path (nm_add_rule_locked, nm_del_rule_locked,
 * nm_select_rule). Their text is cut from kernel/src/nomount.c and nomount.h
 * by tests/run.sh into driver_cut.h; everything below that they call is a stand-in.
 *   driver_model times|immutable|uidall   exit 0 when the case passes
 */
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int64_t loff_t;

#define KERNEL_VERSION(a, b, c) (((a) << 16) + ((b) << 8) + (c))
#define LINUX_VERSION_CODE KERNEL_VERSION(6, 18, 0)
#define BITS_PER_LONG 64
#define SQUASHFS_MAGIC 0x73717368
#define EROFS_SUPER_MAGIC_V1 0xE0F5E1E2
#define STATX_ATTR_COMPRESSED 0x4
#define STATX_ATTR_IMMUTABLE 0x10
#define STATX_ATTR_ENCRYPTED 0x800
#define STATX_ATTR_DAX 0x200000
#define STATX_BASIC_STATS 0x7ff
#define STATX_BTIME 0x800
#define IDMAP_ARG struct mnt_idmap *idmap,
#define IDMAP_CALL idmap,
#define NM_FLAG_IS_DIR (1 << 0)
#define NM_FLAG_VIRTUAL_DIR (1 << 1)
#define NM_FLAG_OPAQUE (1 << 3)
#define NM_NODE_HAS_ANCHOR (1 << 1)
#define NM_NODE_HAS_OPAQUE (1 << 2)
#define GFP_KERNEL 0
#define likely(x) (x)
#define unlikely(x) (x)
#define max(a, b) ((a) > (b) ? (a) : (b))
#define min(a, b) ((a) < (b) ? (a) : (b))
#define swap(a, b) do { __typeof__(a) t_ = (a); (a) = (b); (b) = t_; } while (0)
#define READ_ONCE(x) (x)
#define IS_ERR(p) ((uintptr_t)(p) >= (uintptr_t)-4095)
#define PTR_ERR(p) ((int)(intptr_t)(p))
#define lockdep_is_held(l) 1
#define rcu_dereference_check(p, c) (p)
#define rcu_dereference_protected(p, c) (p)
#define rcu_access_pointer(p) (p)
#define rcu_assign_pointer(p, v) ((p) = (v))
#define RCU_INIT_POINTER(p, v) ((p) = (v))
#define hash_add(ht, n, h) ((void)(h))

struct mnt_idmap { int unused; };
struct super_block { unsigned long s_magic; unsigned int s_dev; };
struct inode {
    struct super_block *i_sb;
    void *i_private;
    unsigned long i_ino;
    unsigned int i_mode;
    loff_t i_size;
    u64 i_blocks;
    int64_t i_atime_sec, i_mtime_sec, i_ctime_sec;
    u32 i_atime_nsec, i_mtime_nsec, i_ctime_nsec;
};
struct dentry { struct inode *d_inode; };
struct path { struct dentry *dentry; };
struct kstat {
    unsigned long ino;
    unsigned int dev, mode;
    loff_t size;
    u64 blocks, attributes, attributes_mask;
    int64_t atime, mtime, ctime;
    u32 atime_ns, mtime_ns, ctime_ns;
    u32 result_mask;
};
struct nm_inode_info { struct path r_path; struct inode *r_inode; };
struct nm_node {
    struct nm_rule_array *rules;
    void *children;
    struct nm_node *parent;
    u32 path_hash;
    u16 path_len;
    u8 flags;
    const char *path;
};

static struct inode *d_backing_inode(struct dentry *d) { return d->d_inode; }
static loff_t i_size_read(struct inode *i) { return i->i_size; }
static void i_size_write(struct inode *i, loff_t size) { i->i_size = size; }
static unsigned int nm_visible_mode(unsigned int mode) { return mode; }
static void generic_fillattr(struct mnt_idmap *idmap, u32 mask, struct inode *i, struct kstat *st)
{
    (void)idmap; (void)mask;
    st->ino = i->i_ino; st->dev = i->i_sb->s_dev; st->mode = i->i_mode;
    st->size = i->i_size; st->blocks = i->i_blocks;
    st->atime = i->i_atime_sec; st->mtime = i->i_mtime_sec; st->ctime = i->i_ctime_sec;
    st->atime_ns = i->i_atime_nsec; st->mtime_ns = i->i_mtime_nsec; st->ctime_ns = i->i_ctime_nsec;
}
static int vfs_getattr_nosec(const struct path *p, struct kstat *st, u32 mask, unsigned int flags)
{
    (void)flags;
    memset(st, 0, sizeof(*st));
    generic_fillattr(NULL, mask, p->dentry->d_inode, st);
    /* what f2fs and ext4 add: a birth time, an attribute, the block of a small file kept in its inode */
    st->result_mask = STATX_BASIC_STATS | STATX_BTIME;
    st->attributes = STATX_ATTR_ENCRYPTED;
    st->attributes_mask = STATX_ATTR_ENCRYPTED | STATX_ATTR_DAX;
    if (!st->blocks) st->blocks = 1;
    return 0;
}

struct nm_rule;
struct nm_rule_array;
static bool nm_shutdown_released;
static struct nm_node *the_node;   /* the one path of the uid case */
static int nm_prepare_rule(const char *, u32, unsigned int, unsigned int, unsigned int, unsigned int, struct nm_rule *);
static struct nm_rule_array *nm_alloc_rule_array(int);
static void nm_publish_rules_locked(struct nm_node *n, struct nm_rule_array *a, struct nm_rule_array *old) { n->rules = a; free(old); }
static void nm_retire_array_locked(struct nm_rule_array *a) { free(a); }
static void nm_retire_node_locked(struct nm_node *n) { (void)n; }
static void nm_delete_child_locked(struct nm_node *n, bool clear) { (void)n; (void)clear; }
static int nm_unlink_branch_locked(struct nm_node *n, bool keep) { (void)keep; free(n->rules); n->rules = NULL; return 0; }
static int nm_revert_to_anchor_locked(struct nm_node *n, struct nm_rule_array *old) { (void)n; (void)old; return -EINVAL; }
static u32 nm_name_hash(const char *s, size_t len) { (void)s; return (u32)len; }
static struct nm_node *nm_find_node(const char *p, u16 len, u32 h) { (void)p; (void)len; (void)h; return the_node; }
static struct nm_node *nm_alloc_node(const char *p, u16 len, u32 h) { (void)p; (void)len; (void)h; return the_node; }
static void nm_resolve_anchor_locked(struct nm_node *n) { (void)n; }
static int nm_check_dir_rule_sb(const char *p, u16 len, const struct nm_rule *r) { (void)p; (void)len; (void)r; return 0; }
static int nm_generate_virtual_topology(struct nm_node *n, unsigned int uid) { (void)n; (void)uid; return 0; }
static void nm_invalidate_cached_child(const char *p, u16 len) { (void)p; (void)len; }
static void path_get(struct path *p) { (void)p; }
static void path_put(struct path *p) { (void)p; }
static void kfree(void *p) { free(p); }
static char *kmemdup_nul(const char *s, size_t len, int gfp) { (void)gfp; return strndup(s, len); }

#include "driver_cut.h"

static struct nm_rule_array nm_virtual_parent_rules;
static struct nm_rule_array *nm_alloc_rule_array(int count)
{
    struct nm_rule_array *a = calloc(1, sizeof(*a) + (size_t)count * sizeof(struct nm_rule));
    if (a) a->count = count;
    return a;
}
/* the flags tell the rules apart */
static int nm_prepare_rule(const char *r_path, u32 flags, unsigned int uid, unsigned int uid_end,
                           unsigned int deny_start, unsigned int deny_end, struct nm_rule *out)
{
    (void)r_path;
    *out = (struct nm_rule){ .flags = (u16)flags, .target_uid = uid, .uid_end = uid_end, .deny_start = deny_start, .deny_end = deny_end };
    return 0;
}

#include "driver_cut_rules.h"

static int failed;
static void expect(const char *what, long long got, long long want)
{
    if (got != want) { failed = 1; printf("%s: %lld, want %lld\n", what, got, want); }
}

static struct kstat stat_after_edit(unsigned long magic, u64 blocks)
{
    struct super_block v_sb = { magic, 7 }, r_sb = { 0xEF53, 8 };
    struct inode r = { .i_sb = &r_sb, .i_ino = 100, .i_size = 10, .i_blocks = 8, .i_atime_sec = 1, .i_mtime_sec = 1, .i_ctime_sec = 1 }, v = r;
    struct dentry rd = { &r }, vd = { &v };
    struct nm_inode_info info = { { &rd }, &r };
    struct path p = { &vd };
    struct kstat st = { .result_mask = STATX_BASIC_STATS, .attributes_mask = STATX_ATTR_DAX };   /* as the VFS hands it over */

    v.i_sb = &v_sb; v.i_ino = 200; v.i_private = &info;
    r.i_size = 9000; r.i_blocks = blocks;
    r.i_atime_sec = 50; r.i_mtime_sec = 60; r.i_ctime_sec = 70;
    r.i_atime_nsec = 5; r.i_mtime_nsec = 6; r.i_ctime_nsec = 7;
    expect("nm_getattr", nm_getattr(NULL, &p, &st, 0, 0), 0);
    return st;
}

static void times(unsigned long magic)
{
    struct kstat st = stat_after_edit(magic, 24);
    expect("size", st.size, 9000);
    expect("blocks", (long long)st.blocks, 24);
    expect("atime", st.atime, 50); expect("atime ns", st.atime_ns, 5);
    expect("mtime", st.mtime, 60); expect("mtime ns", st.mtime_ns, 6);
    expect("ctime", st.ctime, 70); expect("ctime ns", st.ctime_ns, 7);
    expect("inode number", (long long)st.ino, 200);
    expect("device", st.dev, 7);
    expect("birth time of the backing filesystem", st.result_mask & STATX_BTIME, 0);
    expect("blocks of a small file kept in its inode", (long long)stat_after_edit(magic, 0).blocks, 1);
}

#define V "/system/etc/x"
#define ADD(flag, a, b) nm_add_rule_locked(V, NULL, sizeof(V) - 1, 0, flag, a, b, 0, 0)
#define DEL(a, b) nm_del_rule_locked(V, sizeof(V) - 1, a, b, 0, 0)
enum { GLOBAL = 1 << 8, ALL = 1 << 9 };
static int selected(unsigned int uid) { struct nm_rule *r = nm_select_rule(the_node, uid); return r ? r->flags : 0; }

static void uidall(bool global_first)
{
    struct nm_node n = { .path = V, .path_len = sizeof(V) - 1 };
    the_node = &n;
    expect("add first", global_first ? ADD(GLOBAL, 0, 0) : ADD(ALL, 0, UINT_MAX), 0);
    expect("add second", global_first ? ADD(ALL, 0, UINT_MAX) : ADD(GLOBAL, 0, 0), 0);
    expect("rules of the path", n.rules->count, 2);
    expect("scoped rules of the path", n.rules->uid_count, 1);
    expect("rule of uid 0", selected(0), ALL);
    expect("rule of uid 10123", selected(10123), ALL);
    expect("delete the scoped rule", DEL(0, UINT_MAX), 0);
    expect("rules left", n.rules ? n.rules->count : 0, 1);
    expect("rule of uid 10123 after the delete", selected(10123), GLOBAL);
    expect("delete the global rule", DEL(0, 0), 0);
    expect("no rule left", n.rules == NULL, 1);
}

int main(int argc, char **argv)
{
    const char *t = argc > 1 ? argv[1] : "";
    if (!strcmp(t, "times")) {
        times(EROFS_SUPER_MAGIC_V1);
        times(SQUASHFS_MAGIC);
    } else if (!strcmp(t, "immutable")) {
        struct kstat e = stat_after_edit(EROFS_SUPER_MAGIC_V1, 8), s = stat_after_edit(SQUASHFS_MAGIC, 8);
        expect("erofs attributes", (long long)e.attributes, STATX_ATTR_IMMUTABLE);
        expect("erofs attributes_mask", (long long)e.attributes_mask, STATX_ATTR_IMMUTABLE | STATX_ATTR_COMPRESSED | STATX_ATTR_DAX);
        expect("squashfs attributes", (long long)s.attributes, 0);
        expect("squashfs attributes_mask", (long long)s.attributes_mask, STATX_ATTR_DAX);
    } else if (!strcmp(t, "uidall")) {
        uidall(true);
        uidall(false);
    } else return 2;
    return failed;
}
