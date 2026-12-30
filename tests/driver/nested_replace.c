/*
 * One folder with a .replace (opaque folder rule) in another one, of two modules: the inner module can be unloaded while the
 * outer one hides its stock folder. nested_replace_<line>.c run the same cases on the oldest and the newest kernel line.
 */
#include "kernel.h"

#define FOO "/system/app/Foo"
#define LIB FOO "/lib"
#define ARM LIB "/arm64"

static void stock_tree(int root_kind)
{
    boot_with(root_kind, FS_F2FS, 0);
    make_file(FOO "/base.apk", "stock base");
    make_file(LIB "/stock.so", "stock library");
    make_file(ARM "/deep.so", "stock deep");
    make_file(FOO "/res/r.txt", "stock text");
    make_file("/system/app/Foobar/lib/bar.so", "stock bar");
    make_file("/data/A" LIB "/a.so", "file of A");
    make_file("/data/D" ARM "/d.so", "deep file of D");
    make_file("/data/I" LIB "/i.so", "file of I");
    make_file("/data/B" FOO "/b.apk", "file of B");
}

/* ---- modules, as nm sends them: the rule of a folder in front of those of its files, all in one request ---- */
struct mod { const char *name, *folder, *files[4]; };
static const struct mod A = { "A", NULL, { LIB "/a.so" } };         /* a file in a stock subfolder */
static const struct mod D = { "D", NULL, { ARM "/d.so" } };         /* the same one folder deeper */
static const struct mod I = { "I", LIB, { LIB "/i.so" } };          /* replaces the inner folder */
static const struct mod B = { "B", FOO, { FOO "/b.apk" } };         /* replaces the outer folder */

static const char *real_of(const struct mod *m, const char *path) { return text("/data/%s%s", m->name, path); }
static void put_module(const struct mod *m, bool add)
{
    if (m->folder && add) put_rule(m->folder, real_of(m, m->folder), REPLACE, EVERYBODY);
    if (m->folder && !add) put_del(m->folder, EVERYBODY);
    for (int i = 0; i < (int)ARRAY_SIZE(m->files) && m->files[i]; i++) {
        if (add) put_rule(m->files[i], real_of(m, m->files[i]), 0, EVERYBODY);
        else put_del(m->files[i], EVERYBODY);
    }
}
static int send_module(const struct mod *m, bool add)
{
    request_begin(add ? NM_CMD_ADD_RULE : NM_CMD_DEL_RULE);
    put_module(m, add);
    return request_send();
}
static void load_module(const struct mod *m) { expect_ok(text("load of %s", m->name), send_module(m, true)); }
static void unload_module(const struct mod *m) { expect_ok(text("unload of %s", m->name), send_module(m, false)); }

/* ---- what is seen ---- */
static const char *tree(uid_t uid) { return text("%s | %s | %s | %s", ls(uid, FOO), ls(uid, LIB), ls(uid, ARM), ls(uid, FOO "/res")); }
#define STOCK "base.apk lib res | arm64 stock.so | deep.so | r.txt"

/* the four stock files, by name: also what no listing shows has to be hidden, or there */
static void expect_stock_files(const char *when, uid_t uid, bool foo, bool lib)
{
    expect_str(text("%s: the stock file of the folder", when), cat(uid, FOO "/base.apk"), foo ? "stock base" : "ENOENT");
    expect_str(text("%s: the stock file of another subfolder", when), cat(uid, FOO "/res/r.txt"), foo ? "stock text" : "ENOENT");
    expect_str(text("%s: the stock file of the subfolder", when), cat(uid, LIB "/stock.so"), lib ? "stock library" : "ENOENT");
    expect_str(text("%s: the stock file below it", when), cat(uid, ARM "/deep.so"), lib ? "stock deep" : "ENOENT");
}
static void expect_a(const char *when) { expect_str(text("%s: the file of A", when), cat(10001, LIB "/a.so"), "file of A"); }
static void expect_b(const char *when) { expect_str(text("%s: the file of B", when), cat(10001, FOO "/b.apk"), "file of B"); }
/* the driver also lists the folders it made for a rule below them, which have no real path: those belong to no module */
static const char *module_rules(void)
{
    char *came[64], *save = NULL;
    int m = 0;
    for (char *line = strtok_r(strdup(rules()), ";", &save); line; line = strtok_r(NULL, ";", &save)) {
        line += *line == ' ';
        if (strlen(line) > 4 && !strcmp(line + strlen(line) - 4, " -> ")) continue;
        if (m < (int)ARRAY_SIZE(came)) came[m++] = line;
    }
    return sorted(came, m, "; ");
}
/* the list has the rules of exactly the modules in @names ("AIB") and of nobody else */
static void expect_rules(const char *when, const char *names)
{
    static const struct mod *const all[] = { &A, &D, &I, &B };
    char *want[32];
    int n = 0;
    for (int i = 0; i < (int)ARRAY_SIZE(all); i++) {
        if (!strstr(names, all[i]->name)) continue;
        if (all[i]->folder) want[n++] = text("%s => %s", all[i]->folder, real_of(all[i], all[i]->folder));
        for (int k = 0; k < (int)ARRAY_SIZE(all[i]->files) && all[i]->files[k]; k++)
            want[n++] = text("%s -> %s", all[i]->files[k], real_of(all[i], all[i]->files[k]));
    }
    expect_str(text("%s: the rules", when), module_rules(), sorted(want, n, "; "));
}
static void expect_all_gone(void)
{
    expect_str("no module: the rules", rules(), "");
    expect_str("no module: the listings", tree(10001), STOCK);
    expect_stock_files("no module", 10001, true, true);
}

/* ==== one replaced folder in another ==== */
static void inner_goes(int root_kind)
{
    stock_tree(root_kind);
    load_module(&I);
    load_module(&B);
    unload_module(&I);
    expect_rules("B alone", "B");
    expect_str("without the inner one", tree(10001), "b.apk | ENOENT | ENOENT | ENOENT");
    unload_module(&B);
    expect_all_gone();
}
CASE(inner_goes_first, "one replaced folder in another: the inner module is unloaded first, without an error, and takes its rules along") { inner_goes(FS_EROFS); }
CASE(inner_goes_first_ext4, "one replaced folder in another, on ext4: the inner module is unloaded first, without an error, and takes its rules along") { inner_goes(FS_EXT4); }
CASE(inner_comes_again, "one replaced folder in another: the inner module can be unloaded and loaded again below the outer one, as often as wanted")
{
    stock_tree(FS_EROFS);
    load_module(&I);
    load_module(&B);
    for (int round = 0; round < 3; round++) {
        unload_module(&I);
        expect_rules("without I", "B");
        load_module(&I);
        expect_rules("with I", "IB");
        expect_str("the file of I", cat(10001, LIB "/i.so"), "file of I");
        expect_b("with I");
    }
    unload_module(&B);
    expect_str("I alone", tree(10001), "base.apk lib res | i.so | ENOENT | r.txt");
    unload_module(&I);
    expect_all_gone();
}
CASE(inner_goes_first_file, "one replaced folder in another: the inner one goes without an error, the file of a third module in it stays")
{
    stock_tree(FS_EROFS);
    load_module(&I);
    load_module(&B);
    load_module(&A);
    unload_module(&I);
    expect_rules("without I", "AB");
    expect_str("without the inner one", tree(10001), "b.apk lib | a.so | ENOENT | ENOENT");
    expect_a("without I");
    unload_module(&B);
    expect_a("without both");
    expect_rules("without both", "A");
    unload_module(&A);
    expect_all_gone();
}
CASE(inner_goes_first_known, "one replaced folder in another, the file of a third module was there before them: with the outer one gone the stock files are back beside it")
{
    for (int round = 0; round < 3; round++) {
        if (!round) stock_tree(FS_EROFS);
        load_module(&A);
        load_module(&I);
        load_module(&B);
        unload_module(&I);
        expect_rules("without I", "AB");
        expect_a("without I");
        if (round == 1) { load_module(&I); unload_module(&I); }
        unload_module(&B);
        expect_rules("A alone", "A");
        expect_str("A alone", tree(10001), "base.apk lib res | a.so arm64 stock.so | deep.so | r.txt");
        expect_a("A alone");
        unload_module(&A);
        expect_all_gone();
    }
}
CASE(three_deep_known, "three replaced folders in one another above the file of another module, the inner ones go first: with the outer one gone all stock files are back")
{
    stock_tree(FS_EROFS);
    make_file("/data/mod/a/deep", "deep of a"); make_file("/data/mod/arm64/m.so", "deep file");
    must(rule(ARM "/deep", "/data/mod/a/deep"));
    must(rule_replace(ARM, "/data/mod/arm64"));
    load_module(&I);
    load_module(&B);
    expect_ok("the innermost", rule_del(ARM));
    unload_module(&I);
    expect_str("covered", cat(10001, ARM "/deep"), "deep of a");
    unload_module(&B);
    expect_str("the stock files", tree(10001), "base.apk lib res | arm64 stock.so | deep deep.so | r.txt");
    expect_str("the file", cat(10001, ARM "/deep"), "deep of a");
    must(rule_del(ARM "/deep"));
    expect_all_gone();
}
CASE(three_deep, "three replaced folders in one another: the middle one goes without an error, then the others, and all stock files are back")
{
    stock_tree(FS_EROFS);
    make_file("/data/mod/arm64/m.so", "deep file");
    must(rule_replace(ARM, "/data/mod/arm64"));
    must(rule(ARM "/m.so", "/data/mod/arm64/m.so"));
    load_module(&I);
    load_module(&B);
    unload_module(&I);
    expect_str("without the middle one", cat(10001, ARM "/m.so"), "deep file");
    expect_str("the file of the middle one", cat(10001, LIB "/i.so"), "ENOENT");
    unload_module(&B);
    expect_ok("the innermost", rule_del(ARM));
    expect_ok("its file", rule_del(ARM "/m.so"));
    expect_all_gone();
}
CASE(inner_goes_alone, "a replaced folder that no other one covers: unloaded, its stock files are back")
{
    stock_tree(FS_EROFS);
    load_module(&A);
    load_module(&I);
    unload_module(&I);
    expect_str("without it", tree(10001), "base.apk lib res | a.so arm64 stock.so | deep.so | r.txt");
    expect_stock_files("without it", 10001, true, true);
    unload_module(&A);
    expect_all_gone();
}

/* folders two below each other with a stock one between them: the driver has no link from the outer to the inner one */
#define ARM_T "/system/app/Tri/lib/arm64"
static void outer_goes_last(bool hide)
{
    boot();
    make_file("/system/app/Tri/base.apk", "stock base"); make_file("/system/app/Tri/lib/s.so", "stock lib"); make_file(ARM_T "/deep.so", "stock deep");
    make_file("/data/D/d.so", "D"); make_file("/data/J/j.so", "J"); make_file("/data/X/lib/x.so", "X");
    must(rule(ARM_T "/d.so", "/data/D/d.so"));
    must(rule_replace(ARM_T, "/data/J")); must(rule(ARM_T "/j.so", "/data/J/j.so"));
    if (hide) must(rule_hide("/system/app/Tri"));
    else { must(rule_replace("/system/app/Tri", "/data/X")); must(rule("/system/app/Tri/lib/x.so", "/data/X/lib/x.so")); }
    expect_str("covered", cat(10001, ARM_T "/deep.so"), "ENOENT");
    expect_ok("the inner one goes", rule_del(ARM_T)); expect_ok("its file", rule_del(ARM_T "/j.so"));
    expect_ok("the outer one goes", rule_del("/system/app/Tri"));
    if (!hide) expect_ok("its file", rule_del("/system/app/Tri/lib/x.so"));
    expect_str("the inner folder", ls(10001, ARM_T), "d.so deep.so");
    expect_str("its stock file", cat(10001, ARM_T "/deep.so"), "stock deep");
    expect_str("the third module's file", cat(10001, ARM_T "/d.so"), "D");
    expect_ok("the last one goes", rule_del(ARM_T "/d.so"));
    expect_str("no rule", rules(), "");
    expect_str("all stock", ls(10001, ARM_T), "deep.so");
}
CASE(outer_hides, "an unloaded replaced folder deep below one that is hidden: with that one gone its stock files are back") { outer_goes_last(true); }
CASE(outer_replaces, "the same below a replaced folder whose own file lies between them") { outer_goes_last(false); }
CASE(inner_loaded_below, "the inner one is loaded again below the outer one: unloaded after that one, its stock files are back beside the file of another module")
{
    boot();
    make_file("/system/app/Foo/base.apk", "stock base"); make_file("/system/app/Foo/lib/stock.so", "stock");
    make_file("/data/A/a.so", "A"); make_file("/data/I/i.so", "I"); make_file("/data/B/b.apk", "B");
    must(rule_replace("/system/app/Foo", "/data/B")); must(rule("/system/app/Foo/b.apk", "/data/B/b.apk"));
    must(rule_replace("/system/app/Foo/lib", "/data/I")); must(rule("/system/app/Foo/lib/i.so", "/data/I/i.so"));
    expect_ok("the outer one goes", rule_del("/system/app/Foo")); expect_ok("its file", rule_del("/system/app/Foo/b.apk"));
    expect_str("the inner one alone", ls(10001, "/system/app/Foo/lib"), "i.so");
    must(rule("/system/app/Foo/lib/a.so", "/data/A/a.so"));
    expect_ok("the inner one goes", rule_del("/system/app/Foo/lib")); expect_ok("its file", rule_del("/system/app/Foo/lib/i.so"));
    expect_str("its folder", ls(10001, "/system/app/Foo/lib"), "a.so stock.so");
    expect_ok("the last one goes", rule_del("/system/app/Foo/lib/a.so"));
    expect_str("no rule", rules(), "");
    expect_str("all stock", ls(10001, "/system/app/Foo/lib"), "stock.so");
}
CASE(file_below_replaced, "a module has a file in a stock subfolder of a replaced folder, loaded after it: with the replaced one gone the subfolder has its stock files too")
{
    boot();
    make_file("/system/app/Foo/base.apk", "stock base"); make_file("/system/app/Foo/lib/stock.so", "stock"); make_file("/system/app/Foo/lib/arm/deep.so", "deep");
    make_file("/data/A/a.so", "A"); make_file("/data/B/b.apk", "B");
    must(rule_replace("/system/app/Foo", "/data/B")); must(rule("/system/app/Foo/b.apk", "/data/B/b.apk"));
    must(rule("/system/app/Foo/lib/a.so", "/data/A/a.so")); must(rule("/system/app/Foo/lib/arm/new/n.so", "/data/A/a.so"));
    expect_str("covered", ls(10001, "/system/app/Foo/lib"), "a.so arm");
    expect_ok("the replaced one goes", rule_del("/system/app/Foo")); expect_ok("its file", rule_del("/system/app/Foo/b.apk"));
    expect_str("the subfolder", ls(10001, "/system/app/Foo/lib"), "a.so arm stock.so");
    expect_str("the one below", ls(10001, "/system/app/Foo/lib/arm"), "deep.so new");
    expect_str("a folder that only the module has", ls(10001, "/system/app/Foo/lib/arm/new"), "n.so");
    expect_str("its file", cat(10001, "/system/app/Foo/lib/arm/new/n.so"), "A");
    expect_ok("a", rule_del("/system/app/Foo/lib/a.so")); expect_ok("n", rule_del("/system/app/Foo/lib/arm/new/n.so"));
    expect_str("no rule", rules(), "");
    expect_str("all stock", ls(10001, "/system/app/Foo/lib/arm"), "deep.so");
}
CASE(uid_rule_below, "a folder rule for one uid below a replaced folder: deleted there, that uid has the stock folder back with everybody else")
{
    boot();
    make_file("/system/app/Foo/base.apk", "stock base"); make_file("/system/app/Foo/lib/stock.so", "stock");
    make_file("/data/A/a.so", "A"); make_file("/data/U/u.so", "U"); make_file("/data/B/b.apk", "B");
    must(rule("/system/app/Foo/lib/a.so", "/data/A/a.so"));
    must(rule_for("/system/app/Foo/lib", "/data/U", REPLACE, ONLY(10005)));
    must(rule_replace("/system/app/Foo", "/data/B"));
    expect_ok("below the replaced one", rule_del_for("/system/app/Foo/lib", ONLY(10005)));
    expect_str("for that uid", ls(10005, "/system/app/Foo/lib"), "a.so");
    expect_ok("the outer one goes", rule_del("/system/app/Foo"));
    expect_str("for that uid", ls(10005, "/system/app/Foo/lib"), "a.so stock.so");
    expect_str("for others", ls(10001, "/system/app/Foo/lib"), "a.so stock.so");
    expect_ok("the last one goes", rule_del("/system/app/Foo/lib/a.so"));
    expect_str("no rule", rules(), "");
}

CASE(file_goes_first, "a file in a stock subfolder, then the folder above is replaced: the file stays, the stock ones come back later")
{
    boot();
    make_file("/system/app/Foo/base.apk", "stock base"); make_file("/system/app/Foo/lib/stock.so", "stock"); make_file("/system/app/Foo/lib/arm/deep.so", "deep");
    make_file("/data/A/a.so", "A"); make_file("/data/B/b.apk", "B");
    must(rule("/system/app/Foo/lib/a.so", "/data/A/a.so")); must(rule("/system/app/Foo/lib/arm/c.so", "/data/A/a.so"));
    must(rule_replace("/system/app/Foo", "/data/B")); must(rule("/system/app/Foo/b.apk", "/data/B/b.apk"));
    expect_str("the folder", ls(10001, "/system/app/Foo"), "b.apk lib");
    expect_str("the subfolder", ls(10001, "/system/app/Foo/lib"), "a.so arm");
    expect_str("the one below", ls(10001, "/system/app/Foo/lib/arm"), "c.so");
    expect_str("the file", cat(10001, "/system/app/Foo/lib/a.so"), "A");
    expect_ok("the replaced one goes", rule_del("/system/app/Foo")); expect_ok("its file", rule_del("/system/app/Foo/b.apk"));
    expect_str("the folder", ls(10001, "/system/app/Foo"), "base.apk lib");
    expect_str("the subfolder", ls(10001, "/system/app/Foo/lib"), "a.so arm stock.so");
    expect_str("the one below", ls(10001, "/system/app/Foo/lib/arm"), "c.so deep.so");
    must(rule_replace("/system/app/Foo", "/data/B"));
    expect_ok("the file goes below the replaced one", rule_del("/system/app/Foo/lib/a.so")); expect_ok("the other", rule_del("/system/app/Foo/lib/arm/c.so"));
    expect_str("the subfolder is gone with its last file", look(10001, "/system/app/Foo/lib"), "ENOENT");
    expect_ok("the replaced one goes", rule_del("/system/app/Foo"));
    expect_str("no rule", rules(), "");
    expect_str("all stock", ls(10001, "/system/app/Foo/lib"), "arm stock.so");
}
CASE(hidden_only, "only a hidden name in a stock subfolder, then the folder above is replaced: no empty subfolder, until a file comes")
{
    boot();
    make_file("/system/app/Foo/base.apk", "stock base"); make_file("/system/app/Foo/lib/stock.so", "stock"); make_file("/system/app/Foo/lib/other.so", "other");
    make_file("/data/A/a.so", "A"); make_file("/data/B/b.apk", "B");
    must(rule_hide("/system/app/Foo/lib/stock.so"));
    must(rule_replace("/system/app/Foo", "/data/B")); must(rule("/system/app/Foo/b.apk", "/data/B/b.apk"));
    expect_str("the folder", ls(10001, "/system/app/Foo"), "b.apk");
    expect_str("the subfolder", look(10001, "/system/app/Foo/lib"), "ENOENT");
    must(rule("/system/app/Foo/lib/a.so", "/data/A/a.so"));
    expect_str("with a file of a third module", ls(10001, "/system/app/Foo/lib"), "a.so");
    expect_ok("the replaced one goes", rule_del("/system/app/Foo")); expect_ok("its file", rule_del("/system/app/Foo/b.apk"));
    expect_str("the subfolder", ls(10001, "/system/app/Foo/lib"), "a.so other.so");
}
CASE(uid_rule_stays, "a replaced folder and a file below it go, a rule for one uid stays: the others have the stock files, that uid what its rule says")
{
    boot();
    make_file("/system/app/Foo/base.apk", "stock base"); make_file("/system/app/Foo/lib/stock.so", "stock");
    make_file("/data/A/a.so", "A"); make_dir("/data/B", 0755);
    must(rule("/system/app/Foo/lib/a.so", "/data/A/a.so")); must(rule_replace("/system/app/Foo", "/data/B"));
    must(rule_for("/system/app/Foo/lib", NULL, HIDE, ONLY(10123)));
    expect_ok("the replaced one goes", rule_del("/system/app/Foo"));
    expect_str("for others", ls(10001, "/system/app/Foo/lib"), "a.so stock.so");
    expect_str("for that uid", look(10123, "/system/app/Foo/lib"), "ENOENT");
    expect_ok("the file goes", rule_del("/system/app/Foo/lib/a.so"));
    expect_str("for others", ls(10001, "/system/app/Foo/lib"), "stock.so");
    expect_ok("the rule goes", rule_del_for("/system/app/Foo/lib", ONLY(10123)));
    expect_str("for that uid", ls(10123, "/system/app/Foo/lib"), "stock.so");
}
CASE(uid_rule_reload, "a rule for one uid on a subfolder, the folder above is replaced, goes and is replaced again: the others keep the file in the subfolder")
{
    boot();
    make_file("/system/app/Foo/base.apk", "stock base"); make_file("/system/app/Foo/lib/stock.so", "stock");
    make_file("/data/A/a.so", "A"); make_file("/data/U/u.so", "U"); make_dir("/data/B", 0755);
    must(rule("/system/app/Foo/lib/a.so", "/data/A/a.so"));
    must(rule_for("/system/app/Foo/lib", "/data/U", REPLACE, ONLY(10123)));
    for (int i = 0; i < 2; i++) {
        must(rule_replace("/system/app/Foo", "/data/B"));
        expect_str("replaced, for others", ls(10001, "/system/app/Foo/lib"), "a.so");
        expect_str("replaced, the folder", ls(10001, "/system/app/Foo"), "lib");
        expect_str("replaced, for that uid", cat(10123, "/system/app/Foo/lib/a.so"), "A");
        expect_ok("the replaced one goes", rule_del("/system/app/Foo"));
        expect_str("for others", ls(10001, "/system/app/Foo/lib"), "a.so stock.so");
        expect_str("for that uid", ls(10123, "/system/app/Foo/lib"), "a.so");
    }
}
CASE(unlink_of_range, "an app deletes the file that a range of uids has in the place of a folder with rules in it: no lookup below the locked folder")
{
    struct task_struct *was;
    boot();
    mount_fs(FS_EXT4, "/data/app", 0);
    make_dir("/data/app/Foo", 0777); make_file("/data/app/Foo/lib/stock.so", "stock");
    make_file("/data/A/a.so", "A"); make_file("/data/D/d.so", "D");
    must(rule("/data/app/Foo/lib/a.so", "/data/A/a.so"));
    must(rule_for("/data/app/Foo/lib", "/data/D/d.so", 0, UIDS(10100, 10200)));
    expect_str("the range has a file there", look(10123, "/data/app/Foo/lib"), "file");
    was = as(10123);
    expect_ok("unlink", sys_unlink("/data/app/Foo/lib"));
    current = was;
    expect_str("the folder for the range", ls(10123, "/data/app/Foo/lib"), "a.so stock.so");
    expect_str("for others", ls(10001, "/data/app/Foo/lib"), "a.so stock.so");
    expect_str("the rules", rules(), "/data/app/Foo/lib/a.so -> /data/A/a.so");
}
CASE(tmpfs_below, "a rule for a file on a tmpfs below a replaced folder: with that one gone the file rule still holds, and without it the stock file is there")
{
    boot();
    make_file("/system/app/Foo/base.apk", "stock base"); make_dir("/system/app/Foo/box", 0755);
    mount_fs(FS_TMPFS, "/system/app/Foo/box", 0);
    make_file("/system/app/Foo/box/conf", "stock conf"); make_file("/system/app/Foo/box/other", "stock other");
    make_file("/data/A/conf", "A"); make_file("/data/B/b.apk", "B");
    must(rule_replace("/system/app/Foo", "/data/B")); must(rule("/system/app/Foo/box/conf", "/data/A/conf"));
    expect_ok("the replaced one goes", rule_del("/system/app/Foo"));
    expect_str("the rule on the tmpfs", cat(10001, "/system/app/Foo/box/conf"), "A");
    expect_ok("it goes too", rule_del("/system/app/Foo/box/conf"));
    expect_str("no rule", rules(), "");
    expect_str("the stock file", cat(10001, "/system/app/Foo/box/conf"), "stock conf");
    expect_str("the folder", ls(10001, "/system/app/Foo/box"), "conf other");
}
static int file_above_unload_i(void)
{
    request_begin(NM_CMD_DEL_RULE);
    put_del(LIB, EVERYBODY); put_del(LIB "/i.so", EVERYBODY);
    return request_send();
}
CASE(file_rule_above, "a replaced folder is unloaded while a file rule lies on the folder above: when that rule is gone too, the stock files are back")
{
    boot();
    make_file(FOO "/base.apk", "stock base"); make_file(LIB "/stock.so", "stock lib");
    make_file("/data/adb/modules/a/system/app/Foo/lib/a.so", "file of a"); make_file("/data/adb/modules/i/system/app/Foo/lib/i.so", "file of i"); make_file("/data/local/tmp/foo", "a file");
    must(rule(LIB "/a.so", "/data/adb/modules/a/system/app/Foo/lib/a.so"));
    request_begin(NM_CMD_ADD_RULE);
    put_rule(LIB, "/data/adb/modules/i/system/app/Foo/lib", REPLACE, EVERYBODY); put_rule(LIB "/i.so", "/data/adb/modules/i/system/app/Foo/lib/i.so", 0, EVERYBODY);
    must(request_send());
    must(rule(FOO, "/data/local/tmp/foo"));
    expect_str("Foo is a file now", look(10001, FOO), "file");
    file_above_unload_i();
    expect_ok("the file rule goes", rule_del(FOO));
    expect_ok("the unload of i, again", file_above_unload_i());
    expect_str("a alone: the rules", rules(), LIB "/a.so -> /data/adb/modules/a/system/app/Foo/lib/a.so");
    expect_str("a alone: lib", ls(10001, LIB), "a.so stock.so");
    expect_str("a alone: the stock file", cat(10001, LIB "/stock.so"), "stock lib");
    expect_str("a alone: the file of a", cat(10001, LIB "/a.so"), "file of a");
}
static void one_between(bool hide)
{
    boot();
    make_file(FOO "/base.apk", "stock base"); make_file(LIB "/stock.so", "stock lib"); make_file(ARM "/deep.so", "stock deep");
    make_file("/data/adb/modules/d/system/app/Foo/lib/arm64/d.so", "file of d"); make_file("/data/adb/modules/b/system/app/Foo/b.apk", "file of b"); make_file("/data/local/tmp/lib/x.so", "x");
    must(rule(ARM "/d.so", "/data/adb/modules/d/system/app/Foo/lib/arm64/d.so"));
    request_begin(NM_CMD_ADD_RULE);
    put_rule(FOO, "/data/adb/modules/b/system/app/Foo", REPLACE, EVERYBODY); put_rule(FOO "/b.apk", "/data/adb/modules/b/system/app/Foo/b.apk", 0, EVERYBODY);
    must(request_send());
    if (hide) must(rule_hide(LIB));
    else must(rule(LIB, "/data/local/tmp/lib"));
    request_begin(NM_CMD_DEL_RULE);
    put_del(FOO, EVERYBODY); put_del(FOO "/b.apk", EVERYBODY);
    expect_ok("unload of b", request_send());
    expect_ok("the rule on lib goes", rule_del(LIB));
    expect_str("d alone: the rules", rules(), ARM "/d.so -> /data/adb/modules/d/system/app/Foo/lib/arm64/d.so");
    expect_str("d alone: Foo", ls(10001, FOO), "base.apk lib");
    expect_str("d alone: lib", ls(10001, LIB), "arm64 stock.so");
    expect_str("d alone: the stock file of lib", cat(10001, LIB "/stock.so"), "stock lib");
    expect_str("d alone: lib/arm64", ls(10001, ARM), "d.so deep.so");
    expect_str("d alone: the stock file of lib/arm64", cat(10001, ARM "/deep.so"), "stock deep");
    expect_str("d alone: the file of d", cat(10001, ARM "/d.so"), "file of d");
    expect_ok("unload of d", rule_del(ARM "/d.so"));
    expect_str("no module: the rules", rules(), "");
    expect_str("no module: lib", ls(10001, LIB), "arm64 stock.so");
}
CASE(hidden_between, "a file below, the folder above replaced, the one between hidden: the replacing module goes, then the hiding one, and the stock files are back")
{
    one_between(true);
}
CASE(folder_between, "the same with a plain folder rule on the one between")
{
    one_between(false);
}
static void uid_names(bool used_before)
{
    boot();
    make_file(FOO "/base.apk", "stock base"); make_file(LIB "/stock.so", "stock lib"); make_file(LIB "/other.so", "stock other");
    make_file("/data/adb/modules/b/system/app/Foo/b.apk", "file of b"); make_file("/data/adb/modules/s/system/app/Foo/lib/stock.so", "file of s"); make_file("/data/adb/modules/s/system/app/Foo/lib/new.so", "new file of s");
    make_dir("/data/local/tmp/lib", 0755);
    if (used_before) {
        expect_str("before all rules: the stock file", cat(10001, LIB "/stock.so"), "stock lib");
        expect_str("before all rules: no new.so", cat(10001, LIB "/new.so"), "ENOENT");
    }
    request_begin(NM_CMD_ADD_RULE);
    put_rule(FOO, "/data/adb/modules/b/system/app/Foo", REPLACE, EVERYBODY); put_rule(FOO "/b.apk", "/data/adb/modules/b/system/app/Foo/b.apk", 0, EVERYBODY);
    must(request_send());
    request_begin(NM_CMD_ADD_RULE);
    put_rule(LIB "/stock.so", "/data/adb/modules/s/system/app/Foo/lib/stock.so", 0, EVERYBODY); put_rule(LIB "/new.so", "/data/adb/modules/s/system/app/Foo/lib/new.so", 0, EVERYBODY);
    must(request_send());
    must(rule_for(LIB, "/data/local/tmp/lib", REPLACE, ONLY(10123)));
    request_begin(NM_CMD_DEL_RULE);
    put_del(FOO, EVERYBODY); put_del(FOO "/b.apk", EVERYBODY);
    expect_ok("unload of b", request_send());
    expect_str("b unloaded: the file of s in the place of the stock one", cat(10001, LIB "/stock.so"), "file of s");
    expect_str("b unloaded: the new file of s", cat(10001, LIB "/new.so"), "new file of s");
}
CASE(uid_names_used_before, "a file of a module in a subfolder with a uid rule, loaded below a replaced folder: with that one unloaded the other apps read the module's files")
{
    uid_names(true);
}
CASE(uid_names_not_used, "the same when nobody used the two names before the rules: the module's files are read in both versions")
{
    uid_names(false);
}
static void uid_rule_and_file(void)
{
    boot();
    make_file(FOO "/base.apk", "stock base"); make_file(LIB "/stock.so", "stock lib"); make_file(ARM "/deep.so", "stock deep");
    make_file("/data/adb/modules/d/system/app/Foo/lib/arm64/d.so", "file of d"); make_file("/data/adb/modules/i/system/app/Foo/lib/i.so", "file of i");
    must(rule(ARM "/d.so", "/data/adb/modules/d/system/app/Foo/lib/arm64/d.so"));
    request_begin(NM_CMD_ADD_RULE);
    put_rule(LIB, "/data/adb/modules/i/system/app/Foo/lib", REPLACE, EVERYBODY); put_rule(LIB "/i.so", "/data/adb/modules/i/system/app/Foo/lib/i.so", 0, EVERYBODY);
    must(request_send());
    must(rule_for(ARM, NULL, HIDE, ONLY(10123)));
    expect_ok("unload of d", rule_del(ARM "/d.so"));
}
static int uid_rule_unload_i(void)
{
    request_begin(NM_CMD_DEL_RULE);
    put_del(LIB, EVERYBODY); put_del(LIB "/i.so", EVERYBODY);
    return request_send();
}
CASE(uid_rule_empty_folder, "d is unloaded: the replaced folder has no empty arm64 for the other apps, and none is left when the uid rule goes")
{
    uid_rule_and_file();
    expect_str("d unloaded, the replaced lib for another app", ls(10001, LIB), "i.so");
    expect_ok("the uid rule goes", rule_del_for(ARM, ONLY(10123)));
    expect_str("uid rule gone, the replaced lib for another app", ls(10001, LIB), "i.so");
    expect_str("uid rule gone, the rules", rules(), LIB " => /data/adb/modules/i/system/app/Foo/lib; " LIB "/i.so -> /data/adb/modules/i/system/app/Foo/lib/i.so");
    rule_del(ARM);
}
CASE(uid_rule_then_unload, "d is unloaded, the uid rule deleted, then i is unloaded: no crash, all stock files are back")
{
    uid_rule_and_file();
    expect_ok("the uid rule goes", rule_del_for(ARM, ONLY(10123)));
    expect_ok("unload of i", uid_rule_unload_i());
    expect_str("no module: the rules", rules(), "");
    expect_str("no module: lib", ls(10001, LIB), "arm64 stock.so");
    expect_str("no module: the stock file below", cat(10001, ARM "/deep.so"), "stock deep");
}

/* a rule for one uid lies between a replaced folder and a rule below it: it can be deleted while the folder is replaced */
static void uid_rule_covered(bool folder, bool hide)
{
    const char *below = "/system/app/Foo/lib/arm64/n.so";

    boot();
    make_file("/system/app/Foo/lib/stock.so", "stock"); make_file("/system/app/Foo/lib/arm64/deep.so", "deep");
    make_dir("/data/adb/modules/r/Foo", 0755); make_file("/data/adb/modules/m/n.so", "file of m");
    make_file("/data/local/tmp/file", "file of u"); make_dir("/data/local/tmp/dir", 0755);
    must(rule_replace("/system/app/Foo", "/data/adb/modules/r/Foo"));
    must(rule_hide(below));
    must(rule_for("/system/app/Foo/lib", folder ? "/data/local/tmp/dir" : "/data/local/tmp/file", folder ? REPLACE : 0, ONLY(10123)));
    must(rule_del("/system/app/Foo"));
    must(rule_del(below));
    must(rule_replace("/system/app/Foo", "/data/adb/modules/r/Foo"));
    must(hide ? rule_hide(below) : rule(below, "/data/adb/modules/m/n.so"));
    expect_ok("the rule for the uid is deleted", rule_del_for("/system/app/Foo/lib", ONLY(10123)));
    if (!hide) {
        expect_str("the file below, the uid", cat(10123, below), "file of m");
        expect_str("the file below, another app", cat(10001, below), "file of m");
    }
    must(rule_del("/system/app/Foo"));
    expect_str("the folder is back, the uid", ls(10123, "/system/app/Foo/lib"), "arm64 stock.so");
    expect_str("the folder is back, another app", ls(10001, "/system/app/Foo/lib"), "arm64 stock.so");
    must(rule_del(below));
    expect_str("no rule is left", rules(), "");
    expect_str("the stock file", cat(10123, "/system/app/Foo/lib/arm64/deep.so"), "deep");
}
CASE(uid_rule_covered_file, "a file for one uid is deleted while the folder above is replaced again, a file lies below") { uid_rule_covered(false, false); }
CASE(uid_rule_covered_hidden, "the same with a hidden name below") { uid_rule_covered(false, true); }
CASE(uid_rule_covered_dir, "the same with a folder for the uid") { uid_rule_covered(true, false); }
CASE(uid_rule_covered_dir_hidden, "the same with a folder for the uid and a hidden name below") { uid_rule_covered(true, true); }

/* a file comes below the folder of a rule for one uid while a folder above it is replaced: the others see the file */
static void uid_folder_covered(bool was_loaded, bool file_first)
{
    const char *arm = "/system/app/Foo/lib/arm64", *file = "/system/app/Foo/lib/arm64/m.so";

    boot();
    make_file("/system/app/Foo/lib/stock.so", "stock"); make_file("/system/app/Foo/lib/arm64/deep.so", "deep");
    make_dir("/data/adb/modules/r/Foo", 0755); make_dir("/data/adb/modules/a/arm64", 0755); make_file("/data/adb/modules/m/m.so", "file of m");
    make_file("/data/local/tmp/dir/u.so", "file of u");
    must(rule_for(arm, "/data/local/tmp/dir", REPLACE, ONLY(10123)));
    if (was_loaded) {
        must(rule_replace("/system/app/Foo", "/data/adb/modules/r/Foo")); must(rule_replace(arm, "/data/adb/modules/a/arm64"));
        must(rule(text("%s/a.so", arm), "/data/adb/modules/m/m.so"));
        must(rule_del("/system/app/Foo")); must(rule_del(arm)); must(rule_del(text("%s/a.so", arm)));
    }
    if (file_first) must(rule(file, "/data/adb/modules/m/m.so"));
    must(rule_replace("/system/app/Foo", "/data/adb/modules/r/Foo"));
    if (!file_first) must(rule(file, "/data/adb/modules/m/m.so"));
    expect_str("another app, the file", cat(10001, file), "file of m");
    expect_str("another app, its folder", ls(10001, arm), "m.so");
    expect_str("the uid, its own folder", ls(10123, arm), "m.so");
    drop_caches();
    expect_str("another app, the file, after memory pressure", cat(10001, file), "file of m");
    expect_ok("the rule for the uid is deleted", rule_del_for(arm, ONLY(10123)));
    expect_str("another app, the file, without the rule for the uid", cat(10001, file), "file of m");
    must(rule_del("/system/app/Foo"));
    expect_str("the stock folder with the file", ls(10001, arm), "deep.so m.so");
    must(rule_del(file));
    expect_str("no rule is left", rules(), "");
}
CASE(uid_folder_covered, "a folder for one uid, the folder above is replaced, then a file comes below") { uid_folder_covered(false, false); }
CASE(uid_folder_covered_again, "the same after a module that replaced the folder too was loaded and unloaded") { uid_folder_covered(true, false); }
CASE(uid_folder_covered_later, "a folder for one uid, a file comes below, then the folder above is replaced") { uid_folder_covered(false, true); }
CASE(uid_folder_covered_later_again, "the same after a module that replaced the folder too was loaded and unloaded") { uid_folder_covered(true, true); }

/* an app that sees the stock files has one open whose name has a rule: its path stays when the folder above is given back */
static void open_stock_file(bool as_file)
{
    const char *lib = "/system/app/Foo/lib", *so = "/system/app/Foo/lib/arm64/s.so";
    struct task_struct *old;
    struct file *f;

    boot();
    make_file(so, "stock"); make_file("/data/adb/modules/m/s.so", "file of m"); make_file("/data/adb/modules/b/Foo", "a file");
    make_dir("/data/adb/modules/r/Foo", 0755);
    must(uid_exclude(10256));
    must(rule(so, "/data/adb/modules/m/s.so"));
    if (as_file) must(rule_replace(lib, "/data/adb/modules/r/Foo"));
    must(as_file ? rule("/system/app/Foo", "/data/adb/modules/b/Foo") : rule_replace("/system/app/Foo", "/data/adb/modules/r/Foo"));
    if (as_file) must(rule_del(lib));
    old = as(10256);
    f = sys_open(so, O_RDONLY, 0);
    current = old;
    if (IS_ERR(f)) case_error("open: %s", error_name(PTR_ERR(f)));
    must(rule_del("/system/app/Foo"));
    expect_str("the path of the open stock file", file_path(f), so);
    expect_str("another app, the file of the module", cat(10001, so), "file of m");
    expect_str("the path of the open stock file, after another app was there", file_path(f), so);
    sys_close(f);
    must(rule_del(so));
    expect_str("the stock file", cat(10001, so), "stock");
}
CASE(open_stock_replace, "a stock file is open while the replaced folder above it is given back") { open_stock_file(false); }
CASE(open_stock_file, "the same with a file in the place of the folder, after a folder between them was given back") { open_stock_file(true); }

/* a filesystem in memory is mounted below a folder and has a file of a module: the file stays when the folder is replaced */
CASE(tmpfs_mounted_below, "a file on a tmpfs below a folder, the folder is replaced and given back, twice")
{
    const char *lib = "/system/app/Foo/lib", *box = "/system/app/Foo/lib/box", *so = "/system/app/Foo/lib/box/n.so";

    boot();
    make_file("/system/app/Foo/lib/stock.so", "stock"); make_dir(box, 0755);
    mount_fs(FS_TMPFS, box, 0); make_file("/system/app/Foo/lib/box/conf", "conf");
    make_file("/data/adb/modules/m/n.so", "file of m"); make_dir("/data/adb/modules/r/lib", 0755);
    must(rule(so, "/data/adb/modules/m/n.so"));
    for (int i = 0; i < 2; i++) {
        must(rule_replace(lib, "/data/adb/modules/r/lib"));
        expect_str("the replaced folder", ls(10001, lib), "box");
        expect_str("the file in it", cat(10001, so), "file of m");
        must(rule_del(lib));
        expect_str("the folder is back", ls(10001, lib), "box stock.so");
        expect_str("the tmpfs is back", ls(10001, box), "conf n.so");
        expect_str("the file on it", cat(10001, so), "file of m");
    }
    must(rule_del(so));
    expect_str("no rule is left", rules(), "");
}

/* two uids have a rule on one folder, a folder above is replaced, a file lies below: nothing is left when all rules are deleted */
static void two_uid_rules(int second)
{
    const char *foo = "/system/app/Foo", *lib = "/system/app/Foo/lib", *so = "/system/app/Foo/lib/arm64/n.so";

    boot();
    make_file("/system/app/Foo/lib/stock.so", "stock"); make_file("/system/app/Foo/lib/arm64/deep.so", "deep");
    make_dir("/data/adb/modules/r/Foo", 0755); make_file("/data/adb/modules/m/n.so", "file of m");
    make_file("/data/local/tmp/file", "file of u"); make_dir("/data/local/tmp/dir", 0755);
    must(rule_replace(foo, "/data/adb/modules/r/Foo"));
    must(rule_for(lib, "/data/local/tmp/dir", REPLACE, ONLY(10123)));
    must(rule_for(lib, second == HIDE ? NULL : second == REPLACE ? "/data/local/tmp/dir" : "/data/local/tmp/file", second, ONLY(10456)));
    must(rule(so, "/data/adb/modules/m/n.so"));
    must(rule_del_for(lib, ONLY(10123)));
    must(rule_del(foo));
    expect_str("the uid of the deleted rule, the file", cat(10123, so), "file of m");
    must(rule_del_for(lib, ONLY(10456)));
    must(rule_del(so));
    expect_str("no rule is left", rules(), "");
    expect_str("the first uid", ls(10123, lib), "arm64 stock.so");
    expect_str("the second uid", ls(10456, lib), "arm64 stock.so");
    expect_str("another app", ls(10001, lib), "arm64 stock.so");
}
CASE(two_uid_rules_file, "a folder and a file for two uids below a replaced folder, all rules go") { two_uid_rules(0); }
CASE(two_uid_rules_dir, "the same with a folder for both") { two_uid_rules(REPLACE); }
CASE(two_uid_rules_hidden, "the same, hidden for the second") { two_uid_rules(HIDE); }

/* the stock folder behind a link does not lie in the replaced folder that has the link: it stays for the others */
static void uid_folder_behind_link(bool file_first)
{
    const char *lib = "/system/app/Foo/lib", *sub = "/system/app/Foo/lib/link/sub", *so = "/system/app/Foo/lib/link/sub/n.so";

    boot();
    make_file("/system/app/Foo/lib/stock.so", "stock"); make_file("/system/other/sub/a.txt", "stock a"); make_link("/system/app/Foo/lib/link", "/system/other");
    make_dir("/data/adb/modules/r/lib", 0755); make_file("/data/adb/modules/m/n.so", "file of m"); make_dir("/data/local/tmp/dir", 0755);
    must(rule_for(sub, "/data/local/tmp/dir", REPLACE, ONLY(10123)));
    if (file_first) must(rule(so, "/data/adb/modules/m/n.so"));
    must(rule_replace(lib, "/data/adb/modules/r/lib"));
    if (!file_first) must(rule(so, "/data/adb/modules/m/n.so"));
    expect_str("the stock file", cat(10001, "/system/other/sub/a.txt"), "stock a");
    must(rule_del(lib));
    must(rule_del(so));
    must(rule_del_for(sub, ONLY(10123)));
    expect_str("no rule is left", rules(), "");
    expect_str("the stock folder", ls(10123, "/system/other/sub"), "a.txt");
}
CASE(uid_folder_behind_link, "a folder for one uid behind a link, a file in it, then the folder with the link is replaced") { uid_folder_behind_link(true); }
CASE(uid_folder_behind_link_last, "the same, the file comes last") { uid_folder_behind_link(false); }

CASE(uid_rule_after_unload, "a module that replaced a folder and one above is unloaded and leaves a file rule for one uid; the folder above is replaced again")
{
    const char *foo = "/system/app/Foo", *arm = "/system/app/Foo/lib/arm64", *so = "/system/app/Foo/lib/arm64/n.so";

    boot();
    make_file("/system/app/Foo/lib/arm64/deep.so", "deep"); make_dir("/data/adb/modules/r/Foo", 0755); make_dir("/data/adb/modules/r/arm64", 0755);
    make_file("/data/adb/modules/m/n.so", "file of m"); make_file("/data/local/tmp/file", "file of u");
    must(rule_replace(foo, "/data/adb/modules/r/Foo")); must(rule(so, "/data/adb/modules/m/n.so"));
    must(rule_replace(arm, "/data/adb/modules/r/arm64")); must(rule_for(arm, "/data/local/tmp/file", 0, ONLY(10123)));
    must(rule_del(arm)); must(rule_del(foo)); must(rule_del(so));
    must(rule_replace(foo, "/data/adb/modules/r/Foo"));
    must(rule(so, "/data/adb/modules/m/n.so"));
    expect_str("another app", cat(10001, so), "file of m");
    expect_str("the uid", cat(10123, arm), "file of u");
}

/* the folder above is replaced for everybody and has a rule for one uid of its own */
static void uid_rule_beside_replace(bool file_first)
{
    const char *lib = "/system/app/Foo/lib", *arm = "/system/app/Foo/lib/arm64", *so = "/system/app/Foo/lib/arm64/n.so";

    boot();
    make_file("/system/app/Foo/lib/stock.so", "stock"); make_file("/system/app/Foo/lib/arm64/deep.so", "deep");
    make_dir("/data/adb/modules/r/lib", 0755); make_file("/data/adb/modules/m/n.so", "file of m");
    make_file("/data/local/tmp/file", "file of u"); make_dir("/data/local/tmp/dir", 0755);
    must(rule_for(arm, "/data/local/tmp/dir", REPLACE, ONLY(10123)));
    must(rule_for(lib, "/data/local/tmp/file", 0, ONLY(10123)));
    if (file_first) must(rule(so, "/data/adb/modules/m/n.so"));
    must(rule_replace(lib, "/data/adb/modules/r/lib"));
    if (!file_first) must(rule(so, "/data/adb/modules/m/n.so"));
    expect_str("another app", cat(10001, so), "file of m");
    expect_str("another app, the folder", ls(10001, lib), "arm64");
    expect_str("the uid", cat(10123, lib), "file of u");
    must(rule_del(lib)); must(rule_del(so)); must(rule_del_for(lib, ONLY(10123))); must(rule_del_for(arm, ONLY(10123)));
    expect_str("no rule is left", rules(), "");
    expect_str("the stock folder", ls(10123, lib), "arm64 stock.so");
    expect_str("the stock folder below", ls(10001, arm), "deep.so");
}
CASE(uid_rule_beside_replace, "a folder has a rule for one uid and is replaced for everybody, then a file comes below") { uid_rule_beside_replace(false); }
CASE(uid_rule_beside_replace_later, "the same, the file comes before the folder is replaced") { uid_rule_beside_replace(true); }

CASE(uid_rule_made_covered, "a rule for one uid is made below a replaced folder with a file in it; the module is unloaded and loaded again")
{
    const char *lib = "/system/app/Foo/lib", *arm = "/system/app/Foo/lib/arm64", *so = "/system/app/Foo/lib/arm64/n.so";

    boot();
    make_file("/system/app/Foo/lib/stock.so", "stock"); make_file("/system/app/Foo/lib/arm64/deep.so", "deep");
    make_dir("/data/adb/modules/r/lib", 0755); make_file("/data/adb/modules/m/n.so", "file of m"); make_dir("/data/local/tmp/dir", 0755);
    must(rule_replace(lib, "/data/adb/modules/r/lib")); must(rule(so, "/data/adb/modules/m/n.so"));
    must(rule_for(lib, "/data/local/tmp/dir", REPLACE, ONLY(10456)));
    must(rule_for(arm, "/data/local/tmp/dir", REPLACE, ONLY(10123)));
    must(rule_del(lib)); must(rule_del(so));
    must(rule_replace(lib, "/data/adb/modules/r/lib")); must(rule(so, "/data/adb/modules/m/n.so"));
    expect_str("another app", cat(10001, so), "file of m");
    expect_str("another app, the folder", ls(10001, lib), "arm64");
    must(rule_del(lib)); must(rule_del(so)); must(rule_del_for(arm, ONLY(10123))); must(rule_del_for(lib, ONLY(10456)));
    expect_str("no rule is left", rules(), "");
    expect_str("the stock folder", ls(10001, lib), "arm64 stock.so");
    expect_str("the stock folder below", ls(10123, arm), "deep.so");
}

CASE(uid_range_file_covered, "a file for all uids but one in the place of a folder with a file of a module, then the folder above is replaced")
{
    const char *lib = "/system/app/Foo/lib", *arm = "/system/app/Foo/lib/arm64", *so = "/system/app/Foo/lib/arm64/n.so";

    boot();
    make_file("/system/app/Foo/lib/arm64/deep.so", "deep"); make_dir("/data/adb/modules/r/lib", 0755);
    make_file("/data/adb/modules/m/n.so", "file of m"); make_file("/data/local/tmp/file", "file of u");
    must(rule(so, "/data/adb/modules/m/n.so"));
    must(rule_for(arm, "/data/local/tmp/file", 0, ALL_BUT(10256, 10256)));
    must(rule_replace(lib, "/data/adb/modules/r/lib"));
    expect_str("the uid without the rule", cat(10256, so), "file of m");
    expect_str("another app", cat(10001, arm), "file of u");
}

/* lib has a rule for one uid beside the one for everybody; the one for everybody goes while rules lie below */
static void uid_beside_everybody(bool uid_first)
{
    const char *lib = "/system/app/Foo/lib", *arm = "/system/app/Foo/lib/arm64", *so = "/system/app/Foo/lib/arm64/new/n.so";

    boot();
    make_file("/system/app/Foo/lib/stock.so", "stock"); make_file("/system/app/Foo/lib/arm64/deep.so", "deep");
    make_dir("/data/adb/modules/r/lib", 0755); make_file("/data/adb/modules/r/lib/own.so", "own"); make_file("/data/adb/modules/m/n.so", "file of m"); make_dir("/data/local/tmp/dir", 0755);
    must(rule_for(lib, "/data/local/tmp/dir", REPLACE, ONLY(10123)));
    must(rule_replace(lib, "/data/adb/modules/r/lib"));
    must(rule(so, "/data/adb/modules/m/n.so"));
    if (uid_first) {
        must(rule_del_for(lib, ONLY(10123)));
        expect_str("the uid has the folder of everybody again", ls(10123, lib), ls(10001, lib));
    }
    must(rule_del(lib));
    expect_str("another app, the stock file", cat(10001, "/system/app/Foo/lib/stock.so"), "stock");
    expect_str("another app, the stock file below", cat(10001, "/system/app/Foo/lib/arm64/deep.so"), "deep");
    expect_str("another app, the file of the module", cat(10001, so), "file of m");
    if (!uid_first) must(rule_del_for(lib, ONLY(10123)));
    expect_str("the uid", ls(10123, lib), "arm64 stock.so");
    must(rule_del(so));
    expect_str("no rule is left", rules(), "");
    expect_str("the stock folder", ls(10123, arm), "deep.so");
}
CASE(uid_beside_everybody, "a replaced folder has a rule for one uid too, the one for everybody goes first") { uid_beside_everybody(false); }
CASE(uid_beside_everybody_uid_first, "the same, the one for the uid goes first") { uid_beside_everybody(true); }

/* a file of a module stands in the place of Foo: a rule for a folder below it is refused */
static void refused_below_file(int times)
{
    const char *foo = "/system/app/Foo", *arm = "/system/app/Foo/lib/arm64", *so = "/system/app/Foo/lib/arm64/n.so";

    boot();
    make_file("/system/app/Foo/lib/arm64/deep.so", "deep"); make_dir("/data/adb/modules/r/Foo", 0755);
    make_file("/data/adb/modules/b/Foo", "a file"); make_file("/data/adb/modules/m/n.so", "file of m");
    must(rule(so, "/data/adb/modules/m/n.so"));
    must(rule(foo, "/data/adb/modules/b/Foo"));
    for (int i = 0; i < times; i++) expect_error("the rule below a file", rule(arm, "/data/adb/modules/m/n.so"), ENOTDIR);
    must(rule_del(foo));
    must(rule_replace(foo, "/data/adb/modules/r/Foo"));
    expect_str("the file of the module", cat(10001, so), "file of m");
    must(rule_del(foo));
    must(rule_del(so));
    expect_str("no rule is left", rules(), "");
    expect_str("the stock folder", ls(10001, arm), "deep.so");
}
CASE(refused_below_file, "a rule below a file is refused, the folder above is replaced later: the file of another module is there") { refused_below_file(1); }
CASE(refused_below_file_twice, "the same, refused twice: no memory is lost") { refused_below_file(2); }

CASE(uid_folder_behind_link_deleted, "a folder for one uid behind a link, the folder with the link is replaced, the rule for the uid is deleted")
{
    const char *lib = "/system/app/Foo/lib", *sub = "/system/app/Foo/lib/link/sub", *so = "/system/app/Foo/lib/link/sub/n.so";

    boot();
    make_file("/system/app/Foo/lib/stock.so", "stock"); make_file("/system/other/sub/a.txt", "stock a"); make_link("/system/app/Foo/lib/link", "/system/other");
    make_dir("/data/adb/modules/r/lib", 0755); make_file("/data/adb/modules/m/n.so", "file of m"); make_dir("/data/local/tmp/dir", 0755);
    must(rule_for(sub, "/data/local/tmp/dir", REPLACE, ONLY(10123)));
    must(rule(so, "/data/adb/modules/m/n.so"));
    must(rule_replace(lib, "/data/adb/modules/r/lib"));
    rule_del_for(sub, ONLY(10123));
    expect_str("the stock file", cat(10001, "/system/other/sub/a.txt"), "stock a");
    must(rule_del(lib));
    must(rule_del_for(sub, ONLY(10123)));
    must(rule_del(so));
    expect_str("no rule is left", rules(), "");
    expect_str("the stock folder", ls(10123, "/system/other/sub"), "a.txt");
}

CASE(uid_folder_of_its_own, "a module replaces a folder, then one uid gets a new folder with a file in it: nobody else sees the folder")
{
    const char *lib = "/system/app/Foo/lib", *priv = "/system/app/Foo/lib/priv";

    boot();
    make_file("/system/app/Foo/lib/stock.so", "stock"); make_dir("/data/adb/modules/r/lib", 0755);
    make_dir("/data/local/tmp/dir", 0755); make_file("/data/local/tmp/file", "file of u");
    must(rule_replace(lib, "/data/adb/modules/r/lib"));
    must(rule_for(priv, "/data/local/tmp/dir", REPLACE, ONLY(10123)));
    must(rule_for("/system/app/Foo/lib/priv/x", "/data/local/tmp/file", 0, ONLY(10123)));
    expect_str("the uid", cat(10123, "/system/app/Foo/lib/priv/x"), "file of u");
    expect_str("another app", look(10001, priv), "ENOENT");
    expect_str("another app, the listing", ls(10001, lib), "");
    must(rule_del(lib));
    expect_str("unloaded, another app", look(10001, priv), "ENOENT");
    expect_str("unloaded, another app, the listing", ls(10001, lib), "stock.so");
}

/* all uids but one have a folder rule, uid 0 too: the driver looks for the stock folder as that one */
static void uid_range_with_root(bool range_first)
{
    const char *lib = "/system/app/Foo/lib", *arm = "/system/app/Foo/lib/arm64";
    static const int uids[] = { 10001, 10256 };

    boot();
    make_file("/system/app/Foo/lib/stock.so", "stock"); make_file("/system/app/Foo/lib/arm64/deep.so", "deep");
    make_dir("/data/adb/modules/r/lib", 0755); make_file("/data/adb/modules/m/n.so", "file of m"); make_dir("/data/local/tmp/dir", 0755);
    must(rule("/system/app/Foo/lib/arm64/n.so", "/data/adb/modules/m/n.so"));
    must(rule_for(lib, "/data/local/tmp/dir", REPLACE, ALL_BUT(10256, 10256)));
    must(rule_replace(lib, "/data/adb/modules/r/lib"));
    if (range_first) must(rule_del_for(lib, ALL_BUT(10256, 10256)));
    must(rule_del(lib));
    if (!range_first) must(rule_del_for(lib, ALL_BUT(10256, 10256)));
    for (int i = 0; i < 2; i++) {
        expect_str("the stock folder", ls(uids[i], lib), "arm64 stock.so");
        expect_str("the one below", ls(uids[i], arm), "deep.so n.so");
        expect_str("the stock file below", cat(uids[i], "/system/app/Foo/lib/arm64/deep.so"), "deep");
    }
}
CASE(uid_range_with_root, "a folder has a rule for all uids but one and is replaced for everybody; the range goes first, then the module") { uid_range_with_root(true); }
CASE(uid_range_with_root_last, "the same, the module goes first") { uid_range_with_root(false); }

CASE(uid_rule_gone_then_unload, "the rule of one uid on a replaced folder is deleted, then the folder is given back: the uid keeps the files of the other module")
{
    const char *lib = "/system/app/Foo/lib", *so = "/system/app/Foo/lib/arm64/n.so";

    boot();
    make_file("/system/app/Foo/lib/stock.so", "stock"); make_file("/system/app/Foo/lib/arm64/deep.so", "deep");
    make_dir("/data/adb/modules/r/lib", 0755); make_dir("/data/local/tmp/dir", 0755); make_file("/data/adb/modules/m/n.so", "file of m");
    must(rule_for(lib, "/data/local/tmp/dir", REPLACE, ONLY(10123)));
    must(rule_replace(lib, "/data/adb/modules/r/lib"));
    must(rule("/system/app/Foo/lib/x.so", "/data/adb/modules/m/n.so"));
    must(rule(so, "/data/adb/modules/m/n.so"));
    must(rule_del_for(lib, ONLY(10123)));
    expect_str("replaced, the uid", cat(10123, so), "file of m");
    must(rule_del(lib));
    expect_str("the uid", cat(10123, so), "file of m");
    expect_str("the uid, the folder", ls(10123, lib), "arm64 stock.so x.so");
    expect_str("another app", cat(10001, so), "file of m");
}

CASE(uid_folder_behind_link_to_tmpfs, "a folder for one uid, then the folder above gets a rule and has a link to a tmpfs in that place: the folder there stays")
{
    const char *lib = "/system/app/Foo/lib", *arm = "/system/app/Foo/lib/link/arm64";

    boot();
    make_dir("/dev", 0755); mount_fs(FS_TMPFS, "/dev", 0); make_file("/dev/box/arm64/t", "not of the module");
    make_file("/system/app/Foo/lib/link/arm64/deep.so", "deep"); make_link("/data/x/link", "/dev/box");
    make_dir("/data/local/tmp/dir", 0755); make_file("/data/adb/modules/m/n.so", "file of m");
    must(rule_for(arm, "/data/local/tmp/dir", REPLACE, ONLY(10123)));
    must(rule("/system/app/Foo/lib/link/arm64/n.so", "/data/adb/modules/m/n.so"));
    must(rule(lib, "/data/x"));
    expect_str("the folder on the tmpfs", cat(10001, "/dev/box/arm64/t"), "not of the module");
    clear_rules();
    expect_str("without rules", cat(10001, "/dev/box/arm64/t"), "not of the module");
}

/* a stock folder with a hidden name only: a file for one uid is its first file */
static void file_beside_hidden(struct who hidden_from, struct who file_for)
{
    const char *foo = "/system/app/Foo", *res = "/system/app/Foo/res", *n = "/system/app/Foo/res/n.txt";

    boot();
    make_file("/system/app/Foo/res/r.txt", "stock"); make_file("/system/app/Foo/res/s.txt", "stock");
    make_dir("/data/adb/modules/r/Foo", 0755); make_file("/data/local/tmp/file", "file of u");
    must(rule_replace(foo, "/data/adb/modules/r/Foo"));
    must(rule_for("/system/app/Foo/res/r.txt", NULL, HIDE, hidden_from));
    must(rule_del(foo));
    must(rule_replace(foo, "/data/adb/modules/r/Foo"));
    must(rule_for(n, "/data/local/tmp/file", 0, file_for));
    expect_str("the uid", cat(10456, n), "file of u");
    expect_str("the uid, the folder above", ls(10456, foo), "res");
    must(rule_del(foo));
    expect_str("unloaded, the uid", cat(10456, n), "file of u");
    expect_str("unloaded, another app", look(10001, "/system/app/Foo/res/s.txt"), look(10456, "/system/app/Foo/res/s.txt"));
    expect_str("unloaded, the stock file", cat(10001, "/system/app/Foo/res/s.txt"), "stock");
    must(rule_del_for(n, file_for)); must(rule_del_for("/system/app/Foo/res/r.txt", hidden_from));
    expect_str("no rule is left", rules(), "");
    expect_str("the stock folder", ls(10456, res), "r.txt s.txt");
}
CASE(file_beside_hidden, "a name is hidden from one uid, the module that replaced the folder above is loaded again, then another uid gets a file there") { file_beside_hidden(ONLY(10123), ONLY(10456)); }
CASE(file_beside_hidden_all, "the same, the name is hidden from everybody") { file_beside_hidden(EVERYBODY, ONLY(10456)); }
