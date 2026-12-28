/*
 * Host test of a driver function that needs no kernel around it: nm_getattr().
 * Its text is cut from kernel/src/nomount.c and nomount.h by tests/run.sh into
 * driver_cut.h; everything below that it calls is a stand-in.
 *   driver_model times|immutable   exit 0 when the case passes
 */
#include <errno.h>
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
#define likely(x) (x)
#define unlikely(x) (x)
#define READ_ONCE(x) (x)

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

#include "driver_cut.h"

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
    } else return 2;
    return failed;
}
