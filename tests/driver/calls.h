/* Part of kernel.h: the system calls, made by the task "current" (see as() in case.h). They return what the kernel
 * returns: 0 or more, or a negative error. A file or a mapping is a pointer or ERR_PTR(error). */

/* back to the program: deferred closes run, and nothing may be held any more */
static long done(long r)
{
    close_files();
    if (current->nheld) fatal("process %d returns from a call and still holds the lock %s", current->pid, current->held[0].lock->name);
    if (current->rcu_depth || current->spins) fatal("process %d returns from a call inside rcu_read_lock() or with a spinlock", current->pid);
    return r;
}
#define DONE_PTR(p) ({ typeof(p) p_ = (p); done(0); p_; })

/* filename_parentat(): the folder, and the last name in @last */
static int parent_of(const char *path, unsigned int flags, struct path *dir, struct qstr *last, int *type)
{
    struct nameidata nd;
    int err;
    path_init(&nd, path, flags | LOOKUP_RCU, NULL);
    err = *path ? link_path_walk(path, &nd) : -ENOENT;
    nd.flags &= ~LOOKUP_RCU;
    if (!err) err = complete_walk(&nd);
    *last = nd.last;
    *type = nd.last_type;
    if (!err) { *dir = nd.path; nd.path.dentry = NULL; }
    terminate_walk(&nd);
    return err;
}
static umode_t make_mode(umode_t mode) { return mode & ~022; } /* umask 022 */

static int may_create(struct inode *dir, struct dentry *d)
{
    if (d->d_inode) return -EEXIST;
    if (IS_DEADDIR(dir)) return -ENOENT;
    return inode_permission(NS dir, MAY_WRITE | MAY_EXEC);
}
static int may_delete(struct inode *dir, struct dentry *d, bool folder)
{
    int err;
    if (d_is_negative(d)) return -ENOENT;
    if ((err = inode_permission(NS dir, MAY_WRITE | MAY_EXEC))) return err;
    if (IS_APPEND(dir) || IS_APPEND(d->d_inode) || IS_IMMUTABLE(d->d_inode)) return -EPERM;
    if ((dir->i_mode & S_ISVTX) && !capable(0) && !uid_eq(current_fsuid(), dir->i_uid) && !uid_eq(current_fsuid(), d->d_inode->i_uid)) return -EPERM;
    if (folder && !d_is_dir(d)) return -ENOTDIR;
    if (folder && IS_ROOT(d)) return -EBUSY;
    if (!folder && d_is_dir(d)) return -EISDIR;
    return IS_DEADDIR(dir) ? -ENOENT : 0;
}

/* ---- open (fs/namei.c, fs/open.c) ---- */
/* atomic_open() */
static struct dentry *atomic_open(struct nameidata *nd, struct dentry *d, struct file *f, unsigned int flags, umode_t mode)
{
    struct inode *dir = nd->path.dentry->d_inode;
    int err;
    f->f_path = (struct path){ nd->path.mnt, (void *)-1L };
    err = CALL(dir->i_op, atomic_open, dir, d, f, flags, mode);
    d_lookup_done(d);
    if (!err) {
        if (f->f_mode & FMODE_OPENED) {
            if (f->f_path.dentry != d) { dput(d); d = dget(f->f_path.dentry); }
        } else if (f->f_path.dentry == (void *)-1L) {
            fault("atomic_open neither opened the file nor gave the name back");
            err = -EIO;
        } else {
            if (f->f_path.dentry) { dput(d); d = f->f_path.dentry; }
            if (d_is_negative(d)) err = -ENOENT;
        }
    }
    if (!err) return d;
    dput(d);
    return ERR_PTR(err);
}

/* lookup_open() */
static struct dentry *lookup_open(struct nameidata *nd, struct file *f, unsigned int flags, umode_t mode, bool got_write)
{
    struct dentry *dir = nd->path.dentry, *d;
    struct inode *inode = dir->d_inode;
    int err, create_error = 0;

    if (IS_DEADDIR(inode)) return ERR_PTR(-ENOENT);
    for (;;) {
        d = d_alloc_parallel(dir, &nd->last);
        if (d_in_lookup(d)) break;
        err = d_revalidate(d, &nd->flags);
        if (err > 0) break;
        if (!err) d_invalidate(d);
        dput(d);
        if (err) return ERR_PTR(err);
    }
    if (d->d_inode) return d;
    if (flags & O_CREAT) {
        if (flags & O_EXCL) flags &= ~O_TRUNC;
        mode = make_mode(mode);
        create_error = got_write ? may_create(inode, d) : -EROFS;
        if (create_error) flags &= ~O_CREAT;
    }
    if (inode->i_op->atomic_open) {
        d = atomic_open(nd, d, f, flags, mode);
        return create_error && d == ERR_PTR(-ENOENT) ? ERR_PTR(create_error) : d;
    }
    if (d_in_lookup(d)) {
        d = call_lookup(dir, d, nd->flags);
        if (IS_ERR(d)) return d;
    }
    if (!d->d_inode && (flags & O_CREAT)) {
        f->f_mode |= FMODE_CREATED;
        err = inode->i_op->create ? CALL(inode->i_op, create, NS inode, d, mode, flags & O_EXCL) : -EACCES;
    } else err = d->d_inode ? 0 : create_error;
    if (!err) return d;
    dput(d);
    return ERR_PTR(err);
}

/* open_last_lookups() */
static const char *open_last(struct nameidata *nd, struct file *f, unsigned int flags, umode_t mode)
{
    struct inode *dir = nd->path.dentry->d_inode;
    bool got_write = false;
    struct dentry *d;
    const char *link;

    nd->flags |= LOOKUP_OPEN | (flags & O_CREAT ? LOOKUP_CREATE | (flags & O_EXCL ? LOOKUP_EXCL : 0) : 0);
    if (nd->last_type != LAST_NORM) {
        if (nd->depth) put_link(nd);
        handle_dots(nd, nd->last_type);
        return NULL;
    }
    if (!(flags & O_CREAT)) {
        if (nd->last.name[nd->last.len]) nd->flags |= LOOKUP_FOLLOW | LOOKUP_DIRECTORY;
        d = lookup_fast(&nd->last, nd->path.dentry, &nd->flags);
        if (IS_ERR(d)) return ERR_CAST(d);
        if (d) goto found;
    } else {
        nd->flags &= ~LOOKUP_RCU;
        if (nd->last.name[nd->last.len]) return ERR_PTR(-EISDIR);
    }
    if (flags & (O_CREAT | O_TRUNC | O_WRONLY | O_RDWR)) got_write = !mnt_want_write(nd->path.mnt);
    if (flags & O_CREAT) inode_lock(dir);
    else inode_lock_shared(dir);
    d = lookup_open(nd, f, flags, mode, got_write);
    if (flags & O_CREAT) inode_unlock(dir);
    else inode_unlock_shared(dir);
    if (got_write) mnt_drop_write(nd->path.mnt);
    if (IS_ERR(d)) return ERR_CAST(d);
    if ((f->f_mode & FMODE_OPENED) && FROM(6, 12)) fsnotify_open(f);
    if (f->f_mode & (FMODE_OPENED | FMODE_CREATED)) {
        dput(nd->path.dentry);
        nd->path.dentry = d;
        return NULL;
    }
found:
    if (nd->depth) put_link(nd);
    if ((link = step_into(nd, WALK_TRAILING, d))) nd->flags &= ~(LOOKUP_OPEN | LOOKUP_CREATE | LOOKUP_EXCL);
    return link;
}

/* do_truncate() */
static int do_truncate(struct dentry *d, loff_t size, unsigned int more, struct file *f)
{
    struct iattr attr = { .ia_valid = ATTR_SIZE | ATTR_MTIME | ATTR_CTIME | more | (f ? ATTR_FILE : 0) | (capable(0) ? 0 : ATTR_KILL_SUID | ATTR_KILL_SGID), .ia_size = size, .ia_file = f };
    int err;
    if (size < 0) return -EINVAL;
    inode_lock(d->d_inode);
    err = notify_change(NS d, &attr, NULL);
    inode_unlock(d->d_inode);
    return err;
}

/* may_open() */
static int may_open(const struct path *p, int acc, unsigned int flags)
{
    struct inode *inode = p->dentry->d_inode;
    int err;
    if (S_ISLNK(inode->i_mode)) return -ELOOP;
    if (S_ISDIR(inode->i_mode) && (acc & MAY_WRITE)) return -EISDIR;
    if (S_ISDIR(inode->i_mode) && (acc & MAY_EXEC)) return -EACCES;
    if (S_ISREG(inode->i_mode) && (acc & MAY_EXEC) && (p->mnt->mnt_flags & MNT_NOEXEC)) return -EACCES;
    if ((err = inode_permission(NS inode, MAY_OPEN | acc))) return err;
    if (IS_APPEND(inode) && (((flags & O_ACCMODE) != O_RDONLY && !(flags & O_APPEND)) || (flags & O_TRUNC))) return -EPERM;
    return 0;
}

/* do_open() */
static int do_open(struct nameidata *nd, struct file *f, unsigned int flags, int acc)
{
    bool truncate = false;
    int err;
    if (!(f->f_mode & (FMODE_OPENED | FMODE_CREATED)) && (err = complete_walk(nd))) return err;
    if (flags & O_CREAT) {
        if ((flags & O_EXCL) && !(f->f_mode & FMODE_CREATED)) return -EEXIST;
        if (d_is_dir(nd->path.dentry)) return -EISDIR;
    }
    if ((nd->flags & LOOKUP_DIRECTORY) && !d_can_lookup(nd->path.dentry)) return -ENOTDIR;
    if (f->f_mode & FMODE_CREATED) { flags &= ~O_TRUNC; acc = 0; }
    else if (d_is_reg(nd->path.dentry) && (flags & O_TRUNC)) {
        if ((err = mnt_want_write(nd->path.mnt))) return err;
        truncate = true;
    }
    err = flags & O_PATH ? 0 : may_open(&nd->path, acc, flags);
    if (!err && !(f->f_mode & FMODE_OPENED)) {
        err = vfs_open(&nd->path, f);
    }
    if (!err && truncate) err = do_truncate(f->f_path.dentry, 0, ATTR_OPEN, f);
    if (truncate) mnt_drop_write(nd->path.mnt);
    return err;
}

/* path_openat() */
static int path_openat(const char *path, struct file *f, unsigned int flags, umode_t mode, int acc, unsigned int lookup)
{
    struct nameidata nd;
    const char *s = path_init(&nd, path, lookup, NULL);
    int err = *path ? 0 : -ENOENT;

    if (flags & O_DIRECTORY) nd.flags |= LOOKUP_DIRECTORY;
    if (!(flags & O_NOFOLLOW) && (flags & (O_CREAT | O_EXCL)) != (O_CREAT | O_EXCL)) nd.flags |= LOOKUP_FOLLOW;
    while (!err && !(err = link_path_walk(s, &nd)) && (s = open_last(&nd, f, flags, mode)))
        if (IS_ERR(s)) err = PTR_ERR(s);
    if (!err) err = do_open(&nd, f, flags, acc);
    terminate_walk(&nd);
    return err;
}
static struct file *open_as(const char *path, unsigned int flags, umode_t mode, int acc)
{
    struct file *f = alloc_file(flags, current_cred());
    int err = path_openat(path, f, flags, mode, acc, LOOKUP_RCU);
    if (err == -ESTALE) {
        fput(f);
        f = alloc_file(flags, current_cred());
        err = path_openat(path, f, flags, mode, acc, LOOKUP_REVAL);
    }
    if (!err) return f;
    fput(f);
    return ERR_PTR(err);
}

static struct file *sys_open(const char *path, unsigned int flags, umode_t mode)
{
    static const int acc[] = { MAY_READ, MAY_WRITE, MAY_READ | MAY_WRITE, MAY_READ | MAY_WRITE };
    if (!current->compat) flags |= O_LARGEFILE;
    /* build_open_flags() */
#if FROM(6, 1)
    if ((flags & (O_DIRECTORY | O_CREAT)) == (O_DIRECTORY | O_CREAT)) return ERR_PTR(-EINVAL);
#endif
    if (flags & O_PATH) flags &= O_DIRECTORY | O_NOFOLLOW | O_PATH;
    struct file *f = open_as(path, flags, mode, acc[flags & O_ACCMODE] | (flags & O_TRUNC ? MAY_WRITE : 0));
    if (!IS_ERR(f) && !FROM(6, 6)) fsnotify_open(f);
    return DONE_PTR(f);
}
static long sys_close(struct file *f) { fput(f); return done(0); }
/* execve() as far as the file is concerned: do_open_execat() */
static long sys_exec(const char *path)
{
    struct file *f = open_as(path, O_RDONLY | O_LARGEFILE, 0, MAY_EXEC);
    int err;
    if (IS_ERR(f)) return done(PTR_ERR(f));
    err = S_ISREG(file_inode(f)->i_mode) && !(f->f_path.mnt->mnt_flags & MNT_NOEXEC) ? 0 : -EACCES;
    if (!err && !FROM(6, 6)) fsnotify_open(f);
    fput(f);
    return done(err);
}

/* ---- read, write, seek (fs/read_write.c, fs/splice.c) ---- */
/* fdget(): a file opened with O_PATH is good for fstat, close and its path only */
#define FDGET(f) do { if ((f)->f_mode & FMODE_PATH) return -EBADF; } while (0)
static int iocb_flags(struct file *f) { return (f->f_flags & O_APPEND ? IOCB_APPEND : 0) | (f->f_flags & O_DIRECT ? IOCB_DIRECT : 0); }
static long sys_pread(struct file *f, char *buf, size_t size, loff_t *pos)
{
    struct kiocb iocb = { .ki_filp = f, .ki_pos = *pos, .ki_flags = iocb_flags(f) };
    struct iov_iter to = { buf, size };
    ssize_t n;
    if (!(f->f_mode & FMODE_READ)) return -EBADF;
    if (!(f->f_mode & FMODE_CAN_READ)) return -EINVAL;
    if (f->f_op->read) n = CALL(f->f_op, read, f, buf, size, pos);
    else {
        n = CALL(f->f_op, read_iter, &iocb, &to);
        if (iocb.ki_filp != f) fatal("a read comes back with another file");
        if (n >= 0) *pos = iocb.ki_pos;
    }
    if (n > 0) fsnotify_access(f);
    return done(n);
}
static long sys_read(struct file *f, char *buf, size_t size) { return sys_pread(f, buf, size, &f->f_pos); }
static long write_at(struct file *f, const char *buf, size_t size, loff_t *pos, int more)
{
    struct kiocb iocb = { .ki_filp = f, .ki_pos = *pos, .ki_flags = iocb_flags(f) | more };
    struct iov_iter from = { (char *)buf, size };
    ssize_t n;
    if (!(f->f_mode & FMODE_WRITE)) return -EBADF;
    if (!(f->f_mode & FMODE_CAN_WRITE)) return -EINVAL;
    file_start_write(f);
    n = CALL(f->f_op, write_iter, &iocb, &from);
    if (n > 0) fsnotify_modify(f);
    file_end_write(f);
    if (iocb.ki_filp != f) fatal("a write comes back with another file");
    if (n >= 0) *pos = iocb.ki_pos;
    return done(n);
}
static long sys_write(struct file *f, const char *buf, size_t size) { return write_at(f, buf, size, &f->f_pos, 0); }
static loff_t sys_lseek(struct file *f, loff_t offset, int whence) { FDGET(f); return done(vfs_llseek(f, offset, whence)); }
/* sendfile() and splice() from a file, and splice() to one, through @pipe */
static long sys_splice_read(struct file *f, struct pipe_inode_info *pipe, size_t size)
{
    long n;
    if (!(f->f_mode & FMODE_READ)) return -EBADF;
    n = f->f_op->splice_read ? CALL(f->f_op, splice_read, f, &f->f_pos, pipe, size, 0) : -EINVAL;
    if (n > 0) fsnotify_access(f);
    return done(n);
}
static long sys_splice_write(struct file *f, struct pipe_inode_info *pipe, size_t size)
{
    long n;
    if (!(f->f_mode & FMODE_WRITE)) return -EBADF;
    if (!f->f_op->splice_write) return -EINVAL;
    file_start_write(f);
    n = CALL(f->f_op, splice_write, pipe, f, &f->f_pos, size, 0);
    if (n > 0) fsnotify_modify(f);
    file_end_write(f);
    return done(n);
}
/* copy_file_range(), generic_copy_file_checks(): no file here has the call of its own, so within one filesystem it is a
 * splice, and the size in the inode of @in bounds it */
static long sys_copy_file_range(struct file *in, struct file *out, size_t size)
{
    struct pipe_inode_info pipe = { .len = 0 };
    loff_t left = i_size_read(file_inode(in)) - in->f_pos;
    long n;
    FDGET(in);
    FDGET(out);
    if (S_ISDIR(file_inode(in)->i_mode) || S_ISDIR(file_inode(out)->i_mode)) return -EISDIR;
    if (!(in->f_mode & FMODE_READ) || !(out->f_mode & FMODE_WRITE) || (out->f_flags & O_APPEND)) return -EBADF;
    if (file_inode(in)->i_sb != file_inode(out)->i_sb) return -EXDEV;
    if (IS_IMMUTABLE(file_inode(out))) return -EPERM;
    if (left <= 0 || !size) return 0;
    n = sys_splice_read(in, &pipe, min((loff_t)size, left));
    return n > 0 ? sys_splice_write(out, &pipe, n) : n;
}
static long sys_fsync(struct file *f) { FDGET(f); return done(f->f_op->fsync ? CALL(f->f_op, fsync, f, 0, LLONG_MAX, 0) : -EINVAL); }
/* fcntl(F_SETFL): setfl() */
static long sys_setfl(struct file *f, unsigned int flags)
{
#ifdef FMODE_CAN_ODIRECT
    bool direct = f->f_mode & FMODE_CAN_ODIRECT;
#else
    bool direct = f->f_mapping->a_ops && f->f_mapping->a_ops->direct_IO;
#endif
    FDGET(f);
    if ((flags & O_DIRECT) && !direct) return -EINVAL;
    f->f_flags = (f->f_flags & ~(O_APPEND | O_DIRECT)) | (flags & (O_APPEND | O_DIRECT));
    return 0;
}
/* vfs_fallocate() */
static long sys_fallocate(struct file *f, int mode, loff_t offset, loff_t len)
{
    struct inode *inode = file_inode(f);
    long err;
    FDGET(f);
    if (offset < 0 || len <= 0) return -EINVAL;
    if (!(f->f_mode & FMODE_WRITE)) return -EBADF;
    if ((mode & ~FALLOC_FL_KEEP_SIZE) && IS_APPEND(inode)) return -EPERM;
    if (IS_IMMUTABLE(inode)) return -EPERM;
    if (S_ISDIR(inode->i_mode)) return -EISDIR;
    if (offset + len > inode->i_sb->s_maxbytes) return -EFBIG;
    if (!f->f_op->fallocate) return -EOPNOTSUPP;
    file_start_write(f);
    err = CALL(f->f_op, fallocate, f, mode, offset, len);
    if (!err) fsnotify_modify(f);
    file_end_write(f);
    return done(err);
}

/* ---- ioctl (fs/ioctl.c): do_vfs_ioctl(), then the file's own ---- */
static long sys_ioctl(struct file *f, unsigned int cmd, void *arg)
{
    struct inode *inode = file_inode(f);
    long err = -ENOIOCTLCMD;
    FDGET(f);
    if (cmd == FIONREAD && S_ISREG(inode->i_mode)) return put_user((int)(i_size_read(inode) - f->f_pos), (int *)arg);
    if (cmd == FIGETBSZ) return put_user((int)inode->i_sb->s_blocksize, (int *)arg);
    if (cmd == FIOQSIZE) return put_user((inode->i_blocks << 9) + inode->i_bytes, (u64 *)arg);
    if (cmd == FS_IOC_FIEMAP) return done(inode->i_op->fiemap ? CALL(inode->i_op, fiemap, inode, (struct fiemap_extent_info *)arg, 0, LLONG_MAX) : -EOPNOTSUPP);
#if FROM(5, 13)
    if (cmd == FS_IOC_GETFLAGS || cmd == FS_IOC32_GETFLAGS) {
        struct fileattr fa = { 0 };
        if (inode->i_op->fileattr_get) err = CALL(inode->i_op, fileattr_get, f->f_path.dentry, &fa);
        if (err != -ENOIOCTLCMD) return done(err ? err : put_user(fa.flags, (u32 *)arg));
    }
#endif
    if (current->compat) err = f->f_op->compat_ioctl ? CALL(f->f_op, compat_ioctl, f, cmd, (unsigned long)arg) : -ENOIOCTLCMD;
    else err = f->f_op->unlocked_ioctl ? CALL(f->f_op, unlocked_ioctl, f, cmd, (unsigned long)arg) : -ENOTTY;
    return done(err == -ENOIOCTLCMD ? -ENOTTY : err);
}

/* ---- mmap (mm/mmap.c): do_mmap(), mmap_region(). @shared: MAP_SHARED, @write: PROT_WRITE ---- */
static struct vm_area_struct *sys_mmap(struct file *f, bool shared, bool write)
{
    struct vm_area_struct *vma;
    unsigned long flags = VM_MAYREAD | VM_MAYWRITE | VM_MAYEXEC | (write ? VM_WRITE : 0);
    int err;
    if (f->f_mode & FMODE_PATH) return ERR_PTR(-EBADF);
    if (shared) {
        if (write && !(f->f_mode & FMODE_WRITE)) return ERR_PTR(-EACCES);
        flags |= VM_SHARED | VM_MAYSHARE;
        if (!(f->f_mode & FMODE_WRITE)) flags &= ~(VM_MAYWRITE | VM_SHARED);
    }
    if (!(f->f_mode & FMODE_READ)) return ERR_PTR(-EACCES);
    vma = calloc(1, sizeof(*vma));
    vma->vm_flags = flags;
    vma->vm_file = get_file(f);
#if FROM(6, 16)
    if (f->f_op->mmap_prepare) {
        struct vm_area_desc desc = { .file = f, .vm_flags = flags };
        err = CALL(f->f_op, mmap_prepare, &desc);
        vma->vm_flags = desc.vm_flags;
        vma->vm_ops = desc.vm_ops;
    } else
#endif
    err = f->f_op->mmap ? CALL(f->f_op, mmap, f, vma) : -ENODEV;
    if (!err) return DONE_PTR(vma);
    fput(vma->vm_file);
    free(vma);
    return DONE_PTR((struct vm_area_struct *)ERR_PTR(err));
}
static void sys_munmap(struct vm_area_struct *vma) { fput(vma->vm_file); free(vma); done(0); }
/* a read of the mapped memory: the page fault goes to the mapping of the vma's file, filemap_fault() or shmem_fault() */
static long read_mapping(struct vm_area_struct *vma, char *buf, size_t size, loff_t pos)
{
    struct inode *host = vma->vm_file->f_mapping->host;
    if (host->i_sb->kind == FS_TMPFS && vma->vm_ops == &fs_vm_ops) return done(node_read(NODE(host), &pos, buf, size));
    return done(node_read(page_node(vma->vm_file), &pos, buf, size));
}
/* mprotect(PROT_WRITE) */
static long sys_mprotect_write(struct vm_area_struct *vma)
{
    if (!(vma->vm_flags & VM_MAYWRITE)) return -EACCES;
    vma->vm_flags |= VM_WRITE;
    return 0;
}

/* ---- listing (fs/readdir.c) ---- */
/* iterate_dir() */
static int iterate_dir(struct file *f, struct dir_context *ctx)
{
    struct inode *inode = file_inode(f);
    bool shared = f->f_op->iterate_shared != NULL;
    int res = -ENOTDIR;
#ifdef NM_HAS_ITERATE
    if (!shared && !f->f_op->iterate) return res;
#else
    if (!shared) return res;
#endif
    if (shared) inode_lock_shared(inode);
    else inode_lock(inode);
    res = -ENOENT;
    if (!IS_DEADDIR(inode)) {
        ctx->pos = f->f_pos;
#ifdef NM_HAS_ITERATE
        if (!shared) res = CALL(f->f_op, iterate, f, ctx);
        else
#endif
        res = CALL(f->f_op, iterate_shared, f, ctx);
        f->f_pos = ctx->pos;
        fsnotify_access(f);
    }
    if (shared) inode_unlock_shared(inode);
    else inode_unlock(inode);
    return res;
}

/* filldir64(), getdents64() */
struct dirent64 { u64 d_ino; s64 d_off; unsigned short d_reclen; unsigned char d_type; char d_name[]; };
struct getdents { struct dir_context ctx; struct dirent64 *next; size_t prev, room; int error; };
static ACTOR_RET filldir64(struct dir_context *ctx, const char *name, int len, loff_t offset, u64 ino, unsigned int type)
{
    struct getdents *g = container_of(ctx, struct getdents, ctx);
    size_t reclen = ALIGN(offsetof(struct dirent64, d_name) + len + 1, 8);
    if (len <= 0 || memchr(name, '/', len)) { g->error = -EIO; return ACTOR_NO(-EIO); }
    g->error = -EINVAL;
    if (reclen > g->room) return ACTOR_NO(-EINVAL);
    if (g->prev) ((struct dirent64 *)((char *)g->next - g->prev))->d_off = offset;
    *g->next = (struct dirent64){ .d_ino = ino, .d_reclen = reclen, .d_type = type };
    memcpy(g->next->d_name, name, len);
    g->next->d_name[len] = 0;
    g->next = (struct dirent64 *)((char *)g->next + reclen);
    g->prev = reclen;
    g->room -= reclen;
    return ACTOR_YES;
}
static long sys_getdents(struct file *f, void *buf, size_t size)
{
    struct getdents g = { .ctx = { .actor = filldir64 }, .next = buf, .room = size };
    int err;
    FDGET(f);
    err = iterate_dir(f, &g.ctx);
    if (err >= 0) err = g.error;
    if (g.prev) { ((struct dirent64 *)((char *)g.next - g.prev))->d_off = g.ctx.pos; err = size - g.room; }
    return done(err);
}

/* ---- calls with a path ---- */
#define WITH_PATH(name_, flags, ...) ({ \
    struct path at; \
    long err = path_lookup(name_, flags, NULL, &at); \
    if (!err) { __VA_ARGS__; path_put(&at); } \
    done(err); })

#define STATX_ALL (STATX_BASIC_STATS | STATX_BTIME | STATX_DIOALIGN | STATX_SUBVOL | STATX_WRITE_ATOMIC | STATX_DIO_READ_ALIGN) /* a statx() that asks for all */
static long stat_with(const char *path, unsigned int flags, struct kstat *st) { return WITH_PATH(path, flags, err = vfs_getattr_nosec(&at, st, STATX_ALL, 0)); }
static long sys_stat(const char *path, struct kstat *st) { return stat_with(path, LOOKUP_FOLLOW, st); }
static long sys_lstat(const char *path, struct kstat *st) { return stat_with(path, 0, st); }
static long sys_fstat(struct file *f, struct kstat *st) { return done(vfs_getattr_nosec(&f->f_path, st, STATX_ALL, 0)); }
static long sys_statfs(const char *path, struct kstatfs *st) { return WITH_PATH(path, LOOKUP_FOLLOW, err = CALL(at.dentry->d_sb->s_op, statfs, at.dentry, st)); }
static long sys_access(const char *path, int mode)
{
    return WITH_PATH(path, LOOKUP_FOLLOW, {
        err = inode_permission(NS at.dentry->d_inode, mode | MAY_ACCESS);
        if (!err && (mode & MAY_WRITE) && ((at.mnt->mnt_flags & MNT_READONLY) || sb_rdonly(at.mnt->mnt_sb))) err = -EROFS; });
}
/* vfs_readlink() */
static long sys_readlink(const char *path, char *buf, size_t size)
{
    return WITH_PATH(path, 0, {
        struct inode *inode = at.dentry->d_inode;
        struct delayed_call dc = { NULL, NULL };
        const char *to = inode->i_link;
        if (!inode->i_op->get_link || !d_is_symlink(at.dentry)) err = -EINVAL;
        else if (!to && IS_ERR(to = CALL(inode->i_op, get_link, at.dentry, inode, &dc))) err = PTR_ERR(to);
        if (!err) err = snprintf(buf, size, "%s", to);
        if (dc.fn) dc.fn(dc.arg); });
}
static long sys_chdir(const char *path)
{
    return WITH_PATH(path, LOOKUP_FOLLOW | LOOKUP_DIRECTORY, {
        if (!(err = inode_permission(NS at.dentry->d_inode, MAY_EXEC | MAY_CHDIR))) set_path(&current->pwd, at.mnt, at.dentry); });
}
static long change_attr(struct path *p, struct iattr *attr)
{
    long err = mnt_want_write(p->mnt);
    if (err) return err;
    inode_lock(p->dentry->d_inode);
    if (attr->ia_valid & ATTR_MODE) attr->ia_mode = (attr->ia_mode & 07777) | (p->dentry->d_inode->i_mode & S_IFMT);
    err = notify_change(NS p->dentry, attr, NULL);
    inode_unlock(p->dentry->d_inode);
    mnt_drop_write(p->mnt);
    return err;
}
static long sys_chmod(const char *path, umode_t mode)
{
    struct iattr attr = { .ia_valid = ATTR_MODE | ATTR_CTIME, .ia_mode = mode };
    return WITH_PATH(path, LOOKUP_FOLLOW, err = change_attr(&at, &attr));
}
static long sys_chown(const char *path, uid_t uid, gid_t gid)
{
    struct iattr attr = { .ia_valid = ATTR_UID | ATTR_GID | ATTR_CTIME | ATTR_KILL_SUID | ATTR_KILL_SGID, .ia_uid = { uid }, .ia_gid = { gid } };
    return WITH_PATH(path, LOOKUP_FOLLOW, err = change_attr(&at, &attr));
}
static long sys_utimes(const char *path, s64 seconds)
{
    struct iattr attr = { .ia_valid = ATTR_CTIME | ATTR_MTIME | ATTR_ATIME | ATTR_MTIME_SET | ATTR_ATIME_SET, .ia_atime = { seconds, 0 }, .ia_mtime = { seconds, 0 } };
    return WITH_PATH(path, LOOKUP_FOLLOW, err = change_attr(&at, &attr));
}
static long sys_truncate(const char *path, loff_t size)
{
    return WITH_PATH(path, LOOKUP_FOLLOW, {
        if (S_ISDIR(at.dentry->d_inode->i_mode)) err = -EISDIR;
        else if (!(err = mnt_want_write(at.mnt))) {
            if (!(err = inode_permission(NS at.dentry->d_inode, MAY_WRITE))) err = do_truncate(at.dentry, size, 0, NULL);
            mnt_drop_write(at.mnt);
        } });
}
static long sys_ftruncate(struct file *f, loff_t size)
{
    FDGET(f);
    if (!(f->f_mode & FMODE_WRITE) || !S_ISREG(file_inode(f)->i_mode)) return -EINVAL;
    sb_start_write(file_inode(f)->i_sb);
    size = do_truncate(f->f_path.dentry, size, 0, f);
    sb_end_write(file_inode(f)->i_sb);
    return done(size);
}
static long sys_getxattr(const char *path, const char *name, void *buf, size_t size) { return WITH_PATH(path, LOOKUP_FOLLOW, err = vfs_getxattr(at.dentry, name, buf, size)); }
static long sys_listxattr(const char *path, char *buf, size_t size)
{
    return WITH_PATH(path, LOOKUP_FOLLOW, err = at.dentry->d_inode->i_op->listxattr ? CALL(at.dentry->d_inode->i_op, listxattr, at.dentry, buf, size) : 0);
}
/* a NULL value removes the attribute */
static long sys_setxattr(const char *path, const char *name, const void *value, size_t size)
{
    return WITH_PATH(path, LOOKUP_FOLLOW, if (!(err = mnt_want_write(at.mnt))) {
        err = value ? vfs_setxattr(NS at.dentry, name, value, size, 0) : vfs_removexattr(NS at.dentry, name);
        mnt_drop_write(at.mnt); });
}
/* inotify_add_watch(): who may read the folder may watch it; the watch holds the inode */
static struct watch *sys_inotify_watch(const char *path)
{
    struct watch *w = calloc(1, sizeof(*w));
    long err = WITH_PATH(path, LOOKUP_FOLLOW, if (!(err = inode_permission(NS at.dentry->d_inode, MAY_READ))) ihold(w->dir = at.dentry->d_inode));
    if (err) { free(w); return ERR_PTR(err); }
    w->log = calloc(1, 1);
    w->next = all_watches;
    return all_watches = w;
}
static void sys_inotify_unwatch(struct watch *w)
{
    struct watch **p = &all_watches;
    while (*p != w) p = &(*p)->next;
    *p = w->next;
    iput(w->dir);
    free(w->log);
    free(w);
    done(0);
}
/* name_to_handle_at(): exportfs_encode_fh() (fs/exportfs/expfs.c) */
static long sys_name_to_handle(const char *path, u32 *fh, int words)
{
    return WITH_PATH(path, 0, {
        const struct export_operations *op = at.dentry->d_sb->s_export_op;
        struct inode *inode = at.dentry->d_inode;
        if (!op) err = -EOPNOTSUPP;
        else if (op->encode_fh) { err = CALL(op, encode_fh, inode, fh, &words, NULL); if (err == 255) err = -EOVERFLOW; }
        else { fh[0] = (u32)inode->i_ino; fh[1] = inode->i_generation; err = 1; } });
}

/* filename_create(), do_mkdirat(), do_symlinkat(), do_linkat(), do_mknodat() */
enum { MAKE_DIR, MAKE_LINK, MAKE_HARD, MAKE_NODE };
static long make_name(const char *path, int what, umode_t mode, const char *target, struct path *old)
{
    struct path dir;
    struct qstr last;
    struct dentry *d;
    int type;
    long err = parent_of(path, 0, &dir, &last, &type);
    struct inode *inode;
    if (err) return done(err);
    inode = dir.dentry->d_inode;
    if (type != LAST_NORM) { path_put(&dir); return done(-EEXIST); }
    err = mnt_want_write(dir.mnt);
    inode_lock_nested(inode, "parent");
    d = __lookup_hash(&last, dir.dentry, LOOKUP_CREATE | LOOKUP_EXCL);
    if (IS_ERR(d)) { if (!err) mnt_drop_write(dir.mnt); inode_unlock(inode); path_put(&dir); return done(PTR_ERR(d)); }
    if (!err) {
        if (d_is_positive(d)) err = -EEXIST;
        else if (what != MAKE_DIR && last.name[last.len]) err = -ENOENT;
        else if (what == MAKE_HARD && old->mnt != dir.mnt) err = -EXDEV;
        else if ((err = may_create(inode, d))) { }
        else if (what == MAKE_HARD && (IS_APPEND(old->dentry->d_inode) || IS_IMMUTABLE(old->dentry->d_inode))) err = -EPERM;
        else if (what == MAKE_DIR && inode->i_op->mkdir) {
#if FROM(6, 15)
            struct dentry *other = CALL(inode->i_op, mkdir, NS inode, d, make_mode(mode));
            err = PTR_ERR_OR_ZERO(other);
#else
            err = CALL(inode->i_op, mkdir, NS inode, d, make_mode(mode));
#endif
        } else if (what == MAKE_NODE && inode->i_op->mknod) err = CALL(inode->i_op, mknod, NS inode, d, make_mode(mode), 0);
        else if (what == MAKE_LINK && inode->i_op->symlink) err = CALL(inode->i_op, symlink, NS inode, d, target);
        else if (what == MAKE_HARD && inode->i_op->link && !S_ISDIR(old->dentry->d_inode->i_mode)) {
            inode_lock(old->dentry->d_inode);
            err = old->dentry->d_inode->i_nlink ? CALL(inode->i_op, link, old->dentry, inode, d) : -ENOENT;
            inode_unlock(old->dentry->d_inode);
        } else err = -EPERM;
        mnt_drop_write(dir.mnt);
    } else if (d_is_positive(d)) err = -EEXIST;
    dput(d);
    inode_unlock(inode);
    path_put(&dir);
    return done(err);
}
static long sys_mkdir(const char *path, umode_t mode) { return make_name(path, MAKE_DIR, mode, NULL, NULL); }
static long sys_mkfifo(const char *path, umode_t mode) { return make_name(path, MAKE_NODE, S_IFIFO | mode, NULL, NULL); }
static long sys_symlink(const char *target, const char *path) { return make_name(path, MAKE_LINK, 0, target, NULL); }
static long sys_link(const char *old, const char *path) { return WITH_PATH(old, 0, err = make_name(path, MAKE_HARD, 0, NULL, &at)); }

/* do_unlinkat(), vfs_unlink(), do_rmdir(), vfs_rmdir() */
static long remove_name(const char *path, bool folder)
{
    struct path dir;
    struct qstr last;
    struct dentry *d;
    struct inode *inode, *target;
    int type;
    long err = parent_of(path, 0, &dir, &last, &type);
    if (err) return done(err);
    inode = dir.dentry->d_inode;
    if (type != LAST_NORM) err = !folder ? -EISDIR : type == LAST_DOT ? -EINVAL : type == LAST_DOTDOT ? -ENOTEMPTY : -EBUSY;
    if (!err) err = mnt_want_write(dir.mnt);
    if (err) { path_put(&dir); return done(err); }
    inode_lock_nested(inode, "parent");
    d = __lookup_hash(&last, dir.dentry, 0);
    if (IS_ERR(d)) err = PTR_ERR(d);
    else {
        target = d->d_inode;
        if (!folder && target && last.name[last.len]) err = d_is_dir(d) ? -EISDIR : -ENOTDIR;
        else err = may_delete(inode, d, folder);
        if (!err && !(folder ? inode->i_op->rmdir : inode->i_op->unlink)) err = -EPERM;
        if (!err) {
            if (!folder) atomic_inc(&target->i_count); /* a file's inode goes when the parent is unlocked, a folder's before */
            inode_lock(target);
            if (d_mountpoint(d)) err = -EBUSY;
            else if (folder) {
                dget(d);
                if (!(err = CALL(inode->i_op, rmdir, inode, d))) { shrink_dcache_parent(d); target->i_flags |= S_DEAD; detach_mounts(d); }
            } else if (!(err = CALL(inode->i_op, unlink, inode, d))) detach_mounts(d);
            inode_unlock(target);
            if (folder) dput(d);
            if (!err) d_delete(d);
        } else target = NULL;
        dput(d);
        if (target && !folder) { inode_unlock(inode); iput(target); inode = NULL; }
    }
    if (inode) inode_unlock(inode);
    mnt_drop_write(dir.mnt);
    path_put(&dir);
    return done(err);
}
static long sys_unlink(const char *path) { return remove_name(path, false); }
static long sys_rmdir(const char *path) { return remove_name(path, true); }

/* lock_rename() */
static struct dentry *lock_rename(struct dentry *a, struct dentry *b)
{
    struct dentry *p;
    if (a == b) { inode_lock_nested(a->d_inode, "parent"); return NULL; }
    mutex_lock(&a->d_sb->s_vfs_rename_mutex);
    for (p = b; !IS_ROOT(p); p = p->d_parent) if (p->d_parent == a) { inode_lock_nested(a->d_inode, "parent"); inode_lock_nested(b->d_inode, "second parent"); return p; }
    for (p = a; !IS_ROOT(p); p = p->d_parent) if (p->d_parent == b) break;
    inode_lock_nested(b->d_inode, "parent");
    inode_lock_nested(a->d_inode, "second parent");
    return IS_ROOT(p) ? NULL : p;
}

/* vfs_rename() */
static int vfs_rename(struct inode *dir, struct dentry *d, struct inode *to_dir, struct dentry *to, unsigned int flags)
{
    bool folder = d_is_dir(d);
    struct inode *source = d->d_inode, *target = to->d_inode, *first = source, *second = target;
    bool exchange = flags & RENAME_EXCHANGE, to_folder = target && d_is_dir(to), moves = dir != to_dir;
    int err;

    if (source == target) return 0;
    if ((err = may_delete(dir, d, folder))) return err;
    if (!target) err = may_create(to_dir, to);
    else err = may_delete(to_dir, to, exchange ? to_folder : folder);
    if (err) return err;
    if (!dir->i_op->rename) return -EPERM;
    if (moves && folder && (err = inode_permission(NS source, MAY_WRITE))) return err;
    if (moves && exchange && to_folder && (err = inode_permission(NS target, MAY_WRITE))) return err;
    dget(to);
    /* a folder before a file; a folder only when its parent changes or when it is replaced */
    if (target && !folder && (to_folder || target < source)) { first = target; second = source; }
    if (folder && !moves) first = NULL;
    if (to_folder && !moves && exchange) { if (first == target) first = NULL; else second = NULL; }
    if (first) inode_lock_nested(first, "renamed");
    if (second) inode_lock_nested(second, "renamed, second");
    if (d_mountpoint(d) || d_mountpoint(to)) err = -EBUSY;
    if (!err) err = CALL(dir->i_op, rename, NS dir, d, to_dir, to, flags);
    if (!err) {
        if (!exchange && target) {
            if (folder) { shrink_dcache_parent(to); target->i_flags |= S_DEAD; }
            detach_mounts(to);
        }
        __d_move(d, to, exchange);
    }
    if (second) inode_unlock(second);
    if (first) inode_unlock(first);
    dput(to);
    return err;
}

/* do_renameat2() */
static long sys_rename2(const char *from, const char *path, unsigned int flags)
{
    struct path a, b;
    struct qstr last_a, last_b;
    struct dentry *d, *to, *trap;
    int type_a, type_b;
    long err;
    if ((flags & ~(RENAME_NOREPLACE | RENAME_EXCHANGE)) || flags == (RENAME_NOREPLACE | RENAME_EXCHANGE)) return -EINVAL;
    err = parent_of(from, 0, &a, &last_a, &type_a);
    if (err) return done(err);
    if ((err = parent_of(path, 0, &b, &last_b, &type_b))) { path_put(&a); return done(err); }
    if (a.mnt != b.mnt) err = -EXDEV;
    else if (type_a != LAST_NORM) err = -EBUSY;
    else if (type_b != LAST_NORM) err = flags & RENAME_NOREPLACE ? -EEXIST : -EBUSY;
    else err = mnt_want_write(a.mnt);
    if (err) goto out;
    trap = lock_rename(b.dentry, a.dentry);
    d = __lookup_hash(&last_a, a.dentry, 0);
    if (IS_ERR(d)) { err = PTR_ERR(d); goto unlock; }
    if (d_is_negative(d)) { err = -ENOENT; goto put_d; }
    /* from 6.15 the lookup of the new name also carries LOOKUP_CREATE, and LOOKUP_EXCL for RENAME_NOREPLACE */
    to = __lookup_hash(&last_b, b.dentry, flags & RENAME_EXCHANGE ? 0 : LOOKUP_RENAME_TARGET |
                       (FROM(6, 15) ? LOOKUP_CREATE | (flags & RENAME_NOREPLACE ? LOOKUP_EXCL : 0) : 0));
    if (IS_ERR(to)) { err = PTR_ERR(to); goto put_d; }
    if ((flags & RENAME_NOREPLACE) && d_is_positive(to)) err = -EEXIST;
    else if ((flags & RENAME_EXCHANGE) && d_is_negative(to)) err = -ENOENT;
    else if (!d_is_dir(d) && (last_a.name[last_a.len] || (!(flags & RENAME_EXCHANGE) && last_b.name[last_b.len]))) err = -ENOTDIR;
    else if ((flags & RENAME_EXCHANGE) && !d_is_dir(to) && last_b.name[last_b.len]) err = -ENOTDIR;
    else if (d == trap) err = -EINVAL;
    else if (to == trap) err = flags & RENAME_EXCHANGE ? -EINVAL : -ENOTEMPTY;
    else err = vfs_rename(a.dentry->d_inode, d, b.dentry->d_inode, to, flags);
    dput(to);
put_d:
    dput(d);
unlock:
    inode_unlock(a.dentry->d_inode);
    if (a.dentry != b.dentry) { inode_unlock(b.dentry->d_inode); mutex_unlock(&a.dentry->d_sb->s_vfs_rename_mutex); }
    mnt_drop_write(a.mnt);
out:
    path_put(&a);
    path_put(&b);
    return done(err);
}
static long sys_rename(const char *from, const char *to) { return sys_rename2(from, to, 0); }

/* ---- mounts, umount, sync (fs/namespace.c, fs/super.c, fs/sync.c) ---- */
/* evict_inodes(), prune_icache_sb() */
static void evict_unused(struct super_block *sb)
{
    struct inode *inode;
again:
    list_for_each_entry(inode, &sb->s_inodes, i_sb_list) if (!atomic_read(&inode->i_count)) { evict(inode); goto again; }
}

/* generic_shutdown_super(); kill_litter_super() for tmpfs */
static void shutdown_super(struct super_block *sb)
{
    const struct super_operations *sop = sb->s_op;
    struct dentry *d;
    down_write(&sb->s_umount);
    if (sb->kind == FS_TMPFS) list_for_each_entry(d, &sb->s_dentries, d_all) if (d->pinned) { d->pinned = false; d->d_count--; }
    shrink_dcache_sb(sb);
    d_drop(sb->s_root);
    dput(sb->s_root);
    list_for_each_entry(d, &sb->s_dentries, d_all) fault("%s goes away while the dentry %s is in use (%d)", sb->s_id, d->d_name.name, d->d_count);
    if (!sb_rdonly(sb) && sb->s_op->sync_fs) CALL(sb->s_op, sync_fs, sb, 1);
    sb->s_flags &= ~SB_ACTIVE;
    evict_unused(sb);
    if (sop->put_super) CALLV(sop, put_super, sb);
    if (!list_empty(&sb->s_inodes)) fault("%s goes away while an inode is in use", sb->s_id);
    if (!model_table(sb->s_op) || !model_table(sb->s_xattr) || !model_table(sb->s_export_op)) fault("%s goes away with tables of the driver", sb->s_id);
    up_write(&sb->s_umount);
    list_del(&sb->s_list);
    if (sb->upper.dentry) path_put(&sb->upper);
    if (sb->lower.dentry) path_put(&sb->lower);
    kfree_rcu_p(sb);
}
static void kill_mount(struct mount *m)
{
    struct mount **p = &all_mounts;
    struct super_block *sb = m->mnt.mnt_sb;
    while (*p != m) p = &(*p)->next;
    *p = m->next;
    dput(m->mnt.mnt_root);
    if (!--sb->mounts) shutdown_super(sb);
    kfree_rcu_p(m);
}
/* umount(): in use means more users than the mount itself and this call */
static long sys_umount(const char *path)
{
    struct path at;
    long err = path_lookup(path, LOOKUP_FOLLOW, NULL, &at);
    struct mount *m;
    if (err) return done(err);
    m = real_mount(at.mnt);
    if (at.dentry != at.mnt->mnt_root || !m->mnt_mountpoint) err = -EINVAL;
    else if (m->mnt_count > 2) err = -EBUSY;
    else detach_mount(m);
    path_put(&at);
    return done(err);
}
/* ksys_sync(), iterate_supers() */
static void sys_sync(void)
{
    struct super_block *sb;
    for (int wait = 0; wait < 2; wait++)
        list_for_each_entry(sb, &all_sbs, s_list) {
            down_read(&sb->s_umount);
            if (!sb_rdonly(sb) && sb->s_op->sync_fs) CALL(sb->s_op, sync_fs, sb, wait);
            up_read(&sb->s_umount);
        }
    done(0);
}

/* add_key() (security/keys/key.c, key_create_or_update()): the way of a request to the driver */
static long sys_add_key(const char *type, const void *data, size_t len)
{
    struct key_preparsed_payload prep = { data, len };
    struct key_type *t = NULL;
    long err;
    for (int i = 0; i < (int)ARRAY_SIZE(key_types); i++) if (key_types[i] && !strcmp(key_types[i]->name, type)) t = key_types[i];
    if (!t) return -ENODEV;
    err = t->preparse(&prep);
    t->free_preparse(&prep);
    return done(err);
}
