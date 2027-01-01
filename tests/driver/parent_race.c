/*
 * d_revalidate and d_weak_revalidate while the entry moves, its old folder is removed and all of it is freed.
 * Who calls them, and what the caller holds (fs/namei.c, fs/overlayfs/super.c):
 *   d_weak_revalidate  complete_walk(), never in RCU mode: open("/proc/self/fd/N"), "." and ".."; the entry only
 *   d_revalidate       lookup_fast() in RCU mode: nothing, but it is inside rcu_read_lock(), and nothing may sleep;
 *                      ovl_revalidate_real(): the entry only up to 6.12, from 6.14 on the folder too and a copy of the name
 * A call stops at each of its steps in turn, and the other side does everything there.
 */
#include <sys/wait.h>
#include <unistd.h>
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "base.h"
#include "vfs.h"
#include "walk.h"

/* ---- a step: wherever the driver reads something that others change, or comes out of what kept it ---- */
static int step_at;                 /* the call of another task stops at this step from now on; 0: nowhere */
static int locks_taken, refs_taken; /* by the driver */
static void step(void) { if (step_at && flow != &main_flow && !--step_at) hand_over(flow->resumer); }
/* lockref_get(), lockref_get_not_zero() (lib/lockref.c): a reference is taken without the d_lock only as long as nobody has it */
static struct dentry *lockref(struct dentry *d)
{
    if (d && d->d_lock.lock.owner) { spin_lock(&d->d_lock); spin_unlock(&d->d_lock); }
    return d;
}

#pragma push_macro("READ_ONCE")
#pragma push_macro("d_inode")
#pragma push_macro("d_backing_inode")
#pragma push_macro("rcu_read_unlock")
#pragma push_macro("spin_lock")
#pragma push_macro("spin_unlock")
#pragma push_macro("lookup_one_unlocked")
#pragma push_macro("lookup_one_len_unlocked")
#undef READ_ONCE
#undef d_inode
#undef d_backing_inode
#undef rcu_read_unlock
#undef spin_lock
#undef spin_unlock
#define READ_ONCE(x) ({ step(); typeof(x) now_ = *(volatile typeof(x) *)&(x); step(); now_; })
#define d_inode(d) ({ const struct dentry *of_ = (d); step(); of_->d_inode; })
#define d_backing_inode(d) d_inode(d)
#define rcu_read_unlock() (current->rcu_depth--, step())
#define spin_lock(l) (locks_taken++, (void)lock_take(&(l)->lock, (l)->lock.name, false, false, __func__), (void)current->spins++, step())
#define spin_unlock(l) (current->spins--, lock_give(&(l)->lock, false, __func__), step())
#define dget(d) (refs_taken++, dget(lockref(d)))
#define dget_parent(d) ({ struct dentry *of_ = (d), *held_ = (refs_taken++, lockref(of_->d_parent), dget_parent(of_)); step(); held_; })
#define path_get(p) (refs_taken++, path_get(p))
#define dput(d) (dput(d), step())
#define igrab(i) (refs_taken++, igrab(i))
#define ihold(i) (refs_taken++, ihold(i))
#define iput(i) (iput(i), step())
/* the task can lose the processor when it has the address and has not read there yet */
#define memcpy(to, from, size) ({ void *to_ = (to); const void *from_ = (from); size_t size_ = (size); step(); (memcpy)(to_, from_, size_); })
#if FROM(6, 16)
#undef lookup_one_unlocked
#define lookup_one_unlocked(ns, q, dir) ({ const struct qstr *q_ = (q); struct dentry *in_ = (dir); (void)(ns); step(); lookup_one(q_->name, in_, q_->len); })
#else
#undef lookup_one_len_unlocked
#define lookup_one_len_unlocked(name, dir, len) ({ const char *name_ = (name); struct dentry *in_ = (dir); int len_ = (len); step(); lookup_one(name_, in_, len_); })
#endif
#include "nomount.c"
#undef dget
#undef dget_parent
#undef path_get
#undef dput
#undef igrab
#undef ihold
#undef iput
#undef memcpy
#pragma pop_macro("READ_ONCE")
#pragma pop_macro("d_inode")
#pragma pop_macro("d_backing_inode")
#pragma pop_macro("rcu_read_unlock")
#pragma pop_macro("spin_lock")
#pragma pop_macro("spin_unlock")
#pragma pop_macro("lookup_one_unlocked")
#pragma pop_macro("lookup_one_len_unlocked")
#include "fs.h"
#include "calls.h"
#include "case.h"
#pragma GCC diagnostic pop

#define APP 10256 /* excluded where a case says so */
#define OTHER 10001

/* ---- the callers ---- */
/* open("/proc/self/fd/N"): proc_pid_get_link(), nd_jump_link(), do_open() with its complete_walk(); again after ESTALE */
static struct file *sys_reopen(struct file *f)
{
    int err = -ESTALE;
    for (unsigned int more = 0; err == -ESTALE && more <= LOOKUP_REVAL; more += LOOKUP_REVAL) {
        struct nameidata nd = { .path = f->f_path, .flags = LOOKUP_FOLLOW | LOOKUP_OPEN | more, .jumped = true };
        struct file *new = alloc_file(O_RDONLY | O_LARGEFILE, current_cred());
        path_get(&nd.path);
        err = do_open(&nd, new, O_RDONLY | O_LARGEFILE, MAY_READ);
        terminate_walk(&nd);
        if (!err) return DONE_PTR(new);
        fput(new);
    }
    return DONE_PTR((struct file *)ERR_PTR(err));
}
static int ask(struct dentry *d, unsigned int flags)
{
    int answer;
    if (flags & LOOKUP_RCU) {
        rcu_read_lock();
        answer = d->d_parent->d_inode ? CALL(d->d_op, d_revalidate, REVAL_PASS(d, flags)) : -ECHILD;
        rcu_read_unlock();
        return done(answer);
    }
#if FROM(6, 14)
    struct dentry *parent = dget_parent(d);
    struct qstr name = { d->d_name.hash, d->d_name.len, strndup(d->d_name.name, d->d_name.len) };
    answer = CALL(d->d_op, d_revalidate, parent->d_inode, &name, d, flags);
    free((void *)name.name);
    dput(parent);
#else
    answer = CALL(d->d_op, d_revalidate, d, flags);
#endif
    return done(answer);
}
static int ask_weak(struct dentry *d, unsigned int flags) { return done(CALL(d->d_op, d_weak_revalidate, d, flags)); }

static struct file *opened(uid_t uid, const char *path, int flags)
{
    struct task_struct *was = as(uid);
    struct file *f = sys_open(path, flags, 0);
    if (IS_ERR(f)) case_error("open %s: %s", path, error_name(PTR_ERR(f)));
    current = was;
    return f;
}
/* what the program reads when it opens its file or folder once more through /proc/self/fd */
static const char *again(uid_t uid, struct file *f)
{
    struct task_struct *was = as(uid);
    struct file *new = sys_reopen(f);
    char buf[64] = "";
    const char *came;
    if (IS_ERR(new)) came = error_name(PTR_ERR(new));
    else {
        long n = S_ISDIR(file_inode(new)->i_mode) ? sys_getdents(new, buf, 0) : sys_read(new, buf, sizeof(buf) - 1);
        came = S_ISDIR(file_inode(new)->i_mode) ? "folder" : n < 0 ? error_name(n) : text("%s", buf);
        sys_close(new);
    }
    current = was;
    return came;
}

/* ---- one call, stopped at each step of it: every step is a process with a system of its own ---- */
enum call { WEAK, REF, RCU, WEAK_ONCE }; /* WEAK_ONCE: d_weak_revalidate alone, without the second try after ESTALE */
static struct file *held; /* the file or folder whose entry is asked */
static int said;          /* the answer to the last call but WEAK */
static void do_call(void *call)
{
    struct dentry *d = held->f_path.dentry;
    if (*(enum call *)call == WEAK) {
        struct file *f = sys_reopen(held);
        if (!IS_ERR(f)) sys_close(f);
    } else said = *(enum call *)call == WEAK_ONCE ? ask_weak(d, LOOKUP_FOLLOW) : ask(d, *(enum call *)call == RCU ? LOOKUP_RCU : 0);
}
struct race { void (*before)(void), (*meanwhile)(void), (*after)(void); };
static void at_every_step(struct race r, enum call call)
{
    for (int n = 1; ; n++) {
        int status;
        pid_t pid;
        fflush(stdout);
        if (!(pid = fork())) {
            struct flow *f;
            bool stopped;
            r.before();
            step_at = n;
            f = start_until(NULL, APP, do_call, &call);
            stopped = !step_at;
            step_at = 0;
            r.meanwhile();
            finish(f);
            r.after();
            sys_close(held);
            end_of_case();
            fflush(stdout);
            _Exit(wrong ? 1 : stopped ? 0 : 3);
        }
        if (pid < 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status)) case_error("no process for step %d", n);
        if (WEXITSTATUS(status) == 0 && n < 1000) continue;
        if (WEXITSTATUS(status) == 3) { /* past the last step */
            if (n == 1) expect_str("what the driver looks at", "nothing", "the folder of the entry");
            return;
        }
        if (WEXITSTATUS(status) != 1) case_error("step %d ends with %d", n, WEXITSTATUS(status));
        printf("this came when the call was stopped at its step %d\n", n);
        fflush(stdout);
        wrong = 1;
        return;
    }
}

/* ---- the app moves its open file away and removes the folder ---- */
static void app_renames(const char *from, const char *to)
{
    struct task_struct *was = as(APP);
    must(sys_rename(from, to));
    current = was;
}
static const char *old_name = "f", *new_name = "g"; /* in /box/b/dir and in /box/b */
static void file_in_folder(void)
{
    boot();
    mount_fs(FS_EXT4, "/box", 0);
    make_dir("/box/a", 0777);
    make_file_as("/box/a/f", "own", 0644, APP, APP);
    make_dir("/box/b", 0777);
    make_dir("/box/b/dir", 0777);
    make_file("/data/mod/f", "module");
    must(rule("/box/a/f", "/data/mod/f"));
    must(uid_exclude(APP));
    held = opened(APP, "/box/a/f", O_RDONLY);
    app_renames("/box/a/f", text("/box/b/dir/%s", old_name));
}
static void file_moves_in_cache(void) { app_renames("/box/b/dir/f", "/box/b/g"); }
static void file_moves(void)
{
    app_renames("/box/b/dir/f", "/box/b/g");
    drop_caches();
    settle();
}
static void folder_goes(void)
{
    app_renames(text("/box/b/dir/%s", old_name), text("/box/b/%s", new_name));
    must(sys_rmdir("/box/b/dir"));
    drop_caches();
    settle();
}
static void file_moved(void)
{
    expect_str("the open file", again(APP, held), "own");
    expect_str("its path", file_path(held), text("/box/b/%s", new_name));
    expect_str("the new name", cat(APP, text("/box/b/%s", new_name)), "own");
    expect_str("the rule", cat(OTHER, "/box/a/f"), "module");
}
static const struct race moved_away = { file_in_folder, folder_goes, file_moved },
    only_moved = { file_in_folder, file_moves, file_moved }, all_cached = { file_in_folder, file_moves_in_cache, file_moved };

static void beside_another(void)
{
    file_in_folder();
    make_file_as("/box/b/g", "two", 0644, APP, APP);
}
static void both_exchanged(void)
{
    struct task_struct *was = as(APP);
    must(sys_rename2("/box/b/dir/f", "/box/b/g", RENAME_EXCHANGE));
    current = was;
}
static void exchanged(void)
{
    file_moved();
    expect_str("the other file", cat(APP, "/box/b/dir/f"), "two");
}
static const struct race exchange = { beside_another, both_exchanged, exchanged };
static void said_valid(void) { expect_int("the answer (1: valid)", said, 1); }
static const struct race moved_valid = { file_in_folder, file_moves_in_cache, said_valid }, exchanged_valid = { beside_another, both_exchanged, said_valid };

/* ---- a folder of a module is made again while a program stands in its subfolder: d_splice_alias() moves the entry of the
 * subfolder, so its old folder and the memory of its old name go ---- */
#define FOLDER "/system/etc/folder"
static const char *sub = "sub";
enum { FOLDED = CASEFOLD | 4 }; /* module_flags: the filesystem can fold case, and the module's folder does it */
static int module_kind = FS_F2FS, module_flags;
static void in_subfolder(void)
{
    boot();
    mount_fs(module_kind, "/mod", module_flags & CASEFOLD);
    if (module_flags == FOLDED) make_casefold("/mod/dir");
    make_file(text("/mod/dir/%s/one", sub), "1");
    must(rule(FOLDER, "/mod/dir"));
    held = opened(APP, text(FOLDER "/%s", sub), O_RDONLY | O_DIRECTORY);
}
static void folder_made_again(void)
{
    must(rule_del(FOLDER));
    must(rule(FOLDER, "/mod/dir"));
    expect_str("the subfolder", ls(OTHER, text(FOLDER "/%s", sub)), "one");
    drop_caches();
    settle();
}
static void still_there(void)
{
    expect_str("the path of the open folder", file_path(held), text(FOLDER "/%s", sub));
    expect_str("the open folder", again(APP, held), "folder");
    expect_str("its file", cat(APP, text(FOLDER "/%s/one", sub)), "1");
}
static const struct race made_again = { in_subfolder, folder_made_again, still_there };
static void made_again_on(int kind, int flags, enum call call)
{
    module_kind = kind;
    module_flags = flags;
    at_every_step(made_again, call);
}

/* the server of FUSE is asked for the subfolder; it says no, as the module's own folder has just got another name */
static bool renamed_below;
static void server_is_asked(enum call call)
{
    struct flow *f;
    module_kind = FS_FUSE;
    fuse_no_timeout = true;
    in_subfolder();
    f = start_until("fuse request", APP, do_call, &call);
    folder_made_again();
    if (renamed_below) must(sys_rename("/mod/dir/sub", "/mod/dir/old"));
    settle();
    finish(f);
    if (renamed_below) expect_str("the module's folder", ls(OTHER, FOLDER), "old");
    else still_there();
    sys_close(held);
}
/* lookup_one_len_unlocked() has the name and waits, for the lock of the folder or for the disk */
static void name_is_looked_up(enum call call)
{
    struct flow *f;
    module_flags = FOLDED;
    in_subfolder();
    f = start_until("lookup_one_len", APP, do_call, &call);
    folder_made_again();
    finish(f);
    still_there();
    sys_close(held);
}

CASE(folder_goes, "an app opens its file through /proc/self/fd while the file moves away and its old folder is removed") { at_every_step(moved_away, WEAK); }
CASE(folder_unused, "an app opens its file through /proc/self/fd while the file moves away and the unused entry of its old folder leaves the memory") { at_every_step(only_moved, WEAK); }
CASE(subfolder_moves, "a program opens the folder it stands in while a module's folder above is made again") { made_again_on(FS_F2FS, 0, WEAK); }
CASE(subfolder_moves_casefold, "a program opens the folder it stands in while a module's folder above is made again, its files on a filesystem with case folding") { made_again_on(FS_F2FS, CASEFOLD, WEAK); }
CASE(subfolder_moves_folded, "a program opens the folder it stands in while a module's folder above is made again, the module's own folder folds case") { made_again_on(FS_F2FS, FOLDED, WEAK); }
CASE(name_goes, "a program opens the folder it stands in: the memory of its name goes while the name is looked up in the module's folder") { name_is_looked_up(WEAK); }
CASE(overlay_folder_goes, "overlayfs asks for the entry of a layer, d_revalidate, while the file moves away and its old folder is removed") { at_every_step(moved_away, REF); }
CASE(overlay_folder_unused, "overlayfs asks for the entry of a layer while the file moves away and the unused entry of its old folder leaves the memory") { at_every_step(only_moved, REF); }
CASE(overlay_subfolder_moves, "overlayfs asks for the subfolder of a module's folder that is made again") { made_again_on(FS_F2FS, 0, REF); }
CASE(overlay_subfolder_moves_casefold, "overlayfs asks for the subfolder of a module's folder that is made again, its files on a filesystem with case folding") { made_again_on(FS_F2FS, CASEFOLD, REF); }
CASE(overlay_subfolder_moves_folded, "overlayfs asks for the subfolder of a module's folder that is made again, the module's own folder folds case") { made_again_on(FS_F2FS, FOLDED, REF); }
CASE(overlay_name_goes, "overlayfs asks for a subfolder: the memory of its name goes while the name is looked up in the module's folder") { name_is_looked_up(REF); }
CASE(other_length, "the file gets a longer or a shorter name during the call and its old folder is removed")
{
    static const char *const names[] = { "f", "a_name_that_is_too_long_to_be_kept_in_the_entry_itself" };
    for (int i = 0; i < 2; i++) {
        old_name = names[i];
        new_name = names[!i];
        for (enum call c = WEAK; c <= REF; c++) at_every_step(moved_away, c);
    }
}
CASE(still_valid, "the file moves, or changes places with another one, during the call: d_revalidate and d_weak_revalidate say that its entry is valid")
{
    static const enum call calls[] = { WEAK_ONCE, REF };
    for (int i = 0; i < 2; i++) { at_every_step(moved_valid, calls[i]); at_every_step(exchanged_valid, calls[i]); }
}
static void read_rule(void *arg) { cat(OTHER, "/system/etc/x"); done(0); }
CASE(backing_name_goes, "the module's file gets another name while its old one is looked up in the module's folder")
{
    struct flow *f;
    struct path real;
    boot();
    mount_fs(FS_FUSE, "/mod", 0);
    make_file("/mod/other", "module");
    must(rule("/system/etc/x", "/mod/other"));
    must(kern_path("/mod/other", 0, &real));
    d_inode(real.dentry)->i_nlink = 0; /* FUSE takes the number from its server; the driver looks for another file of that name */
    f = start_until("lookup_one_len", OTHER, read_rule, NULL);
    must(sys_rename("/mod/other", "/mod/newer"));
    settle();
    finish(f);
    d_inode(real.dentry)->i_nlink = 1;
    path_put(&real);
    expect_str("the file of the rule", cat(OTHER, "/system/etc/x"), "module");
}

/* ---- what stays ---- */
CASE(rcu_folder_goes, "a path walk in RCU mode asks for the entry while the file moves away and its old folder is removed: nothing sleeps, nothing freed is read") { at_every_step(moved_away, RCU); }
CASE(rcu_subfolder_moves, "a path walk in RCU mode asks for the subfolder of a module's folder that is made again: nothing sleeps, nothing freed is read")
{
    made_again_on(FS_F2FS, 0, RCU);
    made_again_on(FS_F2FS, CASEFOLD, RCU);
    made_again_on(FS_F2FS, FOLDED, RCU);
}
CASE(all_in_memory, "the file moves, or changes places with another one, during the call and nothing is freed: the program gets its file")
{
    for (enum call c = WEAK; c <= RCU; c++) { at_every_step(all_cached, c); at_every_step(exchange, c); }
}
CASE(server_says_yes, "the module's files on FUSE: its server is asked while the folder is made again, and the entry is still good") { server_is_asked(WEAK); }
CASE(server_says_no, "the same, but the server says no: the module's own folder has just got another name")
{
    renamed_below = true;
    server_is_asked(WEAK);
}
CASE(before_and_after, "the move and the removal just before the call and just after it: the program gets its file")
{
    file_in_folder();
    expect_str("before the move", again(APP, held), "own");
    folder_goes();
    file_moved();
    sys_close(held);
}

static const char *answer(int a) { return a > 0 ? "valid" : a ? error_name(a) : "invalid"; }
/* the three answers for an entry: d_revalidate in RCU mode and without it, d_weak_revalidate ("-": not asked). In RCU mode
 * the driver takes no lock and no reference. @maker opens the path before each question, as an invalid entry is dropped */
static void answers(const char *what, uid_t maker, const char *path, uid_t asker, unsigned int flags, const char *want)
{
    const char *came[3];
    for (int i = 0; i < 3; i++) {
        struct file *f = opened(maker, path, O_PATH | O_NOFOLLOW);
        struct dentry *d = f->f_path.dentry;
        struct task_struct *was = as(asker);
        if (!(d->d_flags & DCACHE_OP_REVALIDATE)) case_error("%s: the driver is not asked for the entry", what);
        locks_taken = refs_taken = 0;
        came[i] = i == 0 ? answer(ask(d, flags | LOOKUP_RCU)) : i == 1 ? answer(ask(d, flags)) :
                  d->d_flags & DCACHE_OP_WEAK_REVALIDATE ? answer(ask_weak(d, flags | LOOKUP_FOLLOW)) : "-";
        if (!i) expect_int(text("%s: locks and references in RCU mode", what), locks_taken + refs_taken, 0);
        current = was;
        sys_close(f);
    }
    expect_str(what, text("%s %s %s", came[0], came[1], came[2]), want);
}
static void file_answers(int kind, int flags, const char *path, const char *stock, const char *moved)
{
    boot();
    mount_fs(kind, "/box", flags);
    if (flags) make_casefold("/box/a"); else make_dir("/box/a", 0777);
    disk_node("/box/a")->mode |= 0777;
    make_dir("/box/b", 0777);
    make_file_as("/box/a/f", "own", 0644, APP, APP);
    make_file("/data/mod/f", "module");
    must(rule("/box/a/f", "/data/mod/f"));
    must(uid_exclude(APP));
    answers("the module's file", OTHER, path, OTHER, 0, "valid valid valid");
    answers("the module's file, asked by the excluded app", OTHER, path, APP, 0, "ECHILD invalid invalid");
    answers("the module's file as the target of a rename", OTHER, path, OTHER, LOOKUP_RENAME_TARGET, "ECHILD EPERM EPERM");
    answers("the stock file, asked by the excluded app", APP, path, APP, 0, text("valid valid %s", stock));
    answers("the stock file, asked by another app", APP, path, OTHER, 0, text("ECHILD invalid %s", strcmp(stock, "-") ? "invalid" : stock));
    cat(APP, path);
    app_renames(path, "/box/b/f");
    answers("the stock file in a folder without rules", APP, "/box/b/f", APP, 0, moved);
    answers("the same, asked by another app", APP, "/box/b/f", OTHER, 0, moved);
}
CASE(answers_file, "what both operations answer for a file with a rule and the stock file behind it; no lock and no reference in RCU mode") { file_answers(FS_EXT4, 0, "/box/a/f", "valid", "valid valid valid"); }
CASE(answers_casefold, "the same in a case-insensitive folder, by the name of the rule") { file_answers(FS_F2FS, CASEFOLD, "/box/a/f", "-", "valid valid -"); }
CASE(answers_spelling, "the same in a case-insensitive folder, by another spelling") { file_answers(FS_F2FS, CASEFOLD, "/box/a/F", "-", "valid valid -"); }
CASE(answers_fuse, "the same on FUSE") { file_answers(FS_FUSE, 0, "/box/a/f", "-", "valid valid -"); }

static void folder_answers(int kind, int flags, const char *good)
{
    module_kind = kind;
    module_flags = flags;
    in_subfolder();
    sys_close(held);
    make_file("/mod/dir/x", "x");
    answers("the module's folder", OTHER, FOLDER, OTHER, 0, "valid valid valid");
    answers("a file in it", OTHER, FOLDER "/x", OTHER, 0, good);
    answers("a subfolder", OTHER, FOLDER "/sub", OTHER, 0, good);
    answers("a file below the subfolder", OTHER, FOLDER "/sub/one", OTHER, 0, good);
    answers("a file in it as the target of a rename", OTHER, FOLDER "/x", OTHER, LOOKUP_RENAME_TARGET, "ECHILD EPERM EPERM");
    held = opened(OTHER, FOLDER "/x", O_RDONLY);
    must(sys_unlink("/mod/dir/x"));
    expect_str("a file in it that the module deleted: RCU mode", answer(ask(held->f_path.dentry, LOOKUP_RCU)), "ECHILD");
    expect_str("a file in it that the module deleted", answer(ask_weak(held->f_path.dentry, 0)), "invalid");
    sys_close(held);
}
CASE(answers_folder, "what both operations answer in a module's folder; no lock and no reference in RCU mode") { folder_answers(FS_F2FS, 0, "valid valid valid"); }
CASE(answers_folder_folded, "the same when the module's own folder folds case: ECHILD in RCU mode") { folder_answers(FS_F2FS, FOLDED, "ECHILD valid valid"); }
CASE(answers_folder_casefold, "the same on f2fs with case folding, in a folder that does not fold: no ECHILD") { folder_answers(FS_F2FS, CASEFOLD, "valid valid valid"); }
CASE(answers_folder_casefold_ext4, "the same on ext4 with case folding, in a folder that does not fold: no ECHILD") { folder_answers(FS_EXT4, CASEFOLD, "valid valid valid"); }
CASE(answers_folder_fuse, "the same with the module's files on FUSE") { folder_answers(FS_FUSE, 0, "valid valid valid"); }
CASE(answers_folder_fuse_asked, "the same on FUSE, whose server is asked each time: ECHILD in RCU mode") { fuse_no_timeout = true; folder_answers(FS_FUSE, 0, "ECHILD valid valid"); }
static void name_in_capitals(int flags, const char *old)
{
    module_flags = flags;
    in_subfolder();
    make_file("/mod/dir/x", "x");
    expect_str("before", cat(OTHER, FOLDER "/x"), "x");
    must(sys_rename("/mod/dir/x", "/mod/dir/X"));
    expect_str("the old name", cat(OTHER, FOLDER "/x"), old);
    expect_str("the new name", cat(OTHER, FOLDER "/X"), "x");
    sys_close(held);
}
CASE(capitals, "a module's file gets the same name in capitals, its folder does not fold case but the filesystem can: the old name is gone") { name_in_capitals(CASEFOLD, "ENOENT"); }
CASE(capitals_folded, "the same in a module's folder that folds case: the old name stays") { name_in_capitals(FOLDED, "x"); }

CASE(own_parent, "an entry that is its own parent, the root of a filesystem: valid, with the table of the driver")
{
    const struct dentry_operations *was;
    unsigned int flags;
    struct dentry *root;
    file_in_folder();
    root = disk_node("/box")->sb->s_root;
    was = root->d_op;
    flags = root->d_flags;
    root->d_op = held->f_path.dentry->d_op;
    expect_str("in RCU mode", answer(ask(root, LOOKUP_RCU)), "valid");
    expect_str("without it", answer(ask(root, 0)), "valid");
    expect_str("d_weak_revalidate", answer(ask_weak(root, 0)), "valid");
    root->d_op = was;
    root->d_flags = flags;
    sys_close(held);
}
CASE(removed_folder, "an open file that was deleted, and its folder too: it opens through /proc/self/fd as without the driver")
{
    struct task_struct *was;
    file_in_folder();
    was = as(APP);
    must(sys_unlink("/box/b/dir/f"));
    must(sys_rmdir("/box/b/dir"));
    current = was;
    drop_caches();
    settle();
    for (int i = 0; i < 2; i++) expect_str("the deleted file", again(APP, held), "own");
    expect_str("in RCU mode", answer(ask(held->f_path.dentry, LOOKUP_RCU)), "valid");
    expect_str("its path", file_path(held), "/box/b/dir/f (deleted)");
    sys_close(held);
}
CASE(rule_goes, "the rule of a folder is deleted while a program stands in its subfolder: it opens where it stands, also after the memory is reclaimed")
{
    in_subfolder();
    must(rule_del(FOLDER));
    expect_str("at once", again(APP, held), "folder");
    drop_caches();
    settle();
    expect_str("later", again(APP, held), "folder");
    sys_close(held);
}
CASE(name_lengths, "a subfolder with a name of 1 to 255 bytes, also around the length up to which an entry keeps the name in itself")
{
    static const int lengths[] = { 1, 31, 32, 33, 39, 40, 41, 254, 255 };
    module_flags = FOLDED;
    for (int i = 0; i < (int)ARRAY_SIZE(lengths); i++) {
        char *name = calloc(1, 256);
        memset(name, 'n', lengths[i]);
        name[lengths[i] - 1] = 'z';
        sub = name;
        if (!i) in_subfolder();
        else {
            make_file(text("/mod/dir/%s/one", sub), "1");
            held = opened(APP, text(FOLDER "/%s", sub), O_RDONLY | O_DIRECTORY);
        }
        answers(text("%d bytes", lengths[i]), OTHER, text(FOLDER "/%s", sub), OTHER, 0, "ECHILD valid valid");
        still_there();
        sys_close(held);
    }
}
CASE(no_memory, "no memory during the call: the program gets its folder or ENOMEM, and its folder the next time")
{
    module_flags = FOLDED;
    in_subfolder();
    for (int n = 1; n < 6; n++) {
        const char *came;
        fail_alloc_at = n;
        came = again(APP, held);
        fail_alloc_at = 0;
        if (strcmp(came, "ENOMEM")) expect_str(text("without allocation %d", n), came, "folder");
        still_there();
    }
    sys_close(held);
}
CASE(after_restart, "the driver is unloaded and loaded again while the app has its moved file open: it opens each time")
{
    file_in_folder();
    for (int i = 0; i < 2; i++) {
        must(unload());
        settle();
        expect_str("without the driver", again(APP, held), "own");
        must(load());
        expect_str("loaded, no rules yet", again(APP, held), "own");
        must(rule("/box/a/f", "/data/mod/f"));
        must(uid_exclude(APP));
        app_renames("/box/b/dir/f", "/box/a/f");
        expect_str("back at the name of the rule", again(APP, held), "own");
        app_renames("/box/a/f", "/box/b/dir/f");
        expect_str("away again", again(APP, held), "own");
    }
    folder_goes();
    file_moved();
    sys_close(held);
}
