/*
 * Rules for single apps on a folder, beside and below rules for everybody: who sees the stock folder, the files of the
 * modules and new folders, in every order of adding and deleting, with memory pressure, folders made again and apps that
 * look while a rule changes. A and B are apps with rules, O is any other.
 */
#include "kernel.h"

#define FOO "/system/etc/foo"
#define SUB FOO "/sub"
#define A 10001
#define B 10002
#define C 10003
#define O 2000

static void prep_on(int kind)
{
    boot();
    if (kind >= 0) mount_fs(kind, "/system/etc", 0);
    make_file(FOO "/one", "one");
    make_file(FOO "/two", "two");
    make_file(SUB "/deep", "deep");
    make_file("/data/mod/x", "module");
    make_file("/data/mod/y", "newer");
    make_file("/data/mod/a/in_a", "a");
    make_file("/data/mod/b/in_b", "b");
    make_file("/data/mod/g/in_g", "g");
    make_file("/data/mod/gs/sub/of_g", "of_g");
    make_dir("/data/mod/r", 0755);
}
static void prep(void) { prep_on(-1); }
static void empty(const char *what) { expect_str(text("%s: list", what), rules(), ""); }
static void stock(const char *what)
{
    static const uid_t u[] = {0, A, B, O};
    for (int i = 0; i < 4; i++) {
        expect_str(text("%s: %u ls foo", what, u[i]), ls(u[i], FOO), "one sub two");
        expect_str(text("%s: %u ls sub", what, u[i]), ls(u[i], SUB), "deep");
        expect_str(text("%s: %u deep", what, u[i]), cat(u[i], SUB "/deep"), "deep");
    }
}

CASE(left_out, "folder for all but B, global file: B stock + file")
{
    prep();
    must(rule_for(FOO, "/data/mod/a", 0, ALL_BUT(B, B)));
    must(rule(FOO "/x", "/data/mod/x"));
    expect_str("B ls", ls(B, FOO), "one sub two x");
    expect_str("B x", cat(B, FOO "/x"), "module");
    expect_str("B one", cat(B, FOO "/one"), "one");
    expect_str("O ls", ls(O, FOO), "in_a x");
}

CASE(left_out_replaced, "a stock name replaced")
{
    prep();
    must(rule_for(FOO, "/data/mod/a", 0, ALL_BUT(B, B)));
    must(rule(FOO "/one", "/data/mod/x"));
    expect_str("B one", cat(B, FOO "/one"), "module");
    expect_str("B ls", ls(B, FOO), "one sub two");
    expect_str("O ls", ls(O, FOO), "in_a one");
}

CASE(left_out_hidden, "a stock name hidden")
{
    prep();
    must(rule_for(FOO, "/data/mod/a", 0, ALL_BUT(B, B)));
    must(rule_hide(FOO "/one"));
    expect_str("B one", cat(B, FOO "/one"), "ENOENT");
    expect_str("B ls", ls(B, FOO), "sub two");
    expect_str("O ls", ls(O, FOO), "in_a");
}
static void reclaim(int kind, struct who w, uid_t other)
{
    prep_on(kind);
    must(rule_for(FOO, "/data/mod/a", 0, w));
    must(rule(FOO "/x", "/data/mod/x"));
    expect_str("before", cat(other, FOO "/x"), "module");
    drop_caches();
    settle();
    drop_caches();
    expect_str("after", cat(other, FOO "/x"), "module");
    expect_str("ls", ls(other, FOO), "one sub two x");
    expect_str("A", ls(A, FOO), "in_a x");
}

CASE(reclaim, "reclaim, erofs") { reclaim(-1, ONLY(A), O); }
CASE(reclaim_ext4, "reclaim, ext4") { reclaim(FS_EXT4, ONLY(A), O); }
CASE(reclaim_f2fs, "reclaim, f2fs") { reclaim(FS_F2FS, ONLY(A), O); }
CASE(reclaim_left_out, "reclaim, all but one") { reclaim(-1, ALL_BUT(B, B), B); }
CASE(hidden_first, "hidden from A first, files for all and for C")
{
    prep();
    must(rule_for(FOO, NULL, HIDE, ONLY(A)));
    expect_ok("x", rule(FOO "/x", "/data/mod/x"));
    expect_ok("y", rule_for(FOO "/y", "/data/mod/y", 0, ONLY(O)));
    expect_str("A", look(A, FOO), "ENOENT");
    expect_str("A ls", ls(A, "/system/etc"), "hosts passwd");
    expect_str("B", ls(B, FOO), "one sub two x");
    expect_str("O", ls(O, FOO), "one sub two x y");
    expect_str("O y", cat(O, FOO "/y"), "newer");
}

CASE(hidden_then_replaced, "hidden for all, replaced with .replace, file, folder rule deleted")
{
    prep();
    must(rule_hide(FOO));
    must(rule_replace(FOO, "/data/mod/r"));
    must(rule(FOO "/x", "/data/mod/x"));
    expect_str("O", ls(O, FOO), "x");
    expect_ok("del", rule_del(FOO));
    expect_str("O after", ls(O, FOO), "one sub two x");
    expect_str("x", cat(O, FOO "/x"), "module");
}
static const struct {
    const char *p, *r;
    u32 f;
    struct who w;
} R5[] = {
    {FOO, "/data/mod/g", 0, {0, 0, 0, 0}},      {FOO, "/data/mod/a", 0, {A, A, 0, 0}},      {FOO, "/data/mod/b", 0, {0, UINT_MAX, A, A}}, {FOO, NULL, HIDE, {B, B, 0, 0}},
    {FOO "/x", "/data/mod/x", 0, {0, 0, 0, 0}}, {SUB "/x", "/data/mod/x", 0, {0, 0, 0, 0}}, {SUB "/x", "/data/mod/y", 0, {A, A, 0, 0}},   {SUB, "/data/mod/a", 0, {A, A, 0, 0}}};
/* every set of three rules, added in every order and deleted in every order */

CASE(all_orders, "three rules, all orders")
{
    static const int P[6][3] = {{0, 1, 2}, {0, 2, 1}, {1, 0, 2}, {1, 2, 0}, {2, 0, 1}, {2, 1, 0}};
    prep();
    for (int i = 0; i < 8; i++)
        for (int j = i + 1; j < 8; j++)
            for (int k = j + 1; k < 8; k++)
                for (int p = 0; p < 6; p++)
                    for (int q = 0; q < 6 && !wrong; q++) {
                        int s[3] = {i, j, k};
                        bool in[3];
                        const char *w = text("rules %d %d %d", s[P[p][0]], s[P[p][1]], s[P[p][2]]);
                        for (int n = 0; n < 3; n++) {
                            int m = s[P[p][n]];
                            in[P[p][n]] = !rule_for(R5[m].p, R5[m].r, R5[m].f, R5[m].w);
                        }
                        for (int n = 0; n < 3; n++) {
                            int m = s[P[q][n]];
                            if (in[P[q][n]]) expect_ok(text("%s, del %d", w, m), rule_del_for(R5[m].p, R5[m].w));
                        }
                        settle();
                        empty(text("%s deleted %d %d %d", w, s[P[q][0]], s[P[q][1]], s[P[q][2]]));
                        stock(text("%s deleted %d %d %d", w, s[P[q][0]], s[P[q][1]], s[P[q][2]]));
                        must(clear_rules());
                        settle();
                    }
}

CASE(global_beside_all_uids, "global and one for all uids")
{
    prep();
    must(rule(FOO, "/data/mod/g"));
    must(rule_for(FOO, "/data/mod/a", 0, UIDS(0, UINT_MAX)));
    must(rule(FOO "/x", "/data/mod/x"));
    must(rule_del_for(FOO, UIDS(0, UINT_MAX)));
    expect_str("O", ls(O, FOO), "in_g x");
    expect_str("0", ls(0, FOO), "in_g x");
}
CASE(global_beside_one, "global and one for A")
{
    prep();
    must(rule(FOO, "/data/mod/g"));
    must(rule_for(FOO, "/data/mod/a", 0, ONLY(A)));
    must(rule(FOO "/x", "/data/mod/x"));
    must(rule_del_for(FOO, ONLY(A)));
    expect_str("A", ls(A, FOO), "in_g x");
}
CASE(two_scoped, "two scoped rules")
{
    prep();
    must(rule_for(FOO, "/data/mod/a", 0, ONLY(A)));
    must(rule_for(FOO, "/data/mod/b", 0, ONLY(B)));
    must(rule(FOO "/x", "/data/mod/x"));
    must(rule_del_for(FOO, ONLY(A)));
    expect_str("A", ls(A, FOO), "one sub two x");
    expect_str("B", ls(B, FOO), "in_b x");
}
#define N "/system/etc/new"

CASE(new_folder_of_one, "new folder for A, global file")
{
    prep();
    must(rule_for(N, "/data/mod/a", 0, ONLY(A)));
    must(rule(N "/x", "/data/mod/x"));
    expect_str("O", ls(O, N), "x");
    expect_str("A", ls(A, N), "in_a x");
    expect_str("O x", cat(O, N "/x"), "module");
}
CASE(new_folder_file_of_one, "file for A in a new folder")
{
    prep();
    must(rule_for(N "/x", "/data/mod/x", 0, ONLY(A)));
    expect_str("O", look(O, N), "ENOENT");
    expect_str("O ls", ls(O, "/system/etc"), "foo hosts passwd");
    expect_str("A", cat(A, N "/x"), "module");
    expect_str("A ls", ls(A, "/system/etc"), "foo hosts new passwd");
}
CASE(new_folder_file_of_one_deep, "two levels")
{
    prep();
    must(rule_for(N "/s/x", "/data/mod/x", 0, ONLY(A)));
    expect_str("O", look(O, N), "ENOENT");
    expect_str("A", cat(A, N "/s/x"), "module");
    expect_str("O s", look(O, N "/s"), "ENOENT");
}
static void made_again(bool ask)
{
    prep();
    mount_fs(FS_F2FS, "/disk", 0);
    must(sys_mkdir("/disk/c", 0755));
    must(rule("/disk/c/x", "/system/etc/hosts"));
    must(sys_rmdir("/disk/c"));
    must(sys_mkdir("/disk/c", 0755));
    if (ask) {
        look(O, "/disk/c/x");
        look(O, "/disk/c/y");
    }
    must(rule("/disk/c/y", "/system/etc/passwd"));
    expect_str("y", look(O, "/disk/c/y"), "file");
    expect_str("x", look(O, "/disk/c/x"), "file");
    expect_str("ls", ls(O, "/disk/c"), "x y");
}

CASE(made_again, "folder made again") { made_again(false); }
CASE(made_again_asked, "the names asked before") { made_again(true); }
CASE(sub_file_last, "sub: A's rule then file, F replaced")
{
    prep();
    must(rule_for(SUB, "/data/mod/a", 0, ONLY(A)));
    must(rule(SUB "/x", "/data/mod/x"));
    must(rule(FOO, "/data/mod/g"));
    expect_str("O", cat(O, SUB "/x"), "module");
}
CASE(sub_file_first, "sub: file then A's rule, F replaced")
{
    prep();
    must(rule(SUB "/x", "/data/mod/x"));
    must(rule_for(SUB, "/data/mod/a", 0, ONLY(A)));
    must(rule(FOO, "/data/mod/g"));
    expect_str("O", cat(O, SUB "/x"), "module");
}
CASE(unlink_one, "A deletes his file in place of the folder")
{
    prep();
    mount_fs(FS_F2FS, "/disk", 0);
    make_file("/disk/c/f", "f");
    must(sys_chmod("/disk", 0777));
    must(rule("/disk/c/x", "/system/etc/hosts"));
    must(rule_for("/disk/c", "/system/etc/passwd", 0, ONLY(A)));
    expect_str("A", look(A, "/disk/c"), "file");
    as(A);
    int e = sys_unlink("/disk/c");
    as(0);
    expect_ok("unlink", e);
    expect_str("A", ls(A, "/disk/c"), "f x");
    expect_str("list", rules(), "/disk/c/x -> /system/etc/hosts");
}

CASE(left_out_has_rule, "F all but B, F for B, sub/x, B's deleted")
{
    prep();
    must(rule_for(FOO, "/data/mod/a", 0, ALL_BUT(B, B)));
    must(rule_for(FOO, "/data/mod/b", 0, ONLY(B)));
    must(rule(SUB "/x", "/data/mod/x"));
    must(rule_del_for(FOO, ONLY(B)));
    expect_str("B deep", cat(B, SUB "/deep"), "deep");
    expect_str("B ls", ls(B, FOO), "one sub two");
}
CASE(left_out_two, "two left out, one with a rule")
{
    prep();
    must(rule_for(FOO, "/data/mod/a", 0, ALL_BUT(B, B + 1)));
    must(rule_for(FOO, "/data/mod/b", 0, ONLY(B)));
    must(rule(SUB "/x", "/data/mod/x"));
    must(rule_del_for(FOO, ONLY(B)));
    expect_str("B deep", cat(B, SUB "/deep"), "deep");
    expect_str("B+1 deep", cat(B + 1, SUB "/deep"), "deep");
}
CASE(new_in_new, "new in new for A")
{
    prep();
    must(rule_for(N, "/data/mod/a", 0, ONLY(A)));
    must(rule_for(N "/i", "/data/mod/a", 0, ONLY(A)));
    must(rule(N "/i/x", "/data/mod/x"));
    expect_str("O", cat(O, N "/i/x"), "module");
    expect_str("A", ls(A, N "/i"), "in_a x");
    expect_str("O ls", ls(O, N), "i");
}
CASE(global_file_goes, "global file goes, A's other file stays")
{
    prep();
    must(rule(N "/g", "/data/mod/y"));
    must(rule_for(N "/x", "/data/mod/x", 0, ONLY(A)));
    must(rule_del(N "/g"));
    expect_str("O", look(O, N), "ENOENT");
    expect_str("A", ls(A, N), "x");
}
CASE(global_file_hidden, "global file is hidden")
{
    prep();
    must(rule(N "/g", "/data/mod/y"));
    must(rule_for(N "/x", "/data/mod/x", 0, ONLY(A)));
    must(rule_hide(N "/g"));
    expect_str("O", look(O, N), "ENOENT");
    expect_str("A", ls(A, N), "x");
}
CASE(global_same_name, "the global rule and A's rule are for one name")
{
    prep();
    must(rule(N "/g", "/data/mod/y"));
    must(rule_for(N "/g", "/data/mod/x", 0, ONLY(A)));
    must(rule_del(N "/g"));
    expect_str("O", look(O, N), "ENOENT");
    expect_str("O ls", ls(O, "/system/etc"), "foo hosts passwd");
    expect_str("A", ls(A, N), "g");
}
CASE(global_beside_file, "a rule for everybody beside it holds")
{
    prep();
    must(rule_for(N "/x", "/data/mod/x", 0, ONLY(A)));
    must(rule(N, "/data/mod/g"));
    expect_str("O", ls(O, N), "in_g");
    expect_str("A", ls(A, N), "in_g x");
}
static void sub_goes(bool hide)
{
    prep();
    must(rule_for(FOO, "/data/mod/a", 0, ALL_BUT(B, B)));
    if (hide) must(rule_hide(SUB));
    else must(rule(SUB, "/data/mod/g"));
    int r = rule(SUB "/x", "/data/mod/x");
    must(rule_del(SUB));
    expect_str(r ? "refused; B" : "taken; B", cat(B, SUB "/deep"), "deep");
}

CASE(sub_replaced, "sub replaced") { sub_goes(false); }
CASE(sub_hidden, "sub hidden") { sub_goes(true); }
CASE(range_deleted, "all-but-B deleted, B's stays")
{
    prep();
    must(rule_for(FOO, "/data/mod/a", 0, ALL_BUT(B, B)));
    must(rule_for(FOO, "/data/mod/b", 0, ONLY(B)));
    must(rule(SUB "/x", "/data/mod/x"));
    must(rule_del_for(FOO, ALL_BUT(B, B)));
    expect_str("B", ls(B, FOO), "in_b sub");
    expect_str("B x", cat(B, SUB "/x"), "module");
}
static void through_link(struct who w)
{
    prep();
    make_link("/system/etc/l", FOO);
    must(rule(FOO "/y", "/data/mod/y"));
    must(rule_for("/system/etc/l", "/data/mod/a", 0, w));
    expect_ok("the file", rule("/system/etc/l/x", "/data/mod/x"));
}

CASE(through_link, "for all") { through_link(EVERYBODY); }
CASE(through_link_left_out, "for all but B") { through_link(ALL_BUT(B, B)); }
CASE(loaded_again, "Foo replaced, name hidden, rule for A on lib, unloaded and loaded")
{
    prep();
    make_dir("/data/mod/r", 0755);
    must(rule_replace(FOO, "/data/mod/r"));
    must(rule_hide(SUB "/deep"));
    must(rule_for(SUB, "/data/mod/a", 0, ONLY(A)));
    expect_ok("del", rule_del(FOO));
    expect_ok("del", rule_del(SUB "/deep"));
    expect_ok("again", rule_replace(FOO, "/data/mod/r"));
    expect_ok("again", rule_hide(SUB "/deep"));
}

CASE(file_for_left_out, "F hidden from all but B, a file in it for B")
{
    prep();
    must(rule_for(FOO, NULL, HIDE, ALL_BUT(B, B)));
    int r = rule_for(FOO "/x", "/data/mod/x", 0, ONLY(B));
    if (!r) expect_str("taken, B", cat(B, FOO "/x"), "module");
}
struct peek {
    const char *seen;
};
static void peek(void *p)
{
    struct peek *k = p;
    k->seen = text("%s|%s", ls(A, FOO), cat(A, FOO "/one"));
}
static void add(void *p) { *(int *)p = rule(FOO "/x", "/data/mod/x"); }

CASE(look_while_added, "a covered app looks while the rule is added, at each stop of the add")
{
    static const char *const at[] = {"kern_path", "lookup", "kmalloc"};
    for (int i = 0; i < 3; i++)
        for (int before = 0; before < 2; before++) {
            if (!i && !before) prep();
            int r = 0;
            struct peek k = {""};
            must(rule_for(FOO, "/data/mod/a", 0, ALL_BUT(B, B)));
            if (before) {
                peek(&k);
            }
            struct flow *f = start_until(at[i], 0, add, &r);
            peek(&k);
            finish(f);
            if (strcmp(k.seen, "in_a|ENOENT") && strcmp(k.seen, "in_a x|ENOENT")) expect_str(text("at %s", at[i]), k.seen, "in_a|ENOENT");
            must(r);
            must(clear_rules());
            settle();
            drop_caches();
        }
}
static void folder_moves(bool mount)
{
    prep();
    mount_fs(FS_F2FS, "/disk", 0);
    must(sys_mkdir("/disk/c", 0755));
    make_file("/disk/other/o", "o");
    must(rule_for("/disk/c", "/system/etc/foo", 0, ONLY(A)));
    must(rule_for("/disk/c", "/system/etc/foo", 0, ONLY(C)));
    must(rule("/disk/c/x", "/system/etc/hosts"));
    if (mount) bind_mount("/disk/other", "/disk/c");
    else {
        as(O);
        as(0);
        must(sys_rename("/disk/c", "/disk/old"));
        must(sys_mkdir("/disk/c", 0755));
    }
    must(rule_del_for("/disk/c", ONLY(A)));
    expect_str("A x", look(A, "/disk/c/x"), "file");
}

CASE(folder_renamed, "folder made again") { folder_moves(false); }
CASE(mounted_over, "mounted over") { folder_moves(true); }
CASE(dangling_link, "rule for A and a global file below a dangling link")
{
    prep();
    make_link("/system/etc/d", "/nowhere");
    must(rule_for("/system/etc/d", "/data/mod/a", 0, ONLY(A)));
    int r = rule("/system/etc/d/x", "/data/mod/x");
    expect_ok("taken", r);
    expect_str("O", cat(O, "/system/etc/d/x"), "module");
    expect_str("A", cat(A, "/system/etc/d/x"), "module");
}
CASE(dangling_link_file_first, "the file first, then A's rule")
{
    prep();
    make_link("/system/etc/d", "/nowhere");
    expect_ok("taken", rule("/system/etc/d/x", "/data/mod/x"));
    must(rule_for("/system/etc/d", "/data/mod/a", 0, ONLY(A)));
    expect_str("O", cat(O, "/system/etc/d/x"), "module");
}
struct job {
    const char *path, *real;
    struct who w;
    int r;
    bool del;
};
static void go(void *p)
{
    struct job *j = p;
    j->r = j->del ? rule_del_for(j->path, j->w) : rule_for(j->path, j->real, 0, j->w);
}
struct see {
    const char *got;
    uid_t uid;
    const char *path;
};
static void see(void *p)
{
    struct see *s = p;
    s->got = text("%s|%s", ls(s->uid, s->path), look(s->uid, FOO "/one"));
}
static const char *const at[] = {"kern_path", "lookup", "kmalloc", "rcu_read_lock", "d_splice_alias", "iget5_locked"};
/* the deletion of one of two scoped rules asks for the stock folder: who keeps his rule never sees it */

CASE(race_delete, "A lists while B's rule beside his is deleted")
{
    prep();
    for (int i = 0; i < 3; i++) {
        must(rule_for(FOO, "/data/mod/a", 0, ALL_BUT(B, B)));
        must(rule_for(FOO, "/data/mod/b", 0, ONLY(B)));
        must(rule(FOO "/x", "/data/mod/x"));
        struct job j = {FOO, NULL, ONLY(B), 0, true};
        struct see s = {"", A, FOO};
        struct flow *f = start_until(at[i], 0, go, &j);
        see(&s);
        finish(f);
        expect_str(text("%s", at[i]), s.got, "in_a x|ENOENT");
        must(j.r);
        see(&s);
        expect_str("after", s.got, "in_a x|ENOENT");
        expect_str("B", ls(B, FOO), "one sub two x");
        must(clear_rules());
        settle();
        drop_caches();
    }
}

CASE(race_lookup_first, "A stands in the middle of his lookup while a file rule is added")
{
    prep();
    for (int i = 1; i < 6; i++) {
        must(rule_for(FOO, "/data/mod/a", 0, ALL_BUT(B, B)));
        struct see s = {"", A, FOO};
        struct flow *f = start_until(at[i], A, see, &s);
        must(rule(FOO "/x", "/data/mod/x"));
        finish(f);
        if (strcmp(s.got, "in_a|ENOENT") && strcmp(s.got, "in_a x|ENOENT")) expect_str(text("%s", at[i]), s.got, "in_a x|ENOENT");
        see(&s);
        expect_str("after", s.got, "in_a x|ENOENT");
        s.uid = B;
        see(&s);
        expect_str("B after", s.got, "one sub two x|file");
        must(clear_rules());
        settle();
        drop_caches();
    }
}

CASE(race_left_out, "B stands in the middle of his lookup while a file rule is added")
{
    prep();
    for (int i = 1; i < 6; i++) {
        must(rule_for(FOO, "/data/mod/a", 0, ALL_BUT(B, B)));
        if (i == 5) break;
        if (i == 2) {
            must(clear_rules());
            settle();
            continue;
        }
        struct see s = {"", B, FOO};
        struct flow *f = start_until(i == 4 ? "readdir" : at[i], B, see, &s);
        must(rule(FOO "/x", "/data/mod/x"));
        finish(f);
        see(&s);
        expect_str("B after", s.got, "one sub two x|file");
        must(clear_rules());
        settle();
        drop_caches();
    }
}
static int remade(void)
{
    int e = sys_rmdir("/disk/c");
    return e ? e : sys_mkdir("/disk/c", 0755);
}

CASE(remade_scoped, "a writable folder with a rule for A and a file is made again, new rule")
{
    prep();
    mount_fs(FS_F2FS, "/disk", 0);
    must(sys_mkdir("/disk/c", 0755));
    must(rule_for("/disk/c", "/system/etc/foo", 0, ONLY(A)));
    must(rule("/disk/c/x", "/system/etc/hosts"));
    look(O, "/disk/c/x");
    must(remade());
    look(O, "/disk/c/x");
    must(rule("/disk/c/y", "/system/etc/passwd"));
    expect_str("O", ls(O, "/disk/c"), "x y");
    expect_str("x", look(O, "/disk/c/x"), "file");
    expect_str("A", ls(A, "/disk/c"), "one sub two x y");
    must(rule_del_for("/disk/c", ONLY(A)));
    expect_str("A later", ls(A, "/disk/c"), "x y");
}

CASE(remade_twice, "made again twice, the rules deleted")
{
    prep();
    mount_fs(FS_F2FS, "/disk", 0);
    must(sys_mkdir("/disk/c", 0755));
    must(rule("/disk/c/x", "/system/etc/hosts"));
    for (int i = 0; i < 2; i++) {
        must(remade());
        must(rule("/disk/c/y", "/system/etc/passwd"));
        expect_str("ls", ls(O, "/disk/c"), "x y");
        must(rule_del("/disk/c/y"));
    }
    must(rule_del("/disk/c/x"));
    expect_str("list", rules(), "");
    expect_str("ls", ls(O, "/disk/c"), "");
    must(sys_umount("/disk"));
}

CASE(link_scoped, "a rule for A at a stock link, a file below the link: the others")
{
    prep();
    make_link("/system/etc/l", FOO);
    must(rule_for("/system/etc/l", "/data/mod/a", 0, ONLY(A)));
    must(rule("/system/etc/l/x", "/data/mod/x"));
    expect_str("O", ls(O, FOO), "one sub two x");
    must(rule_del_for("/system/etc/l", ONLY(A)));
    expect_str("A", ls(A, "/system/etc/l/."), "one sub two x");
    must(rule_del("/system/etc/l/x"));
    expect_str("list", rules(), "");
    expect_str("O", ls(O, FOO), "one sub two");
}

CASE(beside, "a placeholder of A stays, then a rule for everybody comes")
{
    prep();
    must(rule_for("/system/etc/n", "/data/mod/a", 0, ONLY(A)));
    must(rule_for("/system/etc/n", "/data/mod/b", 0, ONLY(B)));
    must(rule_for("/system/etc/n/x", "/data/mod/x", 0, ONLY(B)));
    must(rule_del_for("/system/etc/n", ONLY(A)));
    expect_str("A none", look(A, "/system/etc/n"), "ENOENT");
    must(rule("/system/etc/n", "/data/mod/gs"));
    expect_str("A", ls(A, "/system/etc/n"), "sub");
}

CASE(unlink_two, "two apps have a file in the place of a writable folder with a file rule, one deletes his")
{
    prep();
    mount_fs(FS_F2FS, "/disk", 0);
    make_file("/disk/c/f", "f");
    must(sys_chmod("/disk", 0777));
    must(rule("/disk/c/x", "/system/etc/hosts"));
    must(rule_for("/disk/c", "/system/etc/passwd", 0, ONLY(A)));
    must(rule_for("/disk/c", "/system/etc/passwd", 0, ONLY(B)));
    look(A, "/disk/c");
    as(A);
    int e = sys_unlink("/disk/c");
    as(0);
    expect_ok("unlink", e);
    expect_str("A", ls(A, "/disk/c"), "f x");
    expect_str("B", look(B, "/disk/c"), "file");
}

/* a folder that is only hidden from A, not in the replaced folder above: the others see it with the file of a module */
static void hidden_replaced(int order)
{
    prep();
    if (order == 0) {
        must(rule_for(SUB, NULL, HIDE, ONLY(A)));
        must(rule_replace(FOO, "/data/mod/r"));
        must(rule(SUB "/x", "/data/mod/x"));
    }
    if (order == 1) {
        must(rule(SUB "/x", "/data/mod/x"));
        must(rule_for(SUB, NULL, HIDE, ONLY(A)));
        must(rule_replace(FOO, "/data/mod/r"));
    }
    if (order == 2) {
        must(rule_replace(FOO, "/data/mod/r"));
        must(rule_for(SUB, NULL, HIDE, ONLY(A)));
        must(rule(SUB "/x", "/data/mod/x"));
    }
    expect_str("O", cat(O, SUB "/x"), "module");
    expect_str("O ls", ls(O, FOO), "sub");
    expect_str("A", look(A, SUB), "ENOENT");
    expect_str("A ls", ls(A, FOO), "");
    must(rule_del(FOO));
    expect_str("unloaded, O", ls(O, SUB), "deep x");
    expect_str("unloaded, A", look(A, SUB), "ENOENT");
    must(rule_del_for(SUB, ONLY(A)));
    must(rule_del(SUB "/x"));
    empty("all deleted");
    stock("all deleted");
}

CASE(hidden_replaced, "hidden from A, replaced above, a file") { hidden_replaced(0); }
CASE(hidden_replaced_last, "the file, hidden from A, replaced above") { hidden_replaced(1); }
CASE(hidden_replaced_first, "replaced above, hidden from A, a file") { hidden_replaced(2); }

static void prep_deep(void)
{
    boot();
    make_file(FOO "/one", "one");
    make_file(FOO "/sub/deep", "deep");
    make_file(FOO "/sub/two/low", "low");
    make_file("/data/m/a/in_a", "a");
    make_file("/data/m/x", "module");
    make_file("/data/m/y", "newer");
}

CASE(deeper_names, "files deeper in a folder that leaves B out: B sees them with the stock ones")
{
    prep_deep();
    cat(B, FOO "/sub/x");
    must(rule_for(FOO, "/data/m/a", 0, ALL_BUT(B, B)));
    must(rule(FOO "/sub/x", "/data/m/x"));
    must(rule(FOO "/sub/deep", "/data/m/y"));
    expect_str("ls", ls(B, FOO "/sub"), "deep two x");
    expect_str("deep", cat(B, FOO "/sub/deep"), "newer");
    expect_str("x", cat(B, FOO "/sub/x"), "module");
    expect_str("range", ls(10001, FOO "/sub"), "deep x");
    expect_str("range F", ls(10001, FOO), "in_a sub");
    must(rule_del(FOO "/sub/deep"));
    expect_str("deep again", cat(B, FOO "/sub/deep"), "deep");
    must(rule_del(FOO "/sub/x"));
    expect_str("ls after", ls(B, FOO "/sub"), "deep two");
    expect_str("x after", cat(B, FOO "/sub/x"), "ENOENT");
    expect_str("range F after", ls(10001, FOO), "in_a");
    must(rule_del_for(FOO, ALL_BUT(B, B)));
    expect_str("rules", rules(), "");
    expect_str("stock", ls(10001, FOO), "one sub");
    expect_str("stock sub", ls(10001, FOO "/sub"), "deep two");
}

CASE(deeper_two_deep, "two folders deeper and in a new folder, with memory pressure")
{
    prep_deep();
    must(rule_for(FOO, "/data/m/a", 0, ALL_BUT(B, B)));
    must(rule(FOO "/sub/two/x", "/data/m/x"));
    must(rule(FOO "/sub/new/z", "/data/m/y"));
    drop_caches();
    settle();
    drop_caches();
    expect_str("x", cat(B, FOO "/sub/two/x"), "module");
    expect_str("low", cat(B, FOO "/sub/two/low"), "low");
    expect_str("z", cat(B, FOO "/sub/new/z"), "newer");
    expect_str("ls", ls(B, FOO "/sub"), "deep new two");
    expect_str("ls two", ls(B, FOO "/sub/two"), "low x");
    expect_str("range", ls(10001, FOO "/sub"), "new two");
    must(rule_del_for(FOO, ALL_BUT(B, B)));
    expect_str("later", ls(10001, FOO "/sub/two"), "low x");
    expect_str("later sub", ls(10001, FOO "/sub"), "deep new two");
    expect_str("later B", ls(B, FOO "/sub"), "deep new two");
    must(rule_del(FOO "/sub/two/x"));
    must(rule_del(FOO "/sub/new/z"));
    expect_str("rules", rules(), "");
    expect_str("stock", ls(B, FOO "/sub"), "deep two");
}

CASE(deeper_hidden, "a stock file deeper is hidden")
{
    prep_deep();
    must(rule_for(FOO, "/data/m/a", 0, ALL_BUT(B, B)));
    must(rule_hide(FOO "/sub/deep"));
    expect_str("B", ls(B, FOO "/sub"), "two");
    expect_str("B deep", cat(B, FOO "/sub/deep"), "ENOENT");
    must(rule_del(FOO "/sub/deep"));
    expect_str("B later", ls(B, FOO "/sub"), "deep two");
}

CASE(deeper_sub_rule_later, "the folder on the way gets a rule and loses it")
{
    prep_deep();
    must(rule_for(FOO, "/data/m/a", 0, ALL_BUT(B, B)));
    must(rule(FOO "/sub/x", "/data/m/x"));
    must(rule(FOO "/sub", "/data/m/a"));
    expect_str("B", ls(B, FOO "/sub"), "in_a x");
    expect_str("range", ls(10001, FOO "/sub"), "in_a x");
    must(rule_del(FOO "/sub"));
    expect_str("B later", ls(B, FOO "/sub"), "deep two x");
    expect_str("range later", ls(10001, FOO "/sub"), "x");
}

CASE(deeper_replaced_above, "the folder is replaced for everybody too, then given back")
{
    prep_deep();
    make_dir("/data/m/r", 0755);
    must(rule_for(FOO, "/data/m/a", 0, ALL_BUT(B, B)));
    must(rule(FOO "/sub/x", "/data/m/x"));
    must(rule_replace(FOO, "/data/m/r"));
    expect_str("B", ls(B, FOO), "sub");
    expect_str("B sub", ls(B, FOO "/sub"), "x");
    must(rule_del(FOO));
    expect_str("B later", ls(B, FOO "/sub"), "deep two x");
    expect_str("range", cat(10001, FOO "/sub/x"), "module");
}

/* a folder rule whose range has uid 0 in it goes: what lies below gets its stock files back */
static void range_gone(struct who w, u32 flags)
{
    prep_deep();
    must(rule(FOO "/sub/x", "/data/m/x"));
    must(rule_for(FOO, flags ? NULL : "/data/m/a", flags, w));
    must(rule(FOO "/sub/two/x", "/data/m/x"));
    must(rule_del_for(FOO, w));
    expect_str("another app", ls(O, FOO "/sub/two"), "low x");
    expect_str("root", ls(0, FOO "/sub/two"), "low x");
    expect_str("a stock file", cat(O, FOO "/sub/two/low"), "low");
}
CASE(range_gone_but, "a folder rule for all but B goes") { range_gone(ALL_BUT(B, B), 0); }
CASE(range_gone_all, "a folder rule for the range of all goes") { range_gone(UIDS(0, UINT_MAX), 0); }
CASE(range_gone_hidden, "the folder is hidden from the range of all, then not") { range_gone(UIDS(0, UINT_MAX), HIDE); }
CASE(range_gone_name, "the same with a name that is hidden from A: it stays hidden")
{
    prep_deep();
    must(rule(FOO "/sub/x", "/data/m/x"));
    must(rule_for(FOO, "/data/m/a", 0, ALL_BUT(B, B)));
    must(rule_for(FOO "/sub/two/low", NULL, HIDE, ONLY(A)));
    must(rule_del_for(FOO, ALL_BUT(B, B)));
    expect_str("A", cat(A, FOO "/sub/two/low"), "ENOENT");
    expect_str("another app", cat(O, FOO "/sub/two/low"), "low");
}

static void one_of_two_gone(struct who file)
{
    prep_deep();
    make_file("/data/m/b/in_b", "b");
    must(rule_for(FOO, "/data/m/a", 0, ONLY(A)));
    must(rule_for(FOO "/sub", "/data/m/b", 0, ONLY(A)));
    must(rule_for(FOO "/sub", "/data/m/b", 0, ONLY(B)));
    must(rule_for(FOO "/sub/x", "/data/m/x", 0, file));
    must(rule_del_for(FOO "/sub", ONLY(A)));
    expect_str("A", cat(A, FOO "/sub/x"), "module");
    expect_str("A, the folder", ls(A, FOO), "in_a sub");
    expect_str("another app", cat(O, FOO "/sub/deep"), "deep");
}
CASE(one_of_two_gone, "A and B have a rule on a folder, A one above it too; the lower one of A goes: A keeps the file of a module") { one_of_two_gone(EVERYBODY); }
CASE(one_of_two_gone_own, "the same, the file is for A only") { one_of_two_gone(ONLY(A)); }

/* a folder is hidden from A, the one above has a rule for all but B: a file in the folder never costs B the stock files */
static void hidden_left_out(bool hide_first, u32 flags)
{
    int err;

    prep_deep();
    if (hide_first) must(rule_for(FOO "/sub", NULL, HIDE, ONLY(A)));
    must(rule_for(FOO, flags ? NULL : "/data/m/a", flags, ALL_BUT(B, B)));
    if (!hide_first) must(rule_for(FOO "/sub", NULL, HIDE, ONLY(A)));
    err = rule(FOO "/sub/x", "/data/m/x");
    expect_str("B, the stock file", cat(B, FOO "/sub/deep"), "deep");
    expect_str("B, the one below", cat(B, FOO "/sub/two/low"), "low");
    if (!err) expect_str("B, the file of the module", cat(B, FOO "/sub/x"), "module");
}
CASE(hidden_left_out, "hidden from A, a folder rule for all but B above, a file") { hidden_left_out(true, 0); }
CASE(hidden_left_out_last, "the folder rule first") { hidden_left_out(false, 0); }
CASE(hidden_left_out_hidden, "the folder above is hidden from all but B") { hidden_left_out(true, HIDE); }

CASE(replaced_gone_name, "a folder is replaced, the one above for all but B, a name in it is hidden; the first rule goes: the name stays hidden")
{
    prep_deep();
    make_dir("/data/m/r", 0755);
    must(rule_replace(FOO "/sub", "/data/m/r"));
    must(rule_for(FOO, "/data/m/r", REPLACE, ALL_BUT(B, B)));
    must(rule_hide(FOO "/sub/deep"));
    must(rule_del(FOO "/sub"));
    expect_str("B", cat(B, FOO "/sub/deep"), "ENOENT");
}

/* a mount in a folder with a rule for all but B, a rule for something in the mount: B still comes to the mount */
static void mount_left_out(int kind, bool hide)
{
    prep_deep();
    make_dir(FOO "/box", 0755);
    mount_fs(kind, FOO "/box", 0);
    make_file(FOO "/box/conf", "conf");
    must(rule_for(FOO, "/data/m/a", REPLACE, ALL_BUT(B, B)));
    if (hide) must(rule_hide(FOO "/box/n.so"));
    else must(rule(FOO "/box/n.so", "/data/m/x"));
    expect_str("B", ls(B, FOO "/box"), "conf");
    expect_str("B, the file", cat(B, FOO "/box/conf"), "conf");
}
CASE(mount_left_out, "a file in a tmpfs") { mount_left_out(FS_TMPFS, false); }
CASE(mount_left_out_hidden, "a hidden name in a tmpfs") { mount_left_out(FS_TMPFS, true); }
CASE(mount_left_out_erofs, "a file in a mounted erofs") { mount_left_out(FS_EROFS, false); }

CASE(rule_above_later, "A and B have a rule on a folder, that of A goes, then A gets a rule on the folder above: A keeps the file of a module")
{
    prep_deep();
    make_dir("/data/m/r", 0755);
    must(rule_for(FOO "/sub", "/data/m/a", 0, ONLY(A)));
    must(rule(FOO "/sub/x", "/data/m/x"));
    must(rule_for(FOO "/sub", "/data/m/r", REPLACE, ONLY(B)));
    must(rule_del_for(FOO "/sub", ONLY(A)));
    expect_str("A, the stock file", cat(A, FOO "/sub/deep"), "deep");
    must(rule_for(FOO, "/data/m/a", 0, ONLY(A)));
    expect_str("A", cat(A, FOO "/sub/x"), "module");
    must(rule_del_for(FOO, ONLY(A)));
    must(rule_del_for(FOO "/sub", ONLY(B)));
    must(rule_del(FOO "/sub/x"));
    expect_str("no rule is left", rules(), "");
    expect_str("the stock folder", ls(A, FOO "/sub"), "deep two");
}

CASE(replaced_after_rule, "A and B have a rule on a folder, that of B goes, then a module replaces the folder: B does not see the stock files")
{
    prep_deep();
    make_dir("/data/m/r", 0755);
    must(rule_for(FOO, "/data/m/a", 0, ONLY(A)));
    must(rule_for(FOO, "/data/m/a", 0, ONLY(B)));
    must(rule(FOO "/x", "/data/m/x"));
    must(rule_del_for(FOO, ONLY(B)));
    expect_str("B", ls(B, FOO), "one sub x");
    must(rule_replace(FOO, "/data/m/r"));
    expect_str("B, replaced", ls(B, FOO), "x");
    expect_str("B, a stock file", cat(B, FOO "/one"), "ENOENT");
    must(rule_del(FOO));
    expect_str("B, given back", ls(B, FOO), "one sub x");
}
