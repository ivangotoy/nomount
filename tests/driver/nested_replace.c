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
