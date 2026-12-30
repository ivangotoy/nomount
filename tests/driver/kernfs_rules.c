/*
 * Rules for names on sysfs, cgroup and cgroup2. Their entries stay in the dentry cache like those of proc, and the filesystem
 * makes a new one from its own tree whenever one is gone: what a uid without the rule leaves there must not show a hidden name
 * to the others. On debugfs, tracefs, bpffs, configfs and their like the entry is the only copy of a name: there it has to stay.
 */
#include "kernel.h"

#define EXCLUDED 10256
#define OTHER 10001
static const struct { unsigned long magic; const char *top; } trees[] = {
    { SYSFS_MAGIC, "/sys" }, { CGROUP_SUPER_MAGIC, "/acct" }, { CGROUP2_SUPER_MAGIC, "/sys/fs/cgroup" } };
#define EACH_TREE(i) for (int i = 0; i < (int)ARRAY_SIZE(trees); i++)
#define AT(i, name) text("%s/%s", trees[i].top, name)

static void boot_kernfs(void)
{
    boot();
    make_file("/data/mod/new", "module");
    EACH_TREE(i) {
        mount_fs(FS_SYSFS, trees[i].top, 0)->s_magic = trees[i].magic;
        make_file(AT(i, "state"), "stock");
        make_file(AT(i, "other"), "other");
        make_file(AT(i, "group/tasks"), "1");
    }
}
/* a device or a group comes and goes: only the tree of the filesystem changes, not the cache */
static void comes(const char *folder, const char *name, const char *content)
{
    struct node *dir = disk_node(folder), *n = new_node(dir->sb, S_IFREG | 0644);
    n->data = strdup(content);
    n->length = n->size = strlen(content);
    add_entry(dir, name, strlen(name), n);
}
static void goes(const char *folder, const char *name)
{
    struct node *dir = disk_node(folder);
    struct entry *e = find_entry(dir, name, strlen(name));
    e->node->nlink = 0;
    remove_entry(dir, e);
}
static void reads(const char *when, uid_t uid, const char *path, const char *want)
{
    expect_str(text("%s: uid %u reads %s", when, uid, path), cat(uid, path), want);
}
/* @out has no rule and looks, @in has it: before, in between and afterwards */
static void turns(const char *path, uid_t in, uid_t out)
{
    reads("before", in, path, "ENOENT");
    reads("without the rule", out, path, "stock");
    reads("after that", in, path, "ENOENT");
    reads("without the rule, again", out, path, "stock");
    reads("after that", in, path, "ENOENT");
}

CASE(hidden_for_all, "a hidden name stays hidden after an excluded app has read it")
{
    boot_kernfs();
    must(uid_exclude(EXCLUDED));
    EACH_TREE(i) { must(rule_hide(AT(i, "state"))); turns(AT(i, "state"), OTHER, EXCLUDED); }
}
CASE(hidden_first_look, "the same when the excluded app is the first who reads it")
{
    boot_kernfs();
    must(uid_exclude(EXCLUDED));
    EACH_TREE(i) {
        must(rule_hide(AT(i, "state")));
        reads("first", EXCLUDED, AT(i, "state"), "stock");
        reads("after that", OTHER, AT(i, "state"), "ENOENT");
        reads("after that", 0, AT(i, "state"), "ENOENT");
    }
}
CASE(hidden_for_isolated_too, "the same with isolated processes, the first uid of their range and the last one")
{
    boot_kernfs();
    must(exclude_isolated(1));
    EACH_TREE(i) {
        must(rule_hide(AT(i, "state")));
        turns(AT(i, "state"), 89999, 90000);
        turns(AT(i, "state"), 100000, 99999);
    }
}
CASE(hidden_for_one, "a name that is hidden from one app stays hidden from it after another process has read it")
{
    boot_kernfs();
    EACH_TREE(i) { must(rule_for(AT(i, "state"), NULL, HIDE, ONLY(OTHER))); turns(AT(i, "state"), OTHER, 0); }
}
CASE(hidden_for_range, "a name that is hidden from a range of uids: the uid below it and the one above it read it")
{
    boot_kernfs();
    EACH_TREE(i) {
        must(rule_for(AT(i, "state"), NULL, HIDE, UIDS(10010, 10020)));
        turns(AT(i, "state"), 10010, 10009);
        turns(AT(i, "state"), 10020, 10021);
    }
}
CASE(hidden_folder, "a hidden folder stays hidden after an excluded app has listed it and has read a file in it")
{
    boot_kernfs();
    must(uid_exclude(EXCLUDED));
    EACH_TREE(i) {
        must(rule_hide(AT(i, "group")));
        for (int n = 0; n < 2; n++) {
            expect_str("the folder", look(OTHER, AT(i, "group")), "ENOENT");
            reads("in it", OTHER, AT(i, "group/tasks"), "ENOENT");
            expect_str("the excluded app: the folder", ls(EXCLUDED, AT(i, "group")), "tasks");
            reads("in it", EXCLUDED, AT(i, "group/tasks"), "1");
        }
        expect_str(text("afterwards: %s", AT(i, "group")), ls(OTHER, AT(i, "group")), "ENOENT");
    }
}
CASE(hidden_in_subfolder, "a hidden file in a folder further down")
{
    boot_kernfs();
    must(uid_exclude(EXCLUDED));
    EACH_TREE(i) {
        must(rule_hide(AT(i, "group/tasks")));
        for (int n = 0; n < 2; n++) {
            reads("hidden", OTHER, AT(i, "group/tasks"), "ENOENT");
            reads("excluded", EXCLUDED, AT(i, "group/tasks"), "1");
        }
    }
    /* the unload does not give back the memory of a hooked folder below the top of a kernfs, whoever looked: not asked here */
    stays_loaded = true;
}
CASE(hidden_before_it_comes, "a name that is hidden before the device is there: it comes, an excluded app reads it")
{
    boot_kernfs();
    must(uid_exclude(EXCLUDED));
    EACH_TREE(i) {
        must(rule_hide(AT(i, "later")));
        reads("not there", EXCLUDED, AT(i, "later"), "ENOENT");
        reads("not there", OTHER, AT(i, "later"), "ENOENT");
        comes(trees[i].top, "later", "stock");
        turns(AT(i, "later"), OTHER, EXCLUDED);
    }
}
static const char *came[2];
static const char *asked;
static void ask_excluded(void *unused) { came[0] = cat(EXCLUDED, asked); }
static void ask_other(void *unused) { came[1] = cat(OTHER, asked); }
CASE(same_moment, "an excluded app and another one look a hidden name up at the same moment: it is hidden from then on")
{
    boot_kernfs();
    must(uid_exclude(EXCLUDED));
    EACH_TREE(i) {
        struct flow *f, *g;
        asked = AT(i, "state");
        must(rule_hide(asked));
        f = start_until("d_splice_alias", EXCLUDED, ask_excluded, NULL);
        g = start(OTHER, ask_other, NULL);
        finish(f);
        finish(g);
        expect_str("the excluded app", came[0], "stock");
        turns(asked, OTHER, EXCLUDED);
    }
}
CASE(no_memory, "the excluded app's lookup finds no memory: the name stays hidden from the others")
{
    boot_kernfs();
    must(uid_exclude(EXCLUDED));
    EACH_TREE(i) {
        must(rule_hide(AT(i, "state")));
        for (int n = 1; n < 5; n++) {
            const char *got;
            drop_caches();
            fail_alloc_at = n;
            got = cat(EXCLUDED, AT(i, "state"));
            fail_alloc_at = 0;
            if (strcmp(got, "ENOMEM")) expect_str(text("without allocation %d", n), got, "stock");
            reads("after that", OTHER, AT(i, "state"), "ENOENT");
            reads("excluded", EXCLUDED, AT(i, "state"), "stock");
            reads("after that", OTHER, AT(i, "state"), "ENOENT");
        }
    }
}
CASE(after_restart, "a hidden name stays hidden after an excluded app has read it, also when the driver was unloaded and loaded again")
{
    boot_kernfs();
    for (int n = 0; n < 2; n++) {
        must(uid_exclude(EXCLUDED));
        EACH_TREE(i) { must(rule_hide(AT(i, "state"))); turns(AT(i, "state"), OTHER, EXCLUDED); }
        expect_ok("unload", unload());
        settle();
        EACH_TREE(i) reads("without the driver", OTHER, AT(i, "state"), "stock");
        must(load());
    }
}
CASE(changed_rule, "a name that was hidden from one app is hidden from another one instead, both have read it")
{
    boot_kernfs();
    EACH_TREE(i) {
        const char *path = AT(i, "state");
        must(rule_for(path, NULL, HIDE, ONLY(OTHER)));
        turns(path, OTHER, EXCLUDED);
        must(rule_del_for(path, ONLY(OTHER)));
        must(rule_for(path, NULL, HIDE, ONLY(EXCLUDED)));
        turns(path, EXCLUDED, OTHER);
    }
}
CASE(file_rule, "a rule with a file of a module answers EOPNOTSUPP, also after an excluded app has read the stock file")
{
    boot_kernfs();
    must(uid_exclude(EXCLUDED));
    EACH_TREE(i) {
        must(rule(AT(i, "state"), "/data/mod/new"));
        for (int n = 0; n < 2; n++) {
            reads("the rule", OTHER, AT(i, "state"), "EOPNOTSUPP");
            reads("excluded", EXCLUDED, AT(i, "state"), "stock");
        }
    }
}

/* ---- what stays ---- */
CASE(effect_at_once, "a cached name is hidden with its rule at once and is back at once when the rule is deleted or all are cleared")
{
    boot_kernfs();
    must(uid_exclude(EXCLUDED));
    EACH_TREE(i) {
        const char *path = AT(i, "state");
        for (int n = 0; n < 2; n++) {
            reads("no rule", OTHER, path, "stock");
            reads("no rule", EXCLUDED, path, "stock");
            must(rule_hide(path));
            reads("hidden", OTHER, path, "ENOENT");
            expect_int("is it listed", strstr(ls(OTHER, trees[i].top), "state") != NULL, 0);
            reads("excluded", EXCLUDED, path, "stock");
            must(n ? clear_rules() : rule_del(path));
            reads("rule gone", OTHER, path, "stock");
        }
    }
}
CASE(neighbours, "the other names of the folder, its listing and what is below stay for everybody")
{
    boot_kernfs();
    must(uid_exclude(EXCLUDED));
    EACH_TREE(i) {
        static const uid_t uids[] = { OTHER, EXCLUDED, 0, OTHER };
        const char *stock = ls(EXCLUDED, trees[i].top);
        must(rule_hide(AT(i, "state")));
        for (int n = 0; n < (int)ARRAY_SIZE(uids); n++) {
            reads("a neighbour", uids[n], AT(i, "other"), "other");
            reads("below", uids[n], AT(i, "group/tasks"), "1");
            expect_int("is it listed", strstr(ls(uids[n], trees[i].top), "state") != NULL, uids[n] == EXCLUDED);
        }
        expect_str("the excluded app's list", ls(EXCLUDED, trees[i].top), stock);
    }
}
CASE(device_goes, "a device goes while a rule for its name is there: gone for an excluded app that had read it; the next one with its name is seen")
{
    boot_kernfs();
    must(uid_exclude(EXCLUDED));
    EACH_TREE(i) {
        must(rule_hide(AT(i, "state")));
        reads("there", EXCLUDED, AT(i, "state"), "stock");
        goes(trees[i].top, "state");
        reads("gone", EXCLUDED, AT(i, "state"), "ENOENT");
        comes(trees[i].top, "state", "next");
        reads("the next one", EXCLUDED, AT(i, "state"), "next");
        goes(trees[i].top, "state");
        must(rule_del(AT(i, "state")));
        reads("gone, without the rule", OTHER, AT(i, "state"), "ENOENT");
    }
}
static struct file *open_state(int i)
{
    struct file *f;
    as(EXCLUDED);
    f = sys_open(AT(i, "state"), O_RDONLY, 0);
    if (IS_ERR(f)) case_error("open: %s", error_name(PTR_ERR(f)));
    as(0);
    return f;
}
CASE(open_path, "the path of a hidden file that an excluded app has open is the plain one, as without the driver")
{
    boot_kernfs();
    must(uid_exclude(EXCLUDED));
    EACH_TREE(i) {
        struct file *f;
        must(rule_hide(AT(i, "state")));
        f = open_state(i);
        expect_str("the path", file_path(f), AT(i, "state"));
        (void)cat(OTHER, AT(i, "state"));
        expect_str("after another app has asked for it", file_path(f), AT(i, "state"));
        (void)cat(EXCLUDED, AT(i, "state"));
        expect_str("after the excluded app has read it again", file_path(f), AT(i, "state"));
        sys_close(f);
    }
}
CASE(open_over_unload, "an excluded app keeps a hidden file open while others ask for it, the rule is deleted and the driver unloaded")
{
    struct file *f[ARRAY_SIZE(trees)];
    boot_kernfs();
    must(uid_exclude(EXCLUDED));
    EACH_TREE(i) {
        must(rule_hide(AT(i, "state")));
        f[i] = open_state(i);
        (void)cat(OTHER, AT(i, "state"));
        if (i) must(rule_del(AT(i, "state")));
    }
    expect_ok("unload", unload());
    settle();
    EACH_TREE(i) {
        char buf[16] = "";
        as(EXCLUDED);
        expect_int("read on", sys_read(f[i], buf, 8), 5);
        expect_str("the text", buf, "stock");
        sys_close(f[i]);
        as(0);
        reads("without the driver", OTHER, AT(i, "state"), "stock");
    }
}
CASE(mount_stays, "a filesystem mounted on a folder that one app may not see stays there for the others when that app asks for it")
{
    boot_kernfs();
    make_dir("/sys/fs/bpf", 0755);
    mount_fs(FS_TMPFS, "/sys/fs/bpf", 0)->s_magic = BPF_FS_MAGIC;
    make_file("/sys/fs/bpf/map", "map");
    must(rule_for("/sys/fs/bpf", NULL, HIDE, ONLY(OTHER)));
    for (int n = 0; n < 2; n++) {
        reads("the others", 0, "/sys/fs/bpf/map", "map");
        (void)cat(OTHER, "/sys/fs/bpf/map");
        reads("the others", 0, "/sys/fs/bpf/map", "map");
    }
    must(rule_del_for("/sys/fs/bpf", ONLY(OTHER)));
    reads("without the rule", OTHER, "/sys/fs/bpf/map", "map");
}
CASE(file_mount_stays, "a file mounted on a name that one app may not see stays there for the others when that app asks for it")
{
    boot_kernfs();
    make_file("/data/mod/over", "mounted");
    EACH_TREE(i) {
        const char *path = AT(i, "state");
        must(rule_for(path, NULL, HIDE, ONLY(OTHER)));
        bind_mount("/data/mod/over", path);
        for (int n = 0; n < 3; n++) {
            reads("root", 0, path, "mounted");
            reads("another app", EXCLUDED, path, "mounted");
            (void)cat(OTHER, path);
        }
    }
}
CASE(real_file_here, "a rule leads to a file on sysfs or cgroup: the filesystem keeps its own operations, and a rule with a file of a module on it still answers EOPNOTSUPP")
{
    boot_kernfs();
    EACH_TREE(i) {
        struct super_block *sb = disk_node(trees[i].top)->sb;
        const struct super_operations *own = sb->s_op;
        const char *from = text("/system/etc/real%d", i);
        must(rule(from, AT(i, "state")));
        reads("the rule that leads there", OTHER, from, "stock");
        expect_int("its own operations", sb->s_op == own, 1);
        must(rule(AT(i, "other"), "/data/mod/new"));
        reads("a rule on it", OTHER, AT(i, "other"), "EOPNOTSUPP");
        expect_int("its own operations", sb->s_op == own, 1);
    }
}
CASE(included_again, "an app that is no longer excluded does not see the hidden name once the caches are gone")
{
    boot_kernfs();
    must(uid_exclude(EXCLUDED));
    EACH_TREE(i) { must(rule_hide(AT(i, "state"))); reads("excluded", EXCLUDED, AT(i, "state"), "stock"); }
    must(uid_include(EXCLUDED));
    drop_caches();
    EACH_TREE(i) reads("no longer", EXCLUDED, AT(i, "state"), "ENOENT");
}

/* a name comes while a rule for one app is there: root's lookup leaves the entry that then becomes the name. simple_lookup() and
 * d_instantiate(), as in debugfs, tracefs and bpffs */
static void only_copy(unsigned long magic, const char *top)
{
    const char *path = text("%s/name", top);
    struct file *f;
    boot();
    mount_fs(FS_TMPFS, top, 0)->s_magic = magic;
    make_file(text("%s/other", top), "other");
    must(rule_for(path, NULL, HIDE, ONLY(OTHER)));
    f = sys_open(path, O_CREAT | O_EXCL | O_WRONLY, 0644);
    if (IS_ERR(f)) case_error("create: %s", error_name(PTR_ERR(f)));
    expect_int("write", sys_write(f, "stock", 5), 5);
    sys_close(f);
    for (int n = 0; n < 2; n++) {
        reads("root", 0, path, "stock");
        (void)cat(OTHER, path);
        (void)ls(OTHER, top);
        reads("root, after the app of the rule", 0, path, "stock");
        reads("another app", EXCLUDED, path, "stock");
        reads("its neighbour", OTHER, text("%s/other", top), "other");
        drop_caches();
    }
    must(rule_del_for(path, ONLY(OTHER)));
    reads("without the rule", OTHER, path, "stock");
    expect_ok("unload", unload());
    settle();
    reads("without the driver", OTHER, path, "stock");
}
CASE(only_copy_debugfs, "debugfs: a name that comes while a rule hides it from one app is never lost") { only_copy(DEBUGFS_MAGIC, "/debug"); }
CASE(only_copy_tracefs, "tracefs: the same") { only_copy(TRACEFS_MAGIC, "/tracing"); }
CASE(only_copy_bpf, "bpffs: the same") { only_copy(BPF_FS_MAGIC, "/bpf"); }
CASE(only_copy_securityfs, "securityfs: the same") { only_copy(SECURITYFS_MAGIC, "/security"); }
CASE(only_copy_selinux, "selinuxfs: the same") { only_copy(SELINUX_MAGIC, "/selinux"); }
CASE(only_copy_devpts, "devpts: the same") { only_copy(DEVPTS_SUPER_MAGIC, "/pts"); }
/* configfs has no lookup for its folders either; the driver does not know it as one of these, so only the names without a rule count */
CASE(neighbours_configfs, "configfs: the folders and files beside a hidden name stay for everybody, also when they come later")
{
    static const uid_t uids[] = { EXCLUDED, OTHER, 0 };
    boot();
    mount_fs(FS_TMPFS, "/config", 0)->s_magic = 0x62656570; /* CONFIGFS_MAGIC of fs/configfs/mount.c */
    make_file("/config/usb_gadget/g1/UDC", "none");
    must(uid_exclude(EXCLUDED));
    must(rule_hide("/config/hidden"));
    must(rule_hide("/config/usb_gadget/hidden"));
    must(sys_mkdir("/config/usb_gadget/g2", 0755));
    for (int n = 0; n < 2; n++) {
        for (int i = 0; i < (int)ARRAY_SIZE(uids); i++) {
            expect_str("the hidden name", look(uids[i], "/config/usb_gadget/hidden"), "ENOENT");
            expect_str("the list", ls(uids[i], "/config/usb_gadget"), "g1 g2");
            expect_str("the new folder", look(uids[i], "/config/usb_gadget/g2"), "folder");
            reads("a file", uids[i], "/config/usb_gadget/g1/UDC", "none");
        }
        drop_caches();
    }
}
