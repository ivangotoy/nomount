/*
 * What the filesystem of the real file or folder decides behind a rule: whether a file can be mapped (incfs, FUSE,
 * tmpfs and overlayfs refuse pages to a file that is not their own), whether O_DIRECT can be switched on, and where a
 * listing goes on after rewinddir and seekdir (overlayfs keeps a place of its own). backing_<line>.c run the same cases
 * on other kernel lines: who allows O_DIRECT, how tmpfs lists and which of the two mmap calls is used differ there.
 */
#include "kernel.h"

static struct file *opened(const char *path, unsigned int flags)
{
    struct file *f = sys_open(path, flags, 0);
    if (IS_ERR(f)) case_error("open %s: %s", path, error_name(PTR_ERR(f)));
    return f;
}
/* closes the last open file: a real file that the driver opened and never gave back would stay */
static void close_last(struct file *f)
{
    sys_close(f);
    settle();
    for (f = open_files; f; f = f->next_open) expect_str("a file stays open behind the last close", dentry_path(f->f_path.dentry), "none");
}
static const char *kind_name(int kind) { return fs_types[kind].name; }

/* ---- real folders ---- */
enum { MERGED, ONE_LAYER }; /* the two kinds of folder on overlayfs */
static const char *folder_name(int kind) { return kind == MERGED ? "merged overlayfs" : "overlayfs of one layer"; }
#define NAMES ". .. a b c sub"      /* what /real/dir has */
#define SUB ". .. in1 in2"          /* what /real/dir/sub has */
#define WITH_RULES ". .. a c new1 new2 sub" /* /real/dir with the rules of folder_rules() */

static void make_real_folder(int kind)
{
    const char *up = kind == MERGED ? "/data/up" : "/data/low";
    make_file("/data/low/dir/a", "a");
    make_file("/data/low/dir/sub/in1", "in1");
    if (kind == MERGED) {
        make_file("/data/low/dir/gone", "hidden by the upper layer");
        make_whiteout("/data/up/dir/gone");
    }
    make_file(text("%s/dir/b", up), "b");
    make_file(text("%s/dir/c", up), "c");
    make_file(text("%s/dir/sub/in2", up), "in2");
    make_dir("/data/low/empty", 0755);
    make_dir(text("%s/empty", up), 0755);
    mount_overlay("/real", kind == MERGED ? "/data/up" : NULL, "/data/low");
    make_file("/data/mod/new1", "new1");
    make_file("/data/mod/new2", "new2");
}
/* two injected names and a hidden one */
static void folder_rules(const char *path)
{
    must(rule(text("%s/new1", path), "/data/mod/new1"));
    must(rule(text("%s/new2", path), "/data/mod/new2"));
    must(rule_hide(text("%s/b", path)));
}

/* the names from the position of @f to the end of the folder, sorted, each as often as it comes, with "." and ".." */
static const char *names(struct file *f, size_t size)
{
    static char *all[256];
    char *buf = malloc(size);
    size_t n = 0;
    long got;
    while ((got = sys_getdents(f, buf, size)) > 0)
        for (long at = 0; at < got; at += ((struct dirent64 *)(buf + at))->d_reclen) {
            if (n == ARRAY_SIZE(all)) fatal("the listing never ends");
            all[n++] = strdup(((struct dirent64 *)(buf + at))->d_name);
        }
    free(buf);
    return got < 0 ? error_name(got) : sorted(all, n, " ");
}
/* one name, "" at the end; @behind is the position that comes with it, as telldir() gives it */
static loff_t behind;
static const char *next_name(struct file *f)
{
    static int calls; /* a case makes some hundred at most */
    char buf[40] __aligned(8);
    long got = sys_getdents(f, buf, sizeof(buf));
    if (++calls > 5000) fatal("the listing never ends");
    if (got > 0) behind = ((struct dirent64 *)buf)->d_off;
    return got < 0 ? error_name(got) : got ? text("%s", ((struct dirent64 *)buf)->d_name) : "";
}
static void rewind_it(struct file *f) { expect_int("rewinddir", sys_lseek(f, 0, SEEK_SET), 0); }

static void list_again(const char *what, const char *path, const char *want)
{
    static const size_t sizes[] = { 32, 72, 4096 };
    for (int s = 0; s < (int)ARRAY_SIZE(sizes); s++) {
        struct file *f = opened(path, O_RDONLY | O_DIRECTORY);
        rewind_it(f);
        expect_str(text("%s, buffers of %zu, the first listing", what, sizes[s]), names(f, sizes[s]), want);
        expect_str(text("%s, at the end", what), names(f, sizes[s]), "");
        for (int round = 0; round < 2; round++) {
            rewind_it(f);
            expect_str(text("%s, buffers of %zu, after rewinddir", what, sizes[s]), names(f, sizes[s]), want);
        }
        close_last(f);
    }
}
static void list_folders_again(int kind)
{
    boot();
    make_real_folder(kind);
    must(rule("/system/etc/dir", "/real/dir"));
    folder_rules("/system/etc/dir");
    list_again(folder_name(kind), "/system/etc/dir", WITH_RULES);
}
CASE(rewind_merged, "rewinddir: a redirected folder on a merged overlayfs is listed again in full, with injected and without hidden names") { list_folders_again(MERGED); }
CASE(rewind_layer, "rewinddir: a redirected folder on an overlayfs of one layer is listed again in full, with injected and without hidden names") { list_folders_again(ONE_LAYER); }
static void list_plain_again(int kind)
{
    boot();
    make_real_folder(kind);
    must(rule("/system/etc/dir", "/real/dir"));
    must(rule("/system/etc/empty", "/real/empty"));
    list_again(folder_name(kind), "/system/etc/dir", NAMES);
    list_again(text("%s, an empty folder", folder_name(kind)), "/system/etc/empty", ". ..");
}
CASE(rewind_plain_merged, "rewinddir: a redirected folder on a merged overlayfs without a rule inside, also an empty one, is listed again in full") { list_plain_again(MERGED); }
CASE(rewind_plain_layer, "rewinddir: a redirected folder on an overlayfs of one layer without a rule inside, also an empty one, is listed again in full") { list_plain_again(ONE_LAYER); }
static void list_subfolder_again(int kind)
{
    boot();
    make_real_folder(kind);
    must(rule("/system/etc/dir", "/real/dir"));
    list_again(text("%s, a subfolder", folder_name(kind)), "/system/etc/dir/sub", SUB);
}
CASE(rewind_sub_merged, "rewinddir: a subfolder of a redirected folder on a merged overlayfs is listed again in full") { list_subfolder_again(MERGED); }
CASE(rewind_sub_layer, "rewinddir: a subfolder of a redirected folder on an overlayfs of one layer is listed again in full") { list_subfolder_again(ONE_LAYER); }

/* rewinddir behind each name: in the real names, between them and the injected ones, in those, at the end */
static void stop_and_rewind(int kind, bool compat)
{
    boot();
    make_real_folder(kind);
    must(rule("/system/etc/dir", "/real/dir"));
    folder_rules("/system/etc/dir");
    current->compat = compat;
    for (int stop = 0; stop <= 7; stop++) {
        struct file *f = opened("/system/etc/dir", O_RDONLY | O_DIRECTORY);
        for (int i = 0; i < stop; i++) if (!*next_name(f)) case_error("only %d names", i);
        rewind_it(f);
        expect_str(text("%s, rewinddir behind %d names", folder_name(kind), stop), names(f, 4096), WITH_RULES);
        close_last(f);
    }
    current->compat = false;
}
CASE(rewind_middle, "rewinddir in the middle of a listing: a redirected folder on overlayfs is listed in full")
{
    stop_and_rewind(MERGED, false);
}
CASE(rewind_middle_layer, "rewinddir in the middle of a listing: a redirected folder on an overlayfs of one layer is listed in full")
{
    stop_and_rewind(ONE_LAYER, false);
}
CASE(rewind_compat, "rewinddir by a 32-bit program: a redirected folder on overlayfs is listed again in full") { stop_and_rewind(MERGED, true); }

CASE(rewind_rules_change, "rewinddir: a redirected folder on overlayfs shows the rules that were added and deleted since the first listing")
{
    struct file *f;
    boot();
    make_real_folder(MERGED);
    must(rule("/system/etc/dir", "/real/dir"));
    f = opened("/system/etc/dir", O_RDONLY | O_DIRECTORY);
    expect_str("no rule inside", names(f, 4096), NAMES);
    folder_rules("/system/etc/dir");
    rewind_it(f);
    expect_str("rules added", names(f, 4096), WITH_RULES);
    must(rule_del("/system/etc/dir/b"));
    must(rule_del("/system/etc/dir/new1"));
    rewind_it(f);
    expect_str("some of them deleted", names(f, 4096), ". .. a b c new2 sub");
    must(rule_del("/system/etc/dir/new2"));
    rewind_it(f);
    expect_str("all of them deleted", names(f, 4096), NAMES);
    close_last(f);
}

struct lister { struct file *f; const char *came; };
static void list_opened(void *arg) { struct lister *l = arg; l->came = names(l->f, 4096); }
CASE(rewind_two, "rewinddir by one process while another lists the same redirected folder on overlayfs: each gets every name")
{
    struct lister one, two = { 0 };
    struct flow *flow;
    boot();
    make_real_folder(MERGED);
    must(rule("/system/etc/dir", "/real/dir"));
    folder_rules("/system/etc/dir");
    one.f = opened("/system/etc/dir", O_RDONLY | O_DIRECTORY);
    two.f = opened("/system/etc/dir", O_RDONLY | O_DIRECTORY);
    expect_str("the one, first listing", names(one.f, 4096), WITH_RULES);
    flow = start_until("readdir", 10001, list_opened, &two); /* in the real folder, with its locks */
    rewind_it(one.f);
    expect_str("the one, after rewinddir", names(one.f, 4096), WITH_RULES);
    finish(flow);
    expect_str("the other", two.came, WITH_RULES);
    sys_close(one.f);
    close_last(two.f);
}
CASE(rewind_own_position, "rewinddir after seekdir to an injected name: a redirected folder on overlayfs is listed in full")
{
    static const int kinds[] = { MERGED, ONE_LAYER };
    boot();
    make_real_folder(MERGED);
    make_file("/data/single/dir/x", "x");
    make_file("/data/single/dir/y", "y");
    mount_overlay("/single", NULL, "/data/single");
    must(rule("/system/etc/dir", "/real/dir"));
    folder_rules("/system/etc/dir");
    must(rule("/system/etc/one", "/single/dir"));
    must(rule("/system/etc/one/new1", "/data/mod/new1"));
    for (int k = 0; k < 2; k++) {
        struct file *f = opened(k ? "/system/etc/one" : "/system/etc/dir", O_RDONLY | O_DIRECTORY);
        const char *want = k ? ". .. new1 x y" : WITH_RULES, *name;
        loff_t at = 0, injected = -1;
        while (*(name = next_name(f))) {
            if (injected < 0 && !strncmp(name, "new", 3)) injected = at;
            at = sys_lseek(f, 0, SEEK_CUR);
        }
        if (injected < 0) case_error("no injected name came");
        expect_int("seekdir", sys_lseek(f, injected, SEEK_SET), injected);
        expect_str("the injected name", text("%.3s", next_name(f)), "new");
        rewind_it(f);
        expect_str(text("%s, the listing", folder_name(kinds[k])), names(f, 4096), want);
        close_last(f);
    }
}

/* ---- listings that stay as they are ---- */
CASE(rewind_other_kinds, "rewinddir: a redirected folder on every other filesystem, and a subfolder of it, is listed again in full")
{
    static const int kinds[] = { FS_EXT4, FS_F2FS, FS_EROFS, FS_SQUASHFS, FS_TMPFS, FS_FUSE };
    boot();
    make_file("/data/mod/new1", "new1");
    make_file("/data/mod/new2", "new2");
    for (int k = 0; k < (int)ARRAY_SIZE(kinds); k++) {
        const char *disk = text("/disk%d", k), *path = text("/system/etc/dir%d", k);
        static const char *const files[] = { "a", "b", "c", "sub/in1", "sub/in2" };
        mount_fs(kinds[k], disk, 0);
        for (int i = 0; i < (int)ARRAY_SIZE(files); i++) make_file(text("%s/dir/%s", disk, files[i]), "x");
        must(rule(path, text("%s/dir", disk)));
        list_again(text("%s without a rule inside", kind_name(kinds[k])), path, NAMES);
        folder_rules(path);
        list_again(kind_name(kinds[k]), path, WITH_RULES);
        list_again(text("%s, a subfolder", kind_name(kinds[k])), text("%s/sub", path), SUB);
        current->compat = true;
        list_again(text("%s, a 32-bit program", kind_name(kinds[k])), path, WITH_RULES);
        current->compat = false;
    }
}
CASE(rewind_no_real, "rewinddir: a folder that only rules made, and an opaque one over a folder on overlayfs, are listed again in full")
{
    boot();
    make_real_folder(MERGED);
    must(rule("/system/etc/made/new1", "/data/mod/new1"));
    must(rule("/system/etc/made/new2", "/data/mod/new2"));
    must(rule_replace("/system/etc/opaque", "/real/dir"));
    must(rule("/system/etc/opaque/new1", "/data/mod/new1"));
    list_again("made by rules", "/system/etc/made", ". .. new1 new2");
    list_again("opaque", "/system/etc/opaque", ". .. new1");
}

/* reads a listing name by name with a telldir in front of each, then goes back to each position, the last one first.
 * @injected_only: to those of the injected names. The place that lseek() tells is the same one, but on a stock folder on an
 * overlayfs of one layer (@no_lseek) */
static void seek_back(const char *what, const char *path, const char *want, bool injected_only, bool no_lseek)
{
    struct file *f = opened(path, O_RDONLY | O_DIRECTORY);
    static char *came[64];
    loff_t at[64];
    const char *name;
    int n = 0, injected = 0;
    behind = 0;
    for (;; n++) {
        if (n == 64) fatal("the listing never ends");
        at[n] = behind;
        if (!no_lseek) expect_int(text("%s, telldir", what), sys_lseek(f, 0, SEEK_CUR), at[n]);
        if (!*(name = next_name(f))) break;
        came[n] = strdup(name);
        if (!strncmp(name, "new", 3)) injected++;
    }
    expect_str(text("%s, name by name", what), sorted(memcpy(calloc(64, sizeof(char *)), came, sizeof(came)), n, " "), want);
    /* the injected names stand behind the real ones */
    for (int i = n - 1; i >= (injected_only ? n - injected : 0); i--) {
        expect_int(text("%s, seekdir to %s", what, came[i]), sys_lseek(f, at[i], SEEK_SET), at[i]);
        if (!no_lseek) expect_int(text("%s, telldir behind it", what), sys_lseek(f, 0, SEEK_CUR), at[i]);
        for (int k = i; k < n; k++) expect_str(text("%s, name %d after seekdir to %d", what, k, i), next_name(f), came[k]);
        expect_str(text("%s, the end after seekdir to %d", what, i), next_name(f), "");
    }
    sys_close(f);
}
CASE(seek_injected, "telldir and seekdir: every position of an injected name is taken and goes on there, whatever the real folder lies on")
{
    static const int kinds[] = { FS_EXT4, FS_F2FS, FS_EROFS, FS_TMPFS, FS_FUSE };
    boot();
    make_real_folder(MERGED);
    make_file("/data/single/dir/x", "x");
    mount_overlay("/single", NULL, "/data/single");
    must(rule("/system/etc/dir", "/real/dir"));
    folder_rules("/system/etc/dir");
    must(rule("/system/etc/one", "/single/dir"));
    must(rule("/system/etc/one/new1", "/data/mod/new1"));
    must(rule("/system/etc/made/new1", "/data/mod/new1"));
    for (int compat = 0; compat < 2; compat++) {
        current->compat = compat;
        seek_back("merged overlayfs", "/system/etc/dir", WITH_RULES, true, false);
        seek_back("overlayfs of one layer", "/system/etc/one", ". .. new1 x", true, false);
        seek_back("no real folder", "/system/etc/made", ". .. new1", true, false);
        current->compat = false;
    }
    for (int k = 0; k < (int)ARRAY_SIZE(kinds); k++) {
        const char *path = text("/system/etc/dir%d", k);
        mount_fs(kinds[k], text("/disk%d", k), 0);
        make_file(text("/disk%d/dir/a", k), "a");
        make_file(text("/disk%d/dir/b", k), "b");
        must(rule(path, text("/disk%d/dir", k)));
        folder_rules(path);
        seek_back(kind_name(kinds[k]), path, ". .. a new1 new2", true, false);
    }
}
/* @path has the injected names new1 and new2. The place in front of the second one that comes is a position of the driver's
 * own; in front of the first one stands the end of the real folder */
static void seek_behind_rewind(const char *what, const char *path)
{
    struct file *f = opened(path, O_RDONLY | O_DIRECTORY);
    const char *name, *second = "";
    loff_t at = 0;
    int injected = 0;
    behind = 0;
    for (loff_t here = 0; *(name = next_name(f)); here = behind)
        if (!strncmp(name, "new", 3) && ++injected == 2) { at = here; second = name; }
    if (injected != 2) case_error("%d injected names", injected);
    for (int read = 0; read < 3; read++) { /* so many names of the new listing before the seekdir */
        rewind_it(f);
        for (int i = 0; i < read; i++) next_name(f);
        expect_int(text("%s, seekdir behind rewinddir and %d names", what, read), sys_lseek(f, at, SEEK_SET), at);
        expect_str(text("%s, the names after it", what), names(f, 4096), second);
    }
    close_last(f);
}
CASE(seek_after_rewind, "telldir, rewinddir, seekdir: a position among the injected names from before the rewinddir is taken and goes on there")
{
    static const int kinds[] = { FS_EXT4, FS_F2FS, FS_FUSE };
    boot();
    make_real_folder(MERGED);
    make_file("/data/single/dir/x", "x");
    mount_overlay("/single", NULL, "/data/single");
    must(rule("/system/etc/dir", "/real/dir"));
    folder_rules("/system/etc/dir");
    must(rule("/system/etc/one", "/single/dir"));
    must(rule("/system/etc/one/new1", "/data/mod/new1"));
    must(rule("/system/etc/one/new2", "/data/mod/new2"));
    must(rule("/system/etc/made/new1", "/data/mod/new1"));
    must(rule("/system/etc/made/new2", "/data/mod/new2"));
    for (int k = 0; k < (int)ARRAY_SIZE(kinds); k++) {
        mount_fs(kinds[k], text("/disk%d", k), 0);
        make_file(text("/disk%d/dir/a", k), "a");
        make_file(text("/disk%d/dir/b", k), "b");
        must(rule(text("/system/etc/dir%d", k), text("/disk%d/dir", k)));
        folder_rules(text("/system/etc/dir%d", k));
    }
    for (int compat = 0; compat < 2; compat++) {
        current->compat = compat;
        seek_behind_rewind("merged overlayfs", "/system/etc/dir");
        seek_behind_rewind("overlayfs of one layer", "/system/etc/one");
        seek_behind_rewind("no real folder", "/system/etc/made");
        for (int k = 0; k < (int)ARRAY_SIZE(kinds); k++) seek_behind_rewind(kind_name(kinds[k]), text("/system/etc/dir%d", k));
        current->compat = false;
    }
}
CASE(seek_real, "telldir and seekdir: every position of a real name goes on there, where the real folder is found by it")
{
    /* a tmpfs before 6.6 and overlayfs keep a place of their own beside the position */
    static const int kinds[] = { FS_EXT4, FS_F2FS, FS_EROFS, FS_FUSE, FS_TMPFS };
    boot();
    make_file("/data/mod/new1", "new1");
    make_file("/data/mod/new2", "new2");
    for (int k = 0; k < (int)ARRAY_SIZE(kinds) - !FROM(6, 6); k++) {
        const char *path = text("/system/etc/dir%d", k);
        mount_fs(kinds[k], text("/disk%d", k), 0);
        for (int i = 0; i < 5; i++) make_file(text("/disk%d/dir/file%d", k, i), "x");
        must(rule(path, text("/disk%d/dir", k)));
        seek_back(kind_name(kinds[k]), path, ". .. file0 file1 file2 file3 file4", false, false);
        must(rule(text("%s/new1", path), "/data/mod/new1"));
        must(rule_hide(text("%s/file2", path)));
        seek_back(text("%s with rules inside", kind_name(kinds[k])), path, ". .. file0 file1 file3 file4 new1", false, false);
    }
}
/* @all without the word @name, which stands in it once */
static const char *without(const char *all, const char *name)
{
    const char *at = all;
    size_t n = strlen(name);
    while (strncmp(at, name, n) || (at[n] && at[n] != ' ')) { at = strchr(at, ' '); if (!at) return text("%s is not in %s", name, all); at++; }
    return text("%.*s%s", (int)(at - all), all, at[n] ? at + n + 1 : "");
}
CASE(seek_refused, "lseek to a negative position and a buffer too small for a name are refused, the listing goes on where it was")
{
    static const char *const paths[] = { "/system/etc/dir", "/system/etc/made" };
    char buf[24] __aligned(8);
    boot();
    make_real_folder(MERGED);
    must(rule("/system/etc/dir", "/real/dir"));
    folder_rules("/system/etc/dir");
    must(rule("/system/etc/made/new1", "/data/mod/new1"));
    must(rule("/system/etc/made/new2", "/data/mod/new2"));
    for (int i = 0; i < 2; i++) {
        struct file *f = opened(paths[i], O_RDONLY | O_DIRECTORY);
        expect_error("a buffer one byte too small", sys_getdents(f, buf, 23), EINVAL);
        expect_int("a buffer for one name", sys_getdents(f, buf, 24), 24);
        expect_error("lseek", sys_lseek(f, -1, SEEK_SET), EINVAL);
        expect_error("lseek back over the start", sys_lseek(f, -1000 - sys_lseek(f, 0, SEEK_CUR), SEEK_CUR), EINVAL);
        expect_str("the rest", names(f, 4096), without(i ? ". .. new1 new2" : WITH_RULES, ((struct dirent64 *)buf)->d_name));
        sys_close(f);
    }
}
static void use_stock_overlay(int kind)
{
    struct task_struct *was;
    boot();
    make_real_folder(kind);
    list_again("without a rule", "/real/dir", NAMES);
    must(uid_exclude(10001));
    folder_rules("/real/dir");
    list_again("with rules", "/real/dir", WITH_RULES);
    list_again("a folder without a rule", "/real/dir/sub", SUB);
    seek_back("with rules", "/real/dir", WITH_RULES, false, kind == ONE_LAYER);
    was = as(10001);
    list_again("an excluded uid", "/real/dir", NAMES);
    seek_back("an excluded uid", "/real/dir", NAMES, false, kind == ONE_LAYER);
    current = was;
}
CASE(stock_merged, "a stock folder on a merged overlayfs with injected and hidden names: listing, rewinddir and seekdir, the stock listing for an excluded uid") { use_stock_overlay(MERGED); }
CASE(stock_layer, "a stock folder on an overlayfs of one layer with injected and hidden names: listing, rewinddir and seekdir, the stock listing for an excluded uid") { use_stock_overlay(ONE_LAYER); }
CASE(listing_left, "a process ends in the middle of a listing of a folder on overlayfs: the driver unloads, and lists in full when it is loaded again")
{
    for (int round = 0; round < 2; round++) {
        struct file *f;
        if (!round) { boot(); make_real_folder(MERGED); }
        else must(load());
        must(rule("/system/etc/dir", "/real/dir"));
        folder_rules("/system/etc/dir");
        expect_str("the listing", ls(10001, "/system/etc/dir"), "a c new1 new2 sub");
        f = opened("/system/etc/dir", O_RDONLY | O_DIRECTORY);
        for (int i = 0; i < 3 + 3 * round; i++) next_name(f);
        expect_error("unload while it is open", unload(), EAGAIN);
        sys_close(f);
        expect_ok("unload", unload());
        settle();
        expect_str("the stock folder", ls(10001, "/system/etc"), "hosts passwd");
    }
}
CASE(listing_rule_deleted, "a rule in a folder on overlayfs is deleted while another process lists it: no real name is lost or comes twice")
{
    struct lister l = { 0 };
    struct flow *flow;
    boot();
    make_real_folder(MERGED);
    must(rule("/system/etc/dir", "/real/dir"));
    folder_rules("/system/etc/dir");
    l.f = opened("/system/etc/dir", O_RDONLY | O_DIRECTORY);
    flow = start_until("readdir", 10001, list_opened, &l);
    expect_int("delete a rule inside", rule_del("/system/etc/dir/new1"), 0);
    finish(flow);
    if (strcmp(l.came, WITH_RULES)) expect_str("the listing", l.came, ". .. a c new2 sub");
    expect_int("delete the rule of the folder", rule_del("/system/etc/dir"), 0);
    sys_lseek(l.f, 0, SEEK_SET);
    names(l.f, 4096);
    close_last(l.f);
}

/* ---- mappings ---- */
/* "ok" and the text of the mapping, or the error */
static const char *map_with(struct file *f, bool shared)
{
    char buf[32] = "";
    struct vm_area_struct *vma = sys_mmap(f, shared, false);
    if (IS_ERR(vma)) return error_name(PTR_ERR(vma));
    read_mapping(vma, buf, sizeof(buf) - 1, 0);
    sys_munmap(vma);
    return text("%s", buf);
}
static const char *map_file(uid_t uid, const char *path, bool shared)
{
    struct task_struct *was = as(uid);
    struct file *f = opened(path, O_RDONLY);
    const char *out = map_with(f, shared);
    sys_close(f);
    current = was;
    return out;
}
static void make_incfs(void)
{
    mount_fs(FS_INCFS, "/data/app", 0);
    make_file("/data/app/pkg/base.apk", "an app installed in steps");
    make_file("/data/app/pkg/lib/x.so", "its library");
}
CASE(incfs_map, "mmap of a redirected file whose real file lies on incfs is refused with ENODEV, private and shared")
{
    boot();
    make_incfs();
    must(rule("/system/app/Clock/Clock.apk", "/data/app/pkg/base.apk"));
    must(rule("/system/etc/base.apk", "/data/app/pkg/base.apk"));
    expect_str("in the place of a stock file, private", map_file(10001, "/system/app/Clock/Clock.apk", false), "ENODEV");
    expect_str("in the place of a stock file, shared", map_file(10001, "/system/app/Clock/Clock.apk", true), "ENODEV");
    expect_str("an injected file, private", map_file(10001, "/system/etc/base.apk", false), "ENODEV");
    expect_str("an injected file, shared", map_file(10001, "/system/etc/base.apk", true), "ENODEV");
}
CASE(incfs_map_folder, "mmap of a file in a redirected folder on incfs is refused with ENODEV, also below a subfolder")
{
    boot();
    make_incfs();
    must(rule("/system/app/New", "/data/app/pkg"));
    expect_str("a file", map_file(10001, "/system/app/New/base.apk", false), "ENODEV");
    expect_str("a file in a subfolder", map_file(10001, "/system/app/New/lib/x.so", false), "ENODEV");
}
CASE(incfs_map_change, "a rule changes from a file on f2fs to one on incfs and back: the open mapping stays readable, a new one is as its real file allows")
{
    struct file *f;
    struct vm_area_struct *vma;
    char buf[32] = "";
    boot();
    make_incfs();
    make_file("/data/mod/apk", "a file on f2fs");
    must(rule("/system/etc/apk", "/data/mod/apk"));
    f = opened("/system/etc/apk", O_RDONLY);
    vma = sys_mmap(f, false, false);
    must(IS_ERR(vma) ? PTR_ERR(vma) : 0);
    must(rule("/system/etc/apk", "/data/app/pkg/base.apk"));
    expect_str("the new file", cat(10001, "/system/etc/apk"), "an app installed in steps");
    expect_str("its mapping", map_file(10001, "/system/etc/apk", false), "ENODEV");
    expect_int("the old mapping", read_mapping(vma, buf, 14, 0), 14);
    expect_str("its text", buf, "a file on f2fs");
    sys_munmap(vma);
    sys_close(f);
    must(rule("/system/etc/apk", "/data/mod/apk"));
    expect_str("the first file again", map_file(10001, "/system/etc/apk", false), "a file on f2fs");
}
CASE(incfs_read, "a redirected file on incfs: read, pread, lseek, splice, stat and listing show the real file")
{
    static struct pipe_inode_info pipe;
    struct file *f;
    struct kstat st;
    char buf[32] = "";
    loff_t pos = 3;
    boot();
    make_incfs();
    must(rule("/system/etc/base.apk", "/data/app/pkg/base.apk"));
    must(rule("/system/app/New", "/data/app/pkg"));
    expect_str("read", cat(10001, "/system/etc/base.apk"), "an app installed in steps");
    expect_str("read in a redirected folder", cat(10001, "/system/app/New/lib/x.so"), "its library");
    expect_str("listing", ls(10001, "/system/app/New"), "base.apk lib");
    must(sys_stat("/system/etc/base.apk", &st));
    expect_int("size", st.size, 25);
    f = opened("/system/etc/base.apk", O_RDONLY);
    expect_int("pread", sys_pread(f, buf, 3, &pos), 3);
    expect_str("its text", buf, "app");
    expect_int("lseek to the end", sys_lseek(f, -5, SEEK_END), 20);
    expect_int("splice", sys_splice_read(f, &pipe, 100), 5);
    expect_str("its text", text("%.5s", pipe.data), "steps");
    expect_str("path of the open file", file_path(f), "/system/etc/base.apk");
    sys_close(f);
}
CASE(incfs_stock, "a file on incfs is mapped as ever without a rule and by an excluded uid, and a file on f2fs injected beside it can be mapped")
{
    boot();
    make_incfs();
    make_file("/data/mod/base.apk", "a file on f2fs");
    expect_str("no rule", map_file(10001, "/data/app/pkg/base.apk", false), "an app installed in steps");
    must(rule("/data/app/pkg/base.apk", "/data/mod/base.apk"));
    must(rule("/data/app/pkg/more.apk", "/data/mod/base.apk"));
    must(uid_exclude(10001));
    expect_str("an excluded uid", map_file(10001, "/data/app/pkg/base.apk", false), "an app installed in steps");
    expect_str("another uid", map_file(10002, "/data/app/pkg/base.apk", false), "a file on f2fs");
    expect_str("another uid, shared", map_file(10002, "/data/app/pkg/more.apk", true), "a file on f2fs");
    expect_str("a file without a rule", map_file(10002, "/data/app/pkg/lib/x.so", false), "its library");
}
CASE(map_kinds, "mmap of a redirected file: readable on ext4, f2fs, erofs and squashfs, ENODEV on FUSE, tmpfs and overlayfs; never writable when shared")
{
    static const int kinds[] = { FS_EXT4, FS_F2FS, FS_EROFS, FS_SQUASHFS, FS_FUSE, FS_TMPFS };
    struct file *f;
    boot();
    make_real_folder(ONE_LAYER);
    must(rule("/system/etc/overlay", "/real/dir/a"));
    expect_str("overlayfs", map_file(10001, "/system/etc/overlay", false), "ENODEV");
    expect_str("overlayfs, shared", map_file(10001, "/system/etc/overlay", true), "ENODEV");
    expect_str("overlayfs, read", cat(10001, "/system/etc/overlay"), "a");
    for (int k = 0; k < (int)ARRAY_SIZE(kinds); k++) {
        const char *path = text("/system/etc/file%d", k), *want = k < 4 ? "real text" : "ENODEV";
        mount_fs(kinds[k], text("/disk%d", k), 0);
        make_file(text("/disk%d/file", k), "real text");
        must(rule(path, text("/disk%d/file", k)));
        expect_str(text("%s, private", kind_name(kinds[k])), map_file(10001, path, false), want);
        expect_str(text("%s, shared", kind_name(kinds[k])), map_file(10001, path, true), want);
        expect_str(text("%s, read", kind_name(kinds[k])), cat(10001, path), "real text");
    }
    make_file("/data/mod/new", "real text");
    mount_fs(FS_EXT4, "/disk", 0);
    must(rule("/disk/new", "/data/mod/new"));
    f = opened("/disk/new", O_RDWR);
    expect_error("shared and writable", PTR_ERR_OR_ZERO(sys_mmap(f, true, true)), EACCES);
    expect_str("shared, opened for writing", map_with(f, true), "real text");
    sys_close(f);
}

CASE(map_other, "mmap of a redirected file on a filesystem that the driver does not know by name (vfat): readable, also in a redirected folder")
{
    boot();
    mount_fs(FS_VFAT, "/disk", 0);
    make_file("/disk/dir/file", "real text");
    must(rule("/system/etc/hosts", "/disk/dir/file"));
    must(rule("/system/etc/new", "/disk/dir/file"));
    must(rule("/system/etc/dir", "/disk/dir"));
    expect_str("in the place of a stock file", map_file(10001, "/system/etc/hosts", false), "real text");
    expect_str("an injected file", map_file(10001, "/system/etc/new", false), "real text");
    expect_str("an injected file, shared", map_file(10001, "/system/etc/new", true), "real text");
    expect_str("in a redirected folder", map_file(10001, "/system/etc/dir/file", false), "real text");
}

/* ---- O_DIRECT ---- */
static char sector[2048] __aligned(512);
#define SIZE 1000 /* one sector and a part of the next one */
static const char *long_text(void)
{
    static char s[SIZE + 1];
    for (int i = 0; i < SIZE; i++) s[i] = 'a' + i % 23;
    return s;
}
static void expect_read(const char *what, struct file *f, char *to, size_t size, long at, long want)
{
    long n = sys_read(f, to, size);
    expect_int(what, n, want);
    if (n > 0 && memcmp(to, long_text() + at, n)) expect_str(what, "another text", "the text of the real file");
}
/* on a file that is open for reading and has SIZE bytes */
static void switch_direct_on(const char *what, struct file *f)
{
    must(sys_lseek(f, 0, SEEK_SET));
    expect_read(text("%s, a read before", what), f, sector, 10, 0, 10);
    expect_ok(text("%s, fcntl(F_SETFL, O_DIRECT)", what), sys_setfl(f, O_DIRECT));
    if (!(f->f_flags & O_DIRECT)) return;
    must(sys_lseek(f, 0, SEEK_SET));
    expect_read(text("%s, the first sector", what), f, sector, 512, 0, 512);
    expect_read(text("%s, the rest", what), f, sector, 512, 512, SIZE - 512);
}
static void direct_later(int kind)
{
    static const int sizes[] = { 511, 512, 513 };
    const char *name = kind_name(kind);
    struct file *f, *other;
    boot_with(FS_EROFS, kind, 0);
    make_file("/data/mod/file", long_text());
    must(rule("/system/etc/file", "/data/mod/file"));
    f = opened("/system/etc/file", O_RDONLY);
    other = opened("/system/etc/file", O_RDONLY);
    switch_direct_on(name, f);
    if (f->f_flags & O_DIRECT) {
        expect_read(text("%s, the end", name), f, sector, 512, SIZE, 0);
        for (int i = 0; i < 3; i++) {
            must(sys_lseek(f, 0, SEEK_SET));
            expect_str(text("%s, a direct read of %d bytes", name, sizes[i]), error_name(sys_read(f, sector, sizes[i])), sizes[i] == 512 ? "ok" : "EINVAL");
        }
        must(sys_lseek(f, 1, SEEK_SET));
        expect_error(text("%s, a direct read from the second byte on", name), sys_read(f, sector, 512), EINVAL);
        must(sys_lseek(f, 0, SEEK_SET));
        expect_error(text("%s, a direct read to an odd address", name), sys_read(f, sector + 1, 512), EINVAL);
        expect_ok(text("%s, switch it off", name), sys_setfl(f, 0));
        expect_read(text("%s, a read after it", name), f, sector + 1, 13, 0, 13);
        expect_ok(text("%s, switch it on again", name), sys_setfl(f, O_DIRECT | O_APPEND));
    }
    expect_read(text("%s, another open file of the same path", name), other, sector + 1, 13, 0, 13);
    sys_close(other);
    close_last(f);
}
CASE(direct_later_ext4, "O_DIRECT switched on after the open: a redirected file on ext4 takes it and reads whole sectors") { direct_later(FS_EXT4); }
CASE(direct_later_f2fs, "O_DIRECT switched on after the open: a redirected file on f2fs takes it and reads whole sectors") { direct_later(FS_F2FS); }
CASE(direct_later_folder, "O_DIRECT switched on after the open: a file in a redirected folder, a rule for one uid, a 32-bit program")
{
    struct file *f;
    boot();
    make_file("/data/mod/dir/sub/file", long_text());
    must(rule("/system/etc/dir", "/data/mod/dir"));
    must(rule_for("/system/etc/file", "/data/mod/dir/sub/file", 0, ONLY(10001)));
    f = opened("/system/etc/dir/sub/file", O_RDONLY);
    switch_direct_on("in a redirected folder", f);
    sys_close(f);
    as(10001);
    f = opened("/system/etc/file", O_RDONLY);
    switch_direct_on("a rule for one uid", f);
    sys_close(f);
    current->compat = true;
    f = opened("/system/etc/file", O_RDONLY);
    switch_direct_on("a 32-bit program", f);
    close_last(f);
    current->compat = false;
}
struct reader { struct file *f; long n; };
static void read_sector(void *arg) { struct reader *r = arg; r->n = sys_read(r->f, sector, 512); }
CASE(direct_later_deleted, "O_DIRECT switched on after the open: the rule is deleted before it, or during a read: the open file still reads its real file")
{
    struct file *f;
    struct reader r = { 0 };
    boot();
    make_file("/data/mod/file", long_text());
    must(rule("/system/etc/file", "/data/mod/file"));
    f = opened("/system/etc/file", O_RDONLY);
    must(rule_del("/system/etc/file"));
    settle();
    switch_direct_on("the rule is deleted", f);
    sys_close(f);

    must(rule("/system/etc/file", "/data/mod/file"));
    r.f = opened("/system/etc/file", O_RDONLY);
    expect_ok("fcntl(F_SETFL, O_DIRECT)", sys_setfl(r.f, O_DIRECT));
    if (r.f->f_flags & O_DIRECT) {
        struct flow *flow = start_until("open", 10001, read_sector, &r); /* the read opens the real file for itself */
        must(rule_del("/system/etc/file"));
        settle();
        finish(flow);
        expect_int("the read", r.n, 512);
        expect_int("its text", memcmp(sector, long_text(), 512), 0);
        expect_str("the path afterwards", look(10001, "/system/etc/file"), "ENOENT");
    }
    close_last(r.f);
}
struct place { struct file *f; char *to; loff_t at; long n; };
static void pread_sector(void *arg) { struct place *p = arg; p->n = sys_pread(p->f, p->to, 512, &p->at); }
CASE(direct_later_two, "O_DIRECT switched on after the open: two reads of one open file at the same time each get their own sector, no real file stays open")
{
    static const int kinds[] = { FS_EXT4, FS_F2FS };
    static char other[512] __aligned(512);
    boot();
    for (int k = 0; k < 2; k++) {
        const char *name = kind_name(kinds[k]), *path = text("/system/etc/file%d", k);
        struct file *f;
        mount_fs(kinds[k], text("/disk%d", k), 0);
        make_file(text("/disk%d/file", k), long_text());
        must(rule(path, text("/disk%d/file", k)));
        f = opened(path, O_RDONLY);
        expect_ok(text("%s, fcntl(F_SETFL, O_DIRECT)", name), sys_setfl(f, O_DIRECT));
        if (f->f_flags & O_DIRECT) {
            struct place one = { f, sector, 0, 0 }, two = { f, other, 512, 0 };
            struct flow *flow = start_until("open", 10001, pread_sector, &one);
            pread_sector(&two);
            finish(flow);
            expect_int(text("%s, the one", name), one.n, 512);
            expect_int(text("%s, its text", name), memcmp(sector, long_text(), 512), 0);
            expect_int(text("%s, the other", name), two.n, SIZE - 512);
            expect_int(text("%s, its text", name), memcmp(other, long_text() + 512, SIZE - 512), 0);
        }
        close_last(f);
    }
}
/* open(O_DIRECT) and a read of two sectors: the length that came, or the error */
static const char *direct_open(const char *path)
{
    struct file *f = sys_open(path, O_RDONLY | O_DIRECT, 0);
    long n;
    if (IS_ERR(f)) return error_name(PTR_ERR(f));
    n = sys_read(f, sector, 1024);
    if (n > 0 && memcmp(sector, long_text(), n)) n = 0;
    close_last(f);
    return n < 0 ? error_name(n) : text("%ld bytes", n);
}
CASE(direct_open, "open with O_DIRECT: a redirected file allows and refuses it as its real file does")
{
    static const int kinds[] = { FS_EXT4, FS_F2FS, FS_EROFS, FS_SQUASHFS, FS_TMPFS, FS_FUSE, FS_INCFS };
    const char *came;
    boot();
    make_file("/data/single/dir/file", long_text());
    mount_overlay("/single", NULL, "/data/single");
    must(rule("/system/etc/overlay", "/single/dir/file"));
    expect_str("overlayfs", direct_open("/system/etc/overlay"), "1000 bytes");
    for (int k = 0; k < (int)ARRAY_SIZE(kinds); k++) {
        const char *real = text("/disk%d/file", k), *path = text("/system/etc/file%d", k);
        bool never = kinds[k] == FS_SQUASHFS || kinds[k] == FS_INCFS || (kinds[k] == FS_TMPFS && !FROM(6, 6)) || (kinds[k] == FS_EROFS && !FROM(5, 15));
        mount_fs(kinds[k], text("/disk%d", k), 0);
        make_file(real, long_text());
        must(rule(path, real));
        came = direct_open(real);
        if (strcmp(came, never ? "EINVAL" : "1000 bytes")) case_error("the real file on %s: %s", kind_name(kinds[k]), came);
        expect_str(kind_name(kinds[k]), direct_open(path), came);
    }
}
CASE(direct_later_others, "O_DIRECT switched on after the open: taken on erofs from 5.15 on, FUSE and overlayfs, for a verity file and by a stock file, refused on squashfs and incfs")
{
    static const int kinds[] = { FS_EROFS, FS_FUSE, FS_TMPFS, FS_SQUASHFS, FS_INCFS };
    struct file *f;
    boot_with(FS_EXT4, FS_F2FS, 0); /* the stock file: ext4 takes it on every line */
    make_file("/system/etc/stock", long_text());
    make_file("/data/single/dir/file", long_text());
    mount_overlay("/single", NULL, "/data/single");
    must(rule("/system/etc/overlay", "/single/dir/file"));
    make_file("/data/mod/verity", long_text())->flags |= S_VERITY;
    must(rule("/system/etc/verity", "/data/mod/verity"));
    must(rule("/system/etc/hosts", "/data/mod/verity"));
    f = opened("/system/etc/stock", O_RDONLY);
    switch_direct_on("a stock file", f);
    sys_close(f);
    f = opened("/system/etc/overlay", O_RDONLY);
    switch_direct_on("overlayfs", f);
    sys_close(f);
    f = opened("/system/etc/verity", O_RDONLY);
    switch_direct_on("a verity file", f);
    sys_close(f);
    for (int k = 0; k < (int)ARRAY_SIZE(kinds); k++) {
        const char *path = text("/system/etc/file%d", k);
        mount_fs(kinds[k], text("/disk%d", k), 0);
        make_file(text("/disk%d/file", k), long_text());
        must(rule(path, text("/disk%d/file", k)));
        f = opened(path, O_RDONLY);
        if (kinds[k] == FS_FUSE || (kinds[k] == FS_EROFS && FROM(5, 15)) || (kinds[k] == FS_TMPFS && FROM(6, 6))) switch_direct_on(kind_name(kinds[k]), f);
        else {
            expect_error(text("%s, fcntl(F_SETFL, O_DIRECT)", kind_name(kinds[k])), sys_setfl(f, O_DIRECT), EINVAL);
            expect_read(text("%s, a read after it", kind_name(kinds[k])), f, sector + 1, 13, 0, 13);
        }
        close_last(f);
    }
}
CASE(direct_write, "O_DIRECT switched on after an open for writing: a write reaches the real file, a direct read of a part of a sector is refused")
{
    static const int kinds[] = { FS_EXT4, FS_F2FS };
    boot();
    mount_fs(FS_EXT4, "/disk", 0);
    for (int k = 0; k < 2; k++) {
        struct file *f;
        struct kstat st;
        const char *real = text("/real%d/file", k), *path = text("/disk/file%d", k);
        mount_fs(kinds[k], text("/real%d", k), 0);
        make_file(real, "short");
        must(rule(path, real));
        f = opened(path, O_RDWR);
        expect_ok("fcntl(F_SETFL, O_DIRECT)", sys_setfl(f, O_DIRECT));
        memcpy(sector, long_text(), 512);
        expect_int("write", sys_write(f, sector, 512), 512);
        must(sys_lseek(f, 0, SEEK_SET));
        expect_read("read it", f, sector, 512, 0, 512);
        must(sys_fstat(f, &st));
        expect_int("size", st.size, 512);
        expect_error("a direct read of a part of a sector", (sys_lseek(f, 0, SEEK_SET), sys_read(f, sector, 100)), EINVAL);
        sys_close(f);
        must(sys_stat(real, &st));
        expect_int("size of the real file", st.size, 512);
    }
}
