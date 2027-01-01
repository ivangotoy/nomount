/*
 * unlink() of a name with a rule on FUSE. The kernel does not check there who may delete (fuse_permission() looks at
 * nothing, vfs_unlink() goes straight on): the server does it in its own unlink, by the uid that asks. MediaProvider
 * answers EPERM or ENOENT to an app that may not. A rule for more than one uid is not one app's to remove.
 */
#include "kernel.h"

#define APP 10123
#define CONF "/sdcard/conf"
#define HOSTS CONF "/hosts"
#define RANGE UIDS(10000, 19999)

/* the server: what it answers to an unlink, 0 for one that it does, and who asked it last */
static int server_says, asked;
static uid_t asked_by;
static int server_unlink(struct inode *dir, struct dentry *d)
{
    asked++;
    asked_by = current_fsuid().val;
    return server_says ? server_says : fs_unlink(dir, d);
}
static void storage(void)
{
    boot();
    fuse_dir_iops.unlink = server_unlink;
    server_says = -EPERM;
    mount_fs(FS_FUSE, "/sdcard", 0);
    make_file(HOSTS, "stock");
    make_file(CONF "/plain", "plain");
    make_file("/data/mod/hosts", "module");
    make_file("/data/mod/own", "own");
}
static long unlink_as(uid_t uid, const char *path)
{
    struct task_struct *was = as(uid);
    long e = sys_unlink(path);
    current = was;
    return e;
}
struct removal { const char *path; long answer; };
static void remove_it(void *p) { struct removal *r = p; r->answer = sys_unlink(r->path); }

/* @uid is one of several that the rule at @path holds for: it cannot remove it, whatever the server would say */
static void rule_stays(uid_t uid, uid_t another, const char *path, const char *module)
{
    const char *who = text("uid %u", uid), *list = rules();
    for (int allowed = 0; allowed < 2; allowed++) {
        server_says = allowed ? 0 : -EPERM;
        expect_str(text("%s before", who), cat(uid, path), module);
        expect_error(text("%s: unlink, the server would %s", who, allowed ? "do it" : "refuse"), unlink_as(uid, path), ENOENT);
        expect_str(text("%s afterwards", who), cat(uid, path), module);
        expect_str(text("%s: another uid of the rule", who), cat(another, path), module);
        expect_str(text("%s: the rules", who), rules(), list);
        if (wrong) return; /* without the rule the next unlink is for the real file */
    }
    server_says = -EPERM;
}
static void stock_stays(void)
{
    expect_int("the real file", on_disk(CONF, "hosts"), 1);
    if (on_disk(CONF, "hosts")) expect_str("its text", disk_node(HOSTS)->data, "stock");
}
/* @uid has no rule at @path: the server is asked, for it, and its answer comes back */
static void server_decides(const char *what, uid_t uid, const char *path)
{
    static const int answers[] = { EPERM, EACCES, ENOENT };
    for (size_t i = 0; i < ARRAY_SIZE(answers); i++) {
        asked = 0;
        server_says = -answers[i];
        expect_str(text("%s: unlink", what), error_name(unlink_as(uid, path)), error_name(-answers[i]));
        expect_int(text("%s: the server was asked", what), asked, 1);
        expect_int(text("%s: for the uid", what), asked_by, uid);
    }
    server_says = -EPERM;
}

/* ---- a rule for more than one uid stays ---- */
CASE(range, "FUSE: the first, a middle and the last uid of a range cannot remove its rule with unlink: ENOENT, it stays for all")
{
    storage();
    must(rule_for(HOSTS, "/data/mod/hosts", 0, RANGE));
    rule_stays(10000, 10200, HOSTS, "module");
    rule_stays(APP, 10200, HOSTS, "module");
    rule_stays(19999, 10200, HOSTS, "module");
    stock_stays();
}
CASE(all_but, "FUSE: no uid but root removes a rule for all uids but some, or for all uids as a range")
{
    static const uid_t uids[] = { 1, 1000, 10099, 10200, 1010123, UINT_MAX - 1 };
    storage();
    for (int whole = 0; whole < 2; whole++) {
        must(rule_for(HOSTS, "/data/mod/hosts", 0, whole ? UIDS(0, UINT_MAX) : ALL_BUT(10100, 10199)));
        for (size_t i = 0; i < ARRAY_SIZE(uids); i++) rule_stays(uids[i], 2000, HOSTS, "module");
        must(clear_rules());
    }
    stock_stays();
}
CASE(two_uids, "FUSE: two uids are more than one: neither removes the rule of both, side by side, with one left out between them, or with root")
{
    storage();
    must(rule_for(HOSTS, "/data/mod/hosts", 0, UIDS(APP, APP + 1)));
    rule_stays(APP, APP + 1, HOSTS, "module");
    rule_stays(APP + 1, APP, HOSTS, "module");
    must(clear_rules());
    must(rule_for(HOSTS, "/data/mod/hosts", 0, ((struct who){ APP, APP + 2, APP + 1, APP + 1 })));
    rule_stays(APP, APP + 2, HOSTS, "module");
    rule_stays(APP + 2, APP, HOSTS, "module");
    must(clear_rules());
    must(rule_for(HOSTS, "/data/mod/hosts", 0, UIDS(0, 1)));
    rule_stays(1, 0, HOSTS, "module");
    stock_stays();
}
CASE(added_name, "FUSE: a name that only the rule of a range has stays too, in the listing as well")
{
    storage();
    must(rule_for(CONF "/new", "/data/mod/hosts", 0, RANGE));
    rule_stays(APP, 10200, CONF "/new", "module");
    expect_str("the listing", ls(10200, CONF), "hosts new plain");
    expect_str("the listing of a uid outside", ls(20000, CONF), "hosts plain");
}
CASE(beside_others, "FUSE: the rule of a range stays beside one for everybody and one for a single uid, and so do they")
{
    storage();
    make_file("/data/mod/all", "all");
    must(rule(HOSTS, "/data/mod/all"));
    must(rule_for(HOSTS, "/data/mod/hosts", 0, ((struct who){ 10000, 19999, APP, APP })));
    must(rule_for(HOSTS, "/data/mod/own", 0, ONLY(APP)));
    rule_stays(APP + 1, 10000, HOSTS, "module");
    expect_str("the single uid", cat(APP, HOSTS), "own");
    expect_str("a uid outside", cat(20000, HOSTS), "all");
    stock_stays();
}
CASE(instead_of_folder, "FUSE: a file that a range has in the place of a folder with a rule in it stays, and so does that rule")
{
    storage();
    make_file(CONF "/lib/stock", "stock");
    must(rule(CONF "/lib/added", "/data/mod/own"));
    must(rule_for(CONF "/lib", "/data/mod/hosts", 0, RANGE));
    rule_stays(APP, 10200, CONF "/lib", "module");
    expect_str("the folder for others", ls(20000, CONF "/lib"), "added stock");
}
CASE(module_on_fuse, "FUSE: the same when the module's file lies on FUSE too")
{
    storage();
    mount_fs(FS_FUSE, "/mod", 0);
    make_file("/mod/hosts", "module");
    must(rule_for(HOSTS, "/mod/hosts", 0, RANGE));
    rule_stays(APP, 10200, HOSTS, "module");
    stock_stays();
    expect_str("the module's file", disk_node("/mod/hosts")->data, "module");
}
/* The kernel's FUSE knows no case folding: each spelling has an entry of its own. The server finds the file by any of
 * them, and lets no entry stay valid then */
static void server_folds_case(void)
{
    struct kstat st;
    fuse_no_timeout = true;
    must(sys_stat(CONF, &st)); /* the folder is in the cache before its node gets the flag: only the server knows of it */
    disk_node(CONF)->flags |= S_CASEFOLD;
}
CASE(rule_in_other_case, "FUSE: the rule of a range has its name in another case than the file, the server takes both: it stays")
{
    storage();
    server_folds_case();
    must(rule_for(CONF "/Hosts", "/data/mod/hosts", 0, RANGE));
    rule_stays(APP, 10200, CONF "/Hosts", "module");
    stock_stays();
}
CASE(not_in_cache, "FUSE: the same when the name was never used, is out of the cache, or has an entry that is never valid")
{
    storage();
    must(rule_for(HOSTS, "/data/mod/hosts", 0, RANGE));
    for (int i = 0; i < 3; i++) {
        const char *when = !i ? "never used" : i == 1 ? "out of the cache" : "never valid";
        if (i == 1) drop_caches();
        if (i == 2) fuse_no_timeout = true;
        expect_error(text("%s: unlink", when), unlink_as(APP, HOSTS), ENOENT);
        expect_str(text("%s: another app", when), cat(10200, HOSTS), "module");
        expect_str(text("%s: the rules", when), rules(), HOSTS " -> /data/mod/hosts uids 10000-19999");
    }
    stock_stays();
}
CASE(two_at_once, "FUSE: two apps of the range delete the name in the same moment: ENOENT for both, the rule stays")
{
    struct removal one = { HOSTS, 1 }, two = { HOSTS, 1 };
    struct flow *a, *b;
    storage();
    must(rule_for(HOSTS, "/data/mod/hosts", 0, RANGE));
    a = start_until("kmalloc", APP, remove_it, &one);
    b = start(10200, remove_it, &two);
    if (flow_done(b)) case_error("the second unlink did not wait for the first");
    finish(a);
    finish(b);
    expect_error("the first", one.answer, ENOENT);
    expect_error("the second", two.answer, ENOENT);
    expect_str("a third app", cat(10300, HOSTS), "module");
    expect_str("the rules", rules(), HOSTS " -> /data/mod/hosts uids 10000-19999");
    stock_stays();
}
CASE(becomes_a_range, "FUSE: an app is about to delete the name of its own rule when a rule for a range takes its place: that one stays")
{
    struct removal r = { HOSTS, 1 };
    struct flow *f;
    storage();
    must(rule_for(HOSTS, "/data/mod/own", 0, ONLY(APP)));
    expect_str("its own", cat(APP, HOSTS), "own");
    f = start_until("rcu_read_lock", APP, remove_it, &r);
    must(rule_del_for(HOSTS, ONLY(APP)));
    must(rule_for(HOSTS, "/data/mod/hosts", 0, RANGE));
    if (flow_done(f)) case_error("the unlink was over before the rules changed");
    finish(f);
    expect_error("unlink", r.answer, ENOENT);
    expect_str("another app", cat(10200, HOSTS), "module");
    expect_str("the rules", rules(), HOSTS " -> /data/mod/hosts uids 10000-19999");
    stock_stays();
}
CASE(loaded_again, "FUSE: the same after the driver was unloaded and loaded and the rule was given again")
{
    storage();
    must(rule_for(HOSTS, "/data/mod/hosts", 0, RANGE));
    expect_str("before", cat(APP, HOSTS), "module");
    settle();
    must(unload());
    must(load());
    expect_str("without the rule", cat(APP, HOSTS), "stock");
    must(rule_for(HOSTS, "/data/mod/hosts", 0, RANGE));
    rule_stays(APP, 10200, HOSTS, "module");
    stock_stays();
}

/* ---- what stays as it is ---- */
CASE(own_rule, "FUSE: a uid removes the rule that only it has, the server is not in the way; then the real file and its answer are there")
{
    static const uid_t uids[] = { 1, 2000, 10000, APP, 1010123, UINT_MAX - 1 };
    storage();
    for (size_t i = 0; i < ARRAY_SIZE(uids); i++) {
        const char *who = text("uid %u", uids[i]);
        must(rule_for(HOSTS, "/data/mod/own", 0, ONLY(uids[i])));
        must(rule_for(CONF "/new", "/data/mod/own", 0, ONLY(uids[i])));
        expect_str(who, cat(uids[i], HOSTS), "own");
        expect_ok(text("%s: unlink", who), unlink_as(uids[i], HOSTS));
        expect_ok(text("%s: unlink of an added name", who), unlink_as(uids[i], CONF "/new"));
        expect_str(text("%s: the rules", who), rules(), "");
        expect_str(text("%s afterwards", who), cat(uids[i], HOSTS), "stock");
        expect_str(text("%s, the added name", who), cat(uids[i], CONF "/new"), "ENOENT");
        server_decides(text("%s, once more", who), uids[i], HOSTS);
    }
    stock_stays();
}
CASE(own_beside_range, "FUSE: a uid that a range leaves out removes its own rule, the one of the range and the one for everybody stay")
{
    storage();
    make_file("/data/mod/all", "all");
    for (int everybody = 0; everybody < 2; everybody++) {
        if (everybody) must(rule(HOSTS, "/data/mod/all"));
        must(rule_for(HOSTS, "/data/mod/hosts", 0, ((struct who){ 10000, 19999, APP, APP })));
        must(rule_for(HOSTS, "/data/mod/own", 0, ONLY(APP)));
        expect_str("its own", cat(APP, HOSTS), "own");
        expect_ok("unlink", unlink_as(APP, HOSTS));
        expect_str("the rules", rules(), text("%s%s", everybody ? HOSTS " -> /data/mod/all; " : "", HOSTS " -> /data/mod/hosts uids 10000-19999 not 10123-10123"));
        expect_str("the uid", cat(APP, HOSTS), everybody ? "all" : "stock");
        expect_str("the uid before it", cat(APP - 1, HOSTS), "module");
        expect_str("the uid behind it", cat(APP + 1, HOSTS), "module");
        if (everybody) expect_error("once more", unlink_as(APP, HOSTS), ENOENT);
        else server_decides("once more", APP, HOSTS);
        must(clear_rules());
    }
    stock_stays();
}
CASE(root_removes, "FUSE: root removes a rule that holds for it and others with rm: a range from 0 on, all uids but some, all uids")
{
    static const struct who w[] = { UIDS(0, 1), UIDS(0, 19999), ALL_BUT(10000, 19999), UIDS(0, UINT_MAX) };
    storage();
    for (size_t i = 0; i < ARRAY_SIZE(w); i++) {
        const char *what = text("rule %zu", i);
        must(rule_for(HOSTS, "/data/mod/hosts", 0, w[i]));
        expect_str(text("%s, root", what), cat(0, HOSTS), "module");
        expect_str(text("%s, uid 1", what), cat(1, HOSTS), "module");
        expect_ok(text("%s: unlink", what), unlink_as(0, HOSTS));
        expect_str(text("%s: the rules", what), rules(), "");
        expect_str(text("%s, root afterwards", what), cat(0, HOSTS), "stock");
        expect_str(text("%s, uid 1 afterwards", what), cat(1, HOSTS), "stock");
    }
    server_decides("root, without a rule", 0, HOSTS);
    must(rule_for(HOSTS, "/data/mod/hosts", 0, UIDS(1, 19999)));
    server_decides("root, beside a rule from uid 1 on", 0, HOSTS);
    expect_str("uid 1", cat(1, HOSTS), "module");
    stock_stays();
}
CASE(everybody, "FUSE: a rule for everybody is ENOENT for an app and for root, and stays")
{
    storage();
    must(rule(HOSTS, "/data/mod/hosts"));
    must(rule(CONF "/new", "/data/mod/hosts"));
    rule_stays(APP, 10200, HOSTS, "module");
    rule_stays(0, 10200, HOSTS, "module");
    rule_stays(APP, 10200, CONF "/new", "module");
    stock_stays();
}
CASE(outside, "FUSE: an excluded app and the uids next to the range or left out of it get the server's answer, the rule stays")
{
    static const struct { const char *what; uid_t uid; } t[] = {
        { "before the range", 9999 }, { "behind the range", 20000 }, { "left out, first", 10100 }, { "left out, last", 10199 },
        { "excluded", 10500 }, { "root", 0 },
    };
    storage();
    must(rule_for(HOSTS, "/data/mod/hosts", 0, ((struct who){ 10000, 19999, 10100, 10199 })));
    must(uid_exclude(10500));
    for (size_t i = 0; i < ARRAY_SIZE(t); i++) {
        expect_str(t[i].what, cat(t[i].uid, HOSTS), "stock");
        server_decides(t[i].what, t[i].uid, HOSTS);
        expect_str(text("%s: the range", t[i].what), text("%s %s %s", cat(10000, HOSTS), cat(10099, HOSTS), cat(10200, HOSTS)), "module module module");
    }
    stock_stays();
    server_says = 0;
    expect_ok("the server deletes it for an excluded app", unlink_as(10500, HOSTS));
    expect_int("the real file", on_disk(CONF, "hosts"), 0);
    expect_str("the excluded app", cat(10500, HOSTS), "ENOENT");
    expect_str("the range keeps the rule", cat(10200, HOSTS), "module");
}
CASE(no_rule, "FUSE: a file without a rule beside a rule for a range: the server's answer for an app of the range too")
{
    storage();
    must(rule_for(HOSTS, "/data/mod/hosts", 0, RANGE));
    server_decides("an app of the range", APP, CONF "/plain");
    server_decides("another app", 20000, CONF "/plain");
    expect_str("the file", cat(APP, CONF "/plain"), "plain");
    server_says = 0;
    expect_ok("the server deletes it", unlink_as(APP, CONF "/plain"));
    expect_int("the file", on_disk(CONF, "plain"), 0);
    asked = 0;
    expect_error("once more", unlink_as(APP, CONF "/plain"), ENOENT);
    expect_int("there is nothing to ask for", asked, 0);
    expect_str("the rule", cat(APP, HOSTS), "module");
}
CASE(other_case, "FUSE: an app of the range names the file in another case than the rule: it gets the real file and the server's answer")
{
    storage();
    server_folds_case();
    must(rule_for(HOSTS, "/data/mod/hosts", 0, RANGE));
    expect_str("the other spelling", cat(APP, CONF "/HOSTS"), "stock");
    server_decides("the other spelling", APP, CONF "/HOSTS");
    stock_stays();
    server_says = 0;
    expect_ok("the server deletes it", unlink_as(APP, CONF "/HOSTS"));
    expect_int("the real file", on_disk(CONF, "hosts"), 0);
    expect_str("the rule", cat(APP, HOSTS), "module");
}
CASE(rule_del_range, "FUSE: nm rule del removes a rule for a range and one for all uids but some")
{
    static const struct who w[] = { UIDS(10000, 19999), ALL_BUT(10100, 10199), UIDS(APP, APP + 1) };
    storage();
    for (size_t i = 0; i < ARRAY_SIZE(w); i++) {
        must(rule_for(HOSTS, "/data/mod/hosts", 0, w[i]));
        expect_str("with the rule", cat(APP + 1, HOSTS), i == 1 ? "stock" : "module");
        expect_ok("delete it", rule_del_for(HOSTS, w[i]));
        expect_str("the rules", rules(), "");
        expect_str("without it", cat(APP + 1, HOSTS), "stock");
        server_decides("without it", APP + 1, HOSTS);
    }
}
CASE(other_calls, "FUSE: rename, rmdir and unlink of a folder answer as before for a rule of a range, a hidden name is ENOENT")
{
    struct task_struct *was;
    storage();
    make_file(CONF "/dir/in", "stock in");
    make_file("/data/mod/dir/of_module", "x");
    make_file(CONF "/secret", "secret");
    must(rule_for(HOSTS, "/data/mod/hosts", 0, RANGE));
    must(rule_for(CONF "/dir", "/data/mod/dir", 0, RANGE));
    must(rule_for(CONF "/secret", NULL, HIDE, RANGE));
    was = as(APP);
    expect_error("rename", sys_rename(HOSTS, CONF "/moved"), EPERM);
    expect_error("rename onto it", sys_rename(CONF "/plain", HOSTS), EPERM);
    expect_error("rmdir of a file", sys_rmdir(HOSTS), ENOTDIR);
    expect_error("rmdir", sys_rmdir(CONF "/dir"), EPERM);
    expect_error("unlink of a folder", sys_unlink(CONF "/dir"), EISDIR);
    expect_error("unlink of a hidden name", sys_unlink(CONF "/secret"), ENOENT);
    current = was;
    expect_str("the folder", ls(10200, CONF "/dir"), "of_module");
    expect_str("the file", cat(10200, HOSTS), "module");
    expect_str("the hidden file", cat(10200, CONF "/secret"), "ENOENT");
    expect_int("no call came to the server's unlink", asked, 0);
    expect_str("the rules", rules(), CONF "/dir -> /data/mod/dir uids 10000-19999; " HOSTS " -> /data/mod/hosts uids 10000-19999; " CONF "/secret hidden uids 10000-19999");
}
/* the folder is on a filesystem whose rights the kernel checks itself: who may write in it may remove the rule */
static void removed_by_one(int kind, unsigned int flags, const char *module, const char *name)
{
    static const struct { struct who w; uid_t uid; } t[] = {
        { RANGE, 10000 }, { RANGE, 19999 }, { UIDS(APP, APP + 1), APP + 1 }, { ALL_BUT(10100, 10199), 10200 }, { ALL_BUT(10100, 10199), 0 }, { ONLY(APP), APP },
    };
    storage();
    make_file("/sdcard/mod/hosts", "module");
    mount_fs(kind, "/box", flags);
    if (flags) make_casefold("/box/app"); else make_dir("/box/app", 0777);
    must(sys_chmod("/box/app", 0777));
    for (size_t i = 0; i < ARRAY_SIZE(t); i++) {
        const char *what = text("rule %zu, uid %u", i, t[i].uid);
        must(rule_for("/box/app/hosts", module, 0, t[i].w));
        expect_str(what, cat(t[i].uid, name), "module");
        expect_ok(text("%s: unlink", what), unlink_as(t[i].uid, name));
        expect_str(text("%s afterwards", what), cat(t[i].uid, name), "ENOENT");
        expect_str(text("%s: the rules", what), rules(), "");
    }
    must(rule("/box/app/hosts", module));
    expect_error("a rule for everybody", unlink_as(APP, name), ENOENT);
    expect_str("it stays", cat(APP, name), "module");
}
CASE(on_ext4, "ext4: an app that may write in the folder removes the rule of its range as before") { removed_by_one(FS_EXT4, 0, "/data/mod/hosts", "/box/app/hosts"); }
CASE(on_f2fs, "f2fs: the same") { removed_by_one(FS_F2FS, 0, "/data/mod/hosts", "/box/app/hosts"); }
CASE(on_tmpfs, "tmpfs: the same") { removed_by_one(FS_TMPFS, 0, "/data/mod/hosts", "/box/app/hosts"); }
CASE(on_casefold, "f2fs, a folder that folds case: the same by another spelling") { removed_by_one(FS_F2FS, CASEFOLD, "/data/mod/hosts", "/box/app/HOSTS"); }
CASE(on_f2fs_from_fuse, "f2fs: the same with the module's file on FUSE, which has no say on the folder") { removed_by_one(FS_F2FS, 0, "/sdcard/mod/hosts", "/box/app/hosts"); }

struct adding { int answer; };
static void add_it(void *p) { ((struct adding *)p)->answer = rule_for(CONF "/new", "/data/mod/hosts", 0, EVERYBODY); }
CASE(while_nm_works, "FUSE: unlink of the uid's own rule while nm adds another one: EBUSY and the rule stays, later it goes")
{
    struct adding a = { 1 };
    struct flow *f;
    storage();
    must(rule_for(HOSTS, "/data/mod/own", 0, ONLY(APP)));
    expect_str("its own", cat(APP, HOSTS), "own");
    f = start_until("kern_path", 0, add_it, &a);
    expect_error("while nm is at work", unlink_as(APP, HOSTS), EBUSY);
    expect_str("the rule", cat(APP, HOSTS), "own");
    finish(f);
    expect_ok("nm", a.answer);
    expect_ok("unlink", unlink_as(APP, HOSTS));
    expect_str("the rules", rules(), CONF "/new -> /data/mod/hosts");
    stock_stays();
}
CASE(rule_goes_meanwhile, "FUSE: nm removes the rule of the range while an app is about to delete the name: the real file is the server's to keep")
{
    struct removal r = { HOSTS, 1 };
    struct flow *f;
    storage();
    must(rule_for(HOSTS, "/data/mod/hosts", 0, RANGE));
    expect_str("the rule", cat(APP, HOSTS), "module");
    f = start_until("rcu_read_lock", APP, remove_it, &r);
    must(rule_del_for(HOSTS, RANGE));
    if (flow_done(f)) case_error("the unlink was over before the rule went");
    finish(f);
    if (r.answer != -ENOENT) expect_error("unlink", r.answer, EPERM);
    expect_str("the app", cat(APP, HOSTS), "stock");
    expect_str("the rules", rules(), "");
    stock_stays();
}
CASE(no_memory, "FUSE: without memory the uid's own rule and root's range stay, ENOMEM; with memory they go")
{
    storage();
    for (int root = 0; root < 2; root++) {
        uid_t uid = root ? 0 : APP;
        const char *list, *who = root ? "root" : "the app";
        long answer = 1;
        int failed = 0;
        must(rule_for(HOSTS, "/data/mod/own", 0, root ? UIDS(0, 9999) : ONLY(APP)));
        must(rule_for(HOSTS, "/data/mod/hosts", 0, UIDS(20000, 29999)));
        list = rules();
        for (int n = 1; answer && n < 20; n++) {
            expect_str(who, cat(uid, HOSTS), "own");
            fail_alloc_at = n;
            answer = unlink_as(uid, HOSTS);
            fail_alloc_at = 0;
            if (!answer) break;
            failed++;
            expect_error(text("%s, allocation %d fails", who, n), answer, ENOMEM);
            expect_str(text("%s, allocation %d fails: the rules", who, n), rules(), list);
        }
        expect_ok(text("%s, with memory", who), answer);
        expect_int(text("%s: some failed", who), failed > 0, 1);
        expect_str(text("%s: the rules", who), rules(), HOSTS " -> /data/mod/hosts uids 20000-29999");
        expect_str(text("%s afterwards", who), cat(uid, HOSTS), "stock");
        must(clear_rules());
    }
}
CASE(own_loaded_again, "FUSE: after an unload and a load the uid's own rule goes by unlink, root's range too, the one for everybody stays")
{
    storage();
    must(rule_for(HOSTS, "/data/mod/own", 0, ONLY(APP)));
    expect_str("its own", cat(APP, HOSTS), "own");
    settle();
    must(unload());
    server_decides("without the driver", APP, HOSTS);
    must(load());
    server_decides("without rules", APP, HOSTS);
    must(rule_for(HOSTS, "/data/mod/own", 0, ONLY(APP)));
    expect_ok("its own rule", unlink_as(APP, HOSTS));
    must(rule_for(HOSTS, "/data/mod/hosts", 0, ALL_BUT(APP, APP)));
    expect_ok("root", unlink_as(0, HOSTS));
    expect_str("the rules", rules(), "");
    must(rule(HOSTS, "/data/mod/hosts"));
    rule_stays(APP, 10200, HOSTS, "module");
    stock_stays();
}
