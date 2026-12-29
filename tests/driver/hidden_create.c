/*
 * Making a name that a whiteout hides, on a writable filesystem: the stock name is still on the disk, so a create, mkdir,
 * mknod, symlink, link or rename must not put it there once more. Whether the answer is EPERM, EEXIST or the entry that is
 * there is left open; the cases look at the answer, at the disk and at what is there when the whiteout is gone.
 *
 * f2fs does not look on the disk when the same thread was the last to miss a name in this folder, ext4 looks only up to
 * the first gap that is large enough: miss() makes both.
 */
#include "kernel.h"

#define APP 10123
#define OTHER 10124

enum { OPEN, OPEN_NEW, OPEN_LINK, MKDIR, MKNOD, SYMLINK, LINK, RENAME, RENAME_NEW, RENAME_IN, RENAME_FOLDER, WAYS };
static const char *const way_name[WAYS] = { "open with O_CREAT", "open with O_CREAT and O_EXCL", "open with O_CREAT through a link", "mkdir", "mknod",
    "symlink", "link", "rename", "rename with RENAME_NOREPLACE",
    "rename from another folder", "rename of a folder" };

static long open_close(const char *path, unsigned int flags)
{
    struct file *f = sys_open(path, flags, 0644);
    return IS_ERR(f) ? PTR_ERR(f) : sys_close(f);
}
/* the current process makes @dir/@name; what it renames or links is @dir/file, @dir/folder or @dir.from/file,
 * the link to the name is @dir.@name */
static long make(int way, const char *dir, const char *name)
{
    const char *path = text("%s/%s", dir, name), *file = text("%s/file", dir);
    switch (way) {
    case OPEN: return open_close(path, O_CREAT | O_WRONLY);
    case OPEN_NEW: return open_close(path, O_CREAT | O_EXCL | O_WRONLY);
    case OPEN_LINK: return open_close(text("%s.%s", dir, name), O_CREAT | O_WRONLY);
    case MKDIR: return sys_mkdir(path, 0755);
    case MKNOD: return sys_mkfifo(path, 0644);
    case SYMLINK: return sys_symlink("file", path);
    case LINK: return sys_link(file, path);
    case RENAME: return sys_rename(file, path);
    case RENAME_NEW: return sys_rename2(file, path, RENAME_NOREPLACE);
    case RENAME_IN: return sys_rename(text("%s.from/file", dir), path);
    default: return sys_rename(text("%s/folder", dir), path);
    }
}

static struct node *own(struct node *n)
{
    n->uid.val = n->gid.val = APP;
    return n;
}
/* a folder of the app with a stock entry "hidden": a file, a folder with a file for mkdir, an empty folder for the rename of one */
static const char *app_folder(const char *dir, int way)
{
    own(make_dir(dir, 0755));
    own(make_file(text("%s/deleted_before", dir), ""));
    if (way == MKDIR || way == RENAME_FOLDER) own(make_dir(text("%s/hidden", dir), 0755));
    else own(make_file(text("%s/hidden", dir), "stock"));
    if (way == MKDIR) own(make_file(text("%s/hidden/inside", dir), "stock"));
    own(make_file(text("%s/file", dir), "file of the app"));
    own(make_dir(text("%s/folder", dir), 0755));
    own(make_dir(text("%s.from", dir), 0755));
    own(make_file(text("%s.from/file", dir), "file of the app"));
    make_link(text("%s.hidden", dir), text("%s/hidden", dir));
    make_link(text("%s.new", dir), text("%s/new", dir));
    return dir;
}
static const char *hidden_in(const char *dir) { return text("%s/hidden", dir); }
/* the state in which neither filesystem compares the hidden name: a gap in front of it, and this thread missed a name */
static void miss(const char *dir)
{
    struct kstat st;
    must(sys_unlink(text("%s/deleted_before", dir)));
    if (sys_stat(text("%s/not_there", dir), &st) != -ENOENT) case_error("a name that is not there is found");
}
static long make_as(uid_t uid, int way, const char *dir, const char *name, bool missed)
{
    struct task_struct *was = as(uid);
    long r;
    if (missed) miss(dir);
    r = make(way, dir, name);
    current = was;
    return r;
}

/* one entry of the name, and a refusal left everything as it was */
static void check_answer(const char *what, int way, const char *dir, long r)
{
    if (r < 0 && r != -EPERM && r != -EEXIST) expect_str(what, error_name(r), "EPERM, EEXIST or ok");
    expect_int(text("%s: entries of the hidden name on the disk", what), on_disk(dir, "hidden"), 1);
    if (r >= 0) {
        /* what it opened is the stock file: the whiteout goes on hiding it */
        if (way == OPEN || way == OPEN_LINK) expect_str(text("%s: the name for another uid", what), look(OTHER, hidden_in(dir)), "ENOENT");
        return;
    }
    expect_str(text("%s: the name afterwards", what), look(APP, hidden_in(dir)), "ENOENT");
    expect_str(text("%s: the file of the app", what), cat(APP, text("%s/file", dir)), "file of the app");
    expect_str(text("%s: the file in the other folder", what), cat(APP, text("%s.from/file", dir)), "file of the app");
    expect_str(text("%s: the folder of the app", what), look(APP, text("%s/folder", dir)), "folder");
}
static void check_stock(const char *what, int way, const char *dir)
{
    const char *hidden = hidden_in(dir);
    if (way == MKDIR) expect_str(text("%s: the stock folder", what), ls(APP, hidden), "inside");
    else if (way == RENAME_FOLDER) expect_str(text("%s: the stock folder", what), look(APP, hidden), "folder");
    else expect_str(text("%s: the stock file", what), cat(APP, hidden), "stock");
}

/* the ways from @first to @last, each in a folder of its own */
static void over_hidden(int kind, bool missed, int first, int last)
{
    boot_with(FS_EROFS, kind, 0);
    for (int way = first; way <= last; way++) {
        const char *dir = app_folder(text("/data/app%d", way), way), *what = way_name[way];
        long r;
        must(rule_hide(hidden_in(dir)));
        r = make_as(APP, way, dir, "hidden", missed);
        check_answer(what, way, dir, r);
        expect_int(text("%s: delete the whiteout", what), rule_del(hidden_in(dir)), 0);
        if (r < 0) check_stock(what, way, dir);
    }
}
CASE(f2fs_open, "f2fs: open with O_CREAT of a hidden name leaves one entry of it on the disk") { over_hidden(FS_F2FS, true, OPEN, OPEN_LINK); }
CASE(f2fs_mkdir, "f2fs: mkdir of a hidden name leaves one entry of it on the disk") { over_hidden(FS_F2FS, true, MKDIR, MKDIR); }
CASE(f2fs_mknod, "f2fs: mknod of a hidden name leaves one entry of it on the disk") { over_hidden(FS_F2FS, true, MKNOD, MKNOD); }
CASE(f2fs_symlink, "f2fs: symlink at a hidden name leaves one entry of it on the disk") { over_hidden(FS_F2FS, true, SYMLINK, SYMLINK); }
CASE(f2fs_link, "f2fs: a hard link at a hidden name leaves one entry of it on the disk") { over_hidden(FS_F2FS, true, LINK, LINK); }
CASE(f2fs_rename, "f2fs: rename to a hidden name leaves one entry of it on the disk") { over_hidden(FS_F2FS, true, RENAME, RENAME_FOLDER); }
CASE(ext4_open, "ext4: open with O_CREAT of a hidden name leaves one entry of it on the disk") { over_hidden(FS_EXT4, true, OPEN, OPEN_LINK); }
CASE(ext4_mkdir, "ext4: mkdir of a hidden name leaves one entry of it on the disk") { over_hidden(FS_EXT4, true, MKDIR, MKDIR); }
CASE(ext4_mknod, "ext4: mknod of a hidden name leaves one entry of it on the disk") { over_hidden(FS_EXT4, true, MKNOD, MKNOD); }
CASE(ext4_symlink, "ext4: symlink at a hidden name leaves one entry of it on the disk") { over_hidden(FS_EXT4, true, SYMLINK, SYMLINK); }
CASE(ext4_link, "ext4: a hard link at a hidden name leaves one entry of it on the disk") { over_hidden(FS_EXT4, true, LINK, LINK); }
CASE(ext4_rename, "ext4: rename to a hidden name leaves one entry of it on the disk") { over_hidden(FS_EXT4, true, RENAME, RENAME_FOLDER); }

CASE(same_answer, "a hidden name is refused with the same error by every call, on f2fs and ext4, whatever was looked up before")
{
    static const int kinds[] = { FS_F2FS, FS_EXT4 };
    const char *refusal = NULL;
    boot();
    mount_fs(FS_EXT4, "/data/ext4", 0);
    for (int way = 0; way < WAYS; way++) {
        const char *first = NULL;
        for (int i = 0; i < 4; i++) {
            const char *dir = app_folder(text("%s/app%d_%d", kinds[i / 2] == FS_EXT4 ? "/data/ext4" : "/data", way, i), way), *came;
            const char *what = text("%s on %s%s", way_name[way], i / 2 ? "ext4" : "f2fs", i % 2 ? " after a missed name" : "");
            must(rule_hide(hidden_in(dir)));
            came = error_name(make_as(APP, way, dir, "hidden", i % 2));
            if (!first) first = came;
            expect_str(what, came, first);
            if (!strcmp(came, "ok")) continue;
            if (!refusal) refusal = came;
            expect_str(text("%s, against the other calls", what), came, refusal);
        }
    }
}
CASE(hidden_for_one_uid, "a name hidden for one uid: this uid makes no second entry of it, another one still sees the stock file")
{
    const char *dir;
    long r;
    boot();
    dir = app_folder("/data/app", OPEN_NEW);
    must(rule_for(hidden_in(dir), NULL, HIDE, ONLY(APP)));
    expect_str("another uid", cat(OTHER, hidden_in(dir)), "stock");
    r = make_as(APP, OPEN_NEW, dir, "hidden", true);
    check_answer("create", OPEN_NEW, dir, r);
    if (r < 0) expect_str("another uid afterwards", cat(OTHER, hidden_in(dir)), "stock");
}
CASE(casefold, "a hidden name in a case-insensitive folder is not put on the disk a second time")
{
    const char *dir;
    boot_with(FS_EROFS, FS_F2FS, CASEFOLD);
    make_casefold("/data/media");
    dir = app_folder("/data/media/app", MKDIR);
    must(rule_hide(hidden_in(dir)));
    check_answer("mkdir", MKDIR, dir, make_as(APP, MKDIR, dir, "hidden", true));
}
CASE(name_not_there, "a whiteout for a name that is not there: two creates leave at most one entry of it on the disk")
{
    const char *dir;
    int n;
    boot();
    dir = app_folder("/data/app", OPEN);
    must(rule_hide("/data/app/new"));
    make_as(APP, OPEN_NEW, dir, "new", true);
    make_as(APP, OPEN_NEW, dir, "new", false);
    n = on_disk(dir, "new");
    if (n > 1) expect_int("entries of the name on the disk", n, 1);
    must(rule_del("/data/app/new"));
    expect_str("the name without the whiteout", look(APP, "/data/app/new"), n ? "file" : "ENOENT");
}
CASE(made_writable, "a partition is made writable after its whiteout: EROFS before, no second entry of the name after")
{
    struct super_block *sb;
    const char *dir;
    boot();
    sb = mount_fs(FS_EXT4, "/data/part", RO);
    dir = app_folder("/data/part/app", OPEN_NEW);
    must(rule_hide(hidden_in(dir)));
    expect_error("create while it is read-only", make_as(APP, OPEN_NEW, dir, "hidden", false), EROFS);
    sb->s_flags &= ~SB_RDONLY;
    check_answer("create", OPEN_NEW, dir, make_as(APP, OPEN_NEW, dir, "hidden", true));
}

/* ---- what must stay ---- */
CASE(f2fs_other_thread, "f2fs: a hidden name is not made again when another thread missed a name last")
{
    over_hidden(FS_F2FS, false, 0, WAYS - 1);
}
CASE(ext4_no_gap, "ext4: a hidden name is not made again in a folder without a gap") { over_hidden(FS_EXT4, false, 0, WAYS - 1); }

/* every way to make a name that no rule hides */
static void new_names(int kind)
{
    static const char *const names[] = { "hidde", "hidden2", "Hidden", ".hidden" };
    boot_with(FS_EROFS, kind, 0);
    for (int way = 0; way < WAYS; way++) {
        const char *dir = app_folder(text("/data/app%d", way), way), *what = way_name[way];
        must(rule_hide(hidden_in(dir)));
        expect_ok(what, make_as(APP, way, dir, "new", true));
        expect_int(text("%s: entries on the disk", what), on_disk(dir, "new"), 1);
        expect_str(text("%s: the listing", what), ls(APP, dir), way == RENAME || way == RENAME_NEW ? "folder new" : way == RENAME_FOLDER ? "file new" : "file folder new");
        for (int i = 0; i < (int)ARRAY_SIZE(names); i++) {
            expect_ok(text("mkdir %s", names[i]), make_as(APP, MKDIR, dir, names[i], false));
            expect_str(names[i], look(APP, text("%s/%s", dir, names[i])), "folder");
            must(sys_rmdir(text("%s/%s", dir, names[i])));
        }
        must(way == MKDIR || way == RENAME_FOLDER ? sys_rmdir(text("%s/new", dir)) : sys_unlink(text("%s/new", dir)));
        expect_ok(text("%s: make the deleted name again", what), make_as(APP, OPEN_NEW, dir, "new", false));
    }
}
CASE(f2fs_new_names, "f2fs: next to a hidden name every other name can be made, also one letter shorter, longer or of another case") { new_names(FS_F2FS); }
CASE(ext4_new_names, "ext4: next to a hidden name every other name can be made, also one letter shorter, longer or of another case") { new_names(FS_EXT4); }

static void add_other_rule(void *p) { *(long *)p = rule("/data/ext4/app/other", "/data/mod/other"); }
CASE(rule_added_meanwhile, "while a rule is added to the folder of a hidden name, every call that makes another name there works")
{
    struct flow *f;
    long added = -1;
    boot();
    mount_fs(FS_EXT4, "/data/ext4", 0);
    make_file("/data/mod/other", "module");
    app_folder("/data/ext4/app", OPEN);
    must(rule_hide("/data/ext4/app/hidden"));
    f = start_until("kern_path", 0, add_other_rule, &added);
    for (int way = 0; way < WAYS; way++) {
        const char *name = way == OPEN_LINK ? "new" : text("new%d", way);
        if (way == RENAME_NEW) expect_ok("rename the file back", sys_rename(text("/data/ext4/app/new%d", RENAME), "/data/ext4/app/file"));
        expect_ok(way_name[way], make_as(APP, way, "/data/ext4/app", name, false));
        expect_int(text("%s: entries on the disk", way_name[way]), on_disk("/data/ext4/app", name), 1);
    }
    finish(f);
    must(added);
    expect_str("the name with the new rule", cat(APP, "/data/ext4/app/other"), "module");
}

/* what @uid gets for a name that is there, as without the driver */
static void as_stock(uid_t uid, const char *dir, int way)
{
    const char *what = way_name[way], *hidden = hidden_in(dir);
    bool replaces = way == RENAME || way == RENAME_IN || way == RENAME_FOLDER;
    expect_str(what, error_name(make_as(uid, way, dir, "hidden", true)), way == OPEN || way == OPEN_LINK || replaces ? "ok" : "EEXIST");
    expect_int(text("%s: entries on the disk", what), on_disk(dir, "hidden"), 1);
    if (way == RENAME || way == RENAME_IN) expect_str(text("%s: the text", what), cat(uid, hidden), "file of the app");
    else if (!replaces) check_stock(what, way, dir);
}
CASE(excluded_uid, "an excluded uid makes, replaces and deletes a hidden name as without the driver")
{
    boot();
    must(uid_exclude(APP));
    for (int way = 0; way < WAYS; way++) {
        const char *dir = app_folder(text("/data/app%d", way), way), *hidden = hidden_in(dir);
        must(rule_hide(hidden));
        as_stock(APP, dir, way);
        if (way != OPEN_NEW) continue;
        expect_str("another uid", look(OTHER, hidden), "ENOENT");
        as(APP);
        expect_ok("delete it", sys_unlink(hidden));
        expect_ok("make it again", make(OPEN_NEW, dir, "hidden"));
        as(0);
        expect_int("entries on the disk", on_disk(dir, "hidden"), 1);
        expect_str("the listing", ls(APP, dir), "file folder hidden");
        expect_str("the listing of another uid", ls(OTHER, dir), "file folder");
    }
}
CASE(out_of_scope, "a uid that a whiteout does not name makes and replaces the name as without the driver")
{
    boot();
    for (int way = 0; way < WAYS; way++) {
        const char *dir = app_folder(text("/data/app%d", way), way);
        must(rule_for(hidden_in(dir), NULL, HIDE, way % 2 ? ONLY(OTHER) : ALL_BUT(APP, APP)));
        expect_str("the uid in the scope", look(OTHER, hidden_in(dir)), "ENOENT");
        as_stock(APP, dir, way);
    }
}
CASE(read_only, "on a read-only partition a hidden name answers EROFS to every create and ENOENT to an open")
{
    static const int kinds[] = { FS_F2FS, FS_EXT4, FS_EROFS };
    boot();
    for (int k = 0; k < (int)ARRAY_SIZE(kinds); k++) {
        const char *top = text("/data/part%d", k);
        mount_fs(kinds[k], top, RO);
        for (int way = 0; way < WAYS; way++) {
            const char *dir = app_folder(text("%s/app%d", top, way), way), *what = text("%s on %s", way_name[way], fs_types[kinds[k]].name);
            struct kstat st;
            must(rule_hide(hidden_in(dir)));
            must(sys_stat(dir, &st));
            if (sys_stat(text("%s/not_there", dir), &st) != -ENOENT) case_error("a name that is not there is found");
            expect_error(what, make_as(APP, way, dir, "hidden", false), EROFS);
            expect_error(text("%s, a name without a rule", what), make_as(APP, way, dir, "new", false), EROFS);
            expect_error("open for reading", open_close(hidden_in(dir), O_RDONLY), ENOENT);
            expect_error("open for writing", open_close(hidden_in(dir), O_WRONLY), ENOENT);
            must(rule_del(hidden_in(dir)));
            check_stock(what, way, dir);
        }
    }
}
CASE(read_only_folder_rule, "a whiteout inside of a module's folder on a read-only partition: EROFS, the module's folder stays as it is")
{
    boot();
    make_file("/data/mod/Clock/hidden", "module");
    make_file("/data/mod/Clock/file", "module");
    must(rule("/system/app/Clock", "/data/mod/Clock"));
    must(rule_hide("/system/app/Clock/hidden"));
    expect_error("create", open_close("/system/app/Clock/hidden", O_CREAT | O_WRONLY), EROFS);
    expect_error("mkdir", sys_mkdir("/system/app/Clock/hidden", 0755), EROFS);
    expect_error("rename", sys_rename("/system/app/Clock/file", "/system/app/Clock/hidden"), EROFS);
    expect_str("the folder of the module", ls(0, "/data/mod/Clock"), "file hidden");
    expect_str("its file", cat(0, "/data/mod/Clock/hidden"), "module");
}
CASE(not_there_for_others, "a hidden name is not there for a call that makes nothing: open, delete, exchange, rename away, a path through it")
{
    static const int kinds[] = { FS_F2FS, FS_EXT4 };
    struct kstat st;
    boot();
    mount_fs(FS_EXT4, "/data/ext4", 0);
    for (int k = 0; k < 2; k++) {
        const char *dir = app_folder(kinds[k] == FS_EXT4 ? "/data/ext4/app" : "/data/app", MKDIR), *hidden = hidden_in(dir), *file = text("%s/file", dir);
        make_link(text("%s.inside", dir), text("%s/inside", hidden));
        must(rule_hide(hidden));
        as(APP);
        miss(dir);
        expect_error("stat", sys_stat(hidden, &st), ENOENT);
        expect_error("open for writing", open_close(hidden, O_WRONLY), ENOENT);
        expect_error("truncate", sys_truncate(hidden, 0), ENOENT);
        expect_error("unlink", sys_unlink(hidden), ENOENT);
        expect_error("rmdir", sys_rmdir(hidden), ENOENT);
        expect_error("rename it away", sys_rename(hidden, text("%s/new", dir)), ENOENT);
        expect_error("exchange", sys_rename2(file, hidden, RENAME_EXCHANGE), ENOENT);
        expect_error("exchange the other way round", sys_rename2(hidden, file, RENAME_EXCHANGE), ENOENT);
        expect_error("create a file in the hidden folder", open_close(text("%s/inside", hidden), O_CREAT | O_WRONLY), ENOENT);
        expect_error("create it through a link", open_close(text("%s.inside", dir), O_CREAT | O_WRONLY), ENOENT);
        expect_error("mkdir in the hidden folder", sys_mkdir(text("%s/new", hidden), 0755), ENOENT);
        expect_error("rename into the hidden folder", sys_rename(file, text("%s/new", hidden)), ENOENT);
        as(0);
        expect_str("the listing", ls(APP, dir), "file folder");
        must(rule_del(hidden));
        expect_str("the listing without the whiteout", ls(APP, dir), "file folder hidden");
        check_stock("afterwards", MKDIR, dir);
    }
}
CASE(redirected_name, "a name with a file of a module on a writable folder: open with O_CREAT writes that file, rename to it is refused")
{
    const char *dir;
    boot();
    mount_fs(FS_EXT4, "/data/ext4", 0);
    dir = app_folder("/data/ext4/app", OPEN);
    make_file_as("/data/mod/new", "module", 0644, APP, APP);
    must(rule("/data/ext4/app/new", "/data/mod/new"));
    must(rule_hide(hidden_in(dir)));
    expect_ok("open with O_CREAT", make_as(APP, OPEN, dir, "new", true));
    expect_error("with O_EXCL", make_as(APP, OPEN_NEW, dir, "new", false), EEXIST);
    expect_error("mkdir", make_as(APP, MKDIR, dir, "new", false), EEXIST);
    expect_error("rename", make_as(APP, RENAME, dir, "new", false), EPERM);
    expect_str("the text", cat(APP, "/data/ext4/app/new"), "module");
    expect_int("entries on the disk", on_disk(dir, "new"), 0);
}
CASE(after_the_whiteout, "after the delete of a whiteout, and after an unload, the stock name can be opened, replaced and made anew")
{
    boot();
    for (int round = 0; round < 3; round++) {
        const char *dir = app_folder(text("/data/app%d", round), OPEN), *hidden = hidden_in(dir);
        must(rule_hide(hidden));
        make_as(APP, OPEN_NEW, dir, "hidden", false);
        if (round == 0) must(rule_del(hidden));
        else if (round == 1) must(clear_rules());
        else { must(unload()); settle(); }
        expect_int("entries on the disk", on_disk(dir, "hidden"), 1);
        expect_str("the listing", ls(APP, dir), "deleted_before file folder hidden");
        as_stock(APP, dir, OPEN);
        expect_error("with O_EXCL", make_as(APP, OPEN_NEW, dir, "hidden", false), EEXIST);
        expect_ok("rename to it", make_as(APP, RENAME, dir, "hidden", false));
        expect_str("the text", cat(APP, hidden), "file of the app");
        must(sys_unlink(hidden));
        expect_ok("make it anew", make_as(APP, OPEN_NEW, dir, "hidden", false));
        expect_int("entries on the disk", on_disk(dir, "hidden"), 1);
    }
}

struct call { int way; const char *dir; long r; };
static void make_call(void *p) { struct call *c = p; c->r = make(c->way, c->dir, "hidden"); }
CASE(whiteout_changes, "a whiteout is added or deleted while a call makes its name: one entry on the disk, the stock file is unharmed")
{
    static const int ways[] = { OPEN, OPEN_NEW, MKDIR, SYMLINK, LINK, RENAME_NEW };
    boot();
    for (int i = 0; i < 2 * (int)ARRAY_SIZE(ways); i++) {
        int way = ways[i / 2];
        const char *dir = app_folder(text("/data/app%d", i), way), *hidden = hidden_in(dir);
        struct call c = { way, dir, 0 };
        struct flow *f;
        if (i % 2) must(rule_hide(hidden));
        f = start_until(i % 2 ? "rcu_read_lock" : "lookup", APP, make_call, &c);
        must(i % 2 ? rule_del(hidden) : rule_hide(hidden));
        settle();
        finish(f);
        expect_str(text("%s while it is %s", way_name[way], i % 2 ? "deleted" : "added"), error_name(c.r), way == OPEN ? "ok" : "EEXIST");
        expect_int("entries on the disk", on_disk(dir, "hidden"), 1);
        if (!(i % 2)) must(rule_del(hidden));
        check_stock(way_name[way], way, dir);
    }
}
