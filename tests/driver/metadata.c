/*
 * What stat, access checks and the size of an open file say about a path behind a rule: the dates of a folder that only
 * rules make, the fields of statx, a chmod or chown of the real file, the size after a splice or while a file grows.
 */
#include "kernel.h"

static struct file *open_as_uid(uid_t uid, const char *path, unsigned int flags)
{
    struct task_struct *was = as(uid);
    struct file *f = sys_open(path, flags, 0);
    current = was;
    if (IS_ERR(f)) case_error("open %s: %s", path, error_name(PTR_ERR(f)));
    return f;
}
static struct file *open_file(const char *path, unsigned int flags) { return open_as_uid(0, path, flags); }
static struct kstat stat_as(uid_t uid, const char *path)
{
    struct task_struct *was = as(uid);
    struct kstat st;
    long err = sys_lstat(path, &st);
    current = was;
    if (err) case_error("stat %s: %s", path, error_name(err));
    return st;
}
static struct kstat stat_of(const char *path) { return stat_as(0, path); }
static const char *date(struct timespec64 t) { return text("%lld.%09ld", t.tv_sec, t.tv_nsec); }
static const char *dates_of(const char *path)
{
    struct kstat st = stat_of(path);
    return text("modified %s, changed %s, read %s", date(st.mtime), date(st.ctime), date(st.atime));
}
static s64 modified(const char *path) { return stat_of(path).mtime.tv_sec; }
/* the answer of stat, all of it */
static const char *all_of(uid_t uid, const char *path)
{
    struct kstat st = stat_as(uid, path);
    const char *s = text("mask %x mode %o links %u uid %u gid %u size %lld blocks %llu block %u inode %llu device %llu attributes %llx of %llx, %s, %s, %s, born %s",
                st.result_mask, st.mode, st.nlink, st.uid.val, st.gid.val, st.size, st.blocks, st.blksize, st.ino, (u64)st.dev, st.attributes, st.attributes_mask,
                date(st.mtime), date(st.ctime), date(st.atime), date(st.btime));
#if FROM(6, 1)
    s = text("%s, direct %u %u", s, st.dio_mem_align, st.dio_offset_align);
#endif
    return s;
}
static long may(uid_t uid, const char *path, int mode)
{
    struct task_struct *was = as(uid);
    long err = sys_access(path, mode);
    current = was;
    return err;
}
static long run(uid_t uid, const char *path)
{
    struct task_struct *was = as(uid);
    long err = sys_exec(path);
    current = was;
    return err;
}
static void append(const char *path, const char *more)
{
    struct file *f = open_file(path, O_WRONLY | O_APPEND);
    must(sys_write(f, more, strlen(more)));
    sys_close(f);
}
static int bytes_left(struct file *f)
{
    int n = -1;
    must(sys_ioctl(f, FIONREAD, &n));
    return n;
}
static void forget(void) { drop_caches(); settle(); }

/* ---- a folder that is there because of rules only ---- */
#define REAL "/data/mod/system/app/Radio"
static void radio(void)
{
    boot();
    make_file(REAL "/Radio.apk", "radio");
    must(sys_utimes(REAL, 1500000000));
    must(rule("/system/app/Radio/Radio.apk", REAL "/Radio.apk"));
}
CASE(new_folder_date, "a new folder has the dates of the real folder that its file comes from")
{
    radio();
    expect_str("the dates", dates_of("/system/app/Radio"), dates_of(REAL));
}
CASE(new_folder_date_stays, "a new folder keeps its dates when its inode is made again and after a reload of the driver")
{
    const char *want;
    radio();
    want = dates_of(REAL);
    for (int i = 0; i < 3; i++) {
        expect_str("the dates", dates_of("/system/app/Radio"), want);
        forget();
    }
    must(unload());
    settle();
    must(load());
    must(rule("/system/app/Radio/Radio.apk", REAL "/Radio.apk"));
    expect_str("the dates after the reload", dates_of("/system/app/Radio"), want);
}
CASE(new_folder_update, "a new folder whose rule comes back with an updated module has the date of the update")
{
    radio();
    expect_int("the date", modified("/system/app/Radio"), 1500000000);
    must(rule_del("/system/app/Radio/Radio.apk"));
    must(sys_utimes(REAL, 1600000000));
    must(rule("/system/app/Radio/Radio.apk", REAL "/Radio.apk"));
    expect_int("the date after the update", modified("/system/app/Radio"), 1600000000);
}
CASE(new_folders_nested, "new folders below new folders have the date of the module's folders too")
{
    boot();
    make_file(REAL "/oat/arm64/Radio.odex", "code");
    must(sys_utimes(REAL "/oat/arm64", 1500000000));
    must(sys_utimes(REAL "/oat", 1500000000));
    must(sys_utimes(REAL, 1500000000));
    must(rule("/system/app/Radio/oat/arm64/Radio.odex", REAL "/oat/arm64/Radio.odex"));
    expect_int("the first", modified("/system/app/Radio"), 1500000000);
    expect_int("the second", modified("/system/app/Radio/oat"), 1500000000);
    expect_int("the third", modified("/system/app/Radio/oat/arm64"), 1500000000);
}
CASE(new_folder_more_rules, "a new folder keeps the dates of its first rule when rules from other folders follow")
{
    const char *want;
    radio();
    want = dates_of(REAL);
    for (int i = 0; i < 20; i++) {
        make_file(text("/data/mod/other%02d/lib", i), "library");
        must(rule(text("/system/app/Radio/lib%02d", i), text("/data/mod/other%02d/lib", i)));
        if (i % 5) continue;
        expect_str(text("the dates with %d more", i + 1), dates_of("/system/app/Radio"), want);
        forget();
    }
    expect_str("the dates at the end", dates_of("/system/app/Radio"), want);
}
/* the date is one of the two, now and when the inode is made again */
static void expect_one_of_as(uid_t uid, const char *path, s64 a, s64 b)
{
    s64 first = stat_as(uid, path).mtime.tv_sec;
    if (first != a && first != b) expect_str("the date", text("%lld", first), text("%lld or %lld", a, b));
    forget();
    expect_int("the date when the inode is made again", stat_as(uid, path).mtime.tv_sec, first);
}
static void expect_one_of(const char *path, s64 a, s64 b) { expect_one_of_as(0, path, a, b); }
CASE(new_folder_first_gone, "a new folder whose first rule is deleted has the date of a real folder")
{
    radio();
    make_file("/data/mod/other/lib", "library");
    must(sys_utimes("/data/mod/other", 1400000000));
    must(rule("/system/app/Radio/lib", "/data/mod/other/lib"));
    must(rule_del("/system/app/Radio/Radio.apk"));
    expect_str("the folder", ls(0, "/system/app/Radio"), "lib");
    expect_one_of("/system/app/Radio", 1500000000, 1400000000);
}
CASE(new_folder_whiteout_first, "a new folder that starts with a hidden name has the date of a real folder")
{
    boot();
    make_file(REAL "/Radio.apk", "radio");
    must(sys_utimes(REAL, 1500000000));
    must(rule_hide("/system/app/Radio/old"));
    must(rule("/system/app/Radio/Radio.apk", REAL "/Radio.apk"));
    expect_one_of("/system/app/Radio", 1500000000, modified("/system/app"));
}
CASE(new_folder_rule_gone, "a folder rule is deleted and a rule in it stays: the folder has the date of a real folder")
{
    radio();
    make_file("/data/mod/New/one", "one");
    must(sys_utimes("/data/mod/New", 1400000000));
    must(rule("/system/app/New", "/data/mod/New"));
    must(rule("/system/app/New/two", REAL "/Radio.apk"));
    expect_int("the date of the folder rule", modified("/system/app/New"), 1400000000);
    must(rule_del("/system/app/New"));
    expect_str("the folder", ls(0, "/system/app/New"), "two");
    expect_one_of("/system/app/New", 1500000000, 1400000000);
}
CASE(new_folder_rule_for_one_gone, "a folder rule for one uid is deleted and a rule in it stays: the folder has the date of a real folder")
{
    boot();
    make_file(REAL "/Radio.apk", "radio");
    make_file("/data/mod/New/one", "one");
    must(sys_utimes(REAL, 1500000000));
    must(sys_utimes("/data/mod/New", 1400000000));
    must(rule_for("/system/app/New", "/data/mod/New", 0, ONLY(10001)));
    must(rule_for("/system/app/New/two", REAL "/Radio.apk", 0, ONLY(10001)));
    must(rule_del_for("/system/app/New", ONLY(10001)));
    expect_str("the folder", ls(10001, "/system/app/New"), "two");
    expect_one_of_as(10001, "/system/app/New", 1500000000, 1400000000);
    expect_str("the folder for another uid", look(10002, "/system/app/New"), "ENOENT");
}
CASE(new_folder_only_hidden, "a new folder with nothing but a hidden name has the date of a real folder above it")
{
    static const char *const above[] = { "/system/app", "/system", "/" };
    s64 first;
    bool real = false;
    boot();
    must(rule_hide("/system/app/Radio/old"));
    first = modified("/system/app/Radio");
    for (size_t i = 0; i < ARRAY_SIZE(above); i++) real |= first == modified(above[i]);
    if (!real) expect_str("the date", text("%lld", first), text("that of a folder above it, like %lld", modified("/system/app")));
    forget();
    expect_int("the date when the inode is made again", modified("/system/app/Radio"), first);
}
CASE(new_folder_other_rules, "a new folder with a link or a folder in it has the dates of the real folder around them")
{
    boot();
    make_link("/data/mod/a/link", "/system/etc/hosts");
    make_file("/data/mod/b/lib/x.so", "library");
    must(rule("/system/a/link", "/data/mod/a/link"));
    must(rule("/system/b/lib", "/data/mod/b/lib"));
    expect_str("around a link", dates_of("/system/a"), dates_of("/data/mod/a"));
    expect_str("around a folder", dates_of("/system/b"), dates_of("/data/mod/b"));
}

CASE(stock_folder_date, "a stock folder with rules in it keeps its own stat answer, for an excluded uid too")
{
    const char *app, *etc;
    boot();
    app = all_of(0, "/system/app");
    etc = all_of(0, "/system/etc");
    make_file(REAL "/Radio.apk", "radio");
    must(rule("/system/app/Radio/Radio.apk", REAL "/Radio.apk"));
    must(rule("/system/etc/hosts", REAL "/Radio.apk"));
    must(uid_exclude(10001));
    for (int i = 0; i < 2; i++) {
        expect_str("around the new folder", all_of(0, "/system/app"), app);
        expect_str("around the file", all_of(10002, "/system/etc"), etc);
        expect_str("the excluded uid", all_of(10001, "/system/app"), app);
        expect_str("the new folder for the excluded uid", look(10001, "/system/app/Radio"), "ENOENT");
        expect_str("the listing for the excluded uid", ls(10001, "/system/app"), "Clock");
        forget();
    }
}
CASE(folder_rule_date, "a folder rule shows the dates of its real folder, also when they change")
{
    boot();
    make_file("/data/mod/Clock/one", "one");
    must(rule("/system/app/Clock", "/data/mod/Clock"));
    expect_str("the dates", dates_of("/system/app/Clock"), dates_of("/data/mod/Clock"));
    must(sys_utimes("/data/mod/Clock", 1500000000));
    expect_str("after a change", dates_of("/system/app/Clock"), dates_of("/data/mod/Clock"));
    must(sys_unlink("/data/mod/Clock/one"));
    expect_str("after a delete in it", dates_of("/system/app/Clock"), dates_of("/data/mod/Clock"));
}
CASE(new_folder_look, "a new folder is root's, 0755, and a chmod, chown or touch of it does not reach the module's folder")
{
    struct kstat st;
    const char *real;
    boot();
    mount_fs(FS_EXT4, "/disk", 0);
    make_file_as("/data/mod/box/file", "file", 0600, 10001, 10001);
    must(sys_chmod("/data/mod/box", 0700));
    must(sys_chown("/data/mod/box", 10001, 10001));
    must(rule("/disk/box/file", "/data/mod/box/file"));
    real = all_of(0, "/data/mod/box");
    st = stat_of("/disk/box");
    expect_str("the folder", text("%o %u %u", st.mode, st.uid.val, st.gid.val), "40755 0 0");
    expect_int("the size", st.size, 4096);
    expect_int("the links", st.nlink, 2);
    expect_int("the device", st.dev, stat_of("/disk").dev);
    sys_chmod("/disk/box", 0777);
    sys_chown("/disk/box", 10002, 10002);
    sys_utimes("/disk/box", 1000);
    expect_str("the module's folder", all_of(0, "/data/mod/box"), real);
}
CASE(new_folder_source_gone, "the module's folder is deleted below a rule: the new folder still answers, nothing stays in use")
{
    struct kstat st;
    boot();
    mount_fs(FS_F2FS, "/data/box", 0);
    make_file("/data/box/Radio/Radio.apk", "radio");
    must(rule("/system/app/Radio/Radio.apk", "/data/box/Radio/Radio.apk"));
    must(sys_unlink("/data/box/Radio/Radio.apk"));
    must(sys_rmdir("/data/box/Radio"));
    forget();
    expect_ok("stat", sys_stat("/system/app/Radio", &st));
    expect_str("the file", look(0, "/system/app/Radio/Radio.apk"), "ENOENT");
    must(rule_del("/system/app/Radio/Radio.apk"));
    expect_str("the folder after the delete", look(0, "/system/app/Radio"), "ENOENT");
    forget();
    expect_ok("umount what the rule came from", sys_umount("/data/box"));
}
static void look_at_radio(void *out) { *(const char **)out = look(10001, "/system/app/Radio"); }
CASE(new_folder_race, "a rule is deleted while another process looks at its new folder")
{
    const char *came = NULL;
    struct flow *f;
    radio();
    f = start_until("iget5_locked", 10001, look_at_radio, &came);
    must(rule_del("/system/app/Radio/Radio.apk"));
    settle();
    finish(f);
    if (strcmp(came, "ENOENT")) expect_str("the other process", came, "folder");
    expect_str("afterwards", look(10001, "/system/app/Radio"), "ENOENT");
}
CASE(new_folder_no_memory, "a rule with new folders, one allocation of the driver failing after the other")
{
    int err = -ENOMEM;
    boot();
    make_file(REAL "/oat/Radio.odex", "code");
    for (int n = 1; err && n < 60; n++) {
        fail_alloc_at = n;
        err = rule("/system/app/Radio/oat/Radio.odex", REAL "/oat/Radio.odex");
        fail_alloc_at = 0;
        if (err) {
            expect_error("add", err, ENOMEM);
            expect_str("no folder is left", ls(0, "/system/app"), "Clock");
        }
        settle();
    }
    expect_ok("add in the end", err);
    expect_str("the file", cat(0, "/system/app/Radio/oat/Radio.odex"), "code");
}

/* ---- the fields of statx ---- */
static void expect_cleared(const char *path)
{
    struct kstat st = stat_of(path);
    if (!(st.result_mask & STATX_BTIME)) expect_str(text("%s: the birth time, not marked valid", path), date(st.btime), date((struct timespec64){ 0, 0 }));
#if FROM(6, 1)
    if (!(st.result_mask & STATX_DIOALIGN)) expect_str(text("%s: the direct I/O alignment, not marked valid", path), text("%u %u", st.dio_mem_align, st.dio_offset_align), "0 0");
#endif
#if FROM(6, 18)
    if (!(st.result_mask & STATX_WRITE_ATOMIC))
        expect_str(text("%s: the atomic write sizes, not marked valid", path), text("%u %u %u %u", st.atomic_write_unit_min, st.atomic_write_unit_max, st.atomic_write_segments_max, st.atomic_write_unit_max_opt), "0 0 0 0");
#endif
}
static void redirect_all(int root, int data)
{
    boot_with(root, data, 0);
    make_file("/data/mod/hosts", "module");
    make_link("/data/mod/link", "hosts");
    make_file("/data/mod/Clock/one", "one");
    must(rule("/system/etc/hosts", "/data/mod/hosts"));
    must(rule("/system/etc/link", "/data/mod/link"));
    must(rule("/system/app/Clock", "/data/mod/Clock"));
    must(rule("/system/new/hosts", "/data/mod/hosts"));
}
static const char *const redirected[] = { "/system/etc/hosts", "/system/etc/link", "/system/app/Clock", "/system/app/Clock/one", "/system/new", "/system/new/hosts" };
CASE(statx_erofs, "statx on erofs: a field that is not marked valid is 0, as on a stock file")
{
    redirect_all(FS_EROFS, FS_F2FS);
    expect_cleared("/system/etc/passwd");
    for (size_t i = 0; i < ARRAY_SIZE(redirected); i++) expect_cleared(redirected[i]);
}
CASE(statx_squashfs, "statx on squashfs: a field that is not marked valid is 0, as on a stock file")
{
    redirect_all(FS_SQUASHFS, FS_EXT4);
    expect_cleared("/system/etc/passwd");
    for (size_t i = 0; i < ARRAY_SIZE(redirected); i++) expect_cleared(redirected[i]);
}
static void no_birth_time(int root)
{
    struct kstat st;
    redirect_all(root, FS_EXT4);
    st = stat_of("/system/etc/hosts");
    expect_int("the birth time is marked valid", st.result_mask & STATX_BTIME, 0);
    expect_int("the basic fields are", st.result_mask & STATX_BASIC_STATS, STATX_BASIC_STATS);
    expect_int("the size", st.size, 6);
    expect_str("the dates", dates_of("/system/etc/hosts"), dates_of("/data/mod/hosts"));
    expect_int("the attributes", st.attributes, stat_of("/system/etc/passwd").attributes);
    expect_int("the known attributes", st.attributes_mask, stat_of("/system/etc/passwd").attributes_mask);
    expect_int("the device", st.dev, stat_of("/system/etc/passwd").dev);
}
CASE(statx_as_erofs, "statx on erofs: size and dates of the real file, attributes of the partition, no birth time") { no_birth_time(FS_EROFS); }
CASE(statx_as_squashfs, "statx on squashfs: size and dates of the real file, attributes of the partition, no birth time") { no_birth_time(FS_SQUASHFS); }
CASE(statx_ext4, "statx on an ext4 partition: birth time and direct I/O alignment of the real file, marked valid")
{
    struct kstat st, real;
    redirect_all(FS_EXT4, FS_F2FS);
    st = stat_of("/system/etc/hosts");
    real = stat_of("/data/mod/hosts");
    expect_int("the valid fields", st.result_mask, real.result_mask);
    expect_int("the birth time is one of them", st.result_mask & STATX_BTIME, STATX_BTIME);
    expect_str("the birth time", date(st.btime), date(real.btime));
#if FROM(6, 1)
    expect_str("the direct I/O alignment", text("%u %u", st.dio_mem_align, st.dio_offset_align), "4096 4096");
#endif
}
CASE(partition_look, "a redirected file has the filesystem and device of the partition and the label of the real file")
{
    struct kstatfs fs;
    char label[64] = "";
    boot();
    make_file("/data/mod/hosts", "module");
    set_label("/data/mod/hosts", "u:object_r:system_file:s0");
    must(rule("/system/etc/hosts", "/data/mod/hosts"));
    must(sys_statfs("/system/etc/hosts", &fs));
    expect_int("the filesystem", fs.f_type, EROFS_SUPER_MAGIC_V1);
    expect_int("the device", stat_of("/system/etc/hosts").dev, stat_of("/system/etc").dev);
    must(sys_getxattr("/system/etc/hosts", XATTR_NAME_SELINUX, label, sizeof(label)));
    expect_str("the label", label, "u:object_r:system_file:s0");
    expect_error("a rule within one filesystem", rule("/data/other", "/data/mod/hosts"), EXDEV);
}

/* ---- chmod and chown of the real file ---- */
#define TOOL "/data/mod/tool"
static void tool(umode_t mode)
{
    boot();
    make_file_as(TOOL, "module", mode, 0, 0);
    make_file("/system/etc/tool", "stock");
    must(rule("/system/etc/tool", TOOL));
}
CASE(real_chmod_more, "chmod 755 of the real file: another uid may execute the redirected one")
{
    tool(0644);
    expect_error("execute before", run(2000, "/system/etc/tool"), EACCES);
    must(sys_chmod(TOOL, 0755));
    expect_int("the mode in stat", stat_of("/system/etc/tool").mode & 07777, 0755);
    expect_ok("access", may(2000, "/system/etc/tool", MAY_EXEC));
    expect_ok("execute", run(2000, "/system/etc/tool"));
    expect_ok("execute as root", run(0, "/system/etc/tool"));
}
CASE(real_chmod_less, "chmod 600 of the real file: another uid may not read the redirected one")
{
    tool(0644);
    expect_str("before", cat(2000, "/system/etc/tool"), "module");
    must(sys_chmod(TOOL, 0600));
    expect_str("read", cat(2000, "/system/etc/tool"), "EACCES");
    expect_error("access", may(2000, "/system/etc/tool", MAY_READ), EACCES);
    expect_str("read as root", cat(0, "/system/etc/tool"), "module");
}
CASE(real_chmod_back, "chmod of the real file to and fro, with the file open each time: the last one is in force")
{
    struct file *open[6];
    tool(0644);
    for (int i = 0; i < 6; i++) {
        must(sys_chmod(TOOL, i % 2 ? 0644 : 0755));
        expect_str(text("execute after chmod %d", i + 1), error_name(run(2000, "/system/etc/tool")), i % 2 ? "EACCES" : "ok");
        open[i] = open_as_uid(2000, "/system/etc/tool", O_RDONLY);
    }
    for (int i = 0; i < 6; i++) {
        char buf[16] = "";
        expect_int("each open file is read", sys_read(open[i], buf, sizeof(buf)), 6);
        sys_close(open[i]);
    }
}
CASE(real_chown, "chown of the real file: the new owner and the new group may read the redirected one, the old may not")
{
    tool(0640);
    expect_str("before", cat(10100, "/system/etc/tool"), "EACCES");
    must(sys_chown(TOOL, 10100, 0));
    expect_str("the owner", cat(10100, "/system/etc/tool"), "module");
    must(sys_chown(TOOL, 0, 10200));
    expect_str("the group", cat(10200, "/system/etc/tool"), "module");
    expect_str("the old owner", cat(10100, "/system/etc/tool"), "EACCES");
}
CASE(real_chmod_one_uid, "chmod of the real file behind a rule for one uid")
{
    boot();
    make_file("/data/mod/hosts", "for one");
    must(rule_for("/system/etc/hosts", "/data/mod/hosts", 0, ONLY(10001)));
    expect_str("before", cat(10001, "/system/etc/hosts"), "for one");
    must(sys_chmod("/data/mod/hosts", 0600));
    expect_str("the one", cat(10001, "/system/etc/hosts"), "EACCES");
    expect_str("another", cat(10002, "/system/etc/hosts"), "stock hosts");
}

CASE(real_chmod_folder, "chmod and chown of what lies behind a folder rule are in force at the next open")
{
    boot();
    make_file("/data/mod/Clock/lib/one", "one");
    must(rule("/system/app/Clock", "/data/mod/Clock"));
    expect_str("before", cat(2000, "/system/app/Clock/lib/one"), "one");
    must(sys_chmod("/data/mod/Clock/lib/one", 0600));
    expect_str("the file", cat(2000, "/system/app/Clock/lib/one"), "EACCES");
    must(sys_chown("/data/mod/Clock/lib/one", 2000, 2000));
    expect_str("the new owner", cat(2000, "/system/app/Clock/lib/one"), "one");
    must(sys_chmod("/data/mod/Clock", 0700));
    expect_str("the folder", ls(2000, "/system/app/Clock"), "EACCES");
    must(sys_chmod("/data/mod/Clock", 0755));
    expect_str("the folder again", ls(2000, "/system/app/Clock"), "lib");
}
CASE(real_chmod_open_file, "a process with the redirected file open reads, writes and maps on after chmod and chown of the real file")
{
    struct file *f, *w;
    struct vm_area_struct *vma;
    char buf[16] = "";
    boot();
    mount_fs(FS_EXT4, "/disk", 0);
    make_file("/data/mod/tool", "0123456789");
    must(rule("/disk/tool", "/data/mod/tool"));
    f = open_as_uid(2000, "/disk/tool", O_RDONLY);
    w = open_file("/disk/tool", O_RDWR);
    vma = sys_mmap(f, false, false);
    must(IS_ERR(vma) ? PTR_ERR(vma) : 0);
    must(sys_chmod("/data/mod/tool", 0600));
    must(sys_chown("/data/mod/tool", 10100, 10100));
    sys_access("/disk/tool", MAY_READ);
    forget();
    expect_int("read", sys_read(f, buf, 4), 4);
    expect_str("its text", buf, "0123");
    expect_int("write", sys_write(w, "abcdefghijkl", 12), 12);
    expect_int("the size through the writer", bytes_left(w), 0);
    expect_int("the mapping", read_mapping(vma, buf, 4, 0), 4);
    expect_str("its text", text("%.4s", buf), "abcd");
    expect_ok("fsync", sys_fsync(w));
    expect_int("the end", sys_lseek(f, 0, SEEK_END), 12);
    sys_munmap(vma);
    sys_close(f);
    sys_close(w);
    expect_str("the real file", cat(0, "/data/mod/tool"), "abcdefghijkl");
}
CASE(real_unchanged, "a file behind a rule that nobody changed keeps its inode: an open one is not shown as deleted")
{
    static const umode_t modes[] = { 0644, 04755, 02755, 06711 };
    boot();
    for (size_t i = 0; i < ARRAY_SIZE(modes); i++) {
        const char *path = text("/system/etc/tool%zu", i), *real = text("/data/mod/tool%zu", i);
        struct file *f;
        make_file_as(real, "tool", modes[i], 0, 2000);
        must(rule(path, real));
        f = open_file(path, O_RDONLY);
        for (int n = 0; n < 3; n++) expect_int("the mode without setuid and setgid", stat_as(10001, path).mode & 07777, modes[i] & 0777);
        append(real, " and more");
        sys_close(open_as_uid(0, path, O_RDONLY));
        expect_str(text("the open file, mode %o", modes[i]), file_path(f), path);
        sys_close(f);
    }
}
CASE(real_chmod_path, "chmod and chown of the real file: a file that is open keeps its path, it is not shown as deleted")
{
    struct file *f;
    tool(0644);
    f = open_as_uid(2000, "/system/etc/tool", O_RDONLY);
    must(sys_chmod(TOOL, 0755));
    expect_ok("execute after chmod", run(2000, "/system/etc/tool"));
    expect_str("the open file after chmod", file_path(f), "/system/etc/tool");
    must(sys_chown(TOOL, 0, 2000));
    expect_str("read after chown", cat(10001, "/system/etc/tool"), "module");
    expect_str("the open file after chown", file_path(f), "/system/etc/tool");
    sys_close(f);
}
CASE(real_chmod_mounted, "chmod of the real file: a bind mount on the redirected name stays in force and can be taken off")
{
    tool(0644);
    expect_str("before", cat(2000, "/system/etc/tool"), "module");
    make_file("/data/other", "mounted");
    bind_mount("/data/other", "/system/etc/tool");
    must(sys_chmod(TOOL, 0600));
    expect_str("the text at the name", cat(2000, "/system/etc/tool"), "mounted");
    expect_ok("umount", sys_umount("/system/etc/tool"));
    expect_str("without the mount", cat(2000, "/system/etc/tool"), "EACCES");
}
/* execve() takes setuid and setgid from the inode of the open file, not from stat */
CASE(real_chmod_setuid, "chmod u+s and g+s of the real file: a program started through the rule does not get the rights of its owner")
{
    static const umode_t modes[] = { 04755, 02755, 06711 };
    tool(0755);
    expect_ok("execute before", run(2000, "/system/etc/tool"));
    for (size_t i = 0; i < ARRAY_SIZE(modes); i++) {
        struct file *f;
        must(sys_chmod(TOOL, modes[i]));
        expect_ok(text("execute, mode %o", modes[i]), run(2000, "/system/etc/tool"));
        f = open_file("/system/etc/tool", O_RDONLY);
        expect_int(text("setuid and setgid of the open file, mode %o", modes[i]), file_inode(f)->i_mode & (S_ISUID | S_ISGID), 0);
        sys_close(f);
    }
}
CASE(chmod_through_rule, "chmod and chown through the rule reach the real file and are in force at once")
{
    struct file *f;
    boot();
    mount_fs(FS_EXT4, "/disk", 0);
    make_file("/data/mod/tool", "module");
    must(rule("/disk/tool", "/data/mod/tool"));
    f = open_file("/disk/tool", O_RDONLY);
    must(sys_chmod("/disk/tool", 0750));
    must(sys_chown("/disk/tool", 0, 2000));
    expect_ok("the group", run(2000, "/disk/tool"));
    expect_error("another uid", run(2001, "/disk/tool"), EACCES);
    expect_int("the mode of the real file", stat_of("/data/mod/tool").mode & 07777, 0750);
    expect_int("the group of the real file", stat_of("/data/mod/tool").gid.val, 2000);
    expect_str("the open file", file_path(f), "/disk/tool");
    sys_close(f);
}
/* /proc/<pid>/maps and fd: the cache entry of a path goes when an excluded app and another one take turns with it */
CASE(turns_open_path, "an excluded app and another one take turns with a path: the open files of both keep their path, without (deleted)")
{
    struct file *a, *b, *c;
    boot();
    make_file("/data/m/hosts", "module");
    must(rule("/system/etc/hosts", "/data/m/hosts"));
    must(uid_exclude(10256));
    for (int round = 0; round < 2; round++) {
        a = open_as_uid(10100, "/system/etc/hosts", O_RDONLY);
        expect_str("the app, alone", file_path(a), "/system/etc/hosts");
        b = open_as_uid(10256, "/system/etc/hosts", O_RDONLY);
        c = open_as_uid(10101, "/system/etc/hosts", O_RDONLY);
        expect_str("the app", file_path(a), "/system/etc/hosts");
        expect_str("the excluded app", file_path(b), "/system/etc/hosts");
        expect_str("another app", file_path(c), "/system/etc/hosts");
        expect_str("the content for the excluded app", cat(10256, "/system/etc/hosts"), "stock hosts");
        sys_close(a); sys_close(b); sys_close(c);
    }
    a = open_as_uid(10100, "/system/etc/hosts", O_RDONLY);
    must(rule_del("/system/etc/hosts"));
    expect_str("stock again", cat(10100, "/system/etc/hosts"), "stock hosts");
    expect_str("open since before the rule went", file_path(a), "/system/etc/hosts");
    sys_close(a);
}
CASE(turns_folder, "the same in an injected folder and its subfolder, and in one on another mount")
{
    struct file *f[3];
    static const char *const at[] = { "/system/etc/new/a", "/system/etc/new/sub/b", "/vendor/etc/c" };
    boot();
    mount_fs(FS_EXT4, "/vendor", 0);
    make_file("/data/m/new/a", "a"); make_file("/data/m/new/sub/b", "b"); make_file("/data/m/c", "c"); make_dir("/vendor/etc", 0755); make_file("/vendor/etc/c", "stock c");
    must(rule("/system/etc/new", "/data/m/new"));
    must(rule("/vendor/etc/c", "/data/m/c"));
    must(uid_exclude(10256));
    for (int i = 0; i < 3; i++) f[i] = open_as_uid(10100, at[i], O_RDONLY);
    for (int i = 0; i < 3; i++) cat(10256, at[i]);
    for (int i = 0; i < 3; i++) { expect_str("the open file", file_path(f[i]), at[i]); sys_close(f[i]); }
}
CASE(turns_deleted, "a real file that is deleted while it is open is shown as deleted, also after an excluded app had its turn")
{
    struct file *a, *b;
    boot();
    mount_fs(FS_EXT4, "/vendor", 0);
    make_file("/data/m/c", "c"); make_dir("/vendor/etc", 0755); make_file("/vendor/etc/c", "stock c");
    must(rule("/vendor/etc/c", "/data/m/c"));
    must(uid_exclude(10256));
    a = open_as_uid(10100, "/vendor/etc/c", O_RDONLY);
    b = open_as_uid(10256, "/vendor/etc/c", O_RDONLY);
    cat(10100, "/vendor/etc/c");
    must(sys_unlink("/data/m/c"));
    expect_str("the real file is gone", file_path(a), "/vendor/etc/c (deleted)");
    expect_str("the stock one is not", file_path(b), "/vendor/etc/c");
    sys_close(a); sys_close(b);
}
static void turns_at(const char *path, const char *now)
{
    struct file *a = open_as_uid(10100, path, O_RDONLY), *b = open_as_uid(10256, path, O_RDONLY);
    cat(10100, path);
    expect_str("the open file of the app", file_path(a), now);
    expect_str("the open file of the excluded app", file_path(b), now);
    sys_close(a); sys_close(b);
}
CASE(turns_link, "a rule whose path goes through a link: the open files name the place the link leads to, as every file does")
{
    boot();
    mount_fs(FS_EXT4, "/vendor", 0);
    make_file("/system/product/etc/c", "stock"); make_link("/product", "/system/product");
    make_file("/vendor/odm/etc/c", "stock"); make_link("/odm/etc", "/vendor/odm/etc"); make_link("/etc", "/system/etc");
    make_file("/data/m/c", "module"); make_file("/data/m/sub/d", "module");
    must(rule("/product/etc/c", "/data/m/c"));
    must(rule("/odm/etc/c", "/data/m/c"));
    must(rule("/etc/hosts", "/data/m/c"));
    must(rule("/system/etc/passwd", "/data/m/c"));
    must(rule("/product/new", "/data/m/sub"));
    must(uid_exclude(10256));
    turns_at("/product/etc/c", "/system/product/etc/c");
    turns_at("/odm/etc/c", "/vendor/odm/etc/c");
    turns_at("/system/etc/hosts", "/system/etc/hosts");
    turns_at("/system/etc/passwd", "/system/etc/passwd");
}
CASE(turns_rule_gone, "the rules go while their files are open: the open files on another mount still have their whole path")
{
    struct file *a, *b;
    boot();
    mount_fs(FS_EXT4, "/vendor", 0);
    make_dir("/vendor/etc", 0755); make_file("/vendor/etc/c", "stock"); make_file("/data/m/c", "module"); make_file("/data/m/new/d", "d");
    must(rule("/vendor/etc/c", "/data/m/c")); must(rule("/vendor/etc/new", "/data/m/new"));
    a = open_as_uid(10100, "/vendor/etc/c", O_RDONLY);
    b = open_as_uid(10100, "/vendor/etc/new/d", O_RDONLY);
    must(rule_del("/vendor/etc/c")); must(rule_del("/vendor/etc/new"));
    expect_str("stock again", cat(10100, "/vendor/etc/c"), "stock");
    expect_str("gone", cat(10100, "/vendor/etc/new/d"), "ENOENT");
    expect_str("the open file", file_path(a), "/vendor/etc/c");
    sys_close(a); sys_close(b);
}
CASE(turns_bind_mount, "a rule in a folder that is mounted from another one: the path of the mount")
{
    boot();
    mount_fs(FS_EXT4, "/vendor", 0);
    make_file("/vendor/media/x/c", "stock"); make_dir("/storage", 0755); make_file("/data/m/c", "module");
    bind_mount("/vendor/media", "/storage");
    must(rule("/storage/x/c", "/data/m/c"));
    must(uid_exclude(10256));
    turns_at("/storage/x/c", "/storage/x/c");
}
static void turns_dropped_mount(bool hide)
{
    boot();
    mount_fs(FS_EXT4, "/vendor", 0);
    make_file("/vendor/media/x/c", "stock"); make_dir("/storage", 0755); make_file("/data/m/c", "module"); make_dir("/data/m/media", 0755);
    bind_mount("/vendor/media", "/storage");
    must(hide ? rule_hide("/vendor/media") : rule_replace("/vendor/media", "/data/m/media"));
    must(rule("/storage/x/c", "/data/m/c"));
    must(uid_exclude(10256));
    turns_at("/storage/x/c", "/storage/x/c");
}
CASE(turns_mount_replaced, "the same where the mounted folder is replaced, which drops its entry: no \" (deleted)\" in the middle of the path") { turns_dropped_mount(false); }
CASE(turns_mount_hidden, "the same where the mounted folder is hidden") { turns_dropped_mount(true); }
CASE(turns_short_buffer, "the path of such an open file does not fit into the buffer: an error, nothing outside it is written")
{
    struct file *a;
    char buf[64];
    boot();
    make_file("/data/m/hosts", "module");
    must(rule("/system/etc/hosts", "/data/m/hosts"));
    must(uid_exclude(10256));
    a = open_as_uid(10100, "/system/etc/hosts", O_RDONLY);
    cat(10256, "/system/etc/hosts");
    for (int len = 0; len < 30; len++) {
        char *p;
        memset(buf, 'x', sizeof(buf));
        p = d_path(&a->f_path, buf + 8, len);
        expect_str("the answer", IS_ERR(p) ? error_name(PTR_ERR(p)) : p, len < 18 ? "ENAMETOOLONG" : "/system/etc/hosts");
        for (int i = 0; i < 64; i++) if ((i < 8 || i >= 8 + len) && buf[i] != 'x') expect_int("written outside at", i, -1);
    }
    sys_close(a);
}
CASE(real_chmod_excluded, "chmod of the real file changes nothing for an excluded uid")
{
    const char *stock;
    tool(0644);
    must(uid_exclude(10001));
    stock = all_of(10001, "/system/etc/tool");
    must(sys_chmod(TOOL, 0600));
    expect_str("the text", cat(10001, "/system/etc/tool"), "stock");
    expect_str("stat", all_of(10001, "/system/etc/tool"), stock);
    expect_str("the listing", ls(10001, "/system/etc"), "hosts passwd tool");
}
/* chattr of a file on the disk that is in use */
static long chattr(const char *path, unsigned int flag, bool on)
{
    return WITH_PATH(path, 0, {
        struct inode *inode = at.dentry->d_inode;
        inode->i_flags = on ? inode->i_flags | flag : inode->i_flags & ~flag;
        NODE(inode)->flags = inode->i_flags; });
}
CASE(real_chattr, "chattr of the real file is followed at the next open, on and off, for each flag that counts")
{
    static const unsigned int flags[] = { S_IMMUTABLE, S_APPEND, S_SYNC, S_DIRSYNC, S_VERITY };
    struct file *f;
    boot();
    mount_fs(FS_EXT4, "/disk", 0);
    make_file("/data/mod/tool", "module");
    must(rule("/disk/tool", "/data/mod/tool"));
    must(may(0, "/disk/tool", MAY_WRITE));
    must(chattr("/data/mod/tool", S_IMMUTABLE, true));
    expect_error("write to an immutable file", may(0, "/disk/tool", MAY_WRITE), EPERM);
    must(chattr("/data/mod/tool", S_IMMUTABLE, false));
    expect_ok("write to it afterwards", may(0, "/disk/tool", MAY_WRITE));
    must(chattr("/data/mod/tool", S_APPEND, true));
    f = sys_open("/disk/tool", O_WRONLY, 0);
    expect_error("open an append-only file to write", IS_ERR(f) ? PTR_ERR(f) : 0, EPERM);
    if (!IS_ERR(f)) sys_close(f);
    append("/disk/tool", "+");
    must(chattr("/data/mod/tool", S_APPEND, false));
    for (size_t i = 0; i < ARRAY_SIZE(flags); i++)
        for (int on = 1; on >= 0; on--) {
            must(chattr("/data/mod/tool", flags[i], on));
            f = open_file("/disk/tool", O_RDONLY);
            expect_int(text("flag %x", flags[i]), !!(file_inode(f)->i_flags & flags[i]), on);
            sys_close(f);
        }
}
CASE(real_replaced, "the real file is replaced by a rename: the new text, size and mode are there at the next open")
{
    struct file *f;
    char buf[16] = "";
    tool(0644);
    f = open_as_uid(2000, "/system/etc/tool", O_RDONLY);
    make_file_as("/data/mod/sed", "edited text", 0755, 0, 0);
    must(sys_rename("/data/mod/sed", TOOL));
    expect_str("the text", cat(2000, "/system/etc/tool"), "edited text");
    expect_int("the size", stat_of("/system/etc/tool").size, 11);
    expect_ok("execute", run(2000, "/system/etc/tool"));
    expect_int("the old file is still read", sys_read(f, buf, sizeof(buf)), 6);
    sys_close(f);
}
/* an editor saves by renaming the file to a backup and writing a new one with the name */
static void save(const char *path, const char *content)
{
    struct file *f = sys_open(path, O_WRONLY | O_CREAT | O_EXCL, 0644);
    must(IS_ERR(f) ? PTR_ERR(f) : 0);
    expect_int("written", sys_write(f, content, strlen(content)), strlen(content));
    sys_close(f);
}
static void edited(const char *when, uid_t uid, const char *want) { expect_str(when, cat(uid, "/system/etc/tool"), want); }
CASE(real_saved_by_editor, "the real file is renamed to a backup and written anew, as vim does: the new file is there, also when the backup goes")
{
    struct file *f;
    char buf[16] = "";
    tool(0644);
    f = open_as_uid(2000, "/system/etc/tool", O_RDONLY);
    must(sys_rename(TOOL, TOOL "~"));
    edited("while only the backup is there", 2000, "module");
    save(TOOL, "new text");
    edited("with the new file", 2000, "new text");
    edited("another app", 10001, "new text");
    expect_int("the size", stat_of("/system/etc/tool").size, 8);
    must(sys_unlink(TOOL "~"));
    edited("without the backup", 2000, "new text");
    expect_int("the old file is still read", sys_read(f, buf, sizeof(buf)), 6);
    sys_close(f);
    for (int round = 0; round < 3; round++) {
        must(sys_rename(TOOL, TOOL "~"));
        save(TOOL, text("round %d", round));
        edited("saved again", 2000, text("round %d", round));
    }
    must(rule_del("/system/etc/tool"));
    edited("without the rule", 2000, "stock");
}
CASE(real_saved_unseen, "the real file is renamed, written anew and the backup deleted before anybody opens it again: the new file is there")
{
    tool(0644);
    must(sys_rename(TOOL, TOOL "~"));
    save(TOOL, "new text");
    must(sys_unlink(TOOL "~"));
    edited("the first open", 2000, "new text");
    expect_str("the listing", ls(2000, "/system/etc"), "hosts passwd tool");
}
CASE(real_renamed_only, "the real file is only renamed: it is still used, one inode and the same open file, until it is deleted")
{
    tool(0644);
    edited("before", 2000, "module");
    must(sys_rename(TOOL, TOOL ".off"));
    for (int i = 0; i < 3; i++) edited("renamed", 2000, "module");
    must(sys_rename(TOOL ".off", TOOL));
    edited("back again", 2000, "module");
    must(sys_rename(TOOL, "/data/mod/dir-moved"));
    save("/data/mod/tool.other", "other");
    edited("another new file beside it", 2000, "module");
    must(sys_unlink("/data/mod/dir-moved"));
    expect_str("deleted", cat(2000, "/system/etc/tool"), "ENOENT");
    save(TOOL, "made again");
    edited("made again", 2000, "made again");
}
CASE(real_saved_twice, "saved with a backup, and then only renamed over that backup: the renamed file is used, until the new one is there")
{
    struct file *f;
    tool(0644);
    must(sys_rename(TOOL, TOOL "~"));
    save(TOOL, "second");
    edited("saved", 2000, "second");
    must(sys_rename(TOOL, TOOL "~"));
    edited("while only the backup is there", 2000, "second");
    f = open_as_uid(2000, "/system/etc/tool", O_RDONLY);
    for (int i = 0; i < 3; i++) edited("again", 2000, "second");
    expect_str("the open file", file_path(f), "/system/etc/tool");
    sys_close(f);
    save(TOOL, "third");
    edited("the next one", 2000, "third");
}
CASE(real_moved_away, "the real file goes to another folder, where a file with the name of the path lies: that one is never taken")
{
    tool(0644);
    make_dir("/data/bak", 0755); make_file("/data/bak/tool", "foreign");
    must(sys_rename(TOOL, "/data/bak/tool.1"));
    edited("moved", 2000, "module");
    save(TOOL, "new text");
    edited("written anew", 2000, "new text");
    must(sys_unlink("/data/bak/tool.1"));
    edited("without the backup", 2000, "new text");
    must(sys_rename(TOOL, TOOL "~"));
    save(TOOL, "third");
    edited("saved with a backup", 2000, "third");
    must(sys_rename(TOOL "~", "/data/bak/tool.2"));
    edited("the backup is moved", 2000, "third");
}
CASE(real_saved_listed, "the rule list names the file that is shown, and a rule made from it shows the same")
{
    tool(0644);
    must(sys_rename(TOOL, TOOL "~"));
    expect_str("only renamed", rules(), "/system/etc/tool -> " TOOL "~");
    save(TOOL, "new text");
    expect_str("saved", rules(), "/system/etc/tool -> " TOOL);
    edited("saved", 2000, "new text");
    expect_str("used", rules(), "/system/etc/tool -> " TOOL);
}
CASE(real_renamed_chmod, "the real file is only renamed and gets another mode: the inode in use has it, an open file keeps its path")
{
    struct file *f;
    tool(0644);
    f = open_as_uid(2000, "/system/etc/tool", O_RDONLY);
    must(sys_rename(TOOL, TOOL ".off"));
    must(sys_chmod(TOOL ".off", 0600));
    expect_int("the mode", stat_of("/system/etc/tool").mode & 07777, 0600);
    expect_str("the open file", file_path(f), "/system/etc/tool");
    sys_close(f);
}
CASE(real_other_name, "a real file whose name is not that of the path: a file with the name of the path beside it is not taken")
{
    boot();
    make_file("/data/mod/real", "module");
    make_file("/data/mod/hosts", "not this one");
    must(rule("/system/etc/hosts", "/data/mod/real"));
    expect_str("the text", cat(2000, "/system/etc/hosts"), "module");
    must(sys_rename("/data/mod/real", "/data/mod/real~"));
    expect_str("renamed", cat(2000, "/system/etc/hosts"), "module");
    save("/data/mod/new", "edited");
    must(sys_rename("/data/mod/new", "/data/mod/real~"));
    expect_str("replaced by a rename", cat(2000, "/system/etc/hosts"), "edited");
}
CASE(real_new_type, "the real file is renamed and a folder or a link has its name now: the file of the rule stays")
{
    tool(0644);
    must(sys_rename(TOOL, TOOL "~"));
    make_dir(TOOL, 0755);
    edited("a folder with the name", 2000, "module");
}
static void read_tool(void *out) { *(const char **)out = cat(2000, "/system/etc/tool"); }
CASE(real_chmod_race, "the real file is made private while another process opens the redirected one")
{
    static const char *const places[] = { "rcu_read_lock", "iget5_locked", "kmalloc" };
    tool(0644);
    for (size_t i = 0; i < ARRAY_SIZE(places); i++) {
        const char *came = NULL;
        struct flow *f;
        must(sys_chmod(TOOL, 0644));
        forget();
        f = start_until(places[i], 2000, read_tool, &came);
        must(sys_chmod(TOOL, 0600));
        expect_str("root meanwhile", cat(0, "/system/etc/tool"), "module");
        finish(f);
        if (strcmp(came, "module")) expect_str("the other process", came, "EACCES");
    }
}

/* ---- the size after sendfile and splice into a redirected file ---- */
static void disk_file(int kind, const char *content)
{
    boot_with(FS_EROFS, kind, 0);
    mount_fs(kind == FS_EXT4 ? FS_F2FS : FS_EXT4, "/disk", 0);
    make_file("/data/mod/file", content);
    make_file("/disk/out", "");
    must(rule("/disk/file", "/data/mod/file"));
}
static long splice_in(struct file *f, const char *content)
{
    struct pipe_inode_info pipe = { .len = strlen(content) };
    memcpy(pipe.data, content, pipe.len);
    return sys_splice_write(f, &pipe, pipe.len);
}
static void splice_grows(int kind)
{
    struct file *f, *other, *out;
    disk_file(kind, "0123456789");
    f = open_file("/disk/file", O_RDWR);
    other = open_file("/disk/file", O_RDONLY);
    out = open_file("/disk/out", O_WRONLY);
    must(sys_lseek(f, 10, SEEK_SET));
    expect_int("splice", splice_in(f, "abcdef"), 6);
    expect_int("bytes left at the end", bytes_left(f), 0);
    expect_int("bytes left through another open file", bytes_left(other), 16);
    expect_int("copy_file_range", sys_copy_file_range(other, out, 100), 16);
    must(sys_lseek(f, 0, SEEK_SET));
    expect_int("bytes left from the start", bytes_left(f), 16);
    sys_close(f);
    sys_close(other);
    sys_close(out);
    expect_str("the copy", cat(0, "/disk/out"), "0123456789abcdef");
}
CASE(splice_size_f2fs, "splice into a redirected file on f2fs: FIONREAD and copy_file_range know the new size") { splice_grows(FS_F2FS); }
CASE(splice_size_ext4, "splice into a redirected file on ext4: FIONREAD and copy_file_range know the new size") { splice_grows(FS_EXT4); }
CASE(splice_size_fuse, "splice into a redirected file on FUSE: FIONREAD and copy_file_range know the new size") { splice_grows(FS_FUSE); }
CASE(splice_append, "splice into an empty redirected file, twice: FIONREAD knows each new size")
{
    struct file *f;
    disk_file(FS_F2FS, "");
    f = open_file("/disk/file", O_RDWR);
    for (int i = 1; i <= 2; i++) {
        expect_int("splice", splice_in(f, "abc"), 3);
        must(sys_lseek(f, 0, SEEK_SET));
        expect_int("bytes left", bytes_left(f), 3 * i);
        must(sys_lseek(f, 3 * i, SEEK_SET));
    }
    sys_close(f);
}
CASE(splice_same_size, "splice into the middle of a redirected file, up to its end and of nothing: the size stays")
{
    struct file *f;
    struct kstat st;
    disk_file(FS_F2FS, "0123456789");
    f = open_file("/disk/file", O_RDWR);
    expect_int("nothing", splice_in(f, ""), 0);
    expect_int("bytes left", bytes_left(f), 10);
    must(sys_lseek(f, 2, SEEK_SET));
    expect_int("the middle", splice_in(f, "abc"), 3);
    expect_int("bytes left", bytes_left(f), 5);
    expect_int("up to the end", splice_in(f, "vwxyz"), 5);
    expect_int("bytes left", bytes_left(f), 0);
    must(sys_fstat(f, &st));
    expect_int("the size", st.size, 10);
    sys_close(f);
    expect_str("the text", cat(0, "/data/mod/file"), "01abcvwxyz");
}
CASE(size_after_changes, "write, fallocate, truncate and splice: stat, SEEK_END and the text have the new size")
{
    struct file *f;
    struct kstat st;
    disk_file(FS_F2FS, "0123456789");
    f = open_file("/disk/file", O_RDWR);
    must(sys_lseek(f, 0, SEEK_END));
    expect_int("write", sys_write(f, "ab", 2), 2);
    must(sys_lseek(f, 0, SEEK_SET));
    expect_int("bytes left after write", bytes_left(f), 12);
    must(sys_fallocate(f, 0, 0, 20));
    expect_int("bytes left after fallocate", bytes_left(f), 20);
    must(sys_fallocate(f, FALLOC_FL_KEEP_SIZE, 0, 30));
    expect_int("bytes left after fallocate that keeps the size", bytes_left(f), 20);
    must(sys_ftruncate(f, 5));
    expect_int("bytes left after ftruncate", bytes_left(f), 5);
    must(sys_truncate("/disk/file", 3));
    expect_int("bytes left after truncate", bytes_left(f), 3);
    must(sys_lseek(f, 3, SEEK_SET));
    expect_int("splice", splice_in(f, "cd"), 2);
    must(sys_fstat(f, &st));
    expect_int("stat after splice", st.size, 5);
    expect_int("the end after splice", sys_lseek(f, 0, SEEK_END), 5);
    sys_close(f);
    expect_str("the text", cat(0, "/data/mod/file"), "012cd");
}
struct splice { struct file *f; long came; };
static void splice_more(void *p) { ((struct splice *)p)->came = splice_in(((struct splice *)p)->f, "abc"); }
CASE(splice_frozen, "splice into a redirected file waits while the real filesystem is frozen, then it is done")
{
    struct splice s = { NULL, 0 };
    struct super_block *sb;
    struct flow *f;
    disk_file(FS_F2FS, "0123456789");
    sb = disk_node("/data/mod/file")->sb;
    s.f = open_file("/disk/file", O_RDWR);
    sb->s_writers.frozen = true;
    f = start(0, splice_more, &s);
    expect_int("it waits", flow_done(f), 0);
    expect_str("nothing is written", cat(0, "/data/mod/file"), "0123456789");
    sb->s_writers.frozen = false;
    finish(f);
    expect_int("splice", s.came, 3);
    sys_close(s.f);
    expect_str("the text", cat(0, "/disk/file"), "abc3456789");
}

/* ---- a file that grows or shrinks while it is open ---- */
static void grows(int kind, unsigned int flags)
{
    struct file *f, *out;
    char buf[64] = "";
    disk_file(kind, "0123456789");
    f = open_file("/disk/file", flags);
    out = open_file("/disk/out", O_WRONLY);
    expect_int("read", sys_read(f, buf, 4), 4);
    append("/data/mod/file", "abcdef");
    expect_int("read on", sys_read(f, buf, 4), 4);
    expect_int("bytes left", bytes_left(f), 8);
    expect_int("copy_file_range", sys_copy_file_range(f, out, 100), 8);
    append("/data/mod/file", "g");
    expect_int("read the last byte", sys_read(f, buf, 10), 1);
    expect_int("bytes left at the end", bytes_left(f), 0);
    must(sys_truncate("/data/mod/file", 6));
    must(sys_lseek(f, 0, SEEK_SET));
    expect_int("read after the file shrank", sys_read(f, buf, 2), 2);
    expect_int("bytes left", bytes_left(f), 4);
    sys_close(f);
    sys_close(out);
    expect_str("the copy", cat(0, "/disk/out"), "89abcdef");
}
CASE(grows_f2fs, "a file on f2fs grows while it is open: FIONREAD and copy_file_range know the size of the last read") { grows(FS_F2FS, O_RDONLY); }
CASE(grows_fuse, "a file on FUSE grows while it is open: FIONREAD and copy_file_range know the size of the last read") { grows(FS_FUSE, O_RDONLY); }
CASE(grows_rdwr, "a file open for reading and writing grows: FIONREAD and copy_file_range know the size of the last read") { grows(FS_EXT4, O_RDWR); }
static void grows_stat(int kind)
{
    struct file *f;
    struct kstat st;
    disk_file(kind, "0123456789");
    f = open_file("/disk/file", O_RDONLY);
    append("/data/mod/file", "abcdef");
    must(sys_fstat(f, &st));
    expect_int("the size", st.size, 16);
    expect_int("bytes left", bytes_left(f), 16);
    sys_close(f);
}
CASE(grows_stat_f2fs, "a file on f2fs grows while it is open: FIONREAD knows the size of the last fstat") { grows_stat(FS_F2FS); }
CASE(grows_stat_fuse, "a file on FUSE grows while it is open: FIONREAD knows the size of the last fstat") { grows_stat(FS_FUSE); }
CASE(grows_erofs, "a file behind a rule on erofs grows while it is open: FIONREAD knows the size of the last read and fstat")
{
    struct file *f;
    struct kstat st;
    char buf[4];
    boot();
    make_file("/data/mod/hosts", "0123456789");
    must(rule("/system/etc/hosts", "/data/mod/hosts"));
    f = open_as_uid(10001, "/system/etc/hosts", O_RDONLY);
    append("/data/mod/hosts", "abc");
    expect_int("read", sys_read(f, buf, 3), 3);
    expect_int("bytes left after a read", bytes_left(f), 10);
    append("/data/mod/hosts", "def");
    must(sys_fstat(f, &st));
    expect_int("bytes left after fstat", bytes_left(f), 13);
    sys_close(f);
}

/* FIOQSIZE is answered by the kernel from the inode of the rule: blocks of 512 bytes and the bytes behind the last one */
static void allocated(int kind)
{
    struct file *f;
    struct kstat st;
    u64 bytes = 0;
    disk_file(kind, "0123456789");
    f = open_file("/disk/file", O_RDONLY);
    must(WITH_PATH("/data/mod/file", 0, { at.dentry->d_inode->i_blocks = 24; at.dentry->d_inode->i_bytes = 100; }));
    must(sys_fstat(f, &st));
    must(sys_ioctl(f, FIOQSIZE, &bytes));
    expect_int("bytes on the disk", bytes, 24 * 512 + 100);
    sys_close(f);
}
CASE(allocated_f2fs, "a file on f2fs takes more room while it is open: FIOQSIZE knows it after fstat") { allocated(FS_F2FS); }
CASE(allocated_fuse, "a file on FUSE takes more room while it is open: FIOQSIZE knows it after fstat") { allocated(FS_FUSE); }
CASE(allocated_first, "FIOQSIZE of a redirected file that nobody asked for its size: the room of the real file")
{
    struct file *f;
    u64 bytes = 0;
    disk_file(FS_F2FS, "0123456789");
    must(WITH_PATH("/data/mod/file", 0, { at.dentry->d_inode->i_blocks = 8; at.dentry->d_inode->i_bytes = 100; }));
    f = open_file("/disk/file", O_RDONLY);
    must(sys_ioctl(f, FIOQSIZE, &bytes));
    expect_int("bytes on the disk", bytes, 8 * 512 + 100);
    sys_close(f);
}

/* a read that finds nothing more tells the size as well: a loop that reads while there are bytes left comes to its end */
static void shrinks(int kind)
{
    struct file *f, *out;
    char buf[16] = "";
    disk_file(kind, "0123456789");
    f = open_file("/disk/file", O_RDONLY);
    out = open_file("/disk/out", O_WRONLY);
    expect_int("read", sys_read(f, buf, 4), 4);
    must(sys_truncate("/data/mod/file", 2));
    expect_int("read behind the new end", sys_read(f, buf, 4), 0);
    must(sys_lseek(f, 1, SEEK_SET));
    expect_int("bytes left", bytes_left(f), 1);
    expect_int("copy_file_range", sys_copy_file_range(f, out, 100), 1);
    sys_close(f);
    sys_close(out);
}
CASE(shrinks_f2fs, "a file on f2fs is cut while it is open: FIONREAD knows the size after a read that finds nothing") { shrinks(FS_F2FS); }
CASE(shrinks_fuse, "a file on FUSE is cut while it is open: FIONREAD knows the size after a read that finds nothing") { shrinks(FS_FUSE); }
CASE(grows_direct, "a file grows while it is open and fcntl sets O_DIRECT: FIONREAD knows the size of the last read")
{
    struct file *f;
    static char sector[512] __aligned(512); /* a direct read takes whole sectors only */
    disk_file(FS_F2FS, "0123456789");
    f = open_file("/disk/file", O_RDONLY);
    must(sys_setfl(f, O_DIRECT));
    append("/data/mod/file", "abcdef");
    expect_int("read", sys_read(f, sector, 512), 16);
    expect_int("bytes left", bytes_left(f), 0);
    sys_close(f);
}

static void grown_is_read(int kind)
{
    struct file *f;
    struct kstat st;
    loff_t at = 12;
    char buf[64] = "";
    disk_file(kind, "0123456789");
    f = open_file("/disk/file", O_RDONLY);
    expect_int("bytes left", bytes_left(f), 10);
    expect_int("read to the end", sys_read(f, buf, 64), 10);
    expect_int("bytes left at the end", bytes_left(f), 0);
    expect_int("read at the end", sys_read(f, buf, 64), 0);
    append("/data/mod/file", "abcdef");
    expect_int("read what is new", sys_read(f, buf, 64), 6);
    expect_int("pread", sys_pread(f, buf, 64, &at), 4);
    must(sys_fstat(f, &st));
    expect_int("stat", st.size, 16);
    expect_int("the end", sys_lseek(f, 0, SEEK_END), 16);
    expect_int("bytes left there", bytes_left(f), 0);
    sys_close(f);
    f = open_file("/disk/file", O_RDONLY);
    expect_int("bytes left after a new open", bytes_left(f), 16);
    sys_close(f);
}
CASE(grown_read_f2fs, "a file on f2fs that grew while open: read, stat, SEEK_END and a new open have all of it") { grown_is_read(FS_F2FS); }
CASE(grown_read_fuse, "a file on FUSE that grew while open: read, stat, SEEK_END and a new open have all of it") { grown_is_read(FS_FUSE); }
CASE(grown_read_tmpfs, "a file on tmpfs that grew while open: read, stat, SEEK_END and a new open have all of it") { grown_is_read(FS_TMPFS); }

static int asked;
static int asked_getattr(NS_ARG const struct path *path, struct kstat *stat, u32 mask, unsigned int flags) { asked++; return fs_getattr(NS path, stat, mask, flags); }
static int asked_open(struct inode *inode, struct file *f) { asked++; return fs_open(inode, f); }
static loff_t asked_llseek(struct file *f, loff_t offset, int whence) { asked++; return generic_file_llseek(f, offset, whence); }
CASE(reads_stay_cheap, "a read asks the real filesystem for nothing but the data")
{
    static const int kinds[] = { FS_F2FS, FS_FUSE };
    char buf[4];
    boot();
    disk_file_iops.getattr = fuse_file_iops.getattr = asked_getattr;
    disk_file_fops.open = fuse_file_fops.open = asked_open;
    disk_file_fops.llseek = fuse_file_fops.llseek = asked_llseek;
    for (size_t i = 0; i < ARRAY_SIZE(kinds); i++) {
        const char *real = text("/data/box%zu/hosts", i), *path = text("/system/etc/hosts%zu", i);
        struct file *f;
        mount_fs(kinds[i], text("/data/box%zu", i), 0);
        make_file(real, "0123456789");
        must(rule(path, real));
        f = open_file(path, O_RDONLY);
        asked = 0;
        for (int n = 0; n < 10; n++) { must(sys_read(f, buf, 1)); f->f_pos = 0; }
        expect_int(text("calls into %s for ten reads", fs_types[kinds[i]].name), asked, 0);
        sys_close(f);
    }
}
CASE(mapping_rules, "mappings: refused on FUSE, tmpfs and overlayfs, a shared one is read only")
{
    static const char *const refused[] = { "fuse", "tmp", "merged" };
    struct vm_area_struct *vma;
    struct file *f;
    boot();
    mount_fs(FS_EXT4, "/disk", 0);
    mount_fs(FS_FUSE, "/data/fuse", 0);
    mount_fs(FS_TMPFS, "/data/tmp", 0);
    make_file("/data/fuse/file", "text");
    make_file("/data/tmp/file", "text");
    make_file("/data/low/file", "text");
    make_file("/data/mod/file", "text");
    mount_overlay("/data/merged", NULL, "/data/low");
    for (size_t i = 0; i < ARRAY_SIZE(refused); i++) {
        must(rule(text("/disk/%s", refused[i]), text("/data/%s/file", refused[i])));
        f = open_file(text("/disk/%s", refused[i]), O_RDONLY);
        vma = sys_mmap(f, false, false);
        expect_error(text("map a file on %s", refused[i]), IS_ERR(vma) ? PTR_ERR(vma) : 0, ENODEV);
        sys_close(f);
        expect_str("it can be read", cat(0, text("/disk/%s", refused[i])), "text");
    }
    must(rule("/disk/file", "/data/mod/file"));
    f = open_file("/disk/file", O_RDWR);
    vma = sys_mmap(f, true, true);
    expect_error("a shared mapping to write", IS_ERR(vma) ? PTR_ERR(vma) : 0, EACCES);
    vma = sys_mmap(f, false, true);
    expect_ok("a private one to write", IS_ERR(vma) ? PTR_ERR(vma) : 0);
    if (!IS_ERR(vma)) sys_munmap(vma);
    sys_close(f);
}
