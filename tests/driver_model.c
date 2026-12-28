/*
 * The answer of stat on 6.18, run on the whole driver in the model of tests/driver
 * (tests/driver/README.md). tests/run.sh compiles it with tests/driver/cc.sh.
 *   driver_model times|cleared|immutable   exit 0 when the case passes
 */
#define LINUX_VERSION_CODE KERNEL_VERSION(6, 18, 0)
#include "kernel.h"

/* a file on erofs and one on squashfs, both behind a rule to one file on ext4 */
static const char *const paths[] = { "/system/etc/hosts", "/part/etc/hosts" }, *const stock[] = { "/system/etc/passwd", "/part/etc/passwd" };
static void two_partitions(void)
{
    boot_with(FS_EROFS, FS_EXT4, 0);
    mount_fs(FS_SQUASHFS, "/part", 0);
    make_file("/part/etc/hosts", "stock hosts");
    make_file("/part/etc/passwd", "stock passwd");
    make_file("/data/mod/hosts", "module");
    for (int i = 0; i < 2; i++) must(rule(paths[i], "/data/mod/hosts"));
}
static struct kstat stat_of(const char *path) { struct kstat st; must(sys_stat(path, &st)); return st; }
static void expect_date(const char *what, struct timespec64 t, s64 sec, long nsec) { expect_str(what, text("%lld.%09ld", t.tv_sec, t.tv_nsec), text("%lld.%09ld", sec, nsec)); }

static long edit(const char *path, loff_t size, u64 blocks)
{
    return WITH_PATH(path, 0, {
        struct inode *inode = at.dentry->d_inode;
        inode->i_size = size;
        inode->i_blocks = blocks;
        inode_set_atime_to_ts(inode, ((struct timespec64){ 50, 5 }));
        inode_set_mtime_to_ts(inode, ((struct timespec64){ 60, 6 }));
        inode_set_ctime_to_ts(inode, ((struct timespec64){ 70, 7 })); });
}
/* f2fs and ext4 count a block for a small file that they keep in its inode */
static int getattr_inline(NS_ARG const struct path *path, struct kstat *stat, u32 mask, unsigned int flags)
{
    int err = fs_getattr(NS path, stat, mask, flags);
    if (!stat->blocks) stat->blocks = 1;
    return err;
}
CASE(times, "size, times and blocks of an edited backing file, no birth time")
{
    two_partitions();
    disk_file_iops.getattr = getattr_inline;
    for (int i = 0; i < 2; i++) {
        struct kstat st = stat_of(paths[i]);
        u64 ino = st.ino;
        must(edit("/data/mod/hosts", 9000, 24));
        st = stat_of(paths[i]);
        expect_int("size", st.size, 9000);
        expect_int("blocks", st.blocks, 24);
        expect_date("atime", st.atime, 50, 5);
        expect_date("mtime", st.mtime, 60, 6);
        expect_date("ctime", st.ctime, 70, 7);
        expect_int("inode number", st.ino, ino);
        expect_int("device", st.dev, stat_of(stock[i]).dev);
        expect_int("birth time of the backing filesystem", st.result_mask & STATX_BTIME, 0);
        must(edit("/data/mod/hosts", 6, 0));
        expect_int("blocks of a small file kept in its inode", stat_of(paths[i]).blocks, 1);
    }
}

/* cp_statx() copies these fields whatever the mask says: a field that is not marked valid is 0, as on a stock file */
CASE(cleared, "a field that is not marked valid is 0")
{
    two_partitions();
    for (int i = 0; i < 2; i++) {
        struct kstat st = stat_of(paths[i]);
        if (!(st.result_mask & STATX_BTIME)) expect_date("birth time", st.btime, 0, 0);
        if (!(st.result_mask & STATX_DIOALIGN)) expect_str("direct I/O alignment", text("%u %u", st.dio_mem_align, st.dio_offset_align), "0 0");
        if (!(st.result_mask & STATX_WRITE_ATOMIC))
            expect_str("atomic write sizes", text("%u %u %u", st.atomic_write_unit_min, st.atomic_write_unit_max, st.atomic_write_segments_max), "0 0 0");
    }
}

CASE(immutable, "the immutable attribute on erofs only")
{
    two_partitions();
    must(WITH_PATH("/data/mod/hosts", 0, at.dentry->d_inode->i_flags |= S_ENCRYPTED));
    expect_int("the backing file has an attribute of its own", stat_of("/data/mod/hosts").attributes, STATX_ATTR_ENCRYPTED);
    for (int i = 0; i < 2; i++) {
        struct kstat st = stat_of(paths[i]);
        expect_int("attributes", st.attributes, i ? 0 : STATX_ATTR_IMMUTABLE);
        expect_int("attributes_mask", st.attributes_mask, i ? STATX_ATTR_DAX : STATX_ATTR_IMMUTABLE | STATX_ATTR_COMPRESSED | STATX_ATTR_DAX);
    }
}
