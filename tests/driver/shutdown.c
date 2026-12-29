/*
 * The reboot notice: the first sync() of init (process 1) that reaches a filesystem the driver has hooked. The rules go
 * then, so that init can unmount /data. init repeats the umount until it works or its time is over, but another sync()
 * between two attempts comes only when it has just unmounted emulated storage: what is let go later must go without a
 * second notice.
 */
#include "kernel.h"

static void notice(void)
{
    struct task_struct *was = as_init();
    sys_sync();
    current = was;
}
/* a moment later init unmounts it: EBUSY while anybody has a reference, and with the last one the superblock goes */
static long init_umount(const char *path)
{
    struct task_struct *was;
    long err;
    settle();
    was = as_init();
    err = sys_umount(path);
    current = was;
    return err;
}
static struct file *open_by(uid_t uid, const char *path, int flags)
{
    struct task_struct *was = as(uid);
    struct file *f = sys_open(path, flags, 0);
    current = was;
    if (IS_ERR(f)) case_error("%s: %s", path, error_name(PTR_ERR(f)));
    return f;
}
static void go_to(uid_t uid, const char *path)
{
    struct task_struct *was = as(uid);
    must(sys_chdir(path));
    current = was;
}
static const char *read_on(struct file *f, size_t size)
{
    char buf[64];
    long n = sys_read(f, buf, size);
    return n < 0 ? error_name(n) : text("%.*s", (int)n, buf);
}
/* for the preparation: the rule is in force and its file is in the caches now */
static void used(uid_t uid, const char *path, const char *want)
{
    const char *came = cat(uid, path);
    if (strcmp(came, want)) case_error("%s: %s", path, came);
}
static const char *stock_view(uid_t uid)
{
    return text("etc: %s; app: %s; Clock: %s; hosts: %s; passwd: %s; apk: %s; new: %s", ls(uid, "/system/etc"), ls(uid, "/system/app"),
                ls(uid, "/system/app/Clock"), cat(uid, "/system/etc/hosts"), cat(uid, "/system/etc/passwd"),
                cat(uid, "/system/app/Clock/Clock.apk"), look(uid, "/system/etc/new"));
}

/* ---- /data can be unmounted ---- */
CASE(read_once, "after init's sync a file of a rule that was read and closed does not keep /data busy")
{
    boot();
    make_file("/data/mod/hosts", "module");
    must(rule("/system/etc/hosts", "/data/mod/hosts"));
    used(10001, "/system/etc/hosts", "module");
    notice();
    expect_ok("umount of /data", init_umount("/data"));
    expect_str("the stock file", cat(10001, "/system/etc/hosts"), "stock hosts");
}
CASE(every_kind, "after init's sync no kind of rule keeps /data busy: folder, new folder, opaque folder, link, one uid, stat alone")
{
    struct kstat st;
    char label[64];
    boot_with(FS_EROFS, FS_EXT4, 0);
    make_file("/data/mod/Radio/lib/arm/x.so", "library");
    make_file("/data/mod/Clock/more", "more");
    make_file("/data/mod/hosts", "hosts of the module");
    make_file("/data/mod/passwd", "passwd of the module");
    make_file("/data/mod/deep", "deep");
    make_link("/data/mod/link", "hosts");
    set_label("/data/mod/hosts", "label");
    must(rule("/system/app/Radio", "/data/mod/Radio"));
    must(rule_replace("/system/app/Clock", "/data/mod/Clock"));
    must(rule("/system/app/Clock/more", "/data/mod/Clock/more"));
    must(rule("/system/new/one/two/deep", "/data/mod/deep"));
    must(rule("/system/etc/link", "/data/mod/link"));
    must(rule("/system/etc/hosts", "/data/mod/hosts"));
    must(rule_for("/system/etc/passwd", "/data/mod/passwd", 0, ONLY(10002)));
    used(10001, "/system/app/Radio/lib/arm/x.so", "library");
    used(10001, "/system/app/Clock/more", "more");
    used(10001, "/system/new/one/two/deep", "deep");
    used(10002, "/system/etc/passwd", "passwd of the module");
    must(sys_stat("/system/etc/hosts", &st));
    must(sys_getxattr("/system/etc/hosts", XATTR_NAME_SELINUX, label, sizeof(label)));
    if (strcmp(look(10001, "/system/etc/link"), "link to hosts")) case_error("the link does not work");
    if (strcmp(ls(10001, "/system/app/Radio/lib"), "arm")) case_error("the folder does not work");
    notice();
    expect_ok("umount of /data", init_umount("/data"));
}
CASE(rule_gone_before, "after init's sync a file read through a rule that was deleted or replaced before does not keep /data busy")
{
    boot();
    make_file("/data/mod/hosts", "first");
    make_file("/data/mod/hosts2", "second");
    make_file("/data/mod/passwd", "module");
    must(rule("/system/etc/hosts", "/data/mod/hosts"));
    must(rule("/system/etc/passwd", "/data/mod/passwd"));
    used(10001, "/system/etc/hosts", "first");
    used(10001, "/system/etc/passwd", "module");
    must(rule("/system/etc/hosts", "/data/mod/hosts2"));
    must(rule_del("/system/etc/passwd"));
    used(10001, "/system/etc/hosts", "second");
    notice();
    expect_ok("umount of /data", init_umount("/data"));
}
CASE(every_partition, "after init's sync files read on several partitions, read-only and writable, do not keep /data busy")
{
    static const struct { int kind; const char *at; } more[] = { { FS_EXT4, "/vendor" }, { FS_SQUASHFS, "/product" }, { FS_F2FS, "/cache" } };
    boot();
    make_file("/data/mod/x", "module");
    must(rule("/system/etc/hosts", "/data/mod/x"));
    used(10001, "/system/etc/hosts", "module");
    for (int i = 0; i < (int)ARRAY_SIZE(more); i++) {
        const char *path = text("%s/dir/x", more[i].at);
        mount_fs(more[i].kind, more[i].at, i ? 0 : RO);
        make_file(path, "stock");
        must(rule(path, "/data/mod/x"));
        used(10001, path, "module");
    }
    notice();
    expect_ok("umount of /data", init_umount("/data"));
    expect_ok("umount of the writable partition", init_umount("/cache"));
}
CASE(open_file, "a file of a rule that is open or mapped at init's sync lets /data go when it is closed")
{
    struct file *f, *mapped, *deep;
    struct vm_area_struct *vma;
    boot();
    make_file("/data/mod/hosts", "module");
    make_file("/data/mod/passwd", "module");
    make_file("/data/mod/Radio/lib/x.so", "library");
    must(rule("/system/etc/hosts", "/data/mod/hosts"));
    must(rule("/system/etc/passwd", "/data/mod/passwd"));
    must(rule("/system/app/Radio", "/data/mod/Radio"));
    f = open_by(10001, "/system/etc/hosts", O_RDONLY);
    mapped = open_by(10001, "/system/etc/passwd", O_RDONLY);
    deep = open_by(10001, "/system/app/Radio/lib/x.so", O_RDONLY);
    vma = sys_mmap(mapped, false, false);
    must(IS_ERR(vma) ? PTR_ERR(vma) : 0);
    sys_close(mapped); /* the mapping has the file now */
    notice();
    settle();
    sys_close(f);
    sys_munmap(vma);
    sys_close(deep);
    expect_ok("umount of /data", init_umount("/data"));
}
CASE(open_folder, "a folder of a rule that is open, or in which a process stands, at init's sync lets /data go afterwards")
{
    char buf[512];
    struct file *f;
    boot();
    make_file("/data/mod/Radio/lib/x.so", "library");
    make_file("/data/mod/Radio/base", "base");
    must(rule("/system/app/Radio", "/data/mod/Radio"));
    f = open_by(10001, "/system/app/Radio", O_RDONLY | O_DIRECTORY);
    must(sys_getdents(f, buf, 32));
    go_to(10002, "/system/app/Radio/lib");
    notice();
    settle();
    expect_ok("the listing goes on", sys_getdents(f, buf, sizeof(buf)));
    sys_close(f);
    /* names that are looked up from there now, whatever comes, must not stay either */
    cat(10002, "x.so");
    cat(10002, "../base");
    go_to(10002, "/");
    expect_ok("umount of /data", init_umount("/data"));
}
CASE(place_only, "a folder of a rule in which a process stands, and a file opened with O_PATH, let /data go though no file is closed after them")
{
    struct file *f;
    boot();
    make_file("/data/mod/hosts", "module");
    make_file("/data/mod/Radio/lib/x.so", "library");
    must(rule("/system/etc/hosts", "/data/mod/hosts"));
    must(rule("/system/app/Radio", "/data/mod/Radio"));
    f = open_by(10001, "/system/etc/hosts", O_PATH);
    go_to(10002, "/system/app/Radio/lib");
    notice();
    settle();
    sys_close(f);
    go_to(10002, "/");
    expect_ok("umount of /data", init_umount("/data"));
}
/* the notice through one filesystem, as syncfs() gives it */
struct notice_flow { struct super_block *sb; const char *stop_at; bool over; };
static void init_syncs_one(void *p)
{
    struct notice_flow *n = p;
    as_init();
    flow->task = current;
    flow->stop_at = n->stop_at; /* a driver that never comes there goes on to the end */
    down_read(&n->sb->s_umount);
    must(CALL(n->sb->s_op, sync_fs, n->sb, 1));
    up_read(&n->sb->s_umount);
    done(0);
    flow->stop_at = NULL;
    n->over = true;
}
CASE(through_another, "init's sync that comes first through another writable partition, itself with a rule, does not keep /data busy")
{
    struct notice_flow n = { 0 };
    boot();
    n.sb = mount_fs(FS_EXT4, "/cache", 0);
    make_file("/cache/dir/x", "stock");
    make_file("/data/mod/x", "module");
    must(rule("/cache/dir/x", "/data/mod/x"));
    used(10001, "/cache/dir/x", "module");
    finish(start(0, init_syncs_one, &n));
    expect_ok("umount of /data", init_umount("/data")); /* first: a lookup of the name would let the old one go */
    expect_str("the stock file", cat(10001, "/cache/dir/x"), "stock");
}
struct reader { const char *path, *came; };
static void read_file(void *p) { struct reader *r = p; r->came = cat(current->cred.fsuid.val, r->path); }
static void ask_for_file(void *p) { struct reader *r = p; r->came = look(current->cred.fsuid.val, r->path); }
static void in_the_middle(const char *place, void (*call)(void *), const char *stock, const char *module)
{
    struct reader r = { .path = "/system/etc/hosts" };
    struct flow *f;
    boot();
    make_file("/data/mod/hosts", "module");
    must(rule("/system/etc/hosts", "/data/mod/hosts"));
    f = start_until(place, 10001, call, &r);
    notice();
    settle();
    finish(f);
    if (strcmp(r.came, stock)) expect_str("the caller gets one of the two files", r.came, module);
    expect_ok("umount of /data", init_umount("/data"));
}
CASE(lookup_begins, "a lookup that has found its rule when init's sync comes leaves nothing on /data when it is over")
{
    in_the_middle("iget5_locked", read_file, "stock hosts", "module");
}
CASE(lookup_ends, "a lookup that is about to enter its name when init's sync comes leaves nothing on /data when it is over")
{
    in_the_middle("d_splice_alias", read_file, "stock hosts", "module");
}
CASE(stat_ends, "a stat, which opens no file, in the middle of its lookup when init's sync comes leaves nothing on /data")
{
    in_the_middle("d_splice_alias", ask_for_file, "file", "file");
}

/* ---- what stays as it is ---- */
CASE(rules_go, "init's sync clears all rules, every name is the stock one again, later rules are refused, also after a second sync")
{
    const char *stock;
    boot();
    stock = stock_view(10001);
    make_file("/data/mod/hosts", "module");
    make_file("/data/mod/Clock/more", "more");
    must(rule("/system/etc/hosts", "/data/mod/hosts"));
    must(rule("/system/etc/new", "/data/mod/hosts"));
    must(rule_hide("/system/etc/passwd"));
    must(rule_replace("/system/app/Clock", "/data/mod/Clock"));
    must(rule("/system/app/Clock/more", "/data/mod/Clock/more"));
    if (!strcmp(stock_view(10001), stock)) case_error("the rules do not work");
    notice();
    for (int round = 0; round < 2; round++) { /* the second round: Android's userspace was started again */
        expect_str("the list", rules(), "");
        expect_str("what a process sees", stock_view(10001), stock);
        expect_error("a new rule", rule("/system/etc/hosts", "/data/mod/hosts"), ESHUTDOWN);
        expect_error("a new whiteout", rule_hide("/system/etc/hosts"), ESHUTDOWN);
        expect_int("a delete", rule_del("/system/etc/hosts"), 0);
        expect_int("a clear", clear_all(), 0);
        expect_str("the version is still answered", error_name(command(NM_CMD_GET_VERSION, 0, 0)), "ok");
        settle();
        notice();
    }
}
CASE(rules_only, "after init's sync rules whose files were never used do not keep /data busy")
{
    boot();
    make_file("/data/mod/hosts", "module");
    make_file("/data/mod/Radio/base", "base");
    must(rule("/system/etc/hosts", "/data/mod/hosts"));
    must(rule("/system/app/Radio", "/data/mod/Radio"));
    must(rule("/system/new/one/two", "/data/mod/hosts"));
    expect_error("umount before the sync", init_umount("/data"), EBUSY);
    notice();
    expect_ok("umount of /data", init_umount("/data"));
}
CASE(other_sync, "a sync of another process, root or not, changes no rule and no open file")
{
    struct file *f;
    boot();
    make_file("/data/mod/hosts", "module");
    must(rule("/system/etc/hosts", "/data/mod/hosts"));
    f = open_by(10001, "/system/etc/hosts", O_RDONLY);
    for (int i = 0; i < 2; i++) {
        struct task_struct *was = as(i ? 10001 : 0);
        sys_sync();
        current = was;
        settle();
        expect_str("the list", rules(), "/system/etc/hosts -> /data/mod/hosts");
        expect_str("the file", cat(10002, "/system/etc/hosts"), "module");
        expect_str("path of the open file", file_path(f), "/system/etc/hosts");
    }
    expect_int("a new rule", rule("/system/etc/new", "/data/mod/hosts"), 0);
    sys_close(f);
}
CASE(open_files_work, "files and folders of rules that are open at init's sync work on until they are closed")
{
    struct file *f, *w, *d;
    struct vm_area_struct *vma;
    struct kstat st;
    char buf[512] = "";
    long n;
    int names = 0;

    boot();
    mount_fs(FS_EXT4, "/cache", 0);
    make_file("/cache/dir/conf", "stock");
    make_file("/data/mod/hosts", "hosts of the module");
    make_file("/data/mod/conf", "old text");
    for (int i = 0; i < 6; i++) make_file(text("/data/mod/Radio/name%d", i), "x");
    must(rule("/system/etc/hosts", "/data/mod/hosts"));
    must(rule("/cache/dir/conf", "/data/mod/conf"));
    must(rule("/system/app/Radio", "/data/mod/Radio"));
    f = open_by(0, "/system/etc/hosts", O_RDONLY);
    w = open_by(0, "/cache/dir/conf", O_RDWR);
    d = open_by(0, "/system/app/Radio", O_RDONLY | O_DIRECTORY);
    vma = sys_mmap(f, false, false);
    must(IS_ERR(vma) ? PTR_ERR(vma) : 0);
    expect_str("the first half", read_on(f, 9), "hosts of ");
    for (int i = 0; i < 2; i++) { /* "." and the first names */
        n = sys_getdents(d, buf, 72);
        for (long at = 0; at < n; at += ((struct dirent64 *)(buf + at))->d_reclen) names++;
    }
    notice();
    settle();
    expect_error("umount while they are open", init_umount("/data"), EBUSY);
    drop_caches();
    expect_str("the second half", read_on(f, 32), "the module");
    expect_ok("fstat", sys_fstat(f, &st));
    expect_int("size", st.size, 19);
    expect_int("back to the start", sys_lseek(f, 0, SEEK_SET), 0);
    expect_str("read again", read_on(f, 5), "hosts");
    memset(buf, 0, sizeof(buf));
    expect_int("read the mapping", read_mapping(vma, buf, 5, 0), 5);
    expect_str("its text", buf, "hosts");
    expect_int("write", sys_write(w, "new", 3), 3);
    expect_ok("fsync", sys_fsync(w));
    expect_int("back to the start", sys_lseek(w, 0, SEEK_SET), 0);
    expect_str("what was written", read_on(w, 32), "new text");
    while ((n = sys_getdents(d, buf, sizeof(buf))) > 0)
        for (long at = 0; at < n; at += ((struct dirent64 *)(buf + at))->d_reclen) names++;
    expect_ok("the end of the listing", n);
    expect_int("names of the folder, with . and ..", names, 8);
    sys_munmap(vma);
    sys_close(f);
    sys_close(w);
    sys_close(d);
    expect_str("the module's file", cat(0, "/data/mod/conf"), "new text");
    expect_str("the stock file", cat(0, "/cache/dir/conf"), "stock");
}
CASE(stock_files, "open stock files and folders, also those of an excluded uid, keep path, place and text over init's sync")
{
    struct file *plain, *excluded, *dir;
    struct kstat before, after;
    char buf[512];
    boot();
    make_file("/data/mod/hosts", "module");
    make_file("/data/mod/new", "new");
    must(rule("/system/etc/hosts", "/data/mod/hosts"));
    must(rule("/system/etc/new", "/data/mod/new"));
    must(uid_exclude(10001));
    used(10002, "/system/etc/hosts", "module");
    excluded = open_by(10001, "/system/etc/hosts", O_RDONLY);
    plain = open_by(10002, "/system/etc/passwd", O_RDONLY);
    dir = open_by(10001, "/system/etc", O_RDONLY | O_DIRECTORY);
    go_to(10003, "/system/etc");
    must(sys_fstat(excluded, &before));
    expect_str("half of the file", read_on(excluded, 6), "stock ");
    notice();
    settle();
    drop_caches();
    expect_str("the other half", read_on(excluded, 32), "hosts");
    expect_ok("fstat", sys_fstat(excluded, &after));
    expect_int("inode number", after.ino, before.ino);
    expect_int("device", after.dev, before.dev);
    expect_str("path of the excluded uid's file", file_path(excluded), "/system/etc/hosts");
    expect_str("path of the file without a rule", file_path(plain), "/system/etc/passwd");
    expect_str("its text", read_on(plain, 32), "stock passwd");
    expect_str("path of the folder", file_path(dir), "/system/etc");
    expect_int("the folder is listed", sys_getdents(dir, buf, sizeof(buf)) > 0, 1);
    expect_str("a name from where a process stands", cat(10003, "passwd"), "stock passwd");
    expect_str("the ruled name from there", cat(10003, "hosts"), "stock hosts");
    go_to(10003, "/");
    sys_close(excluded);
    sys_close(plain);
    sys_close(dir);
}
CASE(folder_operations, "a writable folder that had rules creates, renames and deletes as before after init's sync")
{
    struct file *f;
    boot();
    mount_fs(FS_F2FS, "/cache", 0);
    make_file("/cache/dir/old", "stock");
    make_file("/data/mod/x", "module");
    must(rule("/cache/dir/old", "/data/mod/x"));
    must(rule("/cache/dir/new", "/data/mod/x"));
    used(0, "/cache/dir/new", "module");
    notice();
    expect_str("the name of the rule", look(0, "/cache/dir/new"), "ENOENT");
    f = sys_open("/cache/dir/new", O_WRONLY | O_CREAT | O_EXCL, 0644);
    expect_ok("create it", IS_ERR(f) ? PTR_ERR(f) : 0);
    if (!IS_ERR(f)) {
        expect_int("write", sys_write(f, "own", 3), 3);
        sys_close(f);
    }
    expect_ok("rename it", sys_rename("/cache/dir/new", "/cache/dir/other"));
    expect_ok("mkdir", sys_mkdir("/cache/dir/sub", 0755));
    expect_str("listing", ls(0, "/cache/dir"), "old other sub");
    expect_str("its text", cat(0, "/cache/dir/other"), "own");
    expect_str("the stock file", cat(0, "/cache/dir/old"), "stock");
    expect_ok("rmdir", sys_rmdir("/cache/dir/sub"));
    expect_ok("unlink", sys_unlink("/cache/dir/other"));
    expect_str("listing", ls(0, "/cache/dir"), "old");
}

/* sync() of init as a call of its own, which would stand if it had to wait */
static void init_syncs(void *over)
{
    as_init();
    flow->task = current;
    sys_sync();
    *(bool *)over = true;
}
static void list_folder(void *p) { struct reader *r = p; r->came = ls(current->cred.fsuid.val, r->path); }
CASE(no_wait, "init's sync ends while other processes stand in the middle of a lookup, an open and a listing")
{
    struct reader reads = { .path = "/system/etc/hosts" }, opens = { .path = "/system/app/Radio" }, lists = { .path = "/system/app/Clock" };
    struct flow *f[3], *sync;
    bool over = false;
    boot();
    make_file("/data/mod/hosts", "module");
    make_file("/data/mod/Radio/base", "base");
    make_file("/data/mod/Clock/more", "more");
    must(rule("/system/etc/hosts", "/data/mod/hosts"));
    must(rule("/system/app/Radio", "/data/mod/Radio"));
    must(rule("/system/app/Clock", "/data/mod/Clock"));
    f[0] = start_until("iget5_locked", 10001, read_file, &reads);
    f[1] = start_until("dentry_open", 10002, list_folder, &opens);
    f[2] = start_until("readdir", 10003, list_folder, &lists);
    sync = start(0, init_syncs, &over);
    expect_int("init's sync is over", over, 1);
    for (int i = 0; i < 3; i++) finish(f[i]);
    finish(sync);
    if (strcmp(reads.came, "stock hosts")) expect_str("the file", reads.came, "module");
    expect_str("the folder that was being opened", opens.came, "base");
    expect_str("the folder that was being listed", lists.came, "more");
    expect_str("afterwards", cat(10001, "/system/etc/hosts"), "stock hosts");
}
static void send_rules(void *result) { *(int *)result = request_send(); }
CASE(request_in_the_middle, "a request with several rules that init's sync comes into leaves no rule and does not keep /data busy")
{
    struct flow *f, *sync;
    bool over = false;
    int result = 0;
    boot();
    make_file("/data/mod/x", "module");
    must(rule("/system/etc/hosts", "/data/mod/x")); /* the notice comes through the filesystem of its file */
    request_begin(NM_CMD_ADD_RULE);
    for (int i = 0; i < 5; i++) put_rule(text("/system/etc/new%d", i), "/data/mod/x", 0, EVERYBODY);
    f = start_until("kern_path", 0, send_rules, &result);
    sync = start(0, init_syncs, &over);
    finish(f);
    finish(sync);
    expect_int("init's sync is over", over, 1);
    if (result) expect_error("the answer to the request", result, ESHUTDOWN);
    expect_str("the list", rules(), "");
    expect_error("a new rule", rule("/system/etc/hosts", "/data/mod/x"), ESHUTDOWN);
    expect_str("the folder", ls(10001, "/system/etc"), "hosts passwd");
    expect_ok("umount of /data", init_umount("/data"));
}
static void umount_cache(void *result) { *(long *)result = sys_umount("/cache"); }
CASE(other_umount, "another process unmounts a filesystem with rules while init's sync is about to drop its names: both calls end")
{
    struct notice_flow n = { 0 };
    struct super_block *cache;
    struct flow *sync, *umount;
    long result = 1;
    boot();
    cache = mount_fs(FS_EXT4, "/cache", 0);
    make_file("/cache/dir/x", "stock");
    make_file("/data/mod/x", "module");
    must(rule("/cache/dir/x", "/data/mod/x"));
    must(rule("/system/etc/hosts", "/data/mod/x"));
    used(10001, "/cache/dir/x", "module");
    n.sb = disk_node("/data")->sb;
    n.stop_at = text("%s", cache->s_id);
    sync = start(0, init_syncs_one, &n);
    umount = start(0, umount_cache, &result);
    settle();
    finish(sync);
    finish(umount);
    settle();
    expect_int("init's sync is over", n.over, 1);
    expect_ok("the umount", result);
    expect_str("the folder below", ls(10001, "/cache"), "");
    expect_str("the list", rules(), "");
    expect_str("a stock file", cat(10001, "/system/etc/hosts"), "stock hosts");
}

static int own_syncs[2];
static int count_sync(struct super_block *sb, int wait) { own_syncs[!!wait]++; return 0; }
static struct super_operations counting_sops OPS;
CASE(own_sync, "the filesystem's own sync is called at the notice as before and after it")
{
    struct super_block *sb;
    boot();
    sb = mount_fs(FS_F2FS, "/cache", 0);
    counting_sops = *sb->s_op;
    counting_sops.sync_fs = count_sync;
    sb->s_op = &counting_sops;
    make_file("/cache/x", "module");
    must(rule("/system/etc/hosts", "/cache/x"));
    used(10001, "/system/etc/hosts", "module");
    for (int i = 1; i <= 2; i++) {
        notice();
        expect_int("without waiting", own_syncs[0], i);
        expect_int("with waiting", own_syncs[1], i);
    }
}
CASE(umount_is_first, "init unmounts a filesystem the driver has hooked before any sync: the umount ends")
{
    boot();
    mount_fs(FS_EXT4, "/cache", 0);
    make_file("/cache/hosts", "module");
    make_file("/data/mod/passwd", "module");
    must(rule("/system/etc/hosts", "/cache/hosts"));
    must(rule("/system/etc/passwd", "/data/mod/passwd"));
    used(10001, "/system/etc/passwd", "module");
    must(rule_del("/system/etc/hosts"));
    expect_ok("umount", init_umount("/cache"));
    expect_str("a stock file", cat(10001, "/system/etc/hosts"), "stock hosts");
}
CASE(unload_afterwards, "the driver can be unloaded after init's sync, but not while a file of a rule is still open")
{
    const char *stock;
    struct file *f;
    boot();
    stock = stock_view(10001);
    make_file("/data/mod/hosts", "module");
    make_file("/data/mod/new", "new");
    must(rule("/system/etc/hosts", "/data/mod/hosts"));
    must(rule("/system/etc/new", "/data/mod/new"));
    used(10001, "/system/etc/new", "new");
    f = open_by(10001, "/system/etc/hosts", O_RDONLY);
    notice();
    settle();
    expect_error("unload", unload(), EAGAIN);
    expect_str("the open file", read_on(f, 32), "module");
    sys_close(f);
    expect_ok("unload", unload());
    settle();
    expect_str("after the unload", stock_view(10001), stock);
    expect_ok("umount of /data", init_umount("/data"));
}
