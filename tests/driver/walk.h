/* Part of kernel.h: the path walk (fs/namei.c), first in RCU mode as the kernel does it: d_revalidate and
 * permission are asked with LOOKUP_RCU / MAY_NOT_BLOCK and once more without when they answer -ECHILD. */
#define MAXSYMLINKS 40
enum { LAST_NORM, LAST_ROOT, LAST_DOT, LAST_DOTDOT };
enum { WALK_TRAILING = 1, WALK_MORE = 2, WALK_NOFOLLOW = 4 };
struct nameidata {
    struct path path, root;
    struct qstr last;
    unsigned int flags;
    int last_type, total_links, depth;
    bool jumped;
    struct { struct delayed_call done; const char *rest; } stack[MAXSYMLINKS + 1];
};

/* d_revalidate(), with the RCU try of lookup_fast() before it */
static int d_revalidate(struct dentry *d, unsigned int *flags)
{
    int ok = 1;
    if (!(d->d_flags & DCACHE_OP_REVALIDATE)) return 1;
    if (*flags & LOOKUP_RCU) {
        rcu_read_lock();
        ok = CALL(d->d_op, d_revalidate, REVAL_PASS(d, *flags));
        rcu_read_unlock();
        if (ok > 0) return ok;
        *flags &= ~LOOKUP_RCU;
        if (ok != -ECHILD) return ok;
    }
    return CALL(d->d_op, d_revalidate, REVAL_PASS(d, *flags));
}

/* may_lookup() */
static int may_lookup(struct inode *dir, unsigned int *flags)
{
    if (*flags & LOOKUP_RCU) {
        int err;
        rcu_read_lock();
        err = inode_permission(NS dir, MAY_EXEC | MAY_NOT_BLOCK);
        rcu_read_unlock();
        if (err != -ECHILD) return err;
        *flags &= ~LOOKUP_RCU;
    }
    return inode_permission(NS dir, MAY_EXEC);
}

/* lookup_dcache(), lookup_fast(): NULL when a real lookup is due */
static struct dentry *lookup_fast(const struct qstr *name, struct dentry *dir, unsigned int *flags)
{
    struct dentry *d = d_lookup(dir, name);
    int ok;
    if (!d) { *flags &= ~LOOKUP_RCU; return NULL; }
    ok = d_revalidate(d, flags);
    if (ok > 0) return d;
    if (!ok) d_invalidate(d);
    dput(d);
    return ERR_PTR(ok);
}

static struct dentry *call_lookup(struct dentry *dir, struct dentry *d, unsigned int flags)
{
    struct dentry *old = CALL(dir->d_inode->i_op, lookup, dir->d_inode, d, flags);
    d_lookup_done(d);
    if (!old) return d;
    dput(d);
    return old;
}

/* __lookup_slow() */
static struct dentry *__lookup_slow(const struct qstr *name, struct dentry *dir, unsigned int flags)
{
    struct dentry *d;
    int ok;
    if (IS_DEADDIR(dir->d_inode)) return ERR_PTR(-ENOENT);
    for (;;) {
        d = d_alloc_parallel(dir, name);
        if (d_in_lookup(d)) return call_lookup(dir, d, flags);
        ok = d_revalidate(d, &flags);
        if (ok > 0) return d;
        if (!ok) d_invalidate(d);
        dput(d);
        if (ok) return ERR_PTR(ok);
    }
}
static struct dentry *lookup_slow(const struct qstr *name, struct dentry *dir, unsigned int flags)
{
    struct dentry *d;
    inode_lock_shared(dir->d_inode);
    d = __lookup_slow(name, dir, flags & ~LOOKUP_RCU);
    inode_unlock_shared(dir->d_inode);
    return d;
}

/* __lookup_hash(), lookup_one_qstr_excl(): the folder is locked by the caller */
static struct dentry *__lookup_hash(const struct qstr *name, struct dentry *dir, unsigned int flags)
{
    struct dentry *d = lookup_fast(name, dir, &flags);
    if (d) return d;
    if (IS_DEADDIR(dir->d_inode)) return ERR_PTR(-ENOENT);
    return call_lookup(dir, d_alloc(dir->d_sb, dir, name), flags);
}

/* lookup_one_common(), lookup_one_len_unlocked(), lookup_one_unlocked() */
static struct dentry *lookup_one(const char *name, struct dentry *dir, int len)
{
    struct qstr q = QSTR_INIT(name, (u32)len);
    unsigned int flags = 0;
    struct dentry *d;
    int err;

    might_sleep();
    point("lookup_one_len");
    if (!len || (name[0] == '.' && (len == 1 || (len == 2 && name[1] == '.'))) || memchr(name, '/', len)) return ERR_PTR(-EACCES);
    if (!dir->d_inode->i_op->lookup) fatal("a name is looked up in something that is no folder");
    if ((err = hash_name(dir, &q)) < 0) return ERR_PTR(err);
    if ((err = inode_permission(NS dir->d_inode, MAY_EXEC))) return ERR_PTR(err);
    d = lookup_fast(&q, dir, &flags);
    return d ? d : lookup_slow(&q, dir, 0);
}
#if FROM(6, 16)
#define lookup_one_unlocked(ns, q, dir) ({ const struct qstr *l_ = (q); (void)(ns); lookup_one(l_->name, dir, l_->len); })
#else
#define lookup_one_len_unlocked(name, dir, len) lookup_one(name, dir, len)
#endif

static void set_path(struct path *to, struct vfsmount *mnt, struct dentry *d)
{
    struct path old = *to;
    *to = (struct path){ mnt, d };
    path_get(to);
    if (old.dentry) path_put(&old);
}

/* __traverse_mounts() */
static void cross_mounts(struct path *p)
{
    struct mount *m;
    while (d_mountpoint(p->dentry) && (m = lookup_mnt(p))) set_path(p, &m->mnt, m->mnt.mnt_root);
}

static void put_link(struct nameidata *nd)
{
    struct delayed_call *c = &nd->stack[--nd->depth].done;
    if (c->fn) c->fn(c->arg);
}

/* pick_link() */
static const char *pick_link(struct nameidata *nd, struct dentry *d)
{
    struct inode *inode = d->d_inode;
    struct delayed_call *done = &nd->stack[nd->depth].done;
    const char *to = inode->i_link;

    *done = (struct delayed_call){ NULL, NULL };
    if (nd->total_links++ >= MAXSYMLINKS) return ERR_PTR(-ELOOP);
    if (!to) {
        to = ERR_PTR(-ECHILD);
        if (nd->flags & LOOKUP_RCU) {
            rcu_read_lock();
            to = CALL(inode->i_op, get_link, NULL, inode, done);
            rcu_read_unlock();
        }
        if (to == ERR_PTR(-ECHILD)) {
            nd->flags &= ~LOOKUP_RCU;
            to = CALL(inode->i_op, get_link, d, inode, done);
        }
        if (!to || IS_ERR(to)) return to;
    }
    if (*to == '/') {
        set_path(&nd->path, nd->root.mnt, nd->root.dentry);
        nd->jumped = true;
        while (*to == '/') to++;
    }
    nd->depth++;
    if (*to) return to;
    put_link(nd); /* a link to "/" */
    return NULL;
}

/* step_into(): takes the reference of @d; the text of a link to follow comes back */
static const char *step_into(struct nameidata *nd, int walk, struct dentry *d)
{
    struct path p = { nd->path.mnt, d };
    const char *link;

    mntget(p.mnt);
    cross_mounts(&p);
    if (d_is_negative(p.dentry)) { path_put(&p); return ERR_PTR(-ENOENT); }
    if (!d_is_symlink(p.dentry) || ((walk & WALK_TRAILING) && !(nd->flags & LOOKUP_FOLLOW)) || (walk & WALK_NOFOLLOW)) {
        path_put(&nd->path);
        nd->path = p;
        return NULL;
    }
    link = pick_link(nd, p.dentry);
    path_put(&p);
    return link;
}

/* handle_dots(), follow_dotdot() */
static void handle_dots(struct nameidata *nd, int type)
{
    struct path p = nd->path;
    if (type != LAST_DOTDOT) return;
    path_get(&p);
    while (!path_equal(&p, &nd->root) && p.dentry == p.mnt->mnt_root && real_mount(p.mnt)->mnt_mountpoint) {
        struct mount *m = real_mount(p.mnt);
        set_path(&p, &m->mnt_parent->mnt, m->mnt_mountpoint);
    }
    if (!path_equal(&p, &nd->root) && !IS_ROOT(p.dentry)) set_path(&p, p.mnt, p.dentry->d_parent);
    cross_mounts(&p);
    path_put(&nd->path);
    nd->path = p;
}

/* walk_component() */
static const char *walk_component(struct nameidata *nd, int walk)
{
    struct dentry *d;
    if (nd->last_type != LAST_NORM) {
        if (!(walk & WALK_MORE) && nd->depth) put_link(nd);
        handle_dots(nd, nd->last_type);
        return NULL;
    }
    d = lookup_fast(&nd->last, nd->path.dentry, &nd->flags);
    if (IS_ERR(d)) return ERR_CAST(d);
    if (!d && IS_ERR(d = lookup_slow(&nd->last, nd->path.dentry, nd->flags))) return ERR_CAST(d);
    if (!(walk & WALK_MORE) && nd->depth) put_link(nd);
    return step_into(nd, walk, d);
}

/* link_path_walk(): up to the last name, which is left in nd->last */
static int link_path_walk(const char *name, struct nameidata *nd)
{
    int depth = nd->depth, err;

    nd->last_type = LAST_ROOT;
    nd->flags |= LOOKUP_PARENT;
    while (*name == '/') name++;
    if (!*name) return 0;
    for (;;) {
        const char *end = name, *link;
        if (!d_can_lookup(nd->path.dentry)) return -ENOTDIR;
        if ((err = may_lookup(nd->path.dentry->d_inode, &nd->flags))) return err;
        while (*end && *end != '/') end++;
        if (end - name > NAME_MAX) return -ENAMETOOLONG;
        nd->last = (struct qstr)QSTR_INIT(name, (u32)(end - name));
        nd->last_type = name[0] != '.' ? LAST_NORM : end - name == 1 ? LAST_DOT : end - name == 2 && name[1] == '.' ? LAST_DOTDOT : LAST_NORM;
        if (nd->last_type == LAST_DOTDOT) nd->jumped = true;
        if (nd->last_type == LAST_NORM) {
            nd->jumped = false;
            if ((err = hash_name(nd->path.dentry, &nd->last)) < 0) return err;
        }
        name = end;
        while (*name == '/') name++;
        if (!*name) {
            /* the last name of the path, or of the link in the middle of it */
            if (nd->depth == depth) { nd->flags &= ~LOOKUP_PARENT; return 0; }
            name = nd->stack[nd->depth - 1].rest;
            link = walk_component(nd, 0);
        } else link = walk_component(nd, WALK_MORE);
        if (IS_ERR(link)) return PTR_ERR(link);
        if (link) {
            nd->stack[nd->depth - 1].rest = name;
            name = link;
        }
    }
}

/* path_init(): @root is given by vfs_path_lookup() only */
static const char *path_init(struct nameidata *nd, const char *name, unsigned int flags, const struct path *root)
{
    memset(nd, 0, sizeof(*nd));
    nd->flags = flags;
    nd->jumped = true;
    nd->root = root ? *root : (struct path){ root_mnt, root_mnt->mnt_root };
    nd->path = *name == '/' || root || !current->pwd.dentry ? nd->root : current->pwd;
    path_get(&nd->path);
    return name;
}

/* complete_walk(): a path that ends in "..", "/" or a jump asks d_weak_revalidate */
static int complete_walk(struct nameidata *nd)
{
    struct dentry *d = nd->path.dentry;
    int ok;
    nd->flags &= ~LOOKUP_RCU;
    if (!nd->jumped || !(d->d_flags & DCACHE_OP_WEAK_REVALIDATE)) return 0;
    ok = CALL(d->d_op, d_weak_revalidate, d, nd->flags);
    return ok > 0 ? 0 : ok ? ok : -ESTALE;
}

static void terminate_walk(struct nameidata *nd)
{
    while (nd->depth) put_link(nd);
    if (nd->path.dentry) path_put(&nd->path);
    nd->path = (struct path){ NULL, NULL };
}

/* path_lookupat(), path_parentat() */
static int path_lookupat(const char *name, unsigned int flags, const struct path *root, struct path *out)
{
    struct nameidata nd;
    const char *s = path_init(&nd, name, flags, root);
    int err;

    while (!(err = link_path_walk(s, &nd)) && nd.last_type != LAST_ROOT) {
        if (nd.last_type == LAST_NORM && nd.last.name[nd.last.len]) nd.flags |= LOOKUP_FOLLOW | LOOKUP_DIRECTORY;
        s = walk_component(&nd, WALK_TRAILING);
        if (!s) break;
        if (IS_ERR(s)) { err = PTR_ERR(s); break; }
    }
    if (!err) err = complete_walk(&nd);
    if (!err && (nd.flags & LOOKUP_DIRECTORY) && !d_can_lookup(nd.path.dentry)) err = -ENOTDIR;
    if (!err) { *out = nd.path; nd.path.dentry = NULL; }
    terminate_walk(&nd);
    return err;
}

/* filename_lookup(): in RCU mode, again without, again with LOOKUP_REVAL */
static int path_lookup(const char *name, unsigned int flags, const struct path *root, struct path *out)
{
    int err;
    might_sleep();
    if (!*name && !root) return -ENOENT;
    err = path_lookupat(name, flags | LOOKUP_RCU, root, out);
    return err == -ESTALE ? path_lookupat(name, flags | LOOKUP_REVAL, root, out) : err;
}
static int kern_path(const char *name, unsigned int flags, struct path *out)
{
    point("kern_path");
    return path_lookup(name, flags, NULL, out);
}
int vfs_path_lookup(struct dentry *d, struct vfsmount *mnt, const char *name, unsigned int flags, struct path *out)
{
    struct path root = { mnt, d };
    return path_lookup(name, flags, &root, out);
}
