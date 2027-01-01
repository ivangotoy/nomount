/*
 * The lists of the real nm (userspace/src/nm.c) from the real driver (kernel/src/nomount.c in the model of tests/driver):
 * nm rule list, nm module list and nm module unload, which reads the list first. Each nm runs in a process of its own, so
 * that what one deletes is there again for the next. tests/run.sh builds it and makes one row of each case.
 *
 * A page of the driver's list has room for 4068 bytes: 24 for the head of a rule, its path, and the real path with a zero
 * byte behind it (d_path() needs that one too). So a rule fits while both paths have 4043 bytes together, and one that hides
 * a path while that has 4044. The driver answers ENAMETOOLONG when the first rule that is asked for does not fit.
 *
 * NM_TOP is an empty folder of this PC; $NM_TOP/modules is the NM_MODULES_DIR that nm is built with. What nm looks at itself
 * (module.prop, the files of a module) lies there, what the driver looks at on the disk of the model, under the same names.
 */
#include "kernel.h"
#include <stdarg.h>
#include <sys/wait.h>
#include <sys/stat.h>
int fork(void); int dup2(int, int); void _exit(int); int symlink(const char *, const char *); unsigned int alarm(unsigned int);
int nm_main(int argc, char **argv);

#define ONE_PAGE_ROOM 4043 /* both paths of a rule */
#define HIDE_ROOM 4044     /* the path of a rule that hides it */

static char *top, *fonts, *other;
static bool older;            /* a driver from before the requests of more than a page */
static int answers = INT_MAX; /* the driver goes away after so many requests */

/* add_key() of nm: what it sends is copied to the user pages of the model, and the answer back */
long nm_test_syscall(long nr, ...)
{
    va_list ap;
    const char *type;
    const struct nm_key_payload *kp;
    void *from;
    size_t len, size;
    struct task_struct *was;
    long err;
    va_start(ap, nr);
    type = va_arg(ap, const char *);
    (void)va_arg(ap, const char *);
    kp = va_arg(ap, const void *);
    len = va_arg(ap, size_t);
    va_end(ap);
    errno = ENODEV;
    if (answers-- <= 0) return -1;
    errno = EINVAL;
    if (older && len == sizeof(*kp)) return -1;
    from = len == sizeof(*kp) ? (void *)(uintptr_t)kp->user_addr : *(void *const *)kp;
    size = len == sizeof(*kp) ? kp->total_size : sizeof(struct nm_payload);
    if (size > sizeof(user_area)) case_error("nm sends more than the model takes");
    memcpy(user_area, from, size);
    {
        struct nm_key_payload mine = { .user_addr = (u64)(uintptr_t)user_area, .total_size = (u32)size };
        u64 address = (u64)(uintptr_t)user_area;
        was = as(0);
        err = len == sizeof(*kp) ? sys_add_key(type, &mine, sizeof(mine)) : sys_add_key(type, &address, sizeof(address));
        current = was;
    }
    memcpy(from, user_area, size);
    errno = (int)-err;
    return -1;
}

/* ---- what the driver has, asked for with the largest request ---- */
struct row { char *path, *real; u32 flags; };
static struct row rows[4096];
static int nrows;
static void read_rows(void)
{
    u32 next = 0;
    nrows = 0;
    do {
        struct nm_key_payload kp = { .user_addr = (u64)(uintptr_t)user_area, .total_size = 1024 * 1024 };
        struct task_struct *was = as(0);
        request_begin(NM_CMD_GET_LIST);
        request->arg1 = next;
        sys_add_key("nomount", &kp, sizeof(kp));
        current = was;
        if (request->status) case_error("the driver does not list its rules: %s", error_name(request->status));
        next = request->arg1;
        for (char *p = request->buffer, *end = p + request->data_size; p < end; ) {
            struct nm_rule_hdr h;
            memcpy(&h, p, sizeof(h));
            p += sizeof(h);
            if (nrows == ARRAY_SIZE(rows)) case_error("more rules than this test takes");
            rows[nrows++] = (struct row){ text("%.*s", h.v_len, p), text("%.*s", h.r_len, p + h.v_len), h.flags };
            p += h.v_len + h.r_len;
        }
    } while (next != ~0U);
}
/* the rules as nm writes them, without those whose real path lies in the folder of one module */
static char *as_text(bool json, const char *without)
{
    size_t size = 64, n = 0;
    char *all;
    read_rows();
    for (int i = 0; i < nrows; i++) size += strlen(rows[i].path) + strlen(rows[i].real) + 100;
    all = calloc(1, size);
    if (json) n += sprintf(all + n, "[\n");
    for (int i = 0, first = 1; i < nrows; i++) {
        struct row *e = &rows[i];
        const char *kind = e->flags & HIDE ? "whiteout" : e->flags & NM_FLAG_VIRTUAL_DIR ? "virtual_dir" : NULL;
        if (without && !strncmp(e->real, without, strlen(without)) && e->real[strlen(without)] == '/') continue;
        if (e->flags & ~(HIDE | NM_FLAG_VIRTUAL_DIR)) case_error("a rule of a kind that this test does not know: %.80s", e->path);
        if (!json) n += kind ? sprintf(all + n, "%s (%s)\n", e->path, *kind == 'w' ? kind : "virtual dir") : sprintf(all + n, "%s -> %s\n", e->path, e->real);
        else n += sprintf(all + n, kind ? "%s  {\n    \"virtual\": \"%s\",\n    \"%s\": true\n  }" : "%s  {\n    \"virtual\": \"%s\",\n    \"real\": \"%s\"\n  }",
                          first ? "" : ",\n", e->path, kind ? kind : e->real);
        first = 0;
    }
    if (json) sprintf(all + n, "\n]\n");
    return all;
}

/* ---- nm ---- */
static char *slurp(const char *path)
{
    FILE *f = fopen(path, "r");
    size_t n = 0, size = 1 << 16;
    char *s = malloc(size);
    if (!f) return text("(no output)");
    for (size_t got; (got = fread(s + n, 1, size - n - 1, f)) > 0; ) if ((n += got) + 1 == size) s = realloc(s, size *= 2);
    s[n] = 0;
    fclose(f);
    return s;
}
struct answer { int status; char *out, *err, *left; };
/* one nm; left: the rules that the driver has after it. One that never ends is stopped, with the status 99 */
static struct answer nm(const char *a, const char *b, const char *c)
{
    char *argv[] = { "nm", (char *)a, (char *)b, (char *)c, NULL };
    struct answer r;
    int st;
    pid_t pid;
    fflush(stdout);
    for (int i = 0; i < 3; i++) remove(text("%s/%d", top, i));
    if (!(pid = fork())) {
        if (!freopen(text("%s/0", top), "w", stdout) || !freopen(text("%s/1", top), "w", stderr)) _exit(98);
        alarm(10);
        st = nm_main(c ? 4 : 3, argv);
        fail_alloc_at = 0;
        fflush(NULL);
        FILE *f = fopen(text("%s/2", top), "w");
        if (!f || fputs(as_text(false, NULL), f) < 0 || fclose(f)) _exit(98);
        _exit(st);
    }
    if (pid < 0) case_error("no second process");
    waitpid(pid, &st, 0);
    r = (struct answer){ WIFEXITED(st) ? WEXITSTATUS(st) : 99, slurp(text("%s/0", top)), slurp(text("%s/1", top)), slurp(text("%s/2", top)) };
    return r;
}
/* a long text is told by its length and the place where it changes */
static void same(const char *what, const char *got, const char *want)
{
    size_t at = 0;
    if (!strcmp(got, want)) return;
    if (strlen(got) < 300 && strlen(want) < 300) { expect_str(what, got, want); return; }
    while (got[at] && got[at] == want[at]) at++;
    expect_str(what, text("%zu bytes, from byte %zu on: %.80s", strlen(got), at, got + at), text("%zu bytes, from byte %zu on: %.80s", strlen(want), at, want + at));
}
static void whole_rule_lists(const char *at)
{
    for (int json = 0; json < 2; json++) {
        struct answer r = nm("rule", "list", json ? "--json" : NULL);
        const char *what = text("nm rule list%s, %s", json ? " --json" : "", at);
        expect_int(text("%s: exit", what), r.status, 0);
        same(what, r.out, as_text(json, NULL));
        same(text("%s: messages", what), r.err, "");
    }
}
static int files_of(const char *module)
{
    int n = 0;
    read_rows();
    for (int i = 0; i < nrows; i++) n += !strncmp(rows[i].real, module, strlen(module)) && rows[i].real[strlen(module)] == '/';
    return n;
}
static void whole_module_list(const char *at)
{
    int f = files_of(fonts), o = files_of(other);
    struct answer r = nm("module", "list", NULL), j = nm("module", "list", "--json");
    const char *what = text("nm module list, %s", at);
    expect_int(text("%s: exit", what), r.status, 0);
    /* in the order of the folder */
    same(what, r.out, r.out[0] == 'o' ? text("other: Other, files: %d\nfonts: Fonts, files: %d\n", o, f) : text("fonts: Fonts, files: %d\nother: Other, files: %d\n", f, o));
    same(text("%s: messages", what), r.err, "");
    expect_int(text("%s, --json: exit", what), j.status, 0);
    for (int i = 0; i < 2; i++) {
        const char *want = text("{\"modId\": \"%s\", \"realName\": \"%s\", \"disable\": false, \"skipMount\": false, \"hasInjectable\": true, \"fileCount\": %d}",
                                i ? "other" : "fonts", i ? "Other" : "Fonts", i ? o : f);
        if (!strstr(j.out, want)) expect_str(text("%s, --json", what), text("%.400s", j.out), want);
    }
}
static void whole_unload(const char *at, const char *module)
{
    struct answer r = nm("module", "unload", module);
    const char *what = text("nm module unload of the module %s, %s", strrchr(module, '/') + 1, at);
    expect_int(text("%s: exit", what), r.status, 0);
    same(text("%s: the rules that are left", what), r.left, as_text(false, module));
    same(text("%s: messages", what), r.err, "nm_unload_status=0\n");
}
static void all_whole(const char *at)
{
    whole_rule_lists(at);
    whole_module_list(at);
    whole_unload(at, other);
    whole_unload(at, fonts);
}

/* ---- the phone ---- */
/* a file on this PC, where nm walks, and on the disk of the model, where the driver looks */
static void both(const char *path, const char *content)
{
    char *p = text("%s", path);
    FILE *f;
    for (char *s = p + 1; (s = strchr(s, '/')); *s++ = '/') { *s = 0; (mkdir)(p, 0755); }
    if (!(f = fopen(p, "w")) || fputs(content, f) < 0 || fclose(f)) case_error("cannot make a file on this PC");
    make_file(path, content);
}
/* a path of exactly len bytes, below folder, with tail (5 digits) at its end */
static char *sized(const char *folder, int len, int tail)
{
    char *s = text("%s", folder);
    while (len - (int)strlen(s) - 6 > 249) s = text("%s/d%0199d", s, 0); /* never the name of a file, which is digits alone */
    if (len - (int)strlen(s) < 6) case_error("no path of %d bytes below %s", len, folder);
    return text("%s/%.*s%05d", s, len - (int)strlen(s) - 6, text("%0250d", 0), tail);
}
/* One phone in a process of its own: the model starts once in a process. Its errors are those of the case */
static void on_a_phone(void (*use)(int i), int i)
{
    int st;
    pid_t pid;
    if (wrong) return; /* what the first one shows is enough */
    fflush(stdout);
    if (!(pid = fork())) { use(i); end_of_case(); fflush(stdout); _exit(wrong); }
    if (pid < 0 || waitpid(pid, &st, 0) != pid || !WIFEXITED(st) || WEXITSTATUS(st) > 1) { fflush(stdout); _exit(2); }
    wrong |= WEXITSTATUS(st);
}
static void phone(void)
{
    top = getenv("NM_TOP");
    if (!top || *top != '/' || strlen(top) > 200) case_error("NM_TOP is no folder");
    fonts = text("%s/modules/fonts", top);
    other = text("%s/modules/other", top);
    boot();
    make_dir("/etc", 0755);
    make_dir("/usr", 0755);
    make_dir(top, 0755);
    mount_fs(FS_F2FS, top, 0);
    both(text("%s/module.prop", fonts), "id=fonts\nname=Fonts\n");
    both(text("%s/module.prop", other), "id=other\nname=Other\n");
    both(text("%s/etc/f", fonts), "x");
    both(text("%s/etc/o", other), "x");
}
static void short_rules(int n)
{
    for (int i = 0; i < n; i++) {
        const char *module = i & 1 ? other : fonts, *real = text("%s/etc/%s%d", module, i & 1 ? "o" : "f", i);
        both(real, "x");
        must(rule(text("/etc/%s%d", i & 1 ? "o" : "f", i), real));
    }
}
enum where { FIRST, MIDDLE, LAST, ANYWHERE };
/* A rule of the module fonts whose two paths have size bytes together, or one that hides a path of size bytes, at that place
 * of the driver's list. The order there is the one of a hash, so names are tried. Returns the number of the name */
static int long_rule(int size, bool hides, enum where where, int from)
{
    int real_len = hides ? 0 : size - (size > 4095 + 2000 ? 4095 : size / 2), len = size - real_len;
    char *folder = sized("/etc", len, 0);
    static const char *made = "";
    *strrchr(folder, '/') = 0;
    make_dir(folder, 0755);
    for (int i = from; i < from + 2000; i++) {
        char *path = sized("/etc", len, i), *real = hides ? NULL : sized(text("%s/etc", fonts), real_len, 0);
        int at;
        if (real && strcmp(made, real)) make_file(made = real, "long");
        must(hides ? rule_hide(path) : rule(path, real));
        if (where == ANYWHERE) return i;
        read_rows();
        for (at = 0; at < nrows && strcmp(rows[at].path, path); at++) { }
        if (at == nrows) case_error("the driver does not list a rule of %d bytes", size);
        if (where == FIRST ? !at : where == LAST ? at == nrows - 1 : at && at < nrows - 1) return i;
        must(rule_del(path));
    }
    case_error("no name found for that place of the list");
    return 0;
}
/* what the driver says to a request of one page for the begin of the list */
static int one_page(void) { return command(NM_CMD_GET_LIST, 0, 0); }

static const struct { int size; bool hides; } too_long[] = {
    { ONE_PAGE_ROOM + 1, false }, { ONE_PAGE_ROOM + 2, false }, { 6000, false }, { 2 * 4095, false }, { HIDE_ROOM + 1, true }, { 4095, true } };
static void (*ask)(const char *at);
static void too_long_phone(int i)
{
    phone();
    short_rules(6);
    long_rule(too_long[i].size, too_long[i].hides, FIRST, 0);
    if (one_page() != -ENAMETOOLONG) case_error("the driver has the first rule in a page");
    ask(text("first a rule %s %d bytes", too_long[i].hides ? "that hides a path of" : "with paths of", too_long[i].size));
}
static void each_too_long(void (*what)(const char *at))
{
    ask = what;
    for (int i = 0; i < (int)ARRAY_SIZE(too_long); i++) on_a_phone(too_long_phone, i);
}
static void unload_other(const char *at) { whole_unload(at, other); }
static void unload_own(const char *at) { whole_unload(at, fonts); }

/* ---- the first rule is too long for one page ---- */
CASE(first_rules, "nm rule list is whole when the first rule of the driver is too long for one page, as text and as JSON") { each_too_long(whole_rule_lists); }
CASE(first_modules, "nm module list counts the files of every module when the first rule of the driver is too long for one page") { each_too_long(whole_module_list); }
CASE(first_unload_other, "nm module unload takes the rules of a module when the first rule, of another module, is too long for one page") { each_too_long(unload_other); }
CASE(first_unload_own, "nm module unload takes the rules of a module when its own one is the first and too long for one page") { each_too_long(unload_own); }
CASE(many_long, "the lists and the unload are whole with more long rules than the largest request holds")
{
    phone();
    short_rules(4);
    for (int i = 0, name = 0; i < 180; i++) name = long_rule(2 * 4095 - i, false, i ? ANYWHERE : FIRST, name + 1);
    all_whole("180 long rules");
}
CASE(app_folder, "an app makes files with long paths in a folder that a module links to: the lists and the unload of every module work")
{
    char *app, *link, *name = NULL, *folder;
    phone();
    app = text("%s/app/files", top);
    link = text("%s/etc/shared", fonts);
    both(text("%s/short", app), "x");
    both(text("%s/usr/before", fonts), "x"); /* nm asks with one page until the driver has taken a rule: a short one goes first */
    for (int i = 0; i < 20; i++) both(text("%s/etc/o%d", other, i), "x");
    if (symlink(app, link)) case_error("cannot make a link on this PC");
    make_link(link, app);
    /* the folders are there in the system too, or the driver lists those that it makes, at places of their own */
    *strrchr(folder = sized("/etc/shared", 2600, 0), '/') = 0;
    make_dir(folder, 0755);
    /* the name that the driver lists first, tried with rules by hand */
    for (int i = 0; i < 20; i++) must(rule(text("/etc/o%d", i), text("%s/etc/o%d", other, i)));
    must(rule("/etc/shared/short", text("%s/short", app)));
    for (int i = 0; i < 2000 && !name; i++) {
        char *path = sized("/etc/shared", 2600, i);
        must(rule(path, text("%s/short", app)));
        read_rows();
        if (!strcmp(rows[0].path, path)) name = path;
        must(rule_del(path));
    }
    if (!name) case_error("no name found that the driver lists first");
    clear_rules();
    both(text("%s%s", app, name + strlen("/etc/shared")), "x");
    for (int i = 0; i < 2; i++) {
        char *argv[] = { "nm", "module", "load", i ? fonts : other, NULL };
        if (nm_main(4, argv)) case_error("the load of a module failed");
    }
    if (one_page() != -ENAMETOOLONG) case_error("the driver has the first rule in a page");
    for (int i = 0; i < 2; i++) {
        struct answer r = nm("module", "unload", i ? fonts : other), l = nm("rule", "list", NULL), m = nm("module", "list", NULL);
        const char *who = i ? "the module with the link" : "the module without a link";
        expect_int("nm rule list: exit", l.status, 0);
        same("nm rule list: messages", l.err, "");
        expect_int("nm rule list has the file of the app", strstr(l.out, name) != NULL, 1);
        expect_int("nm module list: exit", m.status, 0);
        expect_int("nm module list has the files of the module without a link", strstr(m.out, "other: Other, files: 21\n") != NULL, 1);
        expect_int(text("nm module unload of %s: exit", who), r.status, 0);
        expect_int(text("nm module unload of %s: a rule of it is left", who), strstr(r.left, i ? name : "/etc/o1 ") != NULL, 0);
        expect_int(text("nm module unload of %s: the rule of the other one is left", who), strstr(r.left, i ? "/etc/o1 " : name) != NULL, 1);
    }
}

/* ---- what is right today ---- */
static void limit_phone(int i)
{
    phone();
    short_rules(6);
    long_rule((i & 2 ? HIDE_ROOM : ONE_PAGE_ROOM) - (i & 1), i & 2, FIRST, 0);
    expect_int("the first page", one_page(), 0);
    expect_int("the rules in it", request->data_size >= PAGE_SIZE - 32, 1);
    all_whole(text("first a rule %s", i & 2 ? "that hides a path, near the limit" : "near the limit"));
}
CASE(limit, "the lists and the unload are whole with a first rule that is one byte shorter than a page, or fills it")
{
    for (int i = 0; i < 4; i++) on_a_phone(limit_phone, i);
}
static void not_first_phone(int i)
{
    phone();
    short_rules(6);
    long_rule(i & 2 ? 2 * 4095 : ONE_PAGE_ROOM + 1, false, i & 1 ? LAST : MIDDLE, 0);
    expect_int("the first page", one_page(), 0);
    all_whole(text("a long rule %s", i & 1 ? "at the end" : "in the middle"));
}
CASE(not_first, "the lists and the unload are whole with a rule too long for one page in the middle or at the end")
{
    for (int i = 0; i < 4; i++) on_a_phone(not_first_phone, i);
}
static void ordinary_phone(int i)
{
    static const int counts[] = { 0, 1, 2, 150 };
    phone();
    older = i & 1;
    short_rules(counts[i / 2]);
    if (!counts[i / 2]) {
        expect_str("nm rule list of an empty table", nm("rule", "list", NULL).out, "");
        expect_str("nm rule list --json of an empty table", nm("rule", "list", "--json").out, "[\n\n]\n");
    }
    all_whole(text("%d rules, %s driver", counts[i / 2], older ? "an older" : "the"));
}
CASE(ordinary, "the lists and the unload with no rule, one, two, and as many as need more than one page, from a driver of today and an older one")
{
    for (int i = 0; i < 8; i++) on_a_phone(ordinary_phone, i);
}
static void older_limit_phone(int hides)
{
    phone();
    short_rules(6);
    long_rule(hides ? HIDE_ROOM : ONE_PAGE_ROOM, hides, FIRST, 0);
    all_whole("a full page, an older driver");
}
CASE(older_limit, "an older driver with one page: the lists and the unload are whole with a first rule that fills the page")
{
    older = true;
    for (int i = 0; i < 2; i++) on_a_phone(older_limit_phone, i);
}
static void older_long_phone(int i)
{
    struct answer r;
    phone();
    short_rules(6);
    long_rule(ONE_PAGE_ROOM + 1, false, i ? LAST : FIRST, 0);
    for (int json = 0; json < 2; json++) {
        r = nm("rule", "list", json ? "--json" : NULL);
        expect_int("nm rule list: exit", r.status, 1);
        same("nm rule list: messages", r.err, "nm: the driver refused the request: errno 36\n");
        if (!i) same("nm rule list: output", r.out, json ? "[\n\n]\n" : "");
    }
    r = nm("module", "list", NULL);
    expect_int("nm module list: exit", r.status, 1);
    same("nm module list: output", r.out, "");
    same("nm module list: messages", r.err, "nm: module list: errno 36\n");
    for (int m = 0; m < 2; m++) {
        r = nm("module", "unload", m ? fonts : other);
        expect_int("nm module unload: exit", r.status, 1);
        same("nm module unload: messages", r.err, "nm: module unload: errno 36\nnm_unload_status=1\n");
        same("nm module unload: the rules that are left", r.left, as_text(false, NULL));
    }
}
CASE(older_long, "an older driver with one page: a rule that is too long for it is an error with its number as ever, and no rule goes")
{
    older = true;
    for (int i = 0; i < 2; i++) on_a_phone(older_long_phone, i);
}
static void goes_away_phone(int n)
{
    phone();
    short_rules(6);
    long_rule(6000, false, n & 1 ? MIDDLE : FIRST, 0);
    for (int ask = 0; ask < 3; ask++) {
        struct answer r;
        const char *at = text("%s %d, ask %d", n < 10 ? "requests that are answered:" : "the allocation that fails:", n < 10 ? n / 2 : (n - 8) / 2, ask);
        bool whole;
        if (n < 10) answers = n / 2; else fail_alloc_at = (n - 8) / 2;
        r = ask == 2 ? nm("module", "unload", other) : nm(ask ? "module" : "rule", "list", NULL);
        answers = INT_MAX;
        fail_alloc_at = 0;
        whole = ask == 2 ? !strcmp(r.left, as_text(false, other)) : ask ? strstr(r.out, text("other: Other, files: %d\n", files_of(other))) != NULL : !strcmp(r.out, as_text(false, NULL));
        expect_int(text("%s: exit 0 or 1", at), r.status == 0 || r.status == 1, 1);
        if (r.status == 0) expect_int(text("%s: exit 0, whole", at), whole, 1);
        else expect_int(text("%s: an error with its number", at), strstr(r.err, ": errno ") != NULL, 1);
    }
}
CASE(goes_away, "a driver that goes away between two requests, or has no memory for one: a list or an unload that is not whole is an error")
{
    for (int i = 0; i < 16; i++) on_a_phone(goes_away_phone, i);
}
