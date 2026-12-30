/*
 * rename() on a writable filesystem with rules. Three things must hold together: an app that a rule leaves out gets the
 * answer of the same folder without rules, the others keep what the rule says after it, and the filesystem below is never
 * asked to work on the driver's inode. Which error a refusal has is left open where the driver may choose it.
 *
 * Not here: a rename that starts in a folder without any rule and ends on a name with one does not reach the driver
 * (README.md says so), so no case looks at what the others see after it; nor after an exchange that starts there.
 */
#include "kernel.h"

#define APP 10123   /* the app that the rules leave out, or the only one there is */
#define OTHER 10124 /* an app that has the rules */
#define IN "/box/app"

static struct node *own(struct node *n) { n->uid.val = n->gid.val = APP; return n; }
static struct node *own_file(const char *path, const char *content) { struct node *n = own(make_file(path, content)); n->mode |= 0666; return n; }
static const char *renamed_with(uid_t uid, const char *from, const char *to, unsigned int flags)
{
    struct task_struct *was = as(uid);
    const char *res = error_name(sys_rename2(from, to, flags));
    current = was;
    return res;
}
static const char *renamed(uid_t uid, const char *from, const char *to) { return renamed_with(uid, from, to, 0); }
static void expect_refused(const char *what, const char *res) { if (!strcmp(res, "ok")) expect_str(what, res, "an error"); }

/* a folder of the app with files, on a partition of its own; the module's files are on another one. A case-insensitive
 * folder is on f2fs, a tmpfs has no stock file at a name with a rule: such a rule is refused */
static void box(int kind, unsigned int flags)
{
    boot();
    mount_fs(kind, "/box", flags);
    own(flags & CASEFOLD ? make_casefold(IN) : make_dir(IN, 0777))->mode = S_IFDIR | 0777;
    own(make_dir("/box/from", 0777));
    if (kind != FS_TMPFS) own_file(IN "/f", "stock");
    own_file(IN "/tmp", "of the app");
    own_file("/box/from/tmp", "of the app");
    make_file("/data/mod/new", "module");
    make_file("/data/mod/dir/in", "module");
}

/* ---- the others keep the rule after a rename of an app that the rule leaves out ---- */
/* several times, so that the name is once unused, once in use by the app and once by the others */
static void others_keep(int kind, unsigned int flags, const char *to)
{
    box(kind, flags);
    must(uid_exclude(APP));
    must(rule(IN "/f", "/data/mod/new"));
    for (int round = 0; round < 3; round++) {
        const char *mine = text("saved %d", round);
        own_file(text(IN "/save%d", round), mine);
        drop_caches();
        if (round == 1) cat(APP, IN "/f");
        expect_str("rename", renamed(APP, text(IN "/save%d", round), text(IN "/%s", to)), "ok");
        expect_str("another app", cat(OTHER, IN "/f"), "module");
        expect_str("root", cat(0, IN "/f"), "module");
        expect_str("the app", cat(APP, IN "/f"), mine);
        expect_str("another app, after the app", cat(OTHER, IN "/f"), "module");
        expect_int("entries on the disk", on_disk(IN, "f") + on_disk(IN, to) * !!strcmp(to, "f"), 1);
        expect_str("the listing of the app", ls(APP, IN), text("%s tmp", on_disk(IN, "f") ? "f" : to));
        drop_caches();
        expect_str("from the disk again, another app", cat(OTHER, IN "/f"), "module");
        expect_str("from the disk again, the app", cat(APP, IN "/f"), mine);
    }
}
CASE(others_ext4, "ext4: an excluded app renames its file onto a name with a rule: the others go on reading the module's file") { others_keep(FS_EXT4, 0, "f"); }
CASE(others_f2fs, "f2fs: an excluded app renames its file onto a name with a rule: the others go on reading the module's file") { others_keep(FS_F2FS, 0, "f"); }
CASE(others_fuse, "FUSE: an excluded app renames its file onto a name with a rule: the others go on reading the module's file") { others_keep(FS_FUSE, 0, "f"); }
CASE(others_casefold, "a case-insensitive folder: an excluded app renames its file onto another spelling of a name with a rule: the others keep the module's file") { others_keep(FS_F2FS, CASEFOLD, "F"); }
CASE(others_new_name, "an excluded app renames its file onto a name that only a rule has: it has its file there, the others the module's")
{
    box(FS_EXT4, 0);
    must(uid_exclude(APP));
    must(rule(IN "/new", "/data/mod/new"));
    expect_str("rename", renamed(APP, IN "/tmp", IN "/new"), "ok");
    expect_str("another app", cat(OTHER, IN "/new"), "module");
    expect_str("the app", cat(APP, IN "/new"), "of the app");
    expect_str("the listing of the app", ls(APP, IN), "f new");
    expect_str("the listing of another app", ls(OTHER, IN), "f new");
}
CASE(others_hidden, "an excluded app renames its file onto a hidden name: the name stays hidden from the others")
{
    static const int kinds[] = { FS_EXT4, FS_FUSE };
    boot();
    must(uid_exclude(APP));
    for (int k = 0; k < 2; k++) {
        const char *dir = text("/disk%d/app", k);
        mount_fs(kinds[k], text("/disk%d", k), 0);
        own(make_dir(dir, 0777));
        own_file(text("%s/stock", dir), "stock");
        own_file(text("%s/a", dir), "a"); own_file(text("%s/b", dir), "b");
        must(rule_hide(text("%s/stock", dir))); must(rule_hide(text("%s/none", dir)));
        expect_str("rename", renamed(APP, text("%s/a", dir), text("%s/stock", dir)), "ok");
        expect_str("rename to a name that is not on the disk", renamed(APP, text("%s/b", dir), text("%s/none", dir)), "ok");
        expect_str("another app", cat(OTHER, text("%s/stock", dir)), "ENOENT");
        expect_str("another app, the second name", cat(OTHER, text("%s/none", dir)), "ENOENT");
        expect_str("the listing of another app", ls(OTHER, dir), "");
        expect_str("the app", cat(APP, text("%s/stock", dir)), "a");
        expect_str("the app, the second name", cat(APP, text("%s/none", dir)), "b");
    }
}
CASE(others_in_scope, "a uid beside the uids of a rule renames its file onto the name: the first and the last uid of the rule keep the module's file")
{
    static const struct { struct who w; uid_t out, in; } t[] = {
        { ONLY(OTHER), APP, OTHER }, { ONLY(OTHER), OTHER + 1, OTHER }, { UIDS(10100, 10199), 10099, 10100 }, { UIDS(10100, 10199), 10200, 10199 },
        { ALL_BUT(10100, 10199), 10100, 10099 }, { ALL_BUT(10100, 10199), 10199, 10200 },
    };
    box(FS_EXT4, 0);
    for (int i = 0; i < (int)ARRAY_SIZE(t); i++) {
        const char *name = text(IN "/f%d", i), *from = text(IN "/tmp%d", i), *what = text("rule %d, uid %u", i, t[i].out);
        own_file(from, "of the app"); own_file(name, "stock");
        must(rule_for(name, "/data/mod/new", 0, t[i].w));
        expect_str(text("%s: rename", what), renamed(t[i].out, from, name), "ok");
        expect_str(text("%s: uid %u", what, t[i].in), cat(t[i].in, name), "module");
        expect_str(text("%s: the uid itself", what), cat(t[i].out, name), "of the app");
    }
}
CASE(others_exchange, "an excluded app exchanges two of its files, one or both with a rule: the others keep the module's files")
{
    const char *names[] = { IN "/f", IN "/tmp" };
    for (int i = 0; i < 4; i++) {
        const char *dir = text("/box/x%d", i), *a = text("%s/a", dir), *b = text("%s/b", dir);
        if (!i) { box(FS_EXT4, 0); must(uid_exclude(APP)); }
        own(make_dir(dir, 0777)); own_file(a, "stock a"); own_file(b, "stock b");
        must(rule(a, "/data/mod/new"));
        if (i >= 2) must(rule_hide(b));
        names[0] = i % 2 ? b : a; names[1] = i % 2 ? a : b;
        expect_str("exchange", renamed_with(APP, names[0], names[1], RENAME_EXCHANGE), "ok");
        expect_str(text("%d: another app", i), cat(OTHER, a), "module");
        expect_str(text("%d: another app, the other name", i), cat(OTHER, b), i >= 2 ? "ENOENT" : "stock a");
        expect_str(text("%d: the app", i), text("%s, %s", cat(APP, a), cat(APP, b)), "stock b, stock a");
    }
}
/* two folders of the app; the one it starts in has rules too, else the driver is not asked */
static void two_folders(int kind)
{
    box(kind, 0);
    own(make_dir("/box/two", 0777)); own_file("/box/two/f", "stock 2"); own_file("/box/two/g", "stock g");
    make_file("/data/mod/new2", "module 2");
    must(uid_exclude(APP));
    must(rule(IN "/f", "/data/mod/new"));
}
static void others_two_folders(int kind)
{
    two_folders(kind);
    must(rule("/box/two/g", "/data/mod/new2"));
    must(rule_hide("/box/two/f"));
    expect_str("rename", renamed(APP, IN "/tmp", "/box/two/g"), "ok");
    expect_str("another app", cat(OTHER, "/box/two/g"), "module 2");
    expect_str("the app", cat(APP, "/box/two/g"), "of the app");
    expect_str("rename onto the hidden name", renamed(APP, IN "/f", "/box/two/f"), "ok");
    expect_str("another app, the hidden name", cat(OTHER, "/box/two/f"), "ENOENT");
    expect_str("another app, the name it came from", cat(OTHER, IN "/f"), "module");
    expect_str("the app, the hidden name", cat(APP, "/box/two/f"), "stock");
}
CASE(others_two_folders_ext4, "ext4: an excluded app renames from a folder with rules onto names with a rule in another folder: the others keep the rules of both") { others_two_folders(FS_EXT4); }
CASE(others_two_folders_fuse, "FUSE: an excluded app renames from a folder with rules onto names with a rule in another folder: the others keep the rules of both") { others_two_folders(FS_FUSE); }
CASE(others_exchange_two_folders, "an excluded app exchanges two names with a rule in two folders: the others keep the module's file at both")
{
    two_folders(FS_EXT4);
    must(rule("/box/two/f", "/data/mod/new2"));
    expect_str("exchange", renamed_with(APP, IN "/f", "/box/two/f", RENAME_EXCHANGE), "ok");
    expect_str("another app", text("%s, %s", cat(OTHER, IN "/f"), cat(OTHER, "/box/two/f")), "module, module 2");
    expect_str("the app", text("%s, %s", cat(APP, IN "/f"), cat(APP, "/box/two/f")), "stock 2, stock");
}
CASE(others_exchange_no_rules, "an excluded app exchanges a name with a rule with a file in a folder without rules: the others keep the module's file")
{
    two_folders(FS_EXT4);
    expect_str("exchange", renamed_with(APP, IN "/f", "/box/from/tmp", RENAME_EXCHANGE), "ok");
    expect_str("another app", text("%s, %s", cat(OTHER, IN "/f"), cat(OTHER, "/box/from/tmp")), "module, stock");
    expect_str("the app", text("%s, %s", cat(APP, IN "/f"), cat(APP, "/box/from/tmp")), "of the app, stock");
}
CASE(others_folder, "an excluded app renames its folder onto the name of a folder rule: the others keep the module's folder")
{
    box(FS_EXT4, 0);
    own(make_dir(IN "/d", 0777));
    for (int i = 0; i < 2; i++) { own(make_dir(text(IN "/own%d", i), 0777)); own_file(text(IN "/own%d/mine", i), "of the app"); }
    must(uid_exclude(APP));
    must(rule(IN "/new", "/data/mod/dir"));
    must(rule(IN "/d", "/data/mod/dir"));
    expect_str("rename to a new name", renamed(APP, IN "/own0", IN "/new"), "ok");
    expect_str("rename onto an empty stock folder", renamed(APP, IN "/own1", IN "/d"), "ok");
    for (int i = 0; i < 2; i++) {
        const char *d = i ? IN "/d" : IN "/new";
        expect_str("another app", ls(OTHER, d), "in");
        expect_str("another app reads", cat(OTHER, text("%s/in", d)), "module");
        expect_str("the app", ls(APP, d), "mine");
        expect_str("the app reads", cat(APP, text("%s/mine", d)), "of the app");
        expect_str("another app, after the app", ls(OTHER, d), "in");
    }
}
CASE(others_casefold_folder, "an excluded app renames its case-insensitive folder onto a name with a rule: the folder stays case-insensitive, a deleted file is gone in each spelling")
{
    struct task_struct *was;
    box(FS_F2FS, CASEFOLD);
    own(make_casefold(IN "/mine"))->mode = S_IFDIR | 0777;
    own_file(IN "/mine/note", "of the app");
    must(uid_exclude(APP));
    must(rule(IN "/d", "/data/mod/dir"));
    expect_str("rename", renamed(APP, IN "/mine", IN "/d"), "ok");
    expect_str("the file in two spellings", text("%s, %s", cat(APP, IN "/d/note"), cat(APP, IN "/d/NOTE")), "of the app, of the app");
    was = as(APP);
    expect_ok("delete", sys_unlink(IN "/d/note"));
    current = was;
    expect_str("deleted, in two spellings", text("%s, %s", cat(APP, IN "/d/note"), cat(APP, IN "/d/NOTE")), "ENOENT, ENOENT");
    expect_str("another app", ls(OTHER, IN "/d"), "in");
}
CASE(others_open_file, "an excluded app has the file open that it renames onto a name with a rule: the others have the module's file, the app goes on writing its own")
{
    static const int kinds[] = { FS_EXT4, FS_FUSE };
    for (int k = 0; k < 2; k++) {
        const char *dir = text("/disk%d/app", k), *f = text("%s/f", dir), *tmp = text("%s/tmp", dir);
        struct task_struct *was;
        struct file *open;
        if (!k) { boot(); make_file("/data/mod/new", "module"); must(uid_exclude(APP)); }
        mount_fs(kinds[k], text("/disk%d", k), 0);
        own(make_dir(dir, 0777)); own_file(f, "stock"); own_file(tmp, "of the app");
        must(rule(f, "/data/mod/new"));
        was = as(APP);
        open = sys_open(tmp, O_RDWR, 0);
        if (IS_ERR(open)) case_error("open: %s", error_name(PTR_ERR(open)));
        expect_ok("rename", sys_rename(tmp, f));
        current = was;
        expect_str("another app", cat(OTHER, f), "module");
        was = as(APP);
        expect_int("the app writes", sys_write(open, "OF", 2), 2);
        sys_close(open);
        current = was;
        expect_str("another app, after the write", cat(OTHER, f), "module");
        expect_str("the app", cat(APP, f), "OF the app");
        expect_str("the module's file", cat(0, "/data/mod/new"), "module");
    }
}
CASE(others_no_memory, "no memory at one moment of such a rename: it is refused and changes nothing, or the others keep the module's file")
{
    static const int kinds[] = { FS_EXT4, FS_FUSE };
    for (int n = 0; n < 10; n++) {
        const char *dir = text("/disk%d/app", n), *f = text("%s/f", dir), *tmp = text("%s/tmp", dir), *res;
        if (!n) { boot(); make_file("/data/mod/new", "module"); must(uid_exclude(APP)); }
        mount_fs(kinds[n % 2], text("/disk%d", n), 0);
        own(make_dir(dir, 0777)); own_file(f, "stock"); own_file(tmp, "of the app");
        must(rule(f, "/data/mod/new"));
        fail_alloc_at = n / 2 + 1;
        res = renamed(APP, tmp, f);
        fail_alloc_at = 0;
        expect_str(text("allocation %d fails: another app", n / 2 + 1), cat(OTHER, f), "module");
        expect_str("the app", cat(APP, f), strcmp(res, "ok") ? "stock" : "of the app");
        expect_int("the old name on the disk", on_disk(dir, "tmp"), !!strcmp(res, "ok"));
    }
}

/* ---- two events at once: the app's rename stops where it looks its file up, both folders are found and locked ---- */
struct move { const char *from, *to; unsigned int flags; long r; };
static void do_move(void *p) { struct move *m = p; m->r = sys_rename2(m->from, m->to, m->flags); }
static struct flow *stopped(uid_t uid, struct move *m)
{
    struct flow *f;
    ls(uid, IN);
    drop_caches();
    look(uid, IN); look(uid, "/box/from");
    f = start_until("lookup", uid, do_move, m);
    if (f->done) case_error("the rename did not stop");
    return f;
}
CASE(rule_comes, "a rule is added while an excluded app renames its file onto the name: the others have the module's file")
{
    struct move m = { IN "/tmp", IN "/f" };
    struct flow *f;
    box(FS_EXT4, 0);
    must(uid_exclude(APP));
    f = stopped(APP, &m);
    must(rule(IN "/f", "/data/mod/new"));
    finish(f);
    expect_ok("rename", m.r);
    expect_str("another app", cat(OTHER, IN "/f"), "module");
    expect_str("the app", cat(APP, IN "/f"), "of the app");
}
CASE(exclusion_comes, "an app is excluded while it renames its file onto a name with a rule: the others keep the module's file")
{
    struct move m = { IN "/tmp", IN "/f" };
    struct flow *f;
    box(FS_EXT4, 0);
    must(rule(IN "/f", "/data/mod/new"));
    f = stopped(APP, &m);
    must(uid_exclude(APP));
    finish(f);
    expect_str("another app", cat(OTHER, IN "/f"), "module");
    expect_str("the app", cat(APP, IN "/f"), m.r ? "stock" : "of the app");
    expect_int("the old name on the disk", on_disk(IN, "tmp"), !!m.r);
}
CASE(both_rename, "an app with the rule and an excluded one rename onto the name at once: the first is refused, its file and the module's are unharmed")
{
    struct move a = { IN "/tmp", IN "/f" }, b = { IN "/other", IN "/f" };
    struct flow *f, *g;
    box(FS_EXT4, 0);
    own_file(IN "/other", "of the other");
    must(uid_exclude(APP));
    must(rule(IN "/f", "/data/mod/new"));
    f = stopped(APP, &a);
    g = start(OTHER, do_move, &b);
    if (g->done) case_error("the second rename did not wait for the first");
    finish(f);
    finish(g);
    expect_ok("the excluded app", a.r);
    expect_error("the other", b.r, EPERM);
    expect_str("another app", cat(OTHER, IN "/f"), "module");
    expect_str("the file of the refused rename", cat(OTHER, IN "/other"), "of the other");
    expect_str("the excluded app", cat(APP, IN "/f"), "of the app");
}
CASE(rule_goes, "a rule is deleted while an app renames its file onto the name: everybody has that file, as without the rule")
{
    static const char *const from[] = { IN "/tmp", "/box/from/tmp" };
    for (int i = 0; i < 2; i++) {
        struct move m = { from[i], IN "/f" };
        struct flow *f;
        if (!i) box(FS_EXT4, 0);
        must(rule(IN "/f", "/data/mod/new"));
        f = stopped(APP, &m);
        must(rule_del(IN "/f"));
        finish(f);
        expect_ok("rename", m.r);
        expect_str("the app", cat(APP, IN "/f"), "of the app");
        expect_str("another app", cat(OTHER, IN "/f"), "of the app");
    }
}
CASE(exclusion_goes, "an app is included again while it renames its file onto a name with a rule: refused, nothing changed")
{
    struct move m = { IN "/tmp", IN "/f" };
    struct flow *f;
    box(FS_EXT4, 0);
    must(uid_exclude(APP));
    must(rule(IN "/f", "/data/mod/new"));
    f = stopped(APP, &m);
    must(uid_include(APP));
    finish(f);
    expect_error("rename", m.r, EPERM);
    expect_str("the app", cat(APP, IN "/f"), "module");
    expect_str("its file", cat(APP, IN "/tmp"), "of the app");
    must(rule_del(IN "/f"));
    expect_str("the stock file", cat(APP, IN "/f"), "stock");
}

/* ---- the answer to an app that a rule leaves out ---- */
enum { NEW, STOCK, HIDDEN, HIDDEN_NONE, FOLDER_NEW, FOLDER_STOCK, NAMES };
static const char *const names[NAMES] = { "new", "stock", "hidden", "hidden_none", "folder_new", "folder_stock" };
static const char *const sources[] = { "in/file", "in/folder", "from/file" };
static const unsigned int how[] = { 0, RENAME_NOREPLACE, RENAME_EXCHANGE };
static const char *const how_name[] = { "rename", "rename without replacing", "exchange" };
struct scope { struct who w; uid_t in; }; /* @in is a uid that has the rules */

/* each rename in two folders that are alike, only the second one has rules: the app gets the same answer and has the same
 * files after it. @used: another app has used the name before */
static void as_without_rules(int kind, umode_t mode, bool used, struct scope s)
{
    boot();
    mount_fs(kind, "/box", 0);
    make_file("/data/mod/new", "module");
    make_file("/data/mod/dir/in", "module");
    if (!s.w.uid && !s.w.uid_end) must(uid_exclude(APP));
    for (int i = 0; i < NAMES * 9; i++) {
        int name = i / 9, h = i % 9 / 3, src = i % 3;
        const char *got[2], *what = text("%s of %s to %s", how_name[h], sources[src], names[name]);
        for (int with = 0; with < 2; with++) {
            const char *top = text("/box/%s%d", with ? "with" : "without", i), *to = text("%s/in/%s", top, names[name]), *res;
            own(make_dir(top, 0755));
            make_dir(text("%s/in", top), mode);
            own(make_dir(text("%s/from", top), 0755));
            own_file(text("%s/in/file", top), "of the app");
            own_file(text("%s/from/file", top), "of the app");
            own(make_dir(text("%s/in/folder", top), 0755));
            if (name == STOCK || name == HIDDEN) own_file(to, "stock");
            if (name == FOLDER_STOCK) own_file(text("%s/stock", to), "stock");
            if (with) {
                bool hide = name == HIDDEN || name == HIDDEN_NONE;
                must(rule_for(to, hide ? NULL : name >= FOLDER_NEW ? "/data/mod/dir" : "/data/mod/new", hide ? HIDE : 0, s.w));
                if (used) expect_str("the rule for another app", look(s.in, to), hide ? "ENOENT" : name >= FOLDER_NEW ? "folder" : "file");
            }
            res = renamed_with(APP, text("%s/%s", top, sources[src]), to, how[h]);
            got[with] = text("%s; %s has: %s; %s; from: %s", res, names[name], cat(APP, to), ls(APP, text("%s/in", top)), ls(APP, text("%s/from", top)));
        }
        expect_str(what, got[1], got[0]);
    }
}
#define EXCLUDED ((struct scope){ EVERYBODY, OTHER })
CASE(answer_excluded, "an excluded app renames to a name with a rule that another app has used: the answer and its files are those of a folder without rules") { as_without_rules(FS_EXT4, 0777, true, EXCLUDED); }
CASE(answer_excluded_fuse, "FUSE: an excluded app renames to a name with a rule that another app has used: the answer and its files are those of a folder without rules") { as_without_rules(FS_FUSE, 0777, true, EXCLUDED); }
CASE(answer_no_write, "an excluded app renames to names in a folder that it cannot write: the answer does not tell which of them has a rule") { as_without_rules(FS_EXT4, 0755, true, EXCLUDED); }
CASE(answer_one_uid, "an app beside a rule for one uid renames to names in a folder that it cannot write: the answer does not tell which of them has a rule") { as_without_rules(FS_EXT4, 0755, true, (struct scope){ ONLY(OTHER), OTHER }); }
CASE(answer_before_range, "the uid just before the first one of a rule renames to a name that a uid of the rule has used: answer and files as without rules") { as_without_rules(FS_EXT4, 0777, true, (struct scope){ UIDS(OTHER, 10199), OTHER }); }
CASE(answer_after_range, "the uid just after the last one of a rule renames to a name that a uid of the rule has used: answer and files as without rules") { as_without_rules(FS_EXT4, 0777, true, (struct scope){ UIDS(10100, APP - 1), APP - 1 }); }
CASE(answer_first_left_out, "the first uid that a rule for all others leaves out renames to a name that one of them has used: answer and files as without rules") { as_without_rules(FS_EXT4, 0777, true, (struct scope){ ALL_BUT(APP, 10199), APP - 1 }); }
CASE(answer_last_left_out, "the last uid that a rule for all others leaves out renames to a name that one of them has used: answer and files as without rules") { as_without_rules(FS_EXT4, 0777, true, (struct scope){ ALL_BUT(10100, APP), OTHER }); }
CASE(answer_unused, "an excluded app renames to a name with a rule that nobody has used: the answer and its files are those of a folder without rules")
{
    as_without_rules(FS_EXT4, 0777, false, EXCLUDED);
}
CASE(answer_isolated, "isolated processes are excluded: from the first to the last of their uids rename() answers as without a rule, beside them it is refused")
{
    static const uid_t uids[] = { 89999, 90000, 99999, 100000, 189999, 190000 };
    boot();
    mount_fs(FS_EXT4, "/box", 0);
    make_file("/data/mod/new", "module");
    must(exclude_isolated(1));
    for (int i = 0; i < (int)ARRAY_SIZE(uids); i++) {
        const char *dir = text("/box/d%d", i), *f = text("%s/f", dir), *tmp = text("%s/tmp", dir);
        bool isolated = uids[i] % 100000 >= 90000;
        make_dir(dir, 0777); make_file(f, "stock"); make_file(tmp, "of the app");
        must(rule(f, "/data/mod/new"));
        expect_str("another app", cat(OTHER, f), "module");
        expect_str(text("uid %u", uids[i]), renamed(uids[i], tmp, f), isolated ? "ok" : "EPERM");
        expect_str(text("uid %u has", uids[i]), cat(uids[i], f), isolated ? "of the app" : "module");
    }
}
CASE(answer_file_in_use, "another app has the module's file open while an excluded app renames onto the name: it works, the open file stays the module's")
{
    struct task_struct *was;
    struct file *open;
    char buf[8] = "";
    box(FS_EXT4, 0);
    must(uid_exclude(APP));
    must(rule(IN "/f", "/data/mod/new"));
    was = as(OTHER);
    open = sys_open(IN "/f", O_RDONLY, 0);
    if (IS_ERR(open)) case_error("open: %s", error_name(PTR_ERR(open)));
    current = was;
    expect_str("rename", renamed(APP, IN "/tmp", IN "/f"), "ok");
    was = as(OTHER);
    expect_int("the open file", sys_read(open, buf, 6), 6);
    expect_str("its text", buf, "module");
    expect_str("its path", file_path(open), IN "/f");
    sys_close(open);
    current = was;
    expect_str("the app", cat(APP, IN "/f"), "of the app");
}
CASE(answer_late_exclusion, "an app has the module's file, is excluded and included again: its rename onto the name is refused, works, is refused")
{
    box(FS_EXT4, 0);
    must(rule(IN "/f", "/data/mod/new"));
    expect_str("before", cat(APP, IN "/f"), "module");
    expect_str("rename before", renamed(APP, IN "/tmp", IN "/f"), "EPERM");
    must(uid_exclude(APP));
    expect_str("another app", cat(OTHER, IN "/f"), "module");
    expect_str("rename while it is excluded", renamed(APP, IN "/tmp", IN "/f"), "ok");
    expect_str("its file", cat(APP, IN "/f"), "of the app");
    must(uid_include(APP));
    expect_str("afterwards", cat(APP, IN "/f"), "module");
    expect_str("rename afterwards", renamed(APP, "/box/from/tmp", IN "/f"), "EPERM");
    expect_str("the file it wanted to rename", cat(APP, "/box/from/tmp"), "of the app");
}
CASE(answer_from_elsewhere, "an excluded app renames a file from a folder without rules onto a name with one that another app has used: it works, the file is there for it")
{
    box(FS_EXT4, 0);
    must(uid_exclude(APP));
    must(rule(IN "/f", "/data/mod/new"));
    expect_str("another app", cat(OTHER, IN "/f"), "module");
    expect_str("rename", renamed(APP, "/box/from/tmp", IN "/f"), "ok");
    expect_str("the app", cat(APP, IN "/f"), "of the app");
    drop_caches();
    expect_str("another app, from the disk again", cat(OTHER, IN "/f"), "module");
}

/* a rule for some uids lies in a folder that is not on the disk: the driver makes it, and only they see it */
static void made_for_others(int kind, struct scope s)
{
    boot();
    mount_fs(kind, "/box", 0);
    make_file("/data/mod/new", "module");
    for (int i = 0; i < 4; i++) {
        const char *src = i % 2 ? "file" : "folder", *got[2], *what = text("%s of a %s", how_name[i / 2], src);
        for (int with = 0; with < 2; with++) {
            const char *top = text("/box/%s%d", with ? "with" : "without", i), *to = text("%s/made", top), *res;
            own(make_dir(top, 0777)); own(make_dir(text("%s/folder", top), 0777));
            own_file(text("%s/file", top), "of the app");
            if (with) {
                must(rule_for(text("%s/new", to), "/data/mod/new", 0, s.w));
                expect_str("the uid of the rule", ls(s.in, to), "new");
                expect_str("the app before", ls(APP, top), "file folder");
            }
            res = renamed_with(APP, text("%s/%s", top, src), to, how[i / 2]);
            got[with] = text("%s; %s; made is: %s", res, ls(APP, top), look(APP, to));
            if (with) expect_str(text("%s: the uid of the rule afterwards", what), cat(s.in, text("%s/new", to)), "module");
        }
        expect_str(what, got[1], got[0]);
    }
}
CASE(answer_made_folder, "an app renames to the name of a folder that the driver made for another uid and that this one has used: answer and files as without rules") { made_for_others(FS_EXT4, (struct scope){ ONLY(OTHER), OTHER }); }
CASE(answer_made_folder_fuse, "FUSE: an app renames to the name of a folder that the driver made for another uid and that this one has used: answer and files as without rules") { made_for_others(FS_FUSE, (struct scope){ ONLY(OTHER), OTHER }); }
CASE(answer_made_folder_range, "an app renames to the name of a folder that the driver made for a range of uids and that one of them has used: answer and files as without rules") { made_for_others(FS_EXT4, (struct scope){ UIDS(OTHER, 10199), OTHER }); }

/* ---- into a folder that a rule put on a writable partition: its inode is the driver's ---- */
/* /data/app of the app holds the folder "big" of the module, which the app may write */
static void folder_rule(u32 flags)
{
    boot();
    mount_fs(FS_EXT4, "/mnt/sd", 0);
    own(make_dir("/data/app", 0755)); own(make_dir("/data/app/tmp", 0755)); own(make_dir("/data/app/folder", 0755));
    own_file("/data/app/file", "of the app"); own_file("/data/app/tmp/file", "of the app");
    own(make_dir("/mnt/sd/big", 0755)); own(make_dir("/mnt/sd/big/sub", 0755));
    own_file("/mnt/sd/big/there", "module");
    must(rule_for("/data/app/big", "/mnt/sd/big", flags, EVERYBODY));
    expect_str("the module's folder", ls(APP, "/data/app/big"), flags & REPLACE ? "" : "sub there");
}
static void nothing_moved(void)
{
    expect_str("the app's file", cat(APP, "/data/app/file"), "of the app");
    expect_str("the app's file in the other folder", cat(APP, "/data/app/tmp/file"), "of the app");
    expect_str("the app's folder", look(APP, "/data/app/folder"), "folder");
    expect_str("the module's folder", text("%s; %s", ls(0, "/mnt/sd/big"), ls(0, "/mnt/sd/big/sub")), "sub there; ");
    expect_str("the module's file", cat(0, "/mnt/sd/big/there"), "module");
}
static void into(const char *from, const char *to, unsigned int flags)
{
    folder_rule(0);
    expect_refused(text("%s to %s", from, to), renamed_with(APP, from, to, flags));
    nothing_moved();
    expect_str("the folder of the rule", text("%s; %s", ls(APP, "/data/app/big"), ls(APP, "/data/app/big/sub")), "sub there; ");
}
CASE(into_folder, "a rename to a new name in the folder of a folder rule is refused, the filesystem below does not get the driver's inode") { into("/data/app/file", "/data/app/big/new", 0); }
CASE(into_folder_elsewhere, "a rename from a folder without rules to a new name in the folder of a folder rule is refused") { into("/data/app/tmp/file", "/data/app/big/new", 0); }
CASE(into_folder_no_replace, "a rename with RENAME_NOREPLACE to a new name in the folder of a folder rule is refused") { into("/data/app/tmp/file", "/data/app/big/new", RENAME_NOREPLACE); }
CASE(into_folder_sub, "a rename to a new name in a folder below the one of a folder rule is refused") { into("/data/app/tmp/file", "/data/app/big/sub/new", 0); }
CASE(into_folder_a_folder, "a rename of a folder to a new name in the folder of a folder rule is refused") { into("/data/app/folder", "/data/app/big/new", 0); }
CASE(into_replaced_folder, "a rename to a new name in a folder that a rule replaces as a whole is refused")
{
    folder_rule(REPLACE);
    expect_refused("rename", renamed(APP, "/data/app/tmp/file", "/data/app/big/new"));
    expect_str("the folder afterwards", ls(APP, "/data/app/big"), "");
    nothing_moved();
}
CASE(into_made_folder, "a rename to a new name in a folder that the driver made for a rule is refused")
{
    folder_rule(0);
    must(rule("/data/app/made/file", "/mnt/sd/big/there"));
    expect_str("the made folder", ls(0, "/data/app/made"), "file");
    expect_refused("rename", renamed(0, "/data/app/tmp/file", "/data/app/made/new"));
    expect_str("the made folder afterwards", ls(0, "/data/app/made"), "file");
    nothing_moved();
}
CASE(into_folder_after_exclusion, "an app is in the module's folder and is excluded then: its rename to a new name there is still refused")
{
    struct task_struct *was;
    folder_rule(0);
    was = as(APP);
    must(sys_chdir("/data/app/big"));
    current = was;
    must(uid_exclude(APP));
    was = as(APP);
    expect_refused("rename", error_name(sys_rename("/data/app/tmp/file", "new")));
    must(sys_chdir("/"));
    current = was;
    must(uid_include(APP));
    nothing_moved();
}
CASE(into_deleted_folder, "an app is in the module's folder and the rule is deleted: its rename to a new name there is still refused")
{
    struct task_struct *was;
    folder_rule(0);
    was = as(APP);
    must(sys_chdir("/data/app/big"));
    current = was;
    must(rule_del("/data/app/big"));
    was = as(APP);
    expect_refused("rename", error_name(sys_rename("/data/app/tmp/file", "new")));
    must(sys_chdir("/"));
    current = was;
    expect_str("the app's file", cat(APP, "/data/app/tmp/file"), "of the app");
    expect_str("the module's folder", ls(0, "/mnt/sd/big"), "sub there");
    expect_str("the folder of the app", ls(APP, "/data/app"), "file folder tmp");
}
CASE(folder_names, "in the folder of a folder rule a rename onto a name that is there, one that is hidden and one of another rule is refused, nothing changed")
{
    static const char *const to[] = { "there", "sub", "hidden", "ruled" };
    static const char *const from[] = { "/data/app/file", "/data/app/tmp/file", "/data/app/folder" };
    folder_rule(0);
    make_file("/data/app/ruled_file", "module"); make_file("/mnt/sd/ruled", "ruled");
    must(rule_hide("/data/app/big/hidden"));
    must(rule("/data/app/big/ruled", "/mnt/sd/ruled"));
    for (int i = 0; i < (int)ARRAY_SIZE(to) * 6; i++) {
        const char *name = text("/data/app/big/%s", to[i / 6]);
        if (i % 2) look(OTHER, name); else drop_caches();
        expect_refused(text("%s to %s", from[i % 3], name), renamed(APP, from[i % 3], name));
    }
    must(rule_del("/data/app/big/hidden")); must(rule_del("/data/app/big/ruled"));
    nothing_moved();
}
CASE(folder_no_write, "an app that cannot write the module's folder is told EACCES for a new name in it, as in any folder")
{
    static const char *const from[] = { "/data/app/file", "/data/app/tmp/file" };
    folder_rule(0);
    make_dir("/data/app/closed_stock", 0755);
    make_dir("/mnt/sd/closed", 0755);
    must(rule("/data/app/closed", "/mnt/sd/closed"));
    for (int i = 0; i < 2; i++) {
        expect_str("a folder without a rule", renamed(APP, from[i], "/data/app/closed_stock/new"), "EACCES");
        expect_str("the folder of the rule", renamed(APP, from[i], "/data/app/closed/new"), "EACCES");
    }
    nothing_moved();
}
CASE(folder_other_calls, "in the folder of a folder rule a new name is made by no other call either, and nothing is renamed out of it")
{
    struct file *f;
    folder_rule(0);
    as(APP);
    f = sys_open("/data/app/big/new", O_CREAT | O_WRONLY, 0644);
    expect_str("open with O_CREAT", IS_ERR(f) ? error_name(PTR_ERR(f)) : "ok", "EACCES");
    expect_error("mkdir", sys_mkdir("/data/app/big/new", 0755), EPERM);
    expect_error("symlink", sys_symlink("x", "/data/app/big/new"), EPERM);
    expect_error("link", sys_link("/data/app/file", "/data/app/big/new"), EPERM);
    expect_error("rename out of it", sys_rename("/data/app/big/there", "/data/app/new"), EPERM);
    expect_error("rename in it", sys_rename("/data/app/big/there", "/data/app/big/there"), EPERM);
    as(0);
    nothing_moved();
}
CASE(folder_below, "renames in the module's own folder below work and show through the folder rule at once")
{
    folder_rule(0);
    expect_str("replace", (own_file("/mnt/sd/big/next", "next"), renamed(APP, "/mnt/sd/big/next", "/mnt/sd/big/there")), "ok");
    expect_str("the text", cat(OTHER, "/data/app/big/there"), "next");
    expect_str("a new name", renamed(APP, "/mnt/sd/big/there", "/mnt/sd/big/sub/moved"), "ok");
    expect_str("the old name", cat(OTHER, "/data/app/big/there"), "ENOENT");
    expect_str("the new name", cat(OTHER, "/data/app/big/sub/moved"), "next");
    expect_str("without replacing", renamed_with(APP, "/mnt/sd/big/sub/moved", "/mnt/sd/big/there", RENAME_NOREPLACE), "ok");
    expect_str("the listing", ls(OTHER, "/data/app/big"), "sub there");
}
CASE(folder_stock, "an app that a folder rule leaves out renames into the stock folder behind it, from everywhere: the module's folder stays as it is")
{
    boot();
    mount_fs(FS_EXT4, "/mnt/sd", 0);
    own(make_dir("/data/app", 0755)); own(make_dir("/data/app/big", 0755));
    own_file("/data/app/a", "a"); own_file("/data/app/tmp/b", "b"); own_file("/data/app/big/stock", "stock");
    make_file("/mnt/sd/big/there", "module"); make_dir("/mnt/sd/big", 0777);
    own(disk_node("/data/app/tmp"));
    must(rule("/data/app/big", "/mnt/sd/big"));
    must(uid_exclude(APP));
    for (int round = 0; round < 2; round++) {
        expect_str("another app", ls(OTHER, "/data/app/big"), "there");
        expect_str("to a new name", renamed(APP, round ? "/data/app/tmp/b" : "/data/app/a", text("/data/app/big/new%d", round)), "ok");
    }
    expect_str("over a file", renamed(APP, "/data/app/big/new0", "/data/app/big/stock"), "ok");
    expect_str("the stock folder", ls(APP, "/data/app/big"), "new1 stock");
    expect_str("the replaced file", cat(APP, "/data/app/big/stock"), "a");
    expect_str("the module's folder", ls(OTHER, "/data/app/big"), "there");
    expect_str("on its partition", ls(0, "/mnt/sd/big"), "there");
}

/* ---- what stays as it is ---- */
CASE(refused_for_the_rule, "an app with the rule cannot rename onto the name, exchange it or rename it away, used before or not: nothing changes")
{
    static const char *const rule_names[] = { "new", "stock", "folder_new", "folder_stock" };
    box(FS_EXT4, 0);
    own(make_dir(IN "/folder", 0755)); own_file(IN "/stock", "stock"); own_file(IN "/folder_stock/stock", "stock");
    for (int n = 0; n < 4; n++) must(rule(text(IN "/%s", rule_names[n]), n < 2 ? "/data/mod/new" : "/data/mod/dir"));
    for (int i = 0; i < 4 * 2 * 2; i++) {
        const char *name = text(IN "/%s", rule_names[i / 4]), *mine = i / 4 < 2 ? IN "/tmp" : IN "/folder";
        const uid_t uid = i % 2 ? APP : 0;
        if (i % 4 < 2) drop_caches(); else look(OTHER, name);
        expect_str(text("rename to %s", name), renamed(uid, mine, name), "EPERM");
        expect_str(text("rename to %s from a folder without rules", name), renamed(uid, "/box/from/tmp", name), "EPERM");
        expect_refused(text("rename to %s without replacing", name), renamed_with(uid, mine, name, RENAME_NOREPLACE));
        expect_str(text("exchange with %s", name), renamed_with(uid, mine, name, RENAME_EXCHANGE), "EPERM");
        expect_str(text("exchange from %s", name), renamed_with(uid, name, mine, RENAME_EXCHANGE), "EPERM");
        expect_str(text("rename %s away", name), renamed(uid, name, IN "/away"), "EPERM");
    }
    expect_str("the listing", ls(APP, IN), "f folder folder_new folder_stock new stock tmp");
    expect_str("the module's file", text("%s %s", cat(APP, IN "/new"), cat(APP, IN "/stock")), "module module");
    expect_str("the module's folder", text("%s %s", ls(APP, IN "/folder_new"), ls(APP, IN "/folder_stock")), "in in");
    must(clear_rules());
    expect_str("the stock names", ls(APP, IN), "f folder folder_stock stock tmp");
    expect_str("their files", text("%s %s %s %s", cat(APP, IN "/stock"), cat(APP, IN "/folder_stock/stock"), cat(APP, IN "/tmp"), cat(APP, "/box/from/tmp")), "stock stock of the app of the app");
}
CASE(refused_in_scope, "the uids at the limits of a rule: inside it a rename onto the name is refused, also after an app outside has renamed there")
{
    static const struct { struct who w; uid_t out, in; } t[] = {
        { ONLY(OTHER), APP, OTHER }, { UIDS(10100, 10199), 10099, 10100 }, { UIDS(10100, 10199), 10200, 10199 },
        { ALL_BUT(10100, 10199), 10100, 10099 }, { ALL_BUT(10100, 10199), 10199, 10200 },
    };
    box(FS_EXT4, 0);
    for (int i = 0; i < (int)ARRAY_SIZE(t); i++) {
        const char *name = text(IN "/f%d", i), *from = text(IN "/tmp%d", i);
        own_file(from, "of the app"); own_file(name, "stock");
        must(rule_for(name, "/data/mod/new", 0, t[i].w));
        drop_caches();
        expect_str("inside, unused name", renamed(t[i].in, from, name), "EPERM");
        expect_str("inside", cat(t[i].in, name), "module");
        expect_str("inside, used name", renamed(t[i].in, from, name), "EPERM");
        drop_caches();
        expect_str("outside", renamed(t[i].out, from, name), "ok");
        drop_caches();
        expect_str("inside, afterwards", renamed(t[i].in, IN "/tmp", name), "EPERM");
        expect_str("the file of the uid outside", cat(t[i].out, name), "of the app");
        expect_str("the file of the uid inside", cat(t[i].in, name), "module");
        expect_str("what it wanted to rename", cat(t[i].in, IN "/tmp"), "of the app");
    }
}
/* saving through a temporary file, by an app with the rules and by an excluded one, in turns */
static void save(int kind, unsigned int flags)
{
    static const uid_t uids[] = { OTHER, APP };
    box(kind, flags);
    must(uid_exclude(APP));
    must(rule(IN "/ruled", "/data/mod/new"));
    must(rule_hide(IN "/hidden"));
    must(rule(IN "/folder", "/data/mod/dir"));
    for (int round = 0; round < 6; round++) {
        const char *now = text("round %d", round);
        struct task_struct *was = as(uids[round % 2]);
        struct file *f = sys_open(IN "/save", O_CREAT | O_EXCL | O_WRONLY, 0666);
        if (IS_ERR(f)) expect_str("the temporary file", error_name(PTR_ERR(f)), "ok");
        else {
            expect_int("write", sys_write(f, now, strlen(now)), strlen(now));
            if (round < 4) sys_close(f);
            expect_ok("rename", sys_rename(IN "/save", round < 3 ? IN "/plain" : IN "/tmp"));
            if (round >= 4) sys_close(f);
        }
        current = was;
        for (int i = 0; i < 2; i++) expect_str("the saved file", cat(uids[i], round < 3 ? IN "/plain" : IN "/tmp"), now);
        if (round == 2) drop_caches();
    }
    expect_str("the file of the first rounds", cat(OTHER, IN "/plain"), "round 2");
    expect_str("the listing", ls(OTHER, IN), text("%sfolder plain ruled tmp", kind == FS_TMPFS ? "" : "f "));
    expect_str("the listing of the excluded app", ls(APP, IN), text("%splain tmp", kind == FS_TMPFS ? "" : "f "));
    expect_str("the rule", cat(OTHER, IN "/ruled"), "module");
    must(unload());
    expect_str("without the driver", text("%s %s", cat(OTHER, IN "/plain"), cat(APP, IN "/tmp")), "round 2 round 5");
}
CASE(save_ext4, "ext4: a file without a rule is saved through a temporary file and a rename in a folder with rules") { save(FS_EXT4, 0); }
CASE(save_f2fs, "f2fs: a file without a rule is saved through a temporary file and a rename in a folder with rules") { save(FS_F2FS, 0); }
CASE(save_fuse, "FUSE: a file without a rule is saved through a temporary file and a rename in a folder with rules") { save(FS_FUSE, 0); }
CASE(save_tmpfs, "tmpfs: a file without a rule is saved through a temporary file and a rename in a folder with rules") { save(FS_TMPFS, 0); }
CASE(save_casefold, "a case-insensitive folder: a file without a rule is saved through a temporary file and a rename beside rules") { save(FS_F2FS, CASEFOLD); }
CASE(save_no_memory, "no memory at one moment of a rename: a file without a rule is saved in a folder with rules all the same")
{
    box(FS_FUSE, 0);
    must(rule(IN "/f", "/data/mod/new"));
    for (int n = 1; n < 6; n++) {
        const char *now = text("round %d", n);
        own_file(text(IN "/save%d", n), now);
        drop_caches();
        fail_alloc_at = n;
        expect_str("rename", renamed(APP, text(IN "/save%d", n), IN "/tmp"), "ok");
        fail_alloc_at = 0;
        expect_str("the text", cat(OTHER, IN "/tmp"), now);
    }
}
CASE(flags_beside_rules, "names without a rule in a folder with rules: exchange and rename without replacing answer as in a folder without rules, for every app")
{
    static const uid_t uids[] = { 0, APP, OTHER };
    box(FS_EXT4, 0);
    must(uid_exclude(APP));
    must(rule(IN "/f", "/data/mod/new"));
    for (int i = 0; i < 6; i++) {
        uid_t uid = uids[i % 3];
        const char *dir = i < 3 ? IN : "/box/from", *a = text("%s/a%d", dir, i), *b = text("%s/b%d", dir, i), *c = text("%s/c%d", dir, i);
        own_file(a, "a"); own_file(b, "b");
        expect_str("without replacing, there", renamed_with(uid, a, b, RENAME_NOREPLACE), "EEXIST");
        expect_str("exchange, not there", renamed_with(uid, a, c, RENAME_EXCHANGE), "ENOENT");
        expect_str("exchange, the first is not there", renamed_with(uid, c, a, RENAME_EXCHANGE), "ENOENT");
        expect_str("exchange", renamed_with(uid, a, b, RENAME_EXCHANGE), "ok");
        expect_str("the files", text("%s %s", cat(OTHER, a), cat(APP, b)), "b a");
        expect_str("without replacing, free", renamed_with(uid, a, c, RENAME_NOREPLACE), "ok");
        expect_str("the files", text("%s %s %s", cat(OTHER, a), cat(APP, b), cat(OTHER, c)), "ENOENT a b");
        expect_str("onto itself", renamed(uid, c, c), "ok");
    }
}
CASE(between_folders, "a file goes from a folder with rules to one without and back, alone and with its folder: everybody has it at each place")
{
    static const uid_t uids[] = { APP, OTHER };
    box(FS_EXT4, 0);
    own(make_dir("/box/from/d", 0777)); own_file("/box/from/d/x", "x");
    must(uid_exclude(APP));
    must(rule(IN "/f", "/data/mod/new"));
    must(rule_hide(IN "/hidden"));
    for (int i = 0; i < 2; i++) {
        expect_str("away", renamed(uids[i], IN "/tmp", "/box/from/away"), "ok");
        expect_str("there", text("%s %s", cat(APP, "/box/from/away"), cat(OTHER, "/box/from/away")), "of the app of the app");
        expect_str("not here", cat(uids[i], IN "/tmp"), "ENOENT");
        expect_str("back", renamed(uids[i], "/box/from/away", IN "/tmp"), "ok");
        expect_str("here", text("%s %s", cat(APP, IN "/tmp"), cat(OTHER, IN "/tmp")), "of the app of the app");
        expect_str("a folder comes", renamed(uids[i], "/box/from/d", IN "/d"), "ok");
        expect_str("its file", text("%s %s", cat(APP, IN "/d/x"), cat(OTHER, IN "/d/x")), "x x");
        expect_str("the folder goes", renamed(uids[i], IN "/d", "/box/from/d"), "ok");
        expect_str("its file", text("%s %s", cat(APP, "/box/from/d/x"), cat(OTHER, "/box/from/d/x")), "x x");
    }
}
CASE(out_to_fuse, "FUSE: a file goes onto a name with a rule and on into a folder without rules: FUSE is asked again there, a file that its server deleted or replaced is not shown any more")
{
    for (int replaced = 0; replaced < 2; replaced++) {
        const char *out = text("/box/from/out%d", replaced), *name = strrchr(out, '/') + 1;
        struct task_struct *was;
        struct file *open;
        struct node *dir;
        if (!replaced) {
            box(FS_FUSE, 0);
            must(uid_exclude(APP));
            must(rule(IN "/f", "/data/mod/new"));
        }
        own_file(text(IN "/save%d", replaced), "of the app");
        fuse_no_timeout = true; /* the open file keeps the entry in the cache all the same */
        was = as(APP);
        open = sys_open(text(IN "/save%d", replaced), O_RDONLY, 0);
        if (IS_ERR(open)) case_error("open: %s", error_name(PTR_ERR(open)));
        current = was;
        expect_str("rename onto the name with the rule", renamed(APP, text(IN "/save%d", replaced), IN "/f"), "ok");
        expect_str("rename out", renamed(APP, IN "/f", out), "ok");
        expect_str("the file there", text("%s, %s", cat(APP, out), cat(OTHER, out)), "of the app, of the app");
        dir = disk_node("/box/from");
        remove_entry(dir, find_entry(dir, name, strlen(name)));
        if (replaced) {
            struct node *n = own(new_node(dir->sb, S_IFREG | 0666));
            n->data = strdup("next");
            n->length = n->size = 4;
            add_entry(dir, name, strlen(name), n);
        }
        expect_str("after the server's change", text("%s, %s", cat(APP, out), cat(OTHER, out)), replaced ? "next, next" : "ENOENT, ENOENT");
        was = as(APP);
        sys_close(open);
        current = was;
    }
}
CASE(stock_moved_away, "an excluded app renames the stock file behind a rule away: everybody has it at the new name, the others the module's at the old one")
{
    box(FS_EXT4, 0);
    must(uid_exclude(APP));
    must(rule(IN "/f", "/data/mod/new"));
    expect_str("another app", cat(OTHER, IN "/f"), "module");
    expect_str("rename", renamed(APP, IN "/f", IN "/g"), "ok");
    expect_str("the new name", text("%s %s", cat(APP, IN "/g"), cat(OTHER, IN "/g")), "stock stock");
    expect_str("the old name", text("%s %s", cat(APP, IN "/f"), cat(OTHER, IN "/f")), "ENOENT module");
    expect_str("to a folder without rules", renamed(APP, IN "/g", "/box/from/g"), "ok");
    expect_str("there", text("%s %s", cat(APP, "/box/from/g"), cat(OTHER, "/box/from/g")), "stock stock");
}
CASE(failed, "a rename of an excluded app that fails changes nothing: not its files, not what the others have, not a mount")
{
    box(FS_EXT4, 0);
    own(make_dir(IN "/d", 0777)); own_file(IN "/d/x", "x"); own(make_dir(IN "/e", 0777));
    own_file(IN "/mounted", "below"); make_file("/data/mod/above", "above");
    make_file("/box/closed/c", "closed");
    must(uid_exclude(APP));
    must(rule(IN "/f", "/data/mod/new"));
    must(rule(IN "/d", "/data/mod/dir"));
    must(rule_hide(IN "/hidden"));
    bind_mount("/data/mod/above", IN "/mounted");
    for (int round = 0; round < 2; round++) {
        drop_caches();
        if (round) { cat(APP, IN "/f"); ls(APP, IN "/d"); cat(APP, IN "/tmp"); }
        expect_str("a folder onto one that has files", renamed(APP, IN "/e", IN "/d"), "ENOTEMPTY");
        expect_str("a file onto a folder", renamed(APP, IN "/f", IN "/d"), "EISDIR");
        expect_str("a folder onto a file", renamed(APP, IN "/e", IN "/f"), "ENOTDIR");
        expect_str("a folder into itself", renamed(APP, IN "/d", IN "/d/below"), "EINVAL");
        expect_str("a name that is not there", renamed(APP, IN "/none", IN "/f"), "ENOENT");
        expect_str("exchange with a name that is not there", renamed_with(APP, IN "/f", IN "/none", RENAME_EXCHANGE), "ENOENT");
        expect_str("onto a file that is there, without replacing", renamed_with(APP, IN "/tmp", IN "/f", RENAME_NOREPLACE), "EEXIST");
        expect_str("onto a mount", renamed(APP, IN "/tmp", IN "/mounted"), "EBUSY");
        expect_str("a mount away", renamed(APP, IN "/mounted", IN "/free"), "EBUSY");
        expect_str("into a folder it cannot write", renamed(APP, IN "/f", "/box/closed/f"), "EACCES");
        expect_str("out of a folder it cannot write", renamed(APP, "/box/closed/c", IN "/f"), "EACCES");
        expect_str("to another partition", renamed(APP, IN "/f", "/data/f"), "EXDEV");
        expect_str("the app's files", text("%s %s %s; %s", cat(APP, IN "/f"), cat(APP, IN "/tmp"), cat(APP, IN "/d/x"), ls(APP, IN)), "stock of the app x; d e f mounted tmp");
        expect_str("the others", text("%s %s %s; %s", cat(OTHER, IN "/f"), cat(OTHER, IN "/tmp"), ls(OTHER, IN "/d"), ls(OTHER, IN)), "module of the app in; d e f mounted tmp");
        expect_str("the mount", text("%s %s", cat(OTHER, IN "/mounted"), cat(APP, IN "/mounted")), "above above");
    }
    must(sys_umount(IN "/mounted"));
    expect_str("below the mount", cat(APP, IN "/mounted"), "below");
}
CASE(folder_with_mount, "a folder with a mount below it is renamed beside a rule, or the rename fails: the mount stays in it")
{
    static const uid_t uids[] = { APP, OTHER };
    box(FS_EXT4, 0);
    own(make_dir(IN "/d", 0777)); own_file(IN "/d/x", "below"); own(make_dir(IN "/full", 0777)); own_file(IN "/full/y", "y");
    make_file("/data/mod/above", "above");
    must(uid_exclude(APP));
    must(rule(IN "/f", "/data/mod/new"));
    bind_mount("/data/mod/above", IN "/d/x");
    for (int i = 0; i < 2; i++) {
        expect_str("onto a folder that has files", renamed(uids[i], IN "/d", IN "/full"), "ENOTEMPTY");
        expect_str("the mount", cat(OTHER, IN "/d/x"), "above");
        expect_str("to a new name", renamed(uids[i], IN "/d", IN "/e"), "ok");
        expect_str("the mount at the new name", text("%s %s", cat(OTHER, IN "/e/x"), cat(APP, IN "/e/x")), "above above");
        expect_str("back", renamed(uids[i], IN "/e", IN "/d"), "ok");
    }
    must(sys_umount(IN "/d/x"));
    expect_str("below the mount", cat(APP, IN "/d/x"), "below");
}
CASE(again_after_restart, "after a rename onto a name with a rule: without the driver everybody has the app's file, with it and the rule the others the module's")
{
    static const int kinds[] = { FS_EXT4, FS_FUSE };
    for (int k = 0; k < 2; k++) {
        const char *dir = text("/disk%d/app", k), *f = text("%s/f", dir);
        if (!k) { boot(); make_file("/data/mod/new", "module"); }
        mount_fs(kinds[k], text("/disk%d", k), 0);
        own(make_dir(dir, 0777)); own_file(f, "stock"); own_file(text("%s/tmp", dir), "of the app"); own_file(text("%s/next", dir), "next");
        must(uid_exclude(APP));
        must(rule(f, "/data/mod/new"));
        expect_str("rename", renamed(APP, text("%s/tmp", dir), f), "ok");
        must(unload());
        settle();
        expect_str("without the driver", text("%s %s", cat(APP, f), cat(OTHER, f)), "of the app of the app");
        must(load());
        must(rule(f, "/data/mod/new"));
        expect_str("the exclusion is not there yet", cat(APP, f), "module");
        expect_str("nor for a rename", renamed(APP, text("%s/next", dir), f), "EPERM");
        must(uid_exclude(APP));
        expect_str("the rule again", text("%s %s", cat(OTHER, f), cat(APP, f)), "module of the app");
        must(rule_del(f));
        expect_str("the rule deleted", text("%s %s", cat(APP, f), cat(OTHER, f)), "of the app of the app");
        must(rule(f, "/data/mod/new"));
        expect_str("and added", text("%s %s", cat(OTHER, f), cat(APP, f)), "module of the app");
        expect_int("entries on the disk", on_disk(dir, "f"), 1);
        must(uid_include(APP));
    }
}
