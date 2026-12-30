/* Part of kernel.h: the filesystems. What is on "disk" is a tree of nodes; inodes and dentries are made from it by
 * the lookup, as each filesystem does it. A filesystem function that gets an inode or a file that is not its own
 * says so: the kernel would read foreign memory there. */
enum { FS_EXT4, FS_F2FS, FS_EROFS, FS_SQUASHFS, FS_TMPFS, FS_FUSE, FS_OVERLAY, FS_PROC, FS_SYSFS, FS_INCFS, FS_VFAT };
enum { RO = 1, CASEFOLD = 2 }; /* mount_fs() flags: read-only; the filesystem can have case-insensitive folders */
struct xattr { char *name, *value; size_t size; struct xattr *next; };
struct entry { struct entry *next; char *name; struct node *node; u32 slot; };
struct node {
    struct super_block *sb;
    unsigned long ino;
    umode_t mode;
    unsigned int nlink, flags;
    kuid_t uid;
    kgid_t gid;
    dev_t rdev;
    struct timespec64 atime, mtime, ctime, btime;
    char *data;             /* text of a file; what lies behind it up to size reads as zero */
    size_t length;
    loff_t size;
    char *target;           /* text of a link */
    struct xattr *xattrs;
    struct entry *entries;  /* names in a folder, in the order they were made */
    struct task_struct *task; /* f2fs: who looked a missing name up last */
    bool link_read;         /* the page of the link is in memory */
    int fsyncs;
    u32 next_offset;        /* tmpfs from 6.6: the position of the next name */
    struct dentry *pin;     /* tmpfs: the dentry it was made with, to find a folder's */
    struct path upper, lower; /* overlayfs */
};
struct fs_inode { struct node *node; struct inode vfs; };
#define FS_I(i) container_of(i, struct fs_inode, vfs)
static bool fs_owns_inode(struct inode *inode) { return inode->i_op == &bad_inode_ops || FS_I(inode)->node; }

static struct node *node_of(struct inode *inode, const char *who)
{
    if (!FS_I(inode)->node) fatal("%s of %s gets an inode that is not its own", who, inode->i_sb->s_id);
    return FS_I(inode)->node;
}
#define NODE(i) node_of(i, __func__)

/* ---- on "disk" ---- */
static unsigned long next_ino = 100;
static struct node *new_node(struct super_block *sb, umode_t mode)
{
    struct node *n = calloc(1, sizeof(*n));
    n->sb = sb;
    n->ino = next_ino++;
    n->mode = mode;
    n->nlink = S_ISDIR(mode) ? 2 : 1;
    n->atime = n->mtime = n->ctime = n->btime = current_time();
    n->next_offset = 3;
    return n;
}

static struct entry *find_entry(struct node *dir, const char *name, size_t len)
{
    struct entry *e = dir->entries;
    while (e && (strlen(e->name) != len || ((dir->flags & S_CASEFOLD) ? strncasecmp : strncmp)(e->name, name, len))) e = e->next;
    return e;
}

#define SLOTS(len) (((u32)(len) + 7) / 8)
/* f2fs_room_for_filename(), ext4_find_dest_de(): the first gap that is large enough */
static u32 free_slot(struct node *dir, size_t len)
{
    u32 slot = 2;
again:
    for (struct entry *o = dir->entries; o; o = o->next)
        if (slot < o->slot + SLOTS(strlen(o->name)) && o->slot < slot + SLOTS(len)) { slot = o->slot + SLOTS(strlen(o->name)); goto again; }
    return slot;
}
static struct entry *add_entry(struct node *dir, const char *name, size_t len, struct node *n)
{
    struct entry *e = calloc(1, sizeof(*e)), **p = &dir->entries;
    e->name = strndup(name, len);
    e->node = n;
    e->slot = free_slot(dir, len);
    while (*p) p = &(*p)->next;
    *p = e;
    return e;
}
static void remove_entry(struct node *dir, struct entry *e)
{
    struct entry **p = &dir->entries;
    while (*p != e) p = &(*p)->next;
    *p = e->next;
    free(e->name);
    free(e);
}

static struct xattr *find_xattr(struct node *n, const char *name)
{
    struct xattr *x = n->xattrs;
    while (x && strcmp(x->name, name)) x = x->next;
    return x;
}
static void set_node_xattr(struct node *n, const char *name, const void *value, size_t size)
{
    struct xattr *x = find_xattr(n, name);
    if (!x) {
        x = calloc(1, sizeof(*x));
        x->name = strdup(name);
        x->next = n->xattrs;
        n->xattrs = x;
    }
    free(x->value);
    x->value = malloc(size + 1);
    memcpy(x->value, value, size);
    x->value[size] = 0;
    x->size = size;
}

static void node_resize(struct node *n, size_t length)
{
    if (length <= n->length) { if (n->size < (loff_t)n->length) n->length = n->size; return; }
    n->data = realloc(n->data, length + 1);
    memset(n->data + n->length, 0, length + 1 - n->length);
    n->length = length;
}

/* ---- inodes ---- */
static struct inode *fs_alloc_inode(struct super_block *sb) { return &((struct fs_inode *)kzalloc(sizeof(struct fs_inode), GFP_KERNEL))->vfs; }
static void fs_free_inode(struct inode *inode) { kfree(FS_I(inode)); }
/* shmem_free_in_core_inode(), erofs_free_inode(): the text of a link goes with the inode */
static void tmpfs_free_inode(struct inode *inode)
{
    if (S_ISLNK(inode->i_mode)) kfree(inode->i_link);
    fs_free_inode(inode);
}
/* shmem_destroy_inode(): from 6.7, here 6.12, the tree with the names of a folder lies in the same memory as two lists of a file, and
 * only a folder that tmpfs made has set it up: any other finds what the last user left there, a lock that is never free */
static void tmpfs_destroy_inode(struct inode *inode)
{
    if (FROM(6, 12) && S_ISDIR(inode->i_mode) && !FS_I(inode)->node) fatal("tmpfs waits for ever for the lock of a folder it did not make");
}
static struct inode_operations erofs_link_iops;
static void erofs_free_inode(struct inode *inode)
{
    if (inode->i_op == &erofs_link_iops) kfree(inode->i_link);
    fs_free_inode(inode);
}
static void fs_evict_inode(struct inode *inode)
{
    NODE(inode);
    truncate_inode_pages_final(&inode->i_data);
    clear_inode(inode);
}
/* kernfs_evict_inode() */
static void sysfs_evict_inode(struct inode *inode)
{
    fs_evict_inode(inode);
    if (inode->i_private != FS_I(inode)->node) fatal("sysfs lets go of something that is not its own");
}
static void ovl_destroy_inode(struct inode *inode)
{
    struct node *n = FS_I(inode)->node;
    if (!n) return;
    if (n->upper.dentry) path_put(&n->upper);
    if (n->lower.dentry) path_put(&n->lower);
    free(n);
}
static int generic_delete_inode(struct inode *inode) { return 1; }
static int fs_sync(struct super_block *sb, int wait) { return 0; }
static void fs_put_super(struct super_block *sb) { }
static int fs_statfs(struct dentry *d, struct kstatfs *st) { st->f_type = d->d_sb->s_magic; return 0; }

struct fs_type {
    const char *name;
    unsigned long magic;
    const struct super_operations *s_op;
    const struct inode_operations *dir_iop, *file_iop, *link_iop;
    const struct file_operations *dir_fop, *file_fop;
    const struct address_space_operations *a_ops;
    const struct dentry_operations *d_op;
    const struct xattr_handler **xattr;
    const struct export_operations *export_op;
};
static const struct fs_type fs_types[];

static int inode_is_node(struct inode *inode, void *n) { return FS_I(inode)->node == n; }
static int inode_set_node(struct inode *inode, void *n) { FS_I(inode)->node = n; return 0; }

static void load_inode(struct inode *inode, struct node *n)
{
    inode->i_ino = n->ino;
    inode->i_mode = n->mode;
    inode->i_nlink = n->nlink;
    inode->i_uid = n->uid;
    inode->i_gid = n->gid;
    inode->i_rdev = n->rdev;
    inode->i_flags = n->flags;
    inode->i_size = S_ISDIR(n->mode) ? 4096 : n->target ? (loff_t)strlen(n->target) : n->size;
    inode->i_blocks = (inode->i_size + 511) >> 9;
    inode->i_generation = (u32)n->ino * 7;
    inode_set_atime_to_ts(inode, n->atime);
    inode_set_mtime_to_ts(inode, n->mtime);
    inode_set_ctime_to_ts(inode, n->ctime);
}
static void save_inode(struct inode *inode)
{
    struct node *n = NODE(inode);
    n->mode = inode->i_mode;
    n->nlink = inode->i_nlink;
    n->uid = inode->i_uid;
    n->gid = inode->i_gid;
    n->atime = inode_get_atime(inode);
    n->mtime = inode_get_mtime(inode);
    n->ctime = inode_get_ctime(inode);
    if (S_ISREG(n->mode)) n->size = inode->i_size;
}

/* ext4_iget() and its like */
static struct inode *fs_iget(struct super_block *sb, struct node *n)
{
    const struct fs_type *t = &fs_types[sb->kind];
    struct inode *inode = iget5_locked(sb, n->ino, inode_is_node, inode_set_node, n);
    if (!(inode->i_state & I_NEW)) return inode;
    load_inode(inode, n);
    inode->i_op = S_ISDIR(n->mode) ? t->dir_iop : S_ISLNK(n->mode) ? t->link_iop : t->file_iop;
    if (S_ISDIR(n->mode)) inode->i_fop = t->dir_fop;
    else if (S_ISREG(n->mode)) { inode->i_fop = t->file_fop; if (t->a_ops) inode->i_data.a_ops = t->a_ops; }
    /* erofs and tmpfs keep a copy that goes with the inode, ext4 has it in the inode; the others read it each time */
    if (S_ISLNK(n->mode) && (sb->kind == FS_EROFS || sb->kind == FS_TMPFS)) inode->i_link = kstrdup(n->target, GFP_KERNEL);
    if (S_ISLNK(n->mode) && sb->kind == FS_EXT4) inode->i_link = n->target;
    if (sb->kind == FS_SYSFS) inode->i_private = n;
    unlock_new_inode(inode);
    return inode;
}

/* ---- lookup ---- */
/* generic_ci_d_hash(), generic_ci_d_compare() (fs/libfs.c) */
static int ci_d_hash(const struct dentry *d, struct qstr *q)
{
    char low[NAME_MAX + 1];
    if (!d->d_inode || !IS_CASEFOLDED(d->d_inode)) return 0;
    for (u32 i = 0; i < q->len; i++) low[i] = q->name[i] >= 'A' && q->name[i] <= 'Z' ? q->name[i] + 32 : q->name[i];
    q->hash = full_name_hash(d, low, q->len);
    return 0;
}
static int ci_d_compare(const struct dentry *d, unsigned int len, const char *text, const struct qstr *q)
{
    const struct inode *dir = d->d_parent->d_inode;
    if (len != q->len) return 1;
    return dir && IS_CASEFOLDED(dir) ? strncasecmp(text, q->name, len) != 0 : memcmp(text, q->name, len) != 0;
}
static struct dentry_operations ci_dentry_ops OPS = { .d_hash = ci_d_hash, .d_compare = ci_d_compare };

/* ext4_lookup(), f2fs_lookup(), erofs_lookup() */
static struct dentry *disk_lookup(struct inode *dir, struct dentry *d, unsigned int flags)
{
    struct node *n = NODE(dir);
    struct entry *e;

    if (d->d_name.len > NAME_MAX) return ERR_PTR(-ENAMETOOLONG);
    point("lookup");
    e = find_entry(n, d->d_name.name, d->d_name.len);
#if !FROM(6, 9)
    if (dir->i_sb->s_flags & (CASEFOLD << 8)) d_set_d_op(d, &ci_dentry_ops); /* generic_set_encrypted_ci_d_ops() */
#endif
    if (!e && dir->i_sb->kind == FS_F2FS) n->task = current; /* __f2fs_find_entry() */
    if (!e && IS_CASEFOLDED(dir)) return NULL;
    return d_splice_alias(e ? fs_iget(dir->i_sb, e->node) : NULL, d);
}

/* simple_lookup(): every name of a tmpfs is in the dentry cache, so a lookup means there is none */
static int always_delete_dentry(const struct dentry *d) { return 1; }
static struct dentry_operations simple_dops OPS = { .d_delete = always_delete_dentry };
/* from 6.17 the dentries of a tmpfs have a flag for it and no table */
static void set_simple_dops(struct dentry *d)
{
    if (FROM(6, 17)) d->d_flags |= DCACHE_DONTCACHE;
    else d_set_d_op(d, &simple_dops);
}
static struct dentry *tmpfs_lookup(struct inode *dir, struct dentry *d, unsigned int flags)
{
    NODE(dir);
    if (d->d_name.len > NAME_MAX) return ERR_PTR(-ENAMETOOLONG);
    if (!d->d_sb->s_d_op) set_simple_dops(d);
    d_add(d, NULL);
    return NULL;
}

/* proc_lookup_de(), proc_misc_d_revalidate(): a missing name leaves no negative dentry */
static int proc_d_revalidate(REVAL_ARG) { return flags & LOOKUP_RCU ? -ECHILD : FS_I(d_inode(dentry))->node->nlink != 0; }
static int proc_d_delete(const struct dentry *d) { return !FS_I(d_inode(d))->node->nlink; }
static struct dentry_operations proc_dops OPS = { .d_revalidate = proc_d_revalidate, .d_delete = proc_d_delete };
static struct dentry *proc_lookup(struct inode *dir, struct dentry *d, unsigned int flags)
{
    struct entry *e = find_entry(NODE(dir), d->d_name.name, d->d_name.len);
    if (!e) return ERR_PTR(-ENOENT);
    d_set_d_op(d, &proc_dops);
    return d_splice_alias(fs_iget(dir->i_sb, e->node), d);
}

/* kernfs_iop_lookup(), kernfs_dop_revalidate(); before 5.15 a missing name leaves no entry in the cache */
static int sysfs_d_revalidate(REVAL_ARG)
{
    struct entry *e;
    if (flags & LOOKUP_RCU) return -ECHILD;
    e = find_entry(NODE(d_inode(dentry->d_parent)), dentry->d_name.name, dentry->d_name.len);
    return e ? dentry->d_inode && FS_I(dentry->d_inode)->node == e->node : !dentry->d_inode;
}
static struct dentry_operations sysfs_dops OPS = { .d_revalidate = sysfs_d_revalidate };
static struct dentry *sysfs_lookup(struct inode *dir, struct dentry *d, unsigned int flags)
{
    struct entry *e = find_entry(NODE(dir), d->d_name.name, d->d_name.len);
    if (!e && dir->i_sb->kind == FS_SYSFS && !FROM(5, 15)) return NULL;
    return d_splice_alias(e ? fs_iget(dir->i_sb, e->node) : NULL, d);
}

/* fuse_lookup(), fuse_dentry_revalidate(), fuse_dentry_delete(). d_fsdata is the time an entry stays valid: for ever,
 * or not at all when the case sets fuse_no_timeout; an entry for a missing name is never valid */
static bool fuse_no_timeout, fuse_plain_readdir;
static void fuse_entry_valid(struct dentry *d) { d->d_fsdata = (void *)(uintptr_t)(d->d_inode && !fuse_no_timeout); }
static int fuse_d_revalidate(REVAL_ARG)
{
    struct dentry *parent;
    struct entry *e;
    struct qstr q;
    if (dentry->d_fsdata && !(flags & (LOOKUP_EXCL | LOOKUP_REVAL | LOOKUP_RENAME_TARGET))) return 1;
    if (!dentry->d_inode) return 0;
    if (flags & LOOKUP_RCU) return -ECHILD;
    /* the server is asked, which sleeps: up to 6.13 with a parent that FUSE holds itself, from then on with the folder it is given */
    parent = dget_parent(dentry);
    q = (struct qstr)QSTR_INIT(strndup(dentry->d_name.name, dentry->d_name.len), dentry->d_name.len);
    point("fuse request");
#if FROM(6, 14)
    e = find_entry(NODE(dir), q.name, q.len);
#else
    e = find_entry(NODE(d_inode(parent)), q.name, q.len);
#endif
    free((void *)q.name);
    dput(parent);
    if (!e || e->node != NODE(dentry->d_inode)) return 0;
    fuse_entry_valid(dentry);
    return 1;
}
static int fuse_d_delete(const struct dentry *d) { return !d->d_fsdata; }
/* CONFIG_FUSE_BPF, set in the kernels of Android from 5.15 on: each entry has a struct fuse_dentry of its own */
static int fuse_d_init(struct dentry *d) { d->fs_memory = true; return 0; }
static void fuse_d_release(struct dentry *d) { d->fs_memory = false; }
static struct dentry_operations fuse_dops OPS = { .d_revalidate = fuse_d_revalidate, .d_delete = fuse_d_delete, .d_init = fuse_d_init, .d_release = fuse_d_release };
static struct dentry *fuse_lookup(struct inode *dir, struct dentry *d, unsigned int flags)
{
    struct entry *e = find_entry(NODE(dir), d->d_name.name, d->d_name.len);
    struct dentry *res;
    point("lookup");
    res = d_splice_alias(e ? fs_iget(dir->i_sb, e->node) : NULL, d);
    if (!IS_ERR(res)) fuse_entry_valid(res ? res : d);
    return res;
}
/* fuse_permission() without default_permissions: the server decides, the kernel looks at one thing only */
static int fuse_permission(NS_ARG struct inode *inode, int mask)
{
    return (mask & MAY_EXEC) && S_ISREG(inode->i_mode) && !(inode->i_mode & 0111) ? -EACCES : 0;
}

/* ovl_lookup(): the upper layer first, a whiteout or an opaque folder ends the search; read-only here, so there is no
 * copy to the upper layer. The layers are read as the one who mounted, not as the caller (ovl_override_creds) */
static struct cred ovl_enter(void) { struct cred c = current->cred; current->cred = (struct cred){ { 0 }, { 0 } }; return c; }
static void ovl_leave(struct cred c) { current->cred = c; }

static int ovl_look_in(const struct path *layer, const struct qstr *q, struct path *out)
{
    struct dentry *d = lookup_one(q->name, layer->dentry, q->len);
    if (IS_ERR(d)) return PTR_ERR(d);
    if (d_is_negative(d)) { dput(d); return 0; }
    *out = (struct path){ mntget(layer->mnt), d };
    return 1;
}
static bool ovl_whiteout(const struct path *p) { return S_ISCHR(p->dentry->d_inode->i_mode) && !p->dentry->d_inode->i_rdev; }
static bool ovl_opaque(const struct path *p)
{
    char v[4];
    return __vfs_getxattr(p->dentry, p->dentry->d_inode, "trusted.overlay.opaque", v, sizeof(v) XFLAGS) == 1 && v[0] == 'y';
}
static struct path *ovl_real(struct node *n) { return n->upper.dentry ? &n->upper : &n->lower; }
static int inode_is_ovl(struct inode *inode, void *n)
{
    struct node *a = FS_I(inode)->node, *b = n;
    return a && a->upper.dentry == b->upper.dentry && a->lower.dentry == b->lower.dentry;
}
static struct inode *ovl_get_inode(struct super_block *sb, struct node *n)
{
    struct inode *real = ovl_real(n)->dentry->d_inode;
    struct inode *inode = iget5_locked(sb, (unsigned long)real, inode_is_ovl, inode_set_node, n);
    const struct fs_type *t = &fs_types[FS_OVERLAY];
    if (!(inode->i_state & I_NEW)) {
        if (n->upper.dentry) path_put(&n->upper);
        if (n->lower.dentry) path_put(&n->lower);
        free(n);
        return inode;
    }
    n->ino = real->i_ino;
    n->mode = real->i_mode;
    n->nlink = real->i_nlink;
    n->uid = real->i_uid;
    n->gid = real->i_gid;
    n->size = real->i_size;
    n->atime = inode_get_atime(real);
    n->mtime = inode_get_mtime(real);
    n->ctime = inode_get_ctime(real);
    load_inode(inode, n);
    inode->i_op = S_ISDIR(n->mode) ? t->dir_iop : S_ISLNK(n->mode) ? t->link_iop : t->file_iop;
    inode->i_fop = S_ISDIR(n->mode) ? t->dir_fop : t->file_fop;
    inode->i_data.a_ops = t->a_ops;
    unlock_new_inode(inode);
    return inode;
}
/* ovl_dentry_init_reval(): asked only when a layer's own dentries ask */
static void ovl_init_reval(struct dentry *d, struct node *n)
{
    unsigned int f = (n->upper.dentry ? n->upper.dentry->d_flags : 0) | (n->lower.dentry ? n->lower.dentry->d_flags : 0);
    d->d_flags &= ~(DCACHE_OP_REVALIDATE | DCACHE_OP_WEAK_REVALIDATE);
    d->d_flags |= f & (DCACHE_OP_REVALIDATE | DCACHE_OP_WEAK_REVALIDATE);
}
static int ovl_reval_real(struct dentry *d, unsigned int flags)
{
    if (!d || !(d->d_flags & DCACHE_OP_REVALIDATE)) return 1;
    return CALL(d->d_op, d_revalidate, REVAL_PASS(d, flags));
}
static int ovl_d_revalidate(REVAL_ARG)
{
    struct node *n;
    int ok;
    if (!dentry->d_inode) return -ECHILD;
    n = NODE(dentry->d_inode);
    ok = ovl_reval_real(n->upper.dentry, flags);
    return ok > 0 ? ovl_reval_real(n->lower.dentry, flags) : ok;
}
static int ovl_d_weak_revalidate(struct dentry *d, unsigned int flags) { return ovl_d_revalidate(REVAL_PASS(d, flags)); }
static struct dentry *ovl_d_real(struct dentry *d, const struct inode *inode) { return ovl_real(NODE(d->d_inode))->dentry; }
static struct dentry_operations ovl_dops OPS = { .d_revalidate = ovl_d_revalidate, .d_weak_revalidate = ovl_d_weak_revalidate, .d_real = ovl_d_real };

static struct dentry *ovl_lookup(struct inode *dir, struct dentry *d, unsigned int flags)
{
    struct node *p = NODE(dir), *n = calloc(1, sizeof(*n));
    struct cred c = ovl_enter();
    struct inode *inode;
    int up = 0, low = 0;

    n->sb = dir->i_sb;
    if (p->upper.dentry) up = ovl_look_in(&p->upper, &d->d_name, &n->upper);
    if (up > 0 && ovl_whiteout(&n->upper)) { path_put(&n->upper); up = -ENOENT; }
    if (!up || (up > 0 && S_ISDIR(n->upper.dentry->d_inode->i_mode) && !ovl_opaque(&n->upper)))
        if (p->lower.dentry) low = ovl_look_in(&p->lower, &d->d_name, &n->lower);
    if (up > 0 && low > 0 && !S_ISDIR(n->lower.dentry->d_inode->i_mode)) { path_put(&n->lower); n->lower.dentry = NULL; }
    ovl_leave(c);
    if ((up < 0 && up != -ENOENT) || low < 0) { free(n); return ERR_PTR(low < 0 ? low : up); }
    if (up <= 0 && low <= 0) {
        free(n);
        d->d_flags &= ~(DCACHE_OP_REVALIDATE | DCACHE_OP_WEAK_REVALIDATE);
        return d_splice_alias(NULL, d);
    }
    ovl_init_reval(d, n);
    inode = ovl_get_inode(dir->i_sb, n);
    return d_splice_alias(inode, d);
}

/* ---- changes: ext4_create(), f2fs_create(), shmem_mknod(), fuse_create_open() and their like ---- */
static void dir_changed(struct inode *dir)
{
    struct timespec64 now = current_time();
    inode_set_mtime_to_ts(dir, now);
    inode_set_ctime_to_ts(dir, now);
    save_inode(dir);
}

/* f2fs_do_add_link() looks on disk for the name only when another task was the last to miss one; ext4_add_entry() compares
 * the names only up to the gap that it takes */
static int fs_check_name(struct inode *dir, struct dentry *d)
{
    struct node *p = NODE(dir);
    struct entry *e = find_entry(p, d->d_name.name, d->d_name.len);
    if (dir->i_sb->kind == FS_F2FS) {
        if (p->task == current) return 0;
        p->task = NULL;
    }
    return e && (dir->i_sb->kind != FS_EXT4 || e->slot < free_slot(p, d->d_name.len)) ? -EEXIST : 0;
}
static int fs_add_name(struct inode *dir, struct dentry *d, struct node *n)
{
    struct node *p = NODE(dir);
    int err = fs_check_name(dir, d);
    if (err) return err;
    add_entry(p, d->d_name.name, d->d_name.len, n);
    if (dir->i_sb->kind == FS_TMPFS) {
        dget(d);
        d->d_fsdata = (void *)(uintptr_t)p->next_offset++;
        d->pinned = true;
        if (S_ISDIR(n->mode)) n->pin = d;
    }
    return 0;
}

static int fs_new(struct inode *dir, struct dentry *d, umode_t mode, const char *target)
{
    struct node *p = NODE(dir), *n = new_node(dir->i_sb, mode);
    struct xattr *label = find_xattr(p, XATTR_NAME_SELINUX);
    int err;

    n->uid = current->cred.fsuid;
    n->gid = p->mode & S_ISGID ? p->gid : current->cred.fsgid;
    if (target) n->target = strdup(target);
    if (label) set_node_xattr(n, XATTR_NAME_SELINUX, label->value, label->size);
    if (S_ISDIR(mode) && (p->flags & S_CASEFOLD)) n->flags |= S_CASEFOLD;
    if ((err = fs_add_name(dir, d, n))) { free(n->target); free(n); return err; }
    if (S_ISDIR(mode)) dir->i_nlink++;
    dir_changed(dir);
    d_instantiate(d, fs_iget(dir->i_sb, n));
    if (dir->i_sb->kind == FS_FUSE) fuse_entry_valid(d);
    return 0;
}
static int fs_create(NS_ARG struct inode *dir, struct dentry *d, umode_t mode, bool excl) { return fs_new(dir, d, S_IFREG | (mode & 07777), NULL); }
static int fs_mknod(NS_ARG struct inode *dir, struct dentry *d, umode_t mode, dev_t dev) { return fs_new(dir, d, mode, NULL); }
static int fs_symlink(NS_ARG struct inode *dir, struct dentry *d, const char *to) { return fs_new(dir, d, S_IFLNK | 0777, to); }
static MKDIR_RET fs_mkdir(NS_ARG struct inode *dir, struct dentry *d, umode_t mode) { return MKDIR_ERR(fs_new(dir, d, S_IFDIR | (mode & 07777), NULL)); }

static int fs_link(struct dentry *old, struct inode *dir, struct dentry *d)
{
    struct inode *inode = old->d_inode;
    int err = fs_add_name(dir, d, NODE(inode));
    if (err) return err;
    ihold(inode);
    inode->i_nlink++;
    inode_set_ctime_to_ts(inode, current_time());
    save_inode(inode);
    dir_changed(dir);
    d_instantiate(d, inode);
    if (dir->i_sb->kind == FS_FUSE) fuse_entry_valid(d);
    return 0;
}

static void fs_drop_name(struct inode *dir, struct dentry *d, struct entry *e)
{
    struct inode *inode = d->d_inode;
    remove_entry(NODE(dir), e);
    if (inode->i_nlink) inode->i_nlink--;
    if (S_ISDIR(inode->i_mode)) { inode->i_nlink = 0; dir->i_nlink--; }
    inode_set_ctime_to_ts(inode, current_time());
    save_inode(inode);
    dir_changed(dir);
    if (dir->i_sb->kind == FS_FUSE) d->d_fsdata = NULL;
    if (dir->i_sb->kind == FS_TMPFS) { d->pinned = false; dput(d); }
}
/* ext4_unlink() says ENOENT when the name is not on disk or belongs to another inode, f2fs_unlink() says nothing */
static int fs_unlink(struct inode *dir, struct dentry *d)
{
    struct entry *e = find_entry(NODE(dir), d->d_name.name, d->d_name.len);
    if (!e || (dir->i_sb->kind != FS_F2FS && e->node != NODE(d->d_inode))) return !e && dir->i_sb->kind == FS_F2FS ? 0 : -ENOENT;
    fs_drop_name(dir, d, e);
    if (IS_CASEFOLDED(dir)) d_invalidate(d);
    return 0;
}
static int fs_rmdir(struct inode *dir, struct dentry *d) { return NODE(d->d_inode)->entries ? -ENOTEMPTY : fs_unlink(dir, d); }

static int fs_rename(NS_ARG struct inode *dir, struct dentry *d, struct inode *to_dir, struct dentry *to, unsigned int flags)
{
    struct node *a = NODE(dir), *b = NODE(to_dir), *n = NODE(d->d_inode);
    struct entry *e = find_entry(a, d->d_name.name, d->d_name.len), *t = find_entry(b, to->d_name.name, to->d_name.len);
    int err;

    if (!e || e->node != n) return -ENOENT;
    if (flags & RENAME_EXCHANGE) {
        if (!t) return -ENOENT;
        e->node = t->node;
        t->node = n;
        if (S_ISDIR(n->mode)) { dir->i_nlink--; to_dir->i_nlink++; }
        if (S_ISDIR(e->node->mode)) { to_dir->i_nlink--; dir->i_nlink++; }
        if (dir->i_sb->kind == FS_TMPFS) swap(d->d_fsdata, to->d_fsdata); /* simple_offset_rename_exchange() */
    } else {
        if (to->d_inode) {
            if (S_ISDIR(to->d_inode->i_mode) && NODE(to->d_inode)->entries) return -ENOTEMPTY;
            if (!t) return -ENOENT;
            fs_drop_name(to_dir, to, t);
        } else if ((err = fs_check_name(to_dir, to))) return err; /* f2fs_add_link(), ext4_add_entry() */
        if (S_ISDIR(n->mode)) { dir->i_nlink--; to_dir->i_nlink++; }
        remove_entry(a, e);
        add_entry(b, to->d_name.name, to->d_name.len, n);
        if (dir->i_sb->kind == FS_TMPFS) { /* simple_offset_rename(): the position of the name it replaces, or a new one */
            d->d_fsdata = to->d_fsdata ? to->d_fsdata : (void *)(uintptr_t)b->next_offset++;
            to->d_fsdata = NULL;
        }
    }
    inode_set_ctime_to_ts(d->d_inode, current_time());
    save_inode(d->d_inode);
    dir_changed(dir);
    dir_changed(to_dir);
    return 0;
}

/* ---- attributes ---- */
static int fs_setattr(NS_ARG struct dentry *d, struct iattr *attr)
{
    struct inode *inode = d->d_inode;
    struct node *n = NODE(inode);
    int err = setattr_prepare(inode, attr);
    if (err) return err;
    if (attr->ia_valid & ATTR_FILE && file_inode(attr->ia_file) != inode) fatal("setattr of %s gets a file that is not its own", inode->i_sb->s_id);
    if (attr->ia_valid & ATTR_SIZE) {
        inode->i_size = attr->ia_size;
        n->size = attr->ia_size;
        node_resize(n, 0);
    }
    setattr_copy(inode, attr);
    save_inode(inode);
    return 0;
}

static int fs_getattr(NS_ARG const struct path *path, struct kstat *stat, u32 mask, unsigned int flags)
{
    struct inode *inode = d_inode(path->dentry);
    int kind = inode->i_sb->kind;
    NODE(inode);
    if (kind == FS_EXT4 || kind == FS_F2FS) {
        if (IS_APPEND(inode)) stat->attributes |= STATX_ATTR_APPEND;
        if (IS_ENCRYPTED(inode)) stat->attributes |= STATX_ATTR_ENCRYPTED;
        if (IS_IMMUTABLE(inode)) stat->attributes |= STATX_ATTR_IMMUTABLE;
        if (IS_VERITY(inode)) stat->attributes |= STATX_ATTR_VERITY;
        stat->attributes_mask |= STATX_ATTR_APPEND | STATX_ATTR_COMPRESSED | STATX_ATTR_ENCRYPTED | STATX_ATTR_IMMUTABLE | STATX_ATTR_NODUMP | STATX_ATTR_VERITY;
        if (mask & STATX_BTIME) { stat->result_mask |= STATX_BTIME; stat->btime = FS_I(inode)->node->btime; }
#if FROM(6, 1)
        if ((mask & STATX_DIOALIGN) && S_ISREG(inode->i_mode)) { stat->result_mask |= STATX_DIOALIGN; stat->dio_mem_align = stat->dio_offset_align = 4096; }
#endif
#if FROM(6, 18)
        if (kind == FS_EXT4 && (mask & STATX_WRITE_ATOMIC) && S_ISREG(inode->i_mode)) {
            stat->result_mask |= STATX_WRITE_ATOMIC;
            stat->atomic_write_unit_min = stat->atomic_write_unit_max = 4096;
            stat->atomic_write_segments_max = 1;
        }
#endif
    }
    if (kind == FS_EROFS) {
        stat->attributes |= STATX_ATTR_IMMUTABLE;
        stat->attributes_mask |= STATX_ATTR_COMPRESSED | STATX_ATTR_IMMUTABLE;
    }
    generic_fill(inode, stat);
    return 0;
}
static int ovl_getattr(NS_ARG const struct path *path, struct kstat *stat, u32 mask, unsigned int flags)
{
    struct inode *inode = d_inode(path->dentry);
    int err = vfs_getattr_nosec(ovl_real(NODE(inode)), stat, mask, flags);
    if (!err) { stat->ino = inode->i_ino; stat->dev = inode->i_sb->s_dev; }
    return err;
}

static ssize_t fs_listxattr(struct dentry *d, char *buf, size_t size)
{
    size_t used = 0;
    for (struct xattr *x = NODE(d->d_inode)->xattrs; x; x = x->next) {
        size_t n = strlen(x->name) + 1;
        if (size && used + n > size) return -ERANGE;
        if (size) memcpy(buf + used, x->name, n);
        used += n;
    }
    return used;
}
static ssize_t ovl_listxattr(struct dentry *d, char *buf, size_t size)
{
    struct dentry *real = ovl_real(NODE(d->d_inode))->dentry;
    return real->d_inode->i_op->listxattr ? CALL(real->d_inode->i_op, listxattr, real, buf, size) : 0;
}
static int fs_xattr_get(const struct xattr_handler *h, struct dentry *d, struct inode *inode, const char *name, void *buf, size_t size XFLAGS_ARG)
{
    struct xattr *x = find_xattr(NODE(inode), xattr_full_name(h, name));
    if (!x) return -ENODATA;
    if (!size) return (int)x->size;
    if (size < x->size) return -ERANGE;
    memcpy(buf, x->value, x->size);
    return (int)x->size;
}
static int fs_xattr_set(const struct xattr_handler *h, NS_ARG struct dentry *d, struct inode *inode, const char *name, const void *value, size_t size, int flags)
{
    struct node *n = NODE(inode);
    struct xattr **p = &n->xattrs, *x = find_xattr(n, xattr_full_name(h, name));
    if (value) { set_node_xattr(n, xattr_full_name(h, name), value, size); return 0; }
    if (!x) return -ENODATA;
    while (*p != x) p = &(*p)->next;
    *p = x->next;
    free(x->name);
    free(x->value);
    free(x);
    return 0;
}
static int ovl_xattr_get(const struct xattr_handler *h, struct dentry *d, struct inode *inode, const char *name, void *buf, size_t size XFLAGS_ARG)
{
    struct cred c = ovl_enter();
    int n = vfs_getxattr(ovl_real(NODE(inode))->dentry, name, buf, size);
    ovl_leave(c);
    return n;
}
static struct xattr_handler security_xattr OPS = { .prefix = "security.", .get = fs_xattr_get, .set = fs_xattr_set };
static struct xattr_handler trusted_xattr OPS = { .prefix = "trusted.", .get = fs_xattr_get, .set = fs_xattr_set };
static struct xattr_handler user_xattr OPS = { .prefix = "user.", .get = fs_xattr_get, .set = fs_xattr_set };
static struct xattr_handler fuse_xattr OPS = { .prefix = "", .get = fs_xattr_get, .set = fs_xattr_set };
static struct xattr_handler ovl_xattr OPS = { .prefix = "", .get = ovl_xattr_get };
static const struct xattr_handler *disk_xattrs[] OPS = { &user_xattr, &trusted_xattr, &security_xattr, NULL };
static const struct xattr_handler *tmpfs_xattrs[] OPS = { &security_xattr, &trusted_xattr, NULL };
static const struct xattr_handler *fuse_xattrs[] OPS = { &fuse_xattr, NULL };
static const struct xattr_handler *ovl_xattrs[] OPS = { &ovl_xattr, NULL };

static int fs_encode_fh(struct inode *inode, u32 *fh, int *len, struct inode *parent)
{
    if (*len < 2) return 255;
    fh[0] = (u32)NODE(inode)->ino;
    fh[1] = inode->i_generation;
    *len = 2;
    return 1;
}
static struct export_operations encode_ops OPS = { .encode_fh = fs_encode_fh };
#if FROM(6, 7)
#define disk_export_ops encode_ops
#else
static struct export_operations disk_export_ops OPS;
#endif

static int fs_fiemap(struct inode *inode, struct fiemap_extent_info *info, u64 start, u64 len)
{
    info->fi_extents_mapped = NODE(inode)->length != 0;
    return 0;
}
#if FROM(5, 13)
static int fs_fileattr_get(struct dentry *d, struct fileattr *fa)
{
    struct inode *inode = d->d_inode;
    NODE(inode);
    fa->flags = (IS_SYNC(inode) ? FS_SYNC_FL : 0) | (IS_APPEND(inode) ? FS_APPEND_FL : 0) | (IS_IMMUTABLE(inode) ? FS_IMMUTABLE_FL : 0);
    return 0;
}
#define FILEATTR .fileattr_get = fs_fileattr_get,
#else
#define FILEATTR
#endif

/* ---- links ---- */
static const char *simple_get_link(struct dentry *d, struct inode *inode, struct delayed_call *done) { return inode->i_link; }
static int link_pages_held;
static void put_link_page(void *page) { link_pages_held--; free(page); }
static const char *proc_get_link(struct dentry *d, struct inode *inode, struct delayed_call *done) { return NODE(inode)->target; }
/* page_get_link(): without a dentry (RCU mode) only when the page is in memory */
static const char *page_get_link(struct dentry *d, struct inode *inode, struct delayed_call *done)
{
    struct node *n = NODE(inode);
    char *page;
    if (!d && !n->link_read) return ERR_PTR(-ECHILD);
    if (d) might_sleep();
    n->link_read = true;
    page = strdup(n->target);
    link_pages_held++;
    *done = (struct delayed_call){ put_link_page, page };
    return page;
}
static const char *fuse_get_link(struct dentry *d, struct inode *inode, struct delayed_call *done)
{
    return d ? page_get_link(d, inode, done) : ERR_PTR(-ECHILD);
}
static const char *ovl_get_link(struct dentry *d, struct inode *inode, struct delayed_call *done)
{
    struct dentry *real;
    if (!d) return ERR_PTR(-ECHILD);
    real = ovl_real(NODE(inode))->dentry;
    return real->d_inode->i_link ? real->d_inode->i_link : CALL(real->d_inode->i_op, get_link, real, real->d_inode, done);
}

/* ---- content ---- */
/* the node behind a page cache */
static struct node *page_node(struct file *f)
{
    if (!f->f_mapping->a_ops->read_folio) fatal("pages are read through a mapping without read_folio");
    f->f_mapping->a_ops->read_folio(f, NULL);
    return NODE(f->f_mapping->host);
}
static ssize_t node_read(struct node *n, loff_t *pos, char *buf, size_t size)
{
    size_t got = 0;
    for (; got < size && *pos < n->size; got++, (*pos)++) buf[got] = *pos < (loff_t)n->length ? n->data[*pos] : 0;
    return got;
}
/* generic_file_read_iter(), filemap_read() (mm/filemap.c) */
static ssize_t generic_file_read_iter(struct kiocb *iocb, struct iov_iter *to)
{
    struct file *f = iocb->ki_filp;
    ssize_t n;
    if (!to->count) return 0;
    if (iocb->ki_flags & IOCB_DIRECT) {
        if (!f->f_mapping->a_ops->direct_IO) fatal("a direct read through a mapping without direct_IO");
        return CALL(f->f_mapping->a_ops, direct_IO, iocb, to);
    }
    n = node_read(page_node(f), &iocb->ki_pos, to->buf, to->count);
    to->buf += n;
    to->count -= n;
    return n;
}
static int fs_read_folio(struct file *f, void *folio) { NODE(f->f_mapping->host); return 0; }
static ssize_t fs_direct_IO(struct kiocb *iocb, struct iov_iter *to)
{
    ssize_t n = node_read(NODE(iocb->ki_filp->f_mapping->host), &iocb->ki_pos, to->buf, to->count);
    to->buf += n;
    to->count -= n;
    return n;
}
static struct file_operations fuse_file_fops;
static void fuse_check_file(struct file *f)
{
    if (f->f_op != &fuse_file_fops || f->private_data != f) fatal("FUSE takes its own data from a file that is not its own");
}
static int fuse_read_folio(struct file *f, void *folio) { fuse_check_file(f); return 0; }
/* incfs read_folio(), get_incfs_node(): -EBADF for a file that is not its own */
static int incfs_read_folio(struct file *f, void *folio)
{
    if (file_inode(f)->i_sb->kind != FS_INCFS) fatal("incfs refuses a page to a file that is not its own: the process that reads the mapping dies (SIGBUS)");
    return 0;
}
static struct address_space_operations disk_aops OPS = { .read_folio = fs_read_folio, .direct_IO = fs_direct_IO };
/* no O_DIRECT (squashfs, incfs, erofs before 5.15), or allowed by a flag that the filesystem's own open sets: see fs_open() */
static struct address_space_operations page_aops OPS = { .read_folio = fs_read_folio };
static struct address_space_operations incfs_aops OPS = { .read_folio = incfs_read_folio };
static struct address_space_operations fuse_aops OPS = { .read_folio = fuse_read_folio, .direct_IO = fs_direct_IO };
static struct address_space_operations tmpfs_aops OPS;
static struct address_space_operations ovl_aops OPS = { .direct_IO = fs_direct_IO };

static ssize_t fs_read_iter(struct kiocb *iocb, struct iov_iter *to)
{
    struct file *f = iocb->ki_filp;
    int kind = f->f_inode->i_sb->kind;
    NODE(f->f_inode);
    if (kind == FS_FUSE) fuse_check_file(f);
    /* shmem_file_read_iter() and seq_read_iter() do not go through read_folio */
    if (kind == FS_TMPFS || kind == FS_PROC || kind == FS_SYSFS) return fs_direct_IO(iocb, to);
    /* these three have a direct read of their own, in whole sectors (iomap_dio_rw()); before 6.13 erofs_file_read_iter()
     * asks for them at the end of the file too */
    if ((iocb->ki_flags & IOCB_DIRECT) && (kind == FS_EXT4 || kind == FS_F2FS || kind == FS_EROFS)) {
        bool whole = !(((uintptr_t)to->buf | (u64)iocb->ki_pos | to->count) & 511);
        return whole || ((kind != FS_EROFS || FROM(6, 13)) && iocb->ki_pos >= i_size_read(f->f_inode)) ? fs_direct_IO(iocb, to) : -EINVAL;
    }
    return generic_file_read_iter(iocb, to);
}
/* generic_file_write_iter() and its like */
static ssize_t fs_write_iter(struct kiocb *iocb, struct iov_iter *from)
{
    struct file *f = iocb->ki_filp;
    struct inode *inode = f->f_inode;
    struct node *n = NODE(inode);
    size_t size = from->count;
    struct timespec64 now;

    if (inode->i_sb->kind == FS_FUSE) fuse_check_file(f);
    inode_lock(inode);
    if (iocb->ki_flags & IOCB_APPEND) iocb->ki_pos = inode->i_size;
    if (n->size > (loff_t)n->length && iocb->ki_pos + (loff_t)size > (loff_t)n->length) node_resize(n, n->size);
    node_resize(n, iocb->ki_pos + size);
    memcpy(n->data + iocb->ki_pos, from->buf, size);
    iocb->ki_pos += size;
    if (inode->i_size < iocb->ki_pos) inode->i_size = iocb->ki_pos;
    if (!capable(0)) inode->i_mode &= ~(S_ISUID | (inode->i_mode & 010 ? S_ISGID : 0)); /* file_remove_privs() */
    now = current_time();
    inode_set_mtime_to_ts(inode, now);
    inode_set_ctime_to_ts(inode, now);
    save_inode(inode);
    inode_unlock(inode);
    from->count = 0;
    return size;
}
/* generic_file_splice_read(), filemap_splice_read(), iter_file_splice_write() (fs/splice.c) */
static ssize_t generic_file_splice_read(struct file *f, loff_t *pos, struct pipe_inode_info *pipe, size_t size, unsigned int flags)
{
    struct iov_iter to = { pipe->data + pipe->len, min(size, sizeof(pipe->data) - pipe->len) };
    struct kiocb iocb = { .ki_filp = f, .ki_pos = *pos };
#if FROM(6, 5)
    ssize_t n = generic_file_read_iter(&iocb, &to);
#else
    ssize_t n = CALL(f->f_op, read_iter, &iocb, &to);
#endif
    if (n > 0) { pipe->len += n; *pos = iocb.ki_pos; }
    return n;
}
static ssize_t fs_splice_read(struct file *f, loff_t *pos, struct pipe_inode_info *pipe, size_t size, unsigned int flags)
{
    struct iov_iter to = { pipe->data + pipe->len, min(size, sizeof(pipe->data) - pipe->len) };
    struct kiocb iocb = { .ki_filp = f, .ki_pos = *pos };
    ssize_t n = fs_read_iter(&iocb, &to);
    if (n > 0) { pipe->len += n; *pos = iocb.ki_pos; }
    return n;
}
static ssize_t iter_file_splice_write(struct pipe_inode_info *pipe, struct file *f, loff_t *pos, size_t size, unsigned int flags)
{
    struct iov_iter from = { pipe->data, min(size, pipe->len) };
    struct kiocb iocb = { .ki_filp = f, .ki_pos = *pos, .ki_flags = f->f_flags & O_APPEND ? IOCB_APPEND : 0 };
    ssize_t n = fs_write_iter(&iocb, &from);
    if (n > 0) { memmove(pipe->data, pipe->data + n, pipe->len -= n); *pos = iocb.ki_pos; }
    return n;
}

/* generic_file_open() */
static int fs_open(struct inode *inode, struct file *f)
{
    NODE(inode);
    point("open");
    if (S_ISREG(inode->i_mode) && !(f->f_flags & O_LARGEFILE) && i_size_read(inode) > (loff_t)MAX_NON_LFS) return -EOVERFLOW;
    if (IS_ENCRYPTED(inode)) inode->i_crypt_info = inode; /* fscrypt_file_open() loads the key */
    if (inode->i_sb->kind == FS_FUSE) f->private_data = f;
#ifdef FMODE_CAN_ODIRECT
    /* f2fs_file_open(), shmem_file_open() and ext4_file_open() */
    if (S_ISREG(inode->i_mode) && (inode->i_sb->kind == FS_EXT4 ? FROM(6, 12) : FROM(6, 6) && (inode->i_sb->kind == FS_F2FS || inode->i_sb->kind == FS_TMPFS)))
        f->f_mode |= FMODE_CAN_ODIRECT;
#endif
    return 0;
}
static int fs_fsync(struct file *f, loff_t start, loff_t end, int datasync) { NODE(file_inode(f))->fsyncs++; return 0; }
static long fs_fallocate(struct file *f, int mode, loff_t offset, loff_t len)
{
    struct inode *inode = file_inode(f);
    NODE(inode);
    if (mode & ~(FALLOC_FL_KEEP_SIZE | FALLOC_FL_PUNCH_HOLE)) return -EOPNOTSUPP;
    inode_lock(inode);
    if (!(mode & FALLOC_FL_KEEP_SIZE) && inode->i_size < offset + len) inode->i_size = offset + len;
    inode->i_blocks = (offset + len + 511) >> 9;
    save_inode(inode);
    inode_unlock(inode);
    return 0;
}
static long fs_ioctl(struct file *f, unsigned int cmd, unsigned long arg)
{
    struct inode *inode = file_inode(f);
    NODE(inode);
    if (inode->i_sb->kind != FS_EXT4 && inode->i_sb->kind != FS_F2FS) return -ENOTTY;
    if (cmd == FS_IOC_GETVERSION || cmd == FS_IOC32_GETVERSION) return put_user(inode->i_generation, (u32 *)arg);
#if !FROM(5, 13)
    if (cmd == FS_IOC_GETFLAGS || cmd == FS_IOC32_GETFLAGS)
        return put_user((u32)((IS_APPEND(inode) ? FS_APPEND_FL : 0) | (IS_IMMUTABLE(inode) ? FS_IMMUTABLE_FL : 0)), (u32 *)arg);
#endif
    return -ENOTTY;
}
static const struct vm_operations_struct fs_vm_ops;
/* erofs maps read-only: generic_file_readonly_mmap() */
static int fs_mmap_flags(struct inode *inode, unsigned long vm_flags)
{
    NODE(inode);
    return (inode->i_sb->kind == FS_EROFS || inode->i_sb->kind == FS_SQUASHFS) && (vm_flags & VM_SHARED) && (vm_flags & VM_MAYWRITE) ? -EINVAL : 0;
}
static int fs_mmap(struct file *f, struct vm_area_struct *vma) { vma->vm_ops = &fs_vm_ops; return fs_mmap_flags(file_inode(f), vma->vm_flags); }
#if FROM(6, 16)
static int fs_mmap_prepare(struct vm_area_desc *desc) { desc->vm_ops = &fs_vm_ops; return fs_mmap_flags(file_inode(desc->file), desc->vm_flags); }
#define DISK_MMAP .mmap_prepare = fs_mmap_prepare
#else
#define DISK_MMAP .mmap = fs_mmap
#endif

/* ---- listing a folder: each filesystem has its own kind of position ---- */
static unsigned int node_dtype(struct node *n) { return (n->mode & S_IFMT) >> 12; }

/* the names in the order of @key; *@from is the smallest one looked for */
static struct entry *next_entry(struct node *dir, u64 (*key)(struct entry *), u64 from)
{
    struct entry *best = NULL;
    for (struct entry *e = dir->entries; e; e = e->next)
        if (key(e) >= from && (!best || key(e) < key(best))) best = e;
    return best;
}
static u64 slot_key(struct entry *e) { return e->slot; }
static u64 hash_key(struct entry *e) { return (((u64)full_name_hash(NULL, e->name, strlen(e->name)) >> 1) << 32) | full_name_hash((void *)1, e->name, strlen(e->name)) | 4ULL << 32; }

/* ext4_dx_readdir(): the position is the hash of the name, 31 bits of it for a 32-bit program */
static u64 ext4_pos(u64 key) { return in_compat_syscall() ? key >> 32 : key; }
static loff_t ext4_eof(void) { return in_compat_syscall() ? 0x7fffffffLL : 0x7fffffffffffffffLL; }
static int ext4_readdir(struct file *f, struct dir_context *ctx)
{
    struct node *dir = NODE(file_inode(f));
    struct entry *e;
    u64 key;

    point("readdir");
    if (ctx->pos == ext4_eof()) return 0;
    if (ctx->pos == 0 && !dir_emit(ctx, ".", 1, dir->ino, DT_DIR)) return 0;
    if (ctx->pos <= (loff_t)ext4_pos(1ULL << 32)) {
        ctx->pos = ext4_pos(1ULL << 32);
        if (!dir_emit(ctx, "..", 2, d_inode(f->f_path.dentry->d_parent)->i_ino, DT_DIR)) return 0;
    }
    key = ctx->pos <= (loff_t)ext4_pos(1ULL << 32) ? 0 : in_compat_syscall() ? (u64)ctx->pos << 32 : (u64)ctx->pos;
    for (; (e = next_entry(dir, hash_key, key)); key = hash_key(e) + 1) {
        ctx->pos = ext4_pos(hash_key(e));
        if (!dir_emit(ctx, e->name, strlen(e->name), e->node->ino, node_dtype(e->node))) return 0;
    }
    ctx->pos = ext4_eof();
    return 0;
}
static loff_t ext4_dir_llseek(struct file *f, loff_t offset, int whence) { return generic_file_llseek_size(f, offset, whence, ext4_eof(), ext4_eof()); }

/* f2fs_readdir(), f2fs_fill_dentries(): the number of the slot behind the entry last given out */
static int f2fs_readdir(struct file *f, struct dir_context *ctx)
{
    struct node *dir = NODE(file_inode(f));
    struct entry *e;
    u32 end = 2;

    point("readdir");
    for (e = dir->entries; e; e = e->next) end = max(end, e->slot + SLOTS(strlen(e->name)));
    if (ctx->pos >= end) return 0;
    if (!dir_emit_dots(f, ctx)) return 0;
    while ((e = next_entry(dir, slot_key, ctx->pos))) {
        if (!dir_emit(ctx, e->name, strlen(e->name), e->node->ino, node_dtype(e->node))) return 0;
        ctx->pos = e->slot + SLOTS(strlen(e->name));
    }
    ctx->pos = ALIGN((loff_t)end, 256);
    return 0;
}

/* erofs_readdir(): sorted names in blocks of 4096 bytes, 12 bytes and the name each; the position is the byte offset */
static int by_name(const void *a, const void *b) { return strcmp((*(struct entry **)a)->name, (*(struct entry **)b)->name); }
static int erofs_readdir(struct file *f, struct dir_context *ctx)
{
    struct node *dir = NODE(file_inode(f));
    struct entry dots[2] = { { .name = (char *)".", .node = dir }, { .name = (char *)"..", .node = dir } }, *e, **all;
    size_t n = 2, i = 0;
    loff_t block = 0;

    point("readdir");
    for (e = dir->entries; e; e = e->next) n++;
    all = malloc(n * sizeof(*all));
    all[0] = &dots[0];
    all[1] = &dots[1];
    for (e = dir->entries, n = 2; e; e = e->next) all[n++] = e;
    qsort(all, n, sizeof(*all), by_name);
    while (i < n) {
        size_t used = 0, k = i, next;
        while (k < n && used + 12 + strlen(all[k]->name) <= 4096) used += 12 + strlen(all[k++]->name);
        next = k;
        for (k = i; k < next; k++) {
            loff_t at = block + (loff_t)(k - i) * 12;
            u64 ino = strcmp(all[k]->name, "..") ? all[k]->node->ino : d_inode(f->f_path.dentry->d_parent)->i_ino;
            if (at < ctx->pos) continue;
            ctx->pos = at;
            if (!dir_emit(ctx, all[k]->name, strlen(all[k]->name), ino, node_dtype(all[k]->node))) { free(all); return 0; }
            ctx->pos = at + 12;
        }
        if (ctx->pos < block + (loff_t)used) ctx->pos = next < n ? block + 4096 : block + (loff_t)used;
        block += 4096;
        i = next;
    }
    free(all);
    return 0;
}

#if FROM(6, 6)
/* find_positive_dentry(): the first name from @p on; the newest child stands first */
static struct dentry *find_positive_dentry(struct dentry *dir, struct list_head *p)
{
    for (; p != &dir->d_subdirs; p = p->next) {
        struct dentry *d = list_entry(p, struct dentry, d_child);
        if (d->d_inode && !d_unhashed(d)) return d;
    }
    return NULL;
}
/* offset_dir_lookup(): the name with this position. When it is gone: the next higher one before 6.12, the next lower
 * one from then on; when there is none either, the first child */
static struct dentry *offset_dir_lookup(struct dentry *dir, loff_t pos)
{
    struct dentry *d, *found = NULL;
    if (pos != 2)
        list_for_each_entry(d, &dir->d_subdirs, d_child) {
            loff_t at = (loff_t)(uintptr_t)d->d_fsdata;
            if (!at) continue;
#if FROM(6, 12)
            if (at <= pos && (!found || d->d_fsdata > found->d_fsdata)) found = d;
#else
            if (at >= pos && (!found || d->d_fsdata < found->d_fsdata)) found = d;
#endif
        }
    return find_positive_dentry(dir, found ? &found->d_child : dir->d_subdirs.next);
}
/* offset_readdir(), offset_iterate_dir(), offset_dir_llseek(): each name has a number, which is its position; the
 * listing goes from child to child and ends at DIR_OFFSET_EOD */
static int tmpfs_readdir(struct file *f, struct dir_context *ctx)
{
    struct dentry *dir = f->f_path.dentry, *d;
    NODE(file_inode(f));
    if (!dir_emit_dots(f, ctx)) return 0;
    if (ctx->pos == INT_MAX) return 0;
    for (d = offset_dir_lookup(dir, ctx->pos); d; d = find_positive_dentry(dir, d->d_child.next)) {
        ctx->pos = (loff_t)(uintptr_t)d->d_fsdata;
        if (!dir_emit(ctx, d->d_name.name, d->d_name.len, d->d_inode->i_ino, (d->d_inode->i_mode & S_IFMT) >> 12)) return 0;
    }
    ctx->pos = INT_MAX;
    return 0;
}
static loff_t tmpfs_dir_llseek(struct file *f, loff_t offset, int whence)
{
    if (whence == SEEK_CUR) offset += f->f_pos;
    else if (whence != SEEK_SET) return -EINVAL;
    return offset < 0 ? -EINVAL : vfs_setpos(f, offset, FROM(6, 12) ? LLONG_MAX : UINT_MAX);
}
#define tmpfs_dir_open fs_open
#define tmpfs_dir_release NULL
#else
/* dcache_dir_open(), dcache_readdir(), dcache_dir_lseek(): a cursor among the children of the dentry */
static int tmpfs_dir_open(struct inode *inode, struct file *f)
{
    struct dentry *c = d_alloc(inode->i_sb, f->f_path.dentry, &(struct qstr)QSTR_INIT("", 0));
    NODE(inode);
    c->d_flags |= DCACHE_DENTRY_CURSOR;
    list_del_init(&c->d_child);
    f->private_data = c;
    return 0;
}
static int tmpfs_dir_release(struct inode *inode, struct file *f) { dput(f->private_data); return 0; }
/* scan_positives(): the @count-th entry behind @p */
static struct dentry *scan_positives(struct dentry *cursor, struct list_head *p, loff_t count)
{
    struct dentry *dir = cursor->d_parent;
    while ((p = p->next) != &dir->d_subdirs) {
        struct dentry *d = list_entry(p, struct dentry, d_child);
        if (!(d->d_flags & DCACHE_DENTRY_CURSOR) && d->d_inode && !d_unhashed(d) && !--count) return d;
    }
    return NULL;
}
static int tmpfs_readdir(struct file *f, struct dir_context *ctx)
{
    struct dentry *dir = f->f_path.dentry, *cursor = f->private_data, *next;
    struct list_head *p;
    NODE(file_inode(f));
    if (!dir_emit_dots(f, ctx)) return 0;
    if (ctx->pos == 2) p = &dir->d_subdirs;
    else if (!list_empty(&cursor->d_child)) p = &cursor->d_child;
    else return 0;
    while ((next = scan_positives(cursor, p, 1))) {
        if (!dir_emit(ctx, next->d_name.name, next->d_name.len, next->d_inode->i_ino, (next->d_inode->i_mode & S_IFMT) >> 12)) break;
        ctx->pos++;
        p = &next->d_child;
    }
    if (next) list_move_tail(&cursor->d_child, &next->d_child);
    else list_del_init(&cursor->d_child);
    return 0;
}
static loff_t tmpfs_dir_llseek(struct file *f, loff_t offset, int whence)
{
    struct dentry *cursor = f->private_data, *to = NULL;
    if (whence == SEEK_CUR) offset += f->f_pos;
    else if (whence != SEEK_SET) return -EINVAL;
    if (offset < 0) return -EINVAL;
    if (offset == f->f_pos) return offset;
    if (offset > 2) to = scan_positives(cursor, &f->f_path.dentry->d_subdirs, offset - 2);
    if (to) list_move(&cursor->d_child, &to->d_child);
    else list_del_init(&cursor->d_child);
    return f->f_pos = offset;
}
#endif

/* proc_readdir_de(): the number of the name. kernfs_fop_readdir(): the hash of the name */
static int proc_readdir(struct file *f, struct dir_context *ctx)
{
    struct entry *e = NODE(file_inode(f))->entries;
    if (!dir_emit_dots(f, ctx)) return 0;
    for (loff_t i = ctx->pos - 2; e && i; i--) e = e->next;
    for (; e; e = e->next, ctx->pos++) if (!dir_emit(ctx, e->name, strlen(e->name), e->node->ino, node_dtype(e->node))) return 0;
    return 1;
}
static u64 sysfs_key(struct entry *e) { return 3 + full_name_hash(NULL, e->name, strlen(e->name)) % (INT_MAX - 4); }
static int sysfs_readdir(struct file *f, struct dir_context *ctx)
{
    struct node *dir = NODE(file_inode(f));
    struct entry *e;
    u64 key;
    if (!dir_emit_dots(f, ctx)) return 0;
    for (key = ctx->pos; key < INT_MAX && (e = next_entry(dir, sysfs_key, key)); key = sysfs_key(e) + 1) {
        ctx->pos = sysfs_key(e);
        if (!dir_emit(ctx, e->name, strlen(e->name), e->node->ino, node_dtype(e->node))) return 0;
    }
    ctx->pos = INT_MAX;
    return 0;
}

/* fuse_readdir_uncached(), parse_dirplusfile(), fuse_direntplus_link(): one page of answers for each call; the first call
 * asks for the attributes too and puts every name of the page into the dentry cache */
static void fuse_link_entry(struct file *f, struct entry *e)
{
    struct dentry *parent = f->f_path.dentry, *d, *alias;
    struct qstr q = QSTR_INIT(e->name, (u32)strlen(e->name));
    q.hash = full_name_hash(parent, q.name, q.len);
    d = d_lookup(parent, &q);
retry:
    if (!d) d = d_alloc_parallel(parent, &q);
    if (!d_in_lookup(d)) {
        if (!d->d_inode || FS_I(d->d_inode)->node != e->node) { d_invalidate(d); dput(d); d = NULL; goto retry; }
    } else {
        alias = d_splice_alias(fs_iget(parent->d_sb, e->node), d);
        d_lookup_done(d);
        if (alias) { dput(d); d = alias; }
        if (IS_ERR(d)) return;
    }
    fuse_entry_valid(d);
    dput(d);
}
static int fuse_readdir(struct file *f, struct dir_context *ctx)
{
    struct node *dir = NODE(file_inode(f));
    bool plus = ctx->pos == 0 && !fuse_plain_readdir, over = false;
    size_t room = PAGE_SIZE;
    u64 at = ctx->pos;

    if (f->private_data != f) fatal("FUSE takes its own data from a file that is not its own");
    point("readdir");
    for (;;) {
        struct entry dot = { .name = (char *)(at ? ".." : "."), .node = dir }, *e = at < 2 ? &dot : next_entry(dir, slot_key, at);
        size_t need;
        if (!e) return 0;
        need = ALIGN((plus ? 152 : 24) + strlen(e->name), 8);
        if (need > room) return 0;
        room -= need;
        at = e == &dot ? at + 1 : e->slot + 1;
        if (!over && !(over = !dir_emit(ctx, e->name, strlen(e->name), e->node->ino, node_dtype(e->node)))) ctx->pos = at;
        if (plus && e != &dot) fuse_link_entry(f, e);
        if (over && !plus) return 0;
    }
}

/* ovl_iterate(), ovl_dir_llseek(): the merged list is made once for each open folder, the position counts in it, the
 * cursor moves with it; a folder of one layer passes everything on to the real folder's file */
struct ovl_name { struct list_head list; char *name; u64 ino; unsigned int type; bool whiteout; };
struct ovl_dir { struct file *real; bool is_real, filled; struct list_head names, *cursor; };
struct ovl_fill { struct dir_context ctx; struct ovl_dir *od; struct list_head *before; bool any; };
static ACTOR_RET ovl_fill_name(struct dir_context *ctx, const char *name, int len, loff_t offset, u64 ino, unsigned int type)
{
    struct ovl_fill *fill = container_of(ctx, struct ovl_fill, ctx);
    struct ovl_name *n;
    fill->any = true;
    list_for_each_entry(n, &fill->od->names, list)
        if (strlen(n->name) == (size_t)len && !memcmp(n->name, name, len)) { if (fill->before != &fill->od->names) list_move_tail(&n->list, fill->before); return ACTOR_YES; }
    n = calloc(1, sizeof(*n));
    n->name = strndup(name, len);
    n->ino = ino;
    n->type = type;
    n->whiteout = type == DT_CHR;
    list_add_tail(&n->list, fill->before);
    return ACTOR_YES;
}
static int iterate_dir(struct file *f, struct dir_context *ctx);
static void ovl_read_layer(struct ovl_dir *od, const struct path *p, struct list_head *before)
{
    struct ovl_fill fill = { .ctx = { .actor = ovl_fill_name }, .od = od, .before = before };
    struct file *f;
    struct cred c;
    if (!p->dentry) return;
    c = ovl_enter();
    f = dentry_open(p, O_RDONLY | O_LARGEFILE, current_cred());
    if (!IS_ERR(f)) {
        do { fill.any = false; if (iterate_dir(f, &fill.ctx) < 0) break; } while (fill.any);
        fput(f);
    }
    ovl_leave(c);
}
static void ovl_seek_cursor(struct ovl_dir *od, loff_t pos)
{
    od->cursor = od->names.next;
    for (loff_t i = 0; i < pos && od->cursor != &od->names; i++) od->cursor = od->cursor->next;
}
static int ovl_iterate(struct file *f, struct dir_context *ctx)
{
    struct node *n = NODE(file_inode(f));
    struct ovl_dir *od = f->private_data;
    if (od->is_real) {
        struct cred c = ovl_enter();
        int res = iterate_dir(od->real, ctx);
        ovl_leave(c);
        return res;
    }
    if (!od->filled) {
        struct list_head *lower;
        ovl_read_layer(od, &n->upper, &od->names);
        lower = od->names.next;
        ovl_read_layer(od, &n->lower, lower);
        od->filled = true;
        ovl_seek_cursor(od, ctx->pos);
    }
    while (od->cursor != &od->names) {
        struct ovl_name *o = list_entry(od->cursor, struct ovl_name, list);
        if (!o->whiteout && !dir_emit(ctx, o->name, strlen(o->name), o->ino, o->type)) break;
        od->cursor = o->list.next;
        ctx->pos++;
    }
    return 0;
}
static loff_t ovl_dir_llseek(struct file *f, loff_t offset, int whence)
{
    struct ovl_dir *od = f->private_data;
    loff_t res = -EINVAL;
    inode_lock(file_inode(f));
    if (od->is_real) {
        res = vfs_llseek(od->real, offset, whence);
        f->f_pos = od->real->f_pos;
    } else if (whence == SEEK_SET || whence == SEEK_CUR) {
        if (whence == SEEK_CUR) offset += f->f_pos;
        if (offset >= 0) {
            if (offset != f->f_pos) { f->f_pos = offset; if (od->filled) ovl_seek_cursor(od, offset); }
            res = offset;
        }
    }
    inode_unlock(file_inode(f));
    return res;
}
static int ovl_dir_open(struct inode *inode, struct file *f)
{
    struct node *n = NODE(inode);
    struct cred c = ovl_enter();
    struct file *real = dentry_open(ovl_real(n), f->f_flags & ~(O_NOCTTY | O_CREAT | O_EXCL), current_cred());
    struct ovl_dir *od;
    ovl_leave(c);
    if (IS_ERR(real)) return PTR_ERR(real);
    od = calloc(1, sizeof(*od));
    od->real = real;
    od->is_real = !n->upper.dentry || !n->lower.dentry;
    INIT_LIST_HEAD(&od->names);
    f->private_data = od;
    return 0;
}
static int ovl_dir_release(struct inode *inode, struct file *f)
{
    struct ovl_dir *od = f->private_data;
    struct ovl_name *n, *next;
    list_for_each_entry_safe(n, next, &od->names, list) { free(n->name); free(n); }
    fput(od->real);
    free(od);
    return 0;
}
/* ovl_open(), ovl_read_iter(), ovl_mmap(): through a file of the layer */
static int ovl_open(struct inode *inode, struct file *f)
{
    struct cred c = ovl_enter();
    struct file *real = dentry_open(ovl_real(NODE(inode)), f->f_flags & ~(O_CREAT | O_EXCL | O_NOCTTY | O_TRUNC), current_cred());
    ovl_leave(c);
    if (IS_ERR(real)) return PTR_ERR(real);
    f->private_data = real;
    return 0;
}
static int ovl_release(struct inode *inode, struct file *f) { fput(f->private_data); return 0; }
static ssize_t ovl_read_iter(struct kiocb *iocb, struct iov_iter *to)
{
    struct file *f = iocb->ki_filp, *real = f->private_data;
    ssize_t n;
    NODE(file_inode(f));
    iocb->ki_filp = real;
    n = CALL(real->f_op, read_iter, iocb, to);
    iocb->ki_filp = f;
    return n;
}
static loff_t ovl_llseek(struct file *f, loff_t offset, int whence)
{
    struct file *real = f->private_data;
    loff_t res;
    real->f_pos = f->f_pos;
    if ((res = vfs_llseek(real, offset, whence)) >= 0) f->f_pos = real->f_pos;
    return res;
}
static int ovl_mmap(struct file *f, struct vm_area_struct *vma)
{
    struct file *real = f->private_data;
    NODE(file_inode(f));
    if (vma->vm_file) { fput(vma->vm_file); vma->vm_file = get_file(real); } /* vma_set_file() */
#if FROM(6, 16)
    vma->vm_ops = &fs_vm_ops;
    return 0;
#else
    return CALL(real->f_op, mmap, real, vma);
#endif
}

/* fuse_atomic_open(), finish_open(), finish_no_open(): FUSE does the lookup of an open itself */
static int fuse_atomic_open(struct inode *dir, struct dentry *d, struct file *f, unsigned int flags, umode_t mode)
{
    struct dentry *res = NULL;
    int err;
    if (d_in_lookup(d)) {
        res = fuse_lookup(dir, d, 0);
        if (IS_ERR(res)) return PTR_ERR(res);
        if (res) d = res;
    }
    if (!(flags & O_CREAT) || d->d_inode) { f->f_path.dentry = res; return 0; }
    f->f_mode |= FMODE_CREATED;
    err = fs_new(dir, d, S_IFREG | (mode & 07777), NULL);
    if (!err) { f->f_path.dentry = d; err = do_dentry_open(f, d->d_inode); }
    dput(res);
    return err;
}

/* ---- tables ---- */
#define DISK_DIR .setattr = fs_setattr, .getattr = fs_getattr, .listxattr = fs_listxattr, .fiemap = fs_fiemap, FILEATTR
#define CHANGES .create = fs_create, .link = fs_link, .unlink = fs_unlink, .symlink = fs_symlink, .mknod = fs_mknod, .mkdir = fs_mkdir, .rmdir = fs_rmdir, .rename = fs_rename
static struct inode_operations disk_dir_iops OPS = { .lookup = disk_lookup, CHANGES, DISK_DIR };
static struct inode_operations disk_file_iops OPS = { DISK_DIR };
static struct inode_operations ext4_link_iops OPS = { .get_link = simple_get_link, .setattr = fs_setattr, .getattr = fs_getattr, .listxattr = fs_listxattr };
static struct inode_operations f2fs_link_iops OPS = { .get_link = page_get_link, .setattr = fs_setattr, .getattr = fs_getattr, .listxattr = fs_listxattr };
static struct inode_operations erofs_dir_iops OPS = { .lookup = disk_lookup, .getattr = fs_getattr, .listxattr = fs_listxattr, .fiemap = fs_fiemap };
static struct inode_operations erofs_file_iops OPS = { .getattr = fs_getattr, .listxattr = fs_listxattr, .fiemap = fs_fiemap };
static struct inode_operations erofs_link_iops OPS = { .get_link = simple_get_link, .getattr = fs_getattr, .listxattr = fs_listxattr };
static struct inode_operations squashfs_dir_iops OPS = { .lookup = disk_lookup, .listxattr = fs_listxattr };
static struct inode_operations squashfs_file_iops OPS = { .listxattr = fs_listxattr };
static struct inode_operations squashfs_link_iops OPS = { .get_link = page_get_link, .listxattr = fs_listxattr };
static struct inode_operations tmpfs_dir_iops OPS = { .lookup = tmpfs_lookup, CHANGES, .setattr = fs_setattr, .getattr = fs_getattr, .listxattr = fs_listxattr };
static struct inode_operations tmpfs_file_iops OPS = { .setattr = fs_setattr, .getattr = fs_getattr, .listxattr = fs_listxattr };
static struct inode_operations tmpfs_link_iops OPS = { .get_link = simple_get_link, .getattr = fs_getattr, .listxattr = fs_listxattr };
static struct inode_operations fuse_dir_iops OPS = { .lookup = fuse_lookup, CHANGES, .atomic_open = fuse_atomic_open, .permission = fuse_permission,
    .setattr = fs_setattr, .getattr = fs_getattr, .listxattr = fs_listxattr };
static struct inode_operations fuse_file_iops OPS = { .permission = fuse_permission, .setattr = fs_setattr, .getattr = fs_getattr, .listxattr = fs_listxattr };
static struct inode_operations fuse_link_iops OPS = { .get_link = fuse_get_link, .setattr = fs_setattr, .getattr = fs_getattr, .listxattr = fs_listxattr };
static struct inode_operations ovl_dir_iops OPS = { .lookup = ovl_lookup, .getattr = ovl_getattr, .listxattr = ovl_listxattr };
static struct inode_operations ovl_file_iops OPS = { .getattr = ovl_getattr, .listxattr = ovl_listxattr };
static struct inode_operations ovl_link_iops OPS = { .get_link = ovl_get_link, .getattr = ovl_getattr, .listxattr = ovl_listxattr };
static struct inode_operations proc_dir_iops OPS = { .lookup = proc_lookup, .getattr = fs_getattr, .setattr = fs_setattr };
static struct inode_operations proc_file_iops OPS = { .setattr = fs_setattr };
static struct inode_operations proc_link_iops OPS = { .get_link = proc_get_link };
static struct inode_operations sysfs_dir_iops OPS = { .lookup = sysfs_lookup, .getattr = fs_getattr, .setattr = fs_setattr, .listxattr = fs_listxattr };
static struct inode_operations sysfs_file_iops OPS = { .getattr = fs_getattr, .setattr = fs_setattr, .listxattr = fs_listxattr };
static struct inode_operations sysfs_link_iops OPS = { .get_link = fuse_get_link, .getattr = fs_getattr, .listxattr = fs_listxattr };

/* incfs: files come by an ioctl of the installer and are read-only. Its folders stand here as those of f2fs below it do */
static struct inode_operations incfs_dir_iops OPS = { .lookup = sysfs_lookup, .setattr = fs_setattr };
static struct inode_operations incfs_file_iops OPS = { .setattr = fs_setattr, .getattr = fs_getattr, .listxattr = fs_listxattr };

#define DIR_COMMON .read = generic_read_dir, .open = fs_open, .fsync = fs_fsync, .unlocked_ioctl = fs_ioctl, .compat_ioctl = fs_ioctl
#define FILE_COMMON .llseek = generic_file_llseek, .open = fs_open, .fsync = fs_fsync, .unlocked_ioctl = fs_ioctl, .compat_ioctl = fs_ioctl, .read_iter = fs_read_iter
#define WRITABLE .write_iter = fs_write_iter, .splice_write = iter_file_splice_write, .fallocate = fs_fallocate
static struct file_operations ext4_dir_fops OPS = { DIR_COMMON, .llseek = ext4_dir_llseek, .iterate_shared = ext4_readdir };
static struct file_operations f2fs_dir_fops OPS = { DIR_COMMON, .llseek = generic_file_llseek, .iterate_shared = f2fs_readdir };
static struct file_operations erofs_dir_fops OPS = { .read = generic_read_dir, .llseek = generic_file_llseek, .iterate_shared = erofs_readdir };
static struct file_operations tmpfs_dir_fops OPS = { .read = generic_read_dir, .llseek = tmpfs_dir_llseek, .open = tmpfs_dir_open, .release = tmpfs_dir_release,
    .iterate_shared = tmpfs_readdir, .fsync = fs_fsync };
static struct file_operations fuse_dir_fops OPS = { DIR_COMMON, .llseek = generic_file_llseek, .iterate_shared = fuse_readdir };
static struct file_operations ovl_dir_fops OPS = { .read = generic_read_dir, .llseek = ovl_dir_llseek, .open = ovl_dir_open, .release = ovl_dir_release,
#ifdef NM_HAS_ITERATE
    .iterate = ovl_iterate };
#else
    .iterate_shared = ovl_iterate };
#endif
static struct file_operations proc_dir_fops OPS = { .read = generic_read_dir, .llseek = generic_file_llseek, .iterate_shared = proc_readdir };
static struct file_operations sysfs_dir_fops OPS = { .read = generic_read_dir, .llseek = generic_file_llseek, .iterate_shared = sysfs_readdir };
static struct file_operations disk_file_fops OPS = { FILE_COMMON, WRITABLE, .splice_read = fs_splice_read, DISK_MMAP };
static struct file_operations erofs_file_fops OPS = { .llseek = generic_file_llseek, .read_iter = fs_read_iter, .splice_read = fs_splice_read, DISK_MMAP };
static struct file_operations tmpfs_file_fops OPS = { FILE_COMMON, WRITABLE, .splice_read = fs_splice_read, .mmap = fs_mmap };
static struct file_operations fuse_file_fops OPS = { FILE_COMMON, WRITABLE, .splice_read = fs_splice_read, .mmap = fs_mmap };
static struct file_operations ovl_file_fops OPS = { .llseek = ovl_llseek, .open = ovl_open, .release = ovl_release, .read_iter = ovl_read_iter, .splice_read = generic_file_splice_read, .mmap = ovl_mmap };
static struct file_operations incfs_dir_fops OPS = { .read = generic_read_dir, .llseek = generic_file_llseek, .open = fs_open,
#ifdef NM_HAS_ITERATE
    .iterate = f2fs_readdir };
#else
    .iterate_shared = f2fs_readdir };
#endif
static struct file_operations incfs_file_fops OPS = { .llseek = generic_file_llseek, .open = fs_open, .read_iter = generic_file_read_iter, .splice_read = fs_splice_read, .mmap = fs_mmap };
static struct file_operations proc_file_fops OPS = { .llseek = generic_file_llseek, .open = fs_open, .read_iter = fs_read_iter };

#define INODES(f) .alloc_inode = fs_alloc_inode, .free_inode = f, .statfs = fs_statfs
static struct super_operations disk_sops OPS = { INODES(fs_free_inode), .drop_inode = generic_drop_inode, .evict_inode = fs_evict_inode, .put_super = fs_put_super, .sync_fs = fs_sync };
static struct super_operations erofs_sops OPS = { INODES(erofs_free_inode), .put_super = fs_put_super };
static struct super_operations squashfs_sops OPS = { INODES(fs_free_inode), .put_super = fs_put_super };
static struct super_operations tmpfs_sops OPS = { INODES(tmpfs_free_inode), .destroy_inode = tmpfs_destroy_inode, .drop_inode = generic_delete_inode, .evict_inode = fs_evict_inode, .put_super = fs_put_super };
static struct super_operations fuse_sops OPS = { INODES(fs_free_inode), .drop_inode = generic_delete_inode, .evict_inode = fs_evict_inode };
static struct super_operations incfs_sops OPS = { INODES(fs_free_inode), .evict_inode = fs_evict_inode };
static struct super_operations ovl_sops OPS = { INODES(fs_free_inode), .drop_inode = generic_delete_inode, .destroy_inode = ovl_destroy_inode, .put_super = fs_put_super, .sync_fs = fs_sync };
static struct super_operations proc_sops OPS = { INODES(fs_free_inode), .drop_inode = generic_delete_inode, .evict_inode = fs_evict_inode };
static struct super_operations sysfs_sops OPS = { INODES(fs_free_inode), .drop_inode = generic_delete_inode, .evict_inode = sysfs_evict_inode };

static const struct fs_type fs_types[] = {
    [FS_EXT4] = { "ext4", EXT4_SUPER_MAGIC, &disk_sops, &disk_dir_iops, &disk_file_iops, &ext4_link_iops, &ext4_dir_fops, &disk_file_fops, FROM(6, 12) ? &page_aops : &disk_aops, NULL, disk_xattrs, &disk_export_ops },
    [FS_F2FS] = { "f2fs", F2FS_SUPER_MAGIC, &disk_sops, &disk_dir_iops, &disk_file_iops, &f2fs_link_iops, &f2fs_dir_fops, &disk_file_fops, FROM(6, 6) ? &page_aops : &disk_aops, NULL, disk_xattrs, &disk_export_ops },
    [FS_EROFS] = { "erofs", EROFS_SUPER_MAGIC_V1, &erofs_sops, &erofs_dir_iops, &erofs_file_iops, &erofs_link_iops, &erofs_dir_fops, &erofs_file_fops, FROM(5, 15) ? &disk_aops : &page_aops, NULL, disk_xattrs, &disk_export_ops },
    [FS_SQUASHFS] = { "squashfs", SQUASHFS_MAGIC, &squashfs_sops, &squashfs_dir_iops, &squashfs_file_iops, &squashfs_link_iops, &erofs_dir_fops, &erofs_file_fops, &page_aops, NULL, disk_xattrs, NULL },
    [FS_TMPFS] = { "tmpfs", TMPFS_MAGIC, &tmpfs_sops, &tmpfs_dir_iops, &tmpfs_file_iops, &tmpfs_link_iops, &tmpfs_dir_fops, &tmpfs_file_fops, &tmpfs_aops, NULL, tmpfs_xattrs, &encode_ops },
    [FS_FUSE] = { "fuse", FUSE_SUPER_MAGIC, &fuse_sops, &fuse_dir_iops, &fuse_file_iops, &fuse_link_iops, &fuse_dir_fops, &fuse_file_fops, &fuse_aops, &fuse_dops, fuse_xattrs, &encode_ops },
    [FS_OVERLAY] = { "overlay", OVERLAYFS_SUPER_MAGIC, &ovl_sops, &ovl_dir_iops, &ovl_file_iops, &ovl_link_iops, &ovl_dir_fops, &ovl_file_fops, &ovl_aops, &ovl_dops, ovl_xattrs, NULL },
    [FS_PROC] = { "proc", PROC_SUPER_MAGIC, &proc_sops, &proc_dir_iops, &proc_file_iops, &proc_link_iops, &proc_dir_fops, &proc_file_fops, NULL, NULL, NULL, NULL },
    [FS_SYSFS] = { "sysfs", SYSFS_MAGIC, &sysfs_sops, &sysfs_dir_iops, &sysfs_file_iops, &sysfs_link_iops, &sysfs_dir_fops, &proc_file_fops, NULL, &sysfs_dops, tmpfs_xattrs, NULL },
    [FS_INCFS] = { "incfs", INCFS_MAGIC_NUMBER, &incfs_sops, &incfs_dir_iops, &incfs_file_iops, NULL, &incfs_dir_fops, &incfs_file_fops, &incfs_aops, &sysfs_dops, fuse_xattrs, NULL },
    /* for every filesystem that the driver does not know by name: pages for any file as on f2fs, no xattrs; names in the case they are written in */
    [FS_VFAT] = { "vfat", MSDOS_SUPER_MAGIC, &disk_sops, &disk_dir_iops, &disk_file_iops, NULL, &f2fs_dir_fops, &disk_file_fops, &disk_aops, NULL, NULL, &encode_ops },
};
