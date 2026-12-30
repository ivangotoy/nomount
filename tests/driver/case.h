/* Part of kernel.h: what a case is written with. README.md lists it. */

/* ---- the cases of a program ---- */
struct test_case { const char *name, *text; void (*run)(void); int line; struct test_case *next; };
static struct test_case *test_cases;
#define CASE(id, words) \
    static void case_##id(void); \
    static struct test_case info_##id = { #id, words, case_##id, __LINE__, NULL }; \
    __attribute__((constructor)) static void add_##id(void) \
    { \
        struct test_case **p = &test_cases; \
        while (*p && (*p)->line < info_##id.line) p = &(*p)->next; \
        info_##id.next = *p; \
        *p = &info_##id; \
    } \
    static void case_##id(void)

/* ---- texts ---- */
static char *text(const char *f, ...)
{
    char *s = NULL;
    va_list v;
    int n;
    va_start(v, f);
    n = vsnprintf(NULL, 0, f, v);
    va_end(v);
    s = malloc(n + 1);
    va_start(v, f);
    vsnprintf(s, n + 1, f, v);
    va_end(v);
    return s;
}
static const char *error_name(long e)
{
    static const struct { int e; const char *name; } names[] = {
#define E(x) { x, #x }
        E(EPERM), E(ENOENT), E(EIO), E(ENXIO), E(EBADF), E(ECHILD), E(EAGAIN), E(ENOMEM), E(EACCES), E(EFAULT), E(EBUSY), E(EEXIST), E(EXDEV), E(ENODEV),
        E(ENOTDIR), E(EISDIR), E(EINVAL), E(ENOTTY), E(EFBIG), E(ENOSPC), E(ESPIPE), E(EROFS), E(ERANGE), E(ENAMETOOLONG), E(ENOTEMPTY), E(ELOOP),
        E(ENODATA), E(EOVERFLOW), E(EOPNOTSUPP), E(ESTALE), E(ECANCELED), E(ESHUTDOWN), E(EINTR), E(ENOEXEC), E(ENOSYS),
#undef E
    };
    if (e >= 0) return "ok";
    for (size_t i = 0; i < ARRAY_SIZE(names); i++) if (names[i].e == -e) return names[i].name;
    return text("error %ld", -e);
}

static void expect_str(const char *what, const char *got, const char *want)
{
    if (!strcmp(got, want)) return;
    printf("%s\n    expected: %s\n    came:     %s\n", what, want, got);
    fflush(stdout);
    wrong = 1;
}
static void expect_int(const char *what, long long got, long long want)
{
    if (got != want) expect_str(what, text("%lld", got), text("%lld", want));
}
/* the result of a call: "ok" or the name of the error */
#define expect_ok(what, call) expect_str(what, error_name(call), "ok")
#define expect_error(what, call, e) expect_str(what, error_name(call), #e)
/* for the preparation of a case: anything but success is a mistake in the case */
#define must(call) do { long m_ = (call); if (m_ < 0) case_error("%s: %s", #call, error_name(m_)); } while (0)

/* ---- who calls ---- */
/* every uid has a process of its own; @nr tells several processes of one uid apart */
static struct task_struct *as_process(uid_t uid, int nr)
{
    struct task_struct *was = current, *t;
    int pid = 1000 + (int)uid * 100 + nr;
    for (t = all_tasks; t; t = t->next) if (t->pid == pid) break;
    if (!t) {
        t = calloc(1, sizeof(*t));
        t->pid = pid;
        t->cred = (struct cred){ { uid }, { uid } };
        t->next = all_tasks;
        all_tasks = t;
    }
    current = t;
    return was;
}
static struct task_struct *as(uid_t uid)
{
    struct task_struct *was = current;
    if (current->cred.fsuid.val == uid) return was;
    if (uid) return as_process(uid, 0);
    current = &task_shell;
    return was;
}
static struct task_struct *as_init(void)
{
    static struct task_struct init = { .pid = 1 };
    struct task_struct *was = current;
    current = &init;
    return was;
}

/* ---- a call that stops in the middle, or waits, while others go on ---- */
static struct flow *start_until(const char *where, uid_t uid, void (*fn)(void *), void *arg)
{
    static int nr;
    struct flow *f = calloc(1, sizeof(*f)), **p = &all_flows;
    struct task_struct *was = as_process(uid, ++nr);
    f->task = current;
    current = was;
    f->fn = fn;
    f->arg = arg;
    f->stop_at = where;
    while (*p) p = &(*p)->next;
    *p = f;
    if (pthread_create(&f->thread, NULL, flow_main, f)) case_error("no thread");
    run_flow(f);
    if (where && f->stop_at && f->done) case_error("the call never came to %s", where);
    return f;
}
static struct flow *start(uid_t uid, void (*fn)(void *), void *arg) { return start_until(NULL, uid, fn, arg); }
static bool flow_done(void *f) { return ((struct flow *)f)->done; }
static void finish(struct flow *f) { while (!flow_done(f)) run_others(f, "another call to end"); }

/* ---- filesystems ---- */
static struct super_block *new_super(int kind, unsigned int flags)
{
    static int dev;
    const struct fs_type *t = &fs_types[kind];
    struct super_block *sb = kzalloc(sizeof(*sb), GFP_KERNEL);

    if (kind == FS_EROFS || kind == FS_SQUASHFS || kind == FS_OVERLAY) flags |= RO;
    INIT_LIST_HEAD(&sb->s_inodes);
    INIT_LIST_HEAD(&sb->s_dentries);
    list_add_tail(&sb->s_list, &all_sbs);
    sb->s_dev = ++dev;
    snprintf(sb->s_id, sizeof(sb->s_id), "%s %d", t->name, dev);
    sb->s_blocksize = 4096;
    sb->s_magic = t->magic;
    sb->s_maxbytes = kind == FS_EXT4 ? (1LL << 44) - 4096 : MAX_LFS_FILESIZE;
    sb->s_flags = SB_ACTIVE | (flags & RO ? SB_RDONLY : 0) | (flags & CASEFOLD) << 8;
    sb->s_op = t->s_op;
    sb->s_export_op = t->export_op;
    sb->s_xattr = t->xattr;
    sb->s_d_op = t->d_op;
#if FROM(6, 9)
    if (flags & CASEFOLD) sb->s_d_op = &ci_dentry_ops;
#endif
    sb->kind = kind;
    init_rwsem(&sb->s_umount);
    sb->s_umount.lock.name = "sb->s_umount";
    mutex_init(&sb->s_vfs_rename_mutex);
    sb->s_vfs_rename_mutex.lock.name = "sb->s_vfs_rename_mutex";
    spin_lock_init(&sb->s_inode_list_lock);
    sb->s_inode_list_lock.lock.name = "sb->s_inode_list_lock";
    return sb;
}
static void set_root(struct super_block *sb, struct inode *inode)
{
    sb->s_root = d_alloc(sb, NULL, &(struct qstr)QSTR_INIT("/", 1));
    d_instantiate(sb->s_root, inode);
}

/* a new mount of @root at @at; "/" is the first one */
static struct vfsmount *attach_mount(struct super_block *sb, struct dentry *root, const char *at)
{
    struct mount *m = kzalloc(sizeof(*m), GFP_KERNEL), **p = &all_mounts;
    m->mnt = (struct vfsmount){ dget(root), sb, 0 };
    m->mnt_count = 1;
    sb->mounts++;
    if (root_mnt) {
        struct path where;
        long err = path_lookup(at, LOOKUP_FOLLOW, NULL, &where);
        if (err) case_error("the mount point %s: %s", at, error_name(err));
        m->mnt_parent = real_mount(where.mnt);
        m->mnt_mountpoint = where.dentry; /* the references go with the mount */
        where.dentry->d_flags |= DCACHE_MOUNTED;
        done(0);
    } else root_mnt = &m->mnt;
    while (*p) p = &(*p)->next;
    *p = m;
    return &m->mnt;
}

/* the node of a path, without the dentry cache; the text behind the last found name in @rest */
static struct node *node_at(const char *path, const char **rest)
{
    struct mount *at = real_mount(root_mnt), *m;
    struct node *n = FS_I(root_mnt->mnt_root->d_inode)->node;
    for (;;) {
        const char *end;
        struct entry *e;
again:
        for (m = all_mounts; m; m = m->next)
            if (m->mnt_parent == at && m->mnt_mountpoint->d_inode && FS_I(m->mnt_mountpoint->d_inode)->node == n) {
                at = m;
                n = FS_I(m->mnt.mnt_root->d_inode)->node;
                goto again;
            }
        while (*path == '/') path++;
        *rest = path;
        if (!*path) return n;
        for (end = path; *end && *end != '/'; end++) { }
        if (n->sb->kind == FS_OVERLAY) case_error("make what is below an overlay in its layers, before the mount");
        if (!(e = find_entry(n, path, end - path))) return n;
        n = e->node;
        path = end;
    }
}

static struct dentry *cached_dentry(struct node *dir, const char *name)
{
    struct inode *inode;
    struct dentry *d, *c;
    list_for_each_entry(inode, &dir->sb->s_inodes, i_sb_list) {
        if (FS_I(inode)->node != dir || !inode->i_dentry.first) continue;
        d = container_of(inode->i_dentry.first, struct dentry, d_u.d_alias);
        if (!name) return d;
        list_for_each_entry(c, &d->d_subdirs, d_child) if (c->hashed && !strcmp(c->d_name.name, name)) return c;
    }
    return NULL;
}

/* makes the name @path and the folders above it, straight on the disk: before the first use of the name */
static struct node *make_node(const char *path, umode_t mode, struct node *use)
{
    const char *rest;
    struct node *dir = node_at(path, &rest), *n;
    if (!*rest) {
        if (S_ISDIR(mode) && S_ISDIR(dir->mode) && !use) { dir->mode = mode; return dir; }
        case_error("%s is there already", path);
    }
    for (;;) {
        const char *end = strchr(rest, '/');
        char *name = end ? strndup(rest, end - rest) : strdup(rest);
        struct entry *e;
        if (!S_ISDIR(dir->mode)) case_error("%s: what is above is no folder", path);
        if (dir->sb->kind != FS_TMPFS && cached_dentry(dir, name)) case_error("%s was looked up before it was made: use a sys_ call", path);
        n = !end && use ? use : new_node(dir->sb, end ? S_IFDIR | 0755 : mode);
        if (S_ISDIR(n->mode)) { dir->nlink++; n->flags |= dir->flags & S_CASEFOLD; }
        e = add_entry(dir, name, strlen(name), n);
        if (dir->sb->kind == FS_TMPFS) { /* a name of a tmpfs is a dentry */
            struct dentry *parent = dir->pin ? dir->pin : dir->sb->s_root;
            struct qstr q = QSTR_INIT(e->name, (u32)strlen(e->name));
            hash_name(parent, &q);
            n->pin = d_alloc(dir->sb, parent, &q);
            set_simple_dops(n->pin);
            n->pin->d_fsdata = (void *)(uintptr_t)dir->next_offset++;
            n->pin->pinned = true;
        }
        free(name);
        if (!end || !end[strspn(end, "/")]) return n;
        if (n->pin) d_add(n->pin, fs_iget(dir->sb, n));
        dir = n;
        rest = end + strspn(end, "/");
    }
}
static struct node *node_ready(struct node *n)
{
    if (n->pin && !n->pin->d_inode) d_add(n->pin, fs_iget(n->sb, n));
    return n;
}
static struct node *make_dir(const char *path, umode_t mode) { return node_ready(make_node(path, S_IFDIR | mode, NULL)); }
static struct node *make_file_as(const char *path, const char *content, umode_t mode, uid_t uid, gid_t gid)
{
    struct node *n = make_node(path, S_IFREG | mode, NULL);
    n->data = strdup(content);
    n->length = strlen(content);
    n->size = n->length;
    n->uid.val = uid;
    n->gid.val = gid;
    return node_ready(n);
}
static struct node *make_file(const char *path, const char *content) { return make_file_as(path, content, 0644, 0, 0); }
static struct node *make_link(const char *path, const char *target)
{
    struct node *n = make_node(path, S_IFLNK | 0777, NULL);
    n->target = strdup(target);
    return node_ready(n);
}
/* the device 0/0 that hides a name in the upper layer of an overlay */
static struct node *make_whiteout(const char *path) { return node_ready(make_node(path, S_IFCHR, NULL)); }
static struct node *make_hard_link(const char *path, const char *old)
{
    const char *rest;
    struct node *n = node_at(old, &rest);
    if (*rest || S_ISDIR(n->mode) || n->sb->kind == FS_TMPFS) case_error("no hard link to %s", old);
    n->nlink++;
    return make_node(path, 0, n);
}
/* a case-insensitive folder; the mount needs the flag CASEFOLD */
static struct node *make_casefold(const char *path)
{
    struct node *n = make_dir(path, 0755);
    if (!(n->sb->s_flags & (CASEFOLD << 8))) case_error("%s: mount_fs() without CASEFOLD", path);
    n->flags |= S_CASEFOLD;
    return n;
}
static struct node *disk_node(const char *path)
{
    const char *rest;
    struct node *n = node_at(path, &rest);
    if (*rest) case_error("%s is not on the disk", path);
    return n;
}
static void set_label(const char *path, const char *label) { set_node_xattr(disk_node(path), XATTR_NAME_SELINUX, label, strlen(label) + 1); }
/* how often a name is in the folder on the disk */
static int on_disk(const char *folder, const char *name)
{
    int n = 0;
    for (struct entry *e = disk_node(folder)->entries; e; e = e->next) n += !strcmp(e->name, name);
    return n;
}

static struct super_block *mount_fs(int kind, const char *at, unsigned int flags)
{
    struct super_block *sb = new_super(kind, flags);
    sb->root = new_node(sb, S_IFDIR | 0755);
    set_root(sb, fs_iget(sb, sb->root));
    if (sb->kind == FS_FUSE) fuse_entry_valid(sb->s_root);
    if (root_mnt) { const char *rest; node_at(at, &rest); if (*rest) make_dir(at, 0755); }
    attach_mount(sb, sb->s_root, at);
    return sb;
}
/* an overlay of folders that exist; @upper may be NULL. It is read-only */
static struct super_block *mount_overlay(const char *at, const char *upper, const char *lower)
{
    struct super_block *sb = new_super(FS_OVERLAY, RO);
    struct node *n = calloc(1, sizeof(*n));
    const char *rest;
    n->sb = sb;
    if (upper) must(path_lookup(upper, LOOKUP_FOLLOW | LOOKUP_DIRECTORY, NULL, &sb->upper));
    if (lower) must(path_lookup(lower, LOOKUP_FOLLOW | LOOKUP_DIRECTORY, NULL, &sb->lower));
    n->upper = sb->upper;
    n->lower = sb->lower;
    if (upper) path_get(&n->upper);
    if (lower) path_get(&n->lower);
    set_root(sb, ovl_get_inode(sb, n));
    sb->s_root->d_flags &= ~DCACHE_OP_REVALIDATE;
    node_at(at, &rest);
    if (*rest) make_dir(at, 0755);
    attach_mount(sb, sb->s_root, at);
    return sb;
}
static struct vfsmount *bind_mount(const char *from, const char *at)
{
    struct path p;
    struct vfsmount *m;
    const char *rest;
    must(path_lookup(from, LOOKUP_FOLLOW, NULL, &p));
    node_at(at, &rest);
    if (*rest && d_is_dir(p.dentry)) make_dir(at, 0755);
    else if (*rest) make_file(at, "");
    m = attach_mount(p.mnt->mnt_sb, p.dentry, at);
    path_put(&p);
    return m;
}

/* memory pressure: unused dentries and inodes go (the shrinkers of the VFS; the driver has none) */
static void drop_caches(void)
{
    struct super_block *sb;
    list_for_each_entry(sb, &all_sbs, s_list) { shrink_dcache_sb(sb); evict_unused(sb); }
    done(0);
}
/* time passes: work and RCU callbacks run until none is left */
static void settle(void) { while (work_run() || rcu_run()) { } done(0); }

/* ---- the driver: load, unload, requests ---- */
static void check_tables(void);
static void check_references(void);
static bool stays_loaded; /* set by a case that ends without an unload */

static int load(void)
{
    int err;
    driver_gone = false;
    this_module.live = true;
    err = driver_init();
    if (err) this_module.live = false;
    return err;
}

/* delete_module(), free_module(), also with the use count that the driver keeps for itself: every case ends with it, to see
 * that the exit gives everything back. rmmod() is what a user gets */
static int unload(void)
{
    if (!this_module.live) return -ENOENT;
    if (this_module.refs > this_module.pinned) return -EAGAIN;
    this_module.refs = this_module.pinned = 0;
    nm_pinned = false; /* the next load has new memory */
    this_module.live = false;
    driver_exit();
    driver_gone = true;
    for (struct flow *f = all_flows; f; f = f->next)
        if (!f->done && f->task->in_driver) fault("the driver is unloaded while process %d is in its %s", f->task->pid, f->task->driver_op);
    for (struct rcu_head *h = rcu_first; h; h = h->next) if (h->driver) fault("the driver is unloaded while an RCU callback of it waits");
    if (work_queue) fault("the driver is unloaded while a work item of it waits");
    check_tables();
    done(0);
    return 0;
}

static int __attribute__((unused)) rmmod(void) { return this_module.live && this_module.refs ? -EAGAIN : unload(); }

/* a request as nm sends it: the address of a page in the payload of add_key(); several rules go in one request */
static size_t request_size;
#define request ((struct nm_payload *)user_area)
static void request_begin(u32 cmd)
{
    memset(user_area, 0, sizeof(struct nm_payload));
    request->magic = NM_MAGIC_SIG;
    request->cmd = cmd;
    request->status = INT_MIN;
    request_size = 0;
}
static void request_put(const void *p, size_t n)
{
    if (offsetof(struct nm_payload, buffer) + request_size + n > sizeof(user_area)) case_error("the request is too long");
    memcpy(request->buffer + request_size, p, n);
    request_size += n;
    request->data_size = request_size;
}
/* returns the status of the driver, or the error when no driver answers */
static int request_send(void)
{
    struct task_struct *was = as(0);
    size_t size = offsetof(struct nm_payload, buffer) + request_size;
    struct nm_key_payload kp = { .user_addr = (u64)(uintptr_t)user_area, .total_size = (u32)size };
    u64 address = (u64)(uintptr_t)user_area;
    long err = size <= sizeof(struct nm_payload) ? sys_add_key("nomount", &address, sizeof(address)) : sys_add_key("nomount", &kp, sizeof(kp));
    current = was;
    return err == -ECANCELED ? request->status : (int)err;
}
struct who { unsigned int uid, uid_end, deny_start, deny_end; };
#define EVERYBODY ((struct who){ 0, 0, 0, 0 })
#define ONLY(u) ((struct who){ u, u, 0, 0 })
#define UIDS(a, b) ((struct who){ a, b, 0, 0 })
#define ALL_BUT(a, b) ((struct who){ 0, UINT_MAX, a, b })
#define HIDE NM_FLAG_WHITEOUT
#define REPLACE NM_FLAG_OPAQUE
static void put_rule(const char *path, const char *real, u32 flags, struct who w)
{
    struct nm_rule_hdr h = { .flags = flags, .uid = w.uid, .uid_end = w.uid_end, .deny_start = w.deny_start, .deny_end = w.deny_end,
                             .v_len = (u16)strlen(path), .r_len = real ? (u16)strlen(real) : 0 };
    request_put(&h, sizeof(h));
    request_put(path, h.v_len);
    if (real) request_put(real, h.r_len);
}
static void put_del(const char *path, struct who w)
{
    struct nm_del_hdr h = { .uid = w.uid, .uid_end = w.uid_end, .deny_start = w.deny_start, .deny_end = w.deny_end, .v_len = (u16)strlen(path) };
    request_put(&h, sizeof(h));
    request_put(path, h.v_len);
}
static int rule_for(const char *path, const char *real, u32 flags, struct who w)
{
    request_begin(NM_CMD_ADD_RULE);
    put_rule(path, real, flags, w);
    return request_send();
}
static int rule(const char *path, const char *real) { return rule_for(path, real, 0, EVERYBODY); }
static int rule_hide(const char *path) { return rule_for(path, NULL, HIDE, EVERYBODY); }
static int rule_replace(const char *path, const char *real) { return rule_for(path, real, REPLACE, EVERYBODY); }
static int rule_del_for(const char *path, struct who w)
{
    request_begin(NM_CMD_DEL_RULE);
    put_del(path, w);
    return request_send();
}
static int rule_del(const char *path) { return rule_del_for(path, EVERYBODY); }
static int command(u32 cmd, u32 uid, u32 arg)
{
    request_begin(cmd);
    request->target_uid = uid;
    request->arg1 = arg;
    return request_send();
}
#define uid_exclude(u) command(NM_CMD_ADD_UID, u, 0)
#define uid_include(u) command(NM_CMD_DEL_UID, u, 0)
#define exclude_isolated(on) command(NM_CMD_BLOCK_ISOLATED_UIDS, 0, on)
#define clear_rules() command(NM_CMD_CLEAR_RULES, 0, 0)
#define clear_all() command(NM_CMD_CLEAR_ALL, 0, 0)

static int by_text(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
static char *sorted(char **lines, size_t n, const char *between)
{
    size_t len = 1;
    char *all;
    if (n) qsort(lines, n, sizeof(*lines), by_text);
    for (size_t i = 0; i < n; i++) len += strlen(lines[i]) + strlen(between);
    all = calloc(1, len);
    for (size_t i = 0; i < n; i++) { strcat(all, lines[i]); if (i + 1 < n) strcat(all, between); }
    return all;
}
/* nm list, sorted, "; " between the rules */
static const char *rules(void)
{
    static char *lines[4096];
    size_t n = 0;
    u32 next = 0;
    do {
        int err = command(NM_CMD_GET_LIST, 0, next);
        char *p = request->buffer, *end = p + request->data_size;
        if (err) return error_name(err);
        next = request->arg1;
        while (p < end) {
            struct nm_rule_hdr h;
            char *who, *line;
            memcpy(&h, p, sizeof(h));
            p += sizeof(h);
            who = !h.uid && !h.uid_end ? text("") : h.uid == h.uid_end ? text(" uid %u", h.uid) : text(" uids %u-%u", h.uid, h.uid_end);
            if (h.deny_start) who = text("%s not %u-%u", who, h.deny_start, h.deny_end);
            line = h.flags & HIDE ? text("%.*s hidden%s", h.v_len, p, who) :
                   text("%.*s %s %.*s%s", h.v_len, p, h.flags & REPLACE ? "=>" : "->", h.r_len, p + h.v_len, who);
            if (n < ARRAY_SIZE(lines)) lines[n++] = line;
            p += h.v_len + h.r_len;
        }
    } while (next != ~0U && request->data_size);
    return sorted(lines, n, "; ");
}

/* ---- what a process sees ---- */
/* the text of a file, or the name of the error */
static const char *cat(uid_t uid, const char *path)
{
    static char buf[1 << 16];
    struct task_struct *was = as(uid);
    struct file *f = sys_open(path, O_RDONLY, 0);
    const char *out;
    if (IS_ERR(f)) out = error_name(PTR_ERR(f));
    else {
        long n, all = 0;
        while ((n = sys_read(f, buf + all, 4096)) > 0 && all < (long)sizeof(buf) - 8192) all += n;
        out = n < 0 ? error_name(n) : text("%.*s", (int)all, buf);
        sys_close(f);
    }
    current = was;
    return out;
}
/* "file", "folder", "device", "link to x", or the name of the error */
static const char *look(uid_t uid, const char *path)
{
    struct task_struct *was = as(uid);
    struct kstat st;
    char to[PATH_MAX];
    long err = sys_lstat(path, &st);
    const char *out = err ? error_name(err) : S_ISREG(st.mode) ? "file" : S_ISDIR(st.mode) ? "folder" : S_ISLNK(st.mode) ? NULL : "device";
    if (!out) out = (err = sys_readlink(path, to, sizeof(to))) < 0 ? error_name(err) : text("link to %s", to);
    current = was;
    return out;
}
/* the names in a folder, sorted, without "." and ".."; read with buffers of @size bytes, by a 32-bit program if @compat */
static const char *ls_with(uid_t uid, const char *path, size_t size, bool compat)
{
    static char *names[8192];
    struct task_struct *was = as(uid);
    struct file *f;
    size_t n = 0;
    int dots = 0;
    char *buf = malloc(size);
    const char *out = NULL;
    long got = 0;

    current->compat = compat;
    f = sys_open(path, O_RDONLY | O_DIRECTORY, 0);
    if (IS_ERR(f)) out = error_name(PTR_ERR(f));
    for (int calls = 0; !out && (got = sys_getdents(f, buf, size)) > 0; calls++) {
        for (long at = 0; at < got && n < ARRAY_SIZE(names); at += ((struct dirent64 *)(buf + at))->d_reclen) {
            const char *name = ((struct dirent64 *)(buf + at))->d_name;
            if (!strcmp(name, ".") || !strcmp(name, "..")) dots++;
            else names[n++] = strdup(name);
        }
        if (calls > 100000) fatal("the listing of %s never ends", path);
    }
    if (!out) {
        out = got < 0 ? error_name(got) : dots != 2 ? text("%d times \".\" and \"..\": %s", dots, sorted(names, n, " ")) : sorted(names, n, " ");
        sys_close(f);
    }
    free(buf);
    current->compat = false;
    current = was;
    return out;
}
static const char *ls(uid_t uid, const char *path) { return ls_with(uid, path, 32768, false); }
/* an inotify watch of @uid on a folder; events(): what came since the last call, "open x, access x", "/" behind a folder */
static struct watch *watch(uid_t uid, const char *path)
{
    struct task_struct *was = as(uid);
    struct watch *w = sys_inotify_watch(path);
    if (IS_ERR(w)) case_error("no watch on %s: %s", path, error_name(PTR_ERR(w)));
    current = was;
    return w;
}
static const char *events(struct watch *w)
{
    const char *out = *w->log ? text("%s", w->log) : "nothing";
    *w->log = 0;
    w->last = 0;
    return out;
}
#define unwatch(w) sys_inotify_unwatch(w)
/* what /proc shows for an open file or a mapping (d_path) */
static const char *file_path(struct file *f)
{
    static char buf[PATH_MAX];
    char *p = d_path(&f->f_path, buf, sizeof(buf));
    return IS_ERR(p) ? error_name(PTR_ERR(p)) : text("%s", p);
}

/* ---- "/" on a read-only system filesystem, "/data" on a writable one, the driver loaded ---- */
static void boot_with(int root_kind, int data_kind, unsigned int data_flags)
{
    mount_fs(root_kind, "/", 0);
    make_dir("/system/etc", 0755);
    make_file("/system/etc/hosts", "stock hosts");
    make_file("/system/etc/passwd", "stock passwd");
    make_dir("/system/app/Clock", 0755);
    make_file("/system/app/Clock/Clock.apk", "stock clock");
    mount_fs(data_kind, "/data", data_flags);
    make_dir("/data/mod", 0755);
    must(load());
}
static void boot(void) { boot_with(FS_EROFS, FS_F2FS, 0); }

/* ---- checks behind the unload and at the end ---- */
static const char *dentry_path(struct dentry *d)
{
    char *s = text("%s", "");
    for (; !IS_ROOT(d); d = d->d_parent) s = text("/%s%s", d->d_name.name, s);
    return text("%s:%s", d->d_sb->s_id, *s ? s : "/");
}
static const char *inode_path(struct inode *inode)
{
    return inode->i_dentry.first ? dentry_path(container_of(inode->i_dentry.first, struct dentry, d_u.d_alias)) : text("%s: inode %lu", inode->i_sb->s_id, inode->i_ino);
}
/* nothing the kernel still uses may lead into the unloaded driver */
static void check_tables(void)
{
    struct super_block *sb;
    struct inode *inode;
    struct dentry *d;
    list_for_each_entry(sb, &all_sbs, s_list) {
        if (!model_table(sb->s_op)) fault("after the unload %s has the driver's s_op", sb->s_id);
        if (!model_table(sb->s_xattr)) fault("after the unload %s has the driver's s_xattr", sb->s_id);
        if (!model_table(sb->s_export_op)) fault("after the unload %s has the driver's s_export_op", sb->s_id);
        list_for_each_entry(inode, &sb->s_inodes, i_sb_list) {
            if (!model_table(inode->i_op)) fault("after the unload %s has the driver's i_op", inode_path(inode));
            if (!model_table(inode->i_fop)) fault("after the unload %s has the driver's i_fop", inode_path(inode));
            if (!model_table(inode->i_data.a_ops)) fault("after the unload %s has the driver's a_ops", inode_path(inode));
        }
        list_for_each_entry(d, &sb->s_dentries, d_all)
            if (!model_table(d->d_op)) fault("after the unload %s has the driver's d_op", dentry_path(d));
    }
    for (struct file *f = open_files; f; f = f->next_open) if (!model_table(f->f_op)) fault("after the unload an open file has the driver's f_op");
}

static int count_paths(const struct dentry *d, const struct vfsmount *mnt)
{
    int n = 0;
    struct super_block *sb;
    struct inode *inode;
#define COUNT(p) (n += (p).dentry && (d ? (p).dentry == d : (p).mnt == mnt))
    for (struct file *f = open_files; f; f = f->next_open) if (f->f_mode & FMODE_OPENED) COUNT(f->f_path);
    for (struct task_struct *t = all_tasks; t; t = t->next) COUNT(t->pwd);
    list_for_each_entry(sb, &all_sbs, s_list) {
        COUNT(sb->upper);
        COUNT(sb->lower);
        if (sb->kind == FS_OVERLAY)
            list_for_each_entry(inode, &sb->s_inodes, i_sb_list) if (FS_I(inode)->node) { COUNT(FS_I(inode)->node->upper); COUNT(FS_I(inode)->node->lower); }
    }
    for (struct mount *m = all_mounts; m; m = m->next) {
        struct path at = { m->mnt_parent ? &m->mnt_parent->mnt : NULL, m->mnt_mountpoint };
        COUNT(at);
    }
#undef COUNT
    return n;
}
/* every use count against its known users; what is over was left behind */
static void check_references(void)
{
    struct super_block *sb;
    struct inode *inode;
    struct dentry *d, *c;
    for (struct mount *m = all_mounts; m; m = m->next) {
        int want = 1 + count_paths(NULL, &m->mnt);
        if (m->mnt_count != want) fault("the mount of %s has %d users too many", m->mnt.mnt_sb->s_id, m->mnt_count - want);
    }
    list_for_each_entry(sb, &all_sbs, s_list) {
        list_for_each_entry(d, &sb->s_dentries, d_all) {
            int want = count_paths(d, NULL) + (d == sb->s_root);
            for (struct mount *m = all_mounts; m; m = m->next) want += m->mnt.mnt_root == d;
            list_for_each_entry(c, &d->d_subdirs, d_child) want += !(c->d_flags & DCACHE_DENTRY_CURSOR);
            for (struct file *f = open_files; f; f = f->next_open)
                if (f->private_data && !IS_ROOT(d) && (d->d_flags & DCACHE_DENTRY_CURSOR) && f->private_data == d) want++;
            list_for_each_entry(c, &sb->s_dentries, d_all) want += (c->d_flags & DCACHE_DENTRY_CURSOR) && c->d_parent == d;
            want += d->pinned;
            if (d->d_count != want) fault("%s has %d references too many", dentry_path(d), d->d_count - want);
        }
        list_for_each_entry(inode, &sb->s_inodes, i_sb_list) {
            int want = 0;
            struct hlist_node *a;
            for (a = inode->i_dentry.first; a; a = a->next) want++;
            for (struct watch *w = all_watches; w; w = w->next) want += w->dir == inode;
            if (atomic_read(&inode->i_count) != want) fault("the inode of %s has %d references too many", inode_path(inode), atomic_read(&inode->i_count) - want);
        }
    }
    for (int i = 0; i < USER_PAGES; i++) if (user_page[i].refs) { fault("a page of the request stays pinned"); break; }
    if (link_pages_held) fault("the text of a link is never given back");
}

static void end_of_case(void)
{
    current = &task_shell;
    for (struct flow *f = all_flows; f; f = f->next) finish(f);
    done(0);
    if (this_module.live && !stays_loaded) {
        int err = unload();
        if (err) fault("the driver cannot be unloaded: %s, %d users. Did the case close its files?", error_name(err), this_module.refs);
    }
    if (this_module.live) return;
    settle();
    check_references();
    check_memory();
}

#ifdef HAS_ASAN
/* what the driver leaves is counted by check_memory(); a report ends with 1 as every wrong case does */
const char *__asan_default_options(void);
const char *__asan_default_options(void) { return "detect_leaks=0:exitcode=1:abort_on_error=0:halt_on_error=1"; }
#endif

int main(int argc, char **argv)
{
    struct test_case *c;
    if (argc < 2) {
        for (c = test_cases; c; c = c->next) printf("%s %s\n", c->name, c->text);
        return 0;
    }
    for (c = test_cases; c && strcmp(c->name, argv[1]); c = c->next) { }
    if (!c) case_error("no case named %s", argv[1]);
    c->run();
    end_of_case();
    return wrong;
}
