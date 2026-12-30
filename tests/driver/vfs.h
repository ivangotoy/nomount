/* Part of kernel.h: structures of the VFS, inodes, the dentry cache, mounts, files. Above each function that matters
 * stands the kernel function it is; it does what android14-6.1 does unless a version check says otherwise. */

/* ---- signatures that differ between the kernel lines ---- */
#if FROM(6, 3)
struct mnt_idmap { int unused; };
static struct mnt_idmap nop_mnt_idmap;
#define mnt_idmap(m) ((void)(m), &nop_mnt_idmap)
#define NS_ARG struct mnt_idmap *ns,
#define NS_PASS ns,
#define NS &nop_mnt_idmap,
#elif FROM(5, 12)
struct user_namespace { int unused; };
static struct user_namespace init_user_ns;
#define mnt_user_ns(m) ((void)(m), &init_user_ns)
#define NS_ARG struct user_namespace *ns,
#define NS_PASS ns,
#define NS &init_user_ns,
#else
#define NS_ARG
#define NS_PASS
#define NS
#endif
#if FROM(6, 1)
#define ACTOR_RET bool
#define ACTOR_MORE(r) (r)
#define ACTOR_YES true
#define ACTOR_NO(e) false
#define FMODE_CAN_ODIRECT 0x400000U
#else
#define ACTOR_RET int
#define ACTOR_MORE(r) (!(r))
#define ACTOR_YES 0
#define ACTOR_NO(e) (e)
#endif
#if FROM(6, 14)
#define REVAL_ARG struct inode *dir, const struct qstr *name, struct dentry *dentry, unsigned int flags
#define REVAL_PASS(d, f) d_inode((d)->d_parent), &(d)->d_name, d, f
#else
#define REVAL_ARG struct dentry *dentry, unsigned int flags
#define REVAL_PASS(d, f) d, f
#endif
#if FROM(6, 15)
#define MKDIR_RET struct dentry *
#define MKDIR_ERR(e) ERR_PTR(e)
#else
#define MKDIR_RET int
#define MKDIR_ERR(e) (e)
#endif
#if FROM(6, 17)
#define fileattr file_kattr
#endif
#if !FROM(5, 12)
#define XFLAGS_ARG , int flags
#define XFLAGS , 0
#define XFLAGS_PASS , flags
#else
#define XFLAGS_ARG
#define XFLAGS
#define XFLAGS_PASS
#endif

/* ---- constants (include/linux/fs.h, namei.h, dcache.h, include/uapi) ---- */
#define KUIDT_INIT(v) ((kuid_t){ (v) })
#define KGIDT_INIT(v) ((kgid_t){ (v) })
#define GLOBAL_ROOT_UID KUIDT_INIT(0)
#define GLOBAL_ROOT_GID KGIDT_INIT(0)
#define uid_eq(a, b) ((a).val == (b).val)
#define gid_eq(a, b) ((a).val == (b).val)
#define S_IFMT 0170000
#define S_IFSOCK 0140000
#define S_IFLNK 0120000
#define S_IFREG 0100000
#define S_IFBLK 0060000
#define S_IFDIR 0040000
#define S_IFCHR 0020000
#define S_IFIFO 0010000
#define S_ISUID 04000
#define S_ISGID 02000
#define S_ISVTX 01000
#define S_ISLNK(m) (((m) & S_IFMT) == S_IFLNK)
#define S_ISREG(m) (((m) & S_IFMT) == S_IFREG)
#define S_ISDIR(m) (((m) & S_IFMT) == S_IFDIR)
#define S_ISCHR(m) (((m) & S_IFMT) == S_IFCHR)
enum { DT_UNKNOWN, DT_FIFO, DT_CHR, DT_DIR = 4, DT_BLK = 6, DT_REG = 8, DT_LNK = 10, DT_SOCK = 12, DT_WHT = 14 };
#define S_SYNC (1 << 0)
#define S_NOATIME (1 << 1)
#define S_APPEND (1 << 2)
#define S_IMMUTABLE (1 << 3)
#define S_DEAD (1 << 4)
#define S_DIRSYNC (1 << 6)
#define S_NOCMTIME (1 << 7)
#define S_SWAPFILE (1 << 8)
#define S_PRIVATE (1 << 9)
#define S_ENCRYPTED (1 << 14)
#define S_CASEFOLD (1 << 15)
#define S_VERITY (1 << 16)
#define IS_SYNC(i) ((i)->i_flags & S_SYNC)
#define IS_NOATIME(i) ((i)->i_flags & S_NOATIME)
#define IS_APPEND(i) ((i)->i_flags & S_APPEND)
#define IS_IMMUTABLE(i) ((i)->i_flags & S_IMMUTABLE)
#define IS_DEADDIR(i) ((i)->i_flags & S_DEAD)
#define IS_SWAPFILE(i) ((i)->i_flags & S_SWAPFILE)
#define IS_PRIVATE(i) ((i)->i_flags & S_PRIVATE)
#define IS_ENCRYPTED(i) ((i)->i_flags & S_ENCRYPTED)
#define IS_CASEFOLDED(i) ((i)->i_flags & S_CASEFOLD)
#define IS_VERITY(i) ((i)->i_flags & S_VERITY)
#define IOP_FASTPERM 1
#define IOP_LOOKUP 2
#define IOP_NOFOLLOW 4
#define IOP_XATTR 8
#define I_NEW (1 << 3)
#define I_WILL_FREE (1 << 4)
#define I_FREEING (1 << 5)
#define I_CLEAR (1 << 6)
#define I_DONTCACHE (1 << 16)
#define O_ACCMODE 3
#define O_RDONLY 0
#define O_WRONLY 1
#define O_RDWR 2
#define O_CREAT 0100
#define O_EXCL 0200
#define O_NOCTTY 0400
#define O_TRUNC 01000
#define O_APPEND 02000
#define O_DIRECT 040000
#define O_LARGEFILE 0100000
#define O_DIRECTORY 0200000
#define O_NOFOLLOW 0400000
#define O_PATH 010000000
#define MAX_NON_LFS ((1UL << 31) - 1)
#define MAX_LFS_FILESIZE ((loff_t)LLONG_MAX)
#define OFFSET_MAX ((loff_t)LLONG_MAX)
#define FMODE_READ 1U
#define FMODE_WRITE 2U
#define FMODE_LSEEK 4U
#define FMODE_32BITHASH 0x200U
#define FMODE_64BITHASH 0x400U
#define FMODE_PATH 0x4000U
#define FMODE_WRITER 0x10000U
#define FMODE_CAN_READ 0x20000U
#define FMODE_CAN_WRITE 0x40000U
#define FMODE_OPENED 0x80000U
#define FMODE_CREATED 0x100000U
/* events of an open file: one bit up to 6.13, from 6.14 on a field of two bits in which FMODE_NONOTIFY alone means none */
#if FROM(6, 14)
#define FMODE_NONOTIFY (1U << 25)
#define FMODE_NONOTIFY_PERM (1U << 26)
#define FMODE_FSNOTIFY_MASK (FMODE_NONOTIFY | FMODE_NONOTIFY_PERM)
#define FMODE_FSNOTIFY_NONE(mode) (((mode) & FMODE_FSNOTIFY_MASK) == FMODE_NONOTIFY)
#define OPEN_FMODE(flag) (((flag) + 1) & O_ACCMODE)
#else
#define FMODE_NONOTIFY 0x4000000U
#define __FMODE_NONOTIFY ((int)FMODE_NONOTIFY)
#define OPEN_FMODE(flag) ((((flag) + 1) & O_ACCMODE) | ((flag) & __FMODE_NONOTIFY))
#endif
#define IOCB_APPEND 2
#define IOCB_DIRECT 4
#define IOCB_NOWAIT 8
#undef SEEK_DATA
#undef SEEK_HOLE
#define SEEK_DATA 3
#define SEEK_HOLE 4
#define LOOKUP_FOLLOW 0x1
#define LOOKUP_DIRECTORY 0x2
#define LOOKUP_PARENT 0x10
#define LOOKUP_REVAL 0x20
#define LOOKUP_RCU 0x40
#define LOOKUP_OPEN 0x100
#define LOOKUP_CREATE 0x200
#define LOOKUP_EXCL 0x400
#define LOOKUP_RENAME_TARGET 0x800
#define RENAME_NOREPLACE 1
#define RENAME_EXCHANGE 2
#define MAY_EXEC 1
#define MAY_WRITE 2
#define MAY_READ 4
#define MAY_ACCESS 0x10
#define MAY_OPEN 0x20
#define MAY_CHDIR 0x40
#define MAY_NOT_BLOCK 0x80
#define DCACHE_OP_HASH 0x1
#define DCACHE_OP_COMPARE 0x2
#define DCACHE_OP_REVALIDATE 0x4
#define DCACHE_OP_DELETE 0x8
#define DCACHE_OP_PRUNE 0x10
#define DCACHE_DONTCACHE 0x80
#define DCACHE_OP_WEAK_REVALIDATE 0x800
#define DCACHE_MOUNTED 0x10000
#define DCACHE_ENTRY_TYPE 0x700000
#define DCACHE_DIRECTORY_TYPE 0x200000
#define DCACHE_AUTODIR_TYPE 0x300000
#define DCACHE_REGULAR_TYPE 0x400000
#define DCACHE_SPECIAL_TYPE 0x500000
#define DCACHE_SYMLINK_TYPE 0x600000
#define DCACHE_OP_REAL 0x4000000
#define DCACHE_PAR_LOOKUP 0x10000000
#define DCACHE_DENTRY_CURSOR 0x20000000
#define ATTR_MODE (1 << 0)
#define ATTR_UID (1 << 1)
#define ATTR_GID (1 << 2)
#define ATTR_SIZE (1 << 3)
#define ATTR_ATIME (1 << 4)
#define ATTR_MTIME (1 << 5)
#define ATTR_CTIME (1 << 6)
#define ATTR_ATIME_SET (1 << 7)
#define ATTR_MTIME_SET (1 << 8)
#define ATTR_FORCE (1 << 9)
#define ATTR_KILL_SUID (1 << 11)
#define ATTR_KILL_SGID (1 << 12)
#define ATTR_FILE (1 << 13)
#define ATTR_OPEN (1 << 15)
#define STATX_BASIC_STATS 0x7ffU
#define STATX_BTIME 0x800U
#define STATX_DIOALIGN 0x2000U
#define STATX_SUBVOL 0x8000U
#define STATX_WRITE_ATOMIC 0x10000U
#define STATX_DIO_READ_ALIGN 0x20000U
#define STATX_CHANGE_COOKIE 0x40000000U
#define STATX_ATTR_COMPRESSED 0x4
#define STATX_ATTR_IMMUTABLE 0x10
#define STATX_ATTR_APPEND 0x20
#define STATX_ATTR_NODUMP 0x40
#define STATX_ATTR_ENCRYPTED 0x800
#define STATX_ATTR_VERITY 0x100000
#define STATX_ATTR_DAX 0x200000
#define MNT_NOEXEC 0x04
#define MNT_READONLY 0x40
#define SB_RDONLY 1U
#define SB_ACTIVE (1U << 30)
#define VM_WRITE 0x2UL
#define VM_EXEC 0x4UL
#define VM_SHARED 0x8UL
#define VM_MAYREAD 0x10UL
#define VM_MAYWRITE 0x20UL
#define VM_MAYEXEC 0x40UL
#define VM_MAYSHARE 0x80UL
#define FALLOC_FL_KEEP_SIZE 1
#define FALLOC_FL_PUNCH_HOLE 2
#define FIONREAD 0x541B
#define FIOQSIZE 0x5460
#define FIGETBSZ 0x2
#define FS_IOC_FIEMAP 0xC020660BU
#define FS_IOC_GETFLAGS 0x80086601U
#define FS_IOC_FSGETXATTR 0x801C581FU
#define FS_IOC_GETVERSION 0x80087601U
#define FS_IOC32_GETFLAGS 0x80046601U
#define FS_IOC32_GETVERSION 0x80047601U
#define FS_SYNC_FL 0x8
#define FS_IMMUTABLE_FL 0x10
#define FS_APPEND_FL 0x20
#define FS_NOATIME_FL 0x80
#define FS_VERITY_FL 0x100000
#define EXT4_SUPER_MAGIC 0xEF53
#define F2FS_SUPER_MAGIC 0xF2F52010
#define SQUASHFS_MAGIC 0x73717368
#define EROFS_SUPER_MAGIC_V1 0xE0F5E1E2
#define TMPFS_MAGIC 0x01021994
#define RAMFS_MAGIC 0x858458f6
#define OVERLAYFS_SUPER_MAGIC 0x794c7630
#define FUSE_SUPER_MAGIC 0x65735546
#define INCFS_MAGIC_NUMBER (0x5346434e49ul & ULONG_MAX)
#define MSDOS_SUPER_MAGIC 0x4d44
#define PROC_SUPER_MAGIC 0x9fa0
#define SYSFS_MAGIC 0x62656572
#define DEVPTS_SUPER_MAGIC 0x1cd1
#define DEBUGFS_MAGIC 0x64626720
#define TRACEFS_MAGIC 0x74726163
#define SECURITYFS_MAGIC 0x73636673
#define CGROUP_SUPER_MAGIC 0x27e0eb
#define CGROUP2_SUPER_MAGIC 0x63677270
#define SELINUX_MAGIC 0xf97cff8c
#define BPF_FS_MAGIC 0xcafe4a11
#define XATTR_NAME_SELINUX "security.selinux"

/* ---- structures: the fields that the driver or the model uses ---- */
struct inode;
struct super_block;
struct kiocb;
struct iov_iter;
struct pipe_inode_info;
struct vm_area_struct;
struct dir_context;
struct qstr { u32 hash, len; const char *name; };
#define QSTR_INIT(n, l) { .len = (l), .name = (n) }
struct timespec64 { s64 tv_sec; long tv_nsec; };
struct kstat {
    u32 result_mask;
    umode_t mode;
    unsigned int nlink;
    u32 blksize;
    u64 attributes, attributes_mask, ino, blocks;
    dev_t dev, rdev;
    kuid_t uid;
    kgid_t gid;
    loff_t size;
    struct timespec64 atime, mtime, ctime, btime;
    u64 mnt_id;
#if FROM(6, 1)
    u32 dio_mem_align, dio_offset_align;
#endif
#if FROM(6, 6)
    u64 change_cookie;
#endif
#if FROM(6, 12)
    u64 subvol;
    u32 atomic_write_unit_min, atomic_write_unit_max, atomic_write_segments_max;
#endif
#if FROM(6, 18)
    u32 dio_read_offset_align, atomic_write_unit_max_opt;
#endif
};
struct kstatfs { long f_type; };
struct iattr {
    unsigned int ia_valid;
    umode_t ia_mode;
    kuid_t ia_uid;
    kgid_t ia_gid;
    loff_t ia_size;
    struct timespec64 ia_atime, ia_mtime, ia_ctime;
    struct file *ia_file;
};
struct fileattr { u32 flags; };
struct fiemap_extent_info { u32 fi_extents_mapped; };
struct delayed_call { void (*fn)(void *); void *arg; };
typedef ACTOR_RET (*filldir_t)(struct dir_context *, const char *, int, loff_t, u64, unsigned int);
struct dir_context { filldir_t actor; loff_t pos; };
struct iov_iter { char *buf; size_t count; };
struct kiocb { struct file *ki_filp; loff_t ki_pos; void (*ki_complete)(struct kiocb *, long); int ki_flags; };
struct pipe_inode_info { char data[8192]; size_t len; };
struct vm_operations_struct { int unused; };
struct vm_area_struct { unsigned long vm_flags; struct file *vm_file; const struct vm_operations_struct *vm_ops; };
struct vm_area_desc { struct file *file; unsigned long vm_flags; const struct vm_operations_struct *vm_ops; };

struct inode_operations {
    struct dentry *(*lookup)(struct inode *, struct dentry *, unsigned int);
    const char *(*get_link)(struct dentry *, struct inode *, struct delayed_call *);
    int (*permission)(NS_ARG struct inode *, int);
    int (*create)(NS_ARG struct inode *, struct dentry *, umode_t, bool);
    int (*link)(struct dentry *, struct inode *, struct dentry *);
    int (*unlink)(struct inode *, struct dentry *);
    int (*symlink)(NS_ARG struct inode *, struct dentry *, const char *);
    int (*mknod)(NS_ARG struct inode *, struct dentry *, umode_t, dev_t);
    MKDIR_RET (*mkdir)(NS_ARG struct inode *, struct dentry *, umode_t);
    int (*rmdir)(struct inode *, struct dentry *);
    int (*rename)(NS_ARG struct inode *, struct dentry *, struct inode *, struct dentry *, unsigned int);
    int (*setattr)(NS_ARG struct dentry *, struct iattr *);
    int (*getattr)(NS_ARG const struct path *, struct kstat *, u32, unsigned int);
    ssize_t (*listxattr)(struct dentry *, char *, size_t);
    int (*fiemap)(struct inode *, struct fiemap_extent_info *, u64, u64);
    int (*atomic_open)(struct inode *, struct dentry *, struct file *, unsigned int, umode_t);
#if FROM(5, 13)
    int (*fileattr_get)(struct dentry *, struct fileattr *);
#endif
};
struct file_operations {
    struct module *owner;
    loff_t (*llseek)(struct file *, loff_t, int);
    ssize_t (*read)(struct file *, char *, size_t, loff_t *);
    ssize_t (*read_iter)(struct kiocb *, struct iov_iter *);
    ssize_t (*write_iter)(struct kiocb *, struct iov_iter *);
#ifdef NM_HAS_ITERATE
    int (*iterate)(struct file *, struct dir_context *);
#endif
    int (*iterate_shared)(struct file *, struct dir_context *);
    long (*unlocked_ioctl)(struct file *, unsigned int, unsigned long);
    long (*compat_ioctl)(struct file *, unsigned int, unsigned long);
    int (*mmap)(struct file *, struct vm_area_struct *);
#if FROM(6, 16)
    int (*mmap_prepare)(struct vm_area_desc *);
#endif
    int (*open)(struct inode *, struct file *);
    int (*release)(struct inode *, struct file *);
    int (*fsync)(struct file *, loff_t, loff_t, int);
    ssize_t (*splice_write)(struct pipe_inode_info *, struct file *, loff_t *, size_t, unsigned int);
    ssize_t (*splice_read)(struct file *, loff_t *, struct pipe_inode_info *, size_t, unsigned int);
    long (*fallocate)(struct file *, int, loff_t, loff_t);
};
struct dentry_operations {
    int (*d_revalidate)(REVAL_ARG);
    int (*d_weak_revalidate)(struct dentry *, unsigned int);
    int (*d_hash)(const struct dentry *, struct qstr *);
    int (*d_compare)(const struct dentry *, unsigned int, const char *, const struct qstr *);
    int (*d_delete)(const struct dentry *);
    int (*d_init)(struct dentry *);
    void (*d_release)(struct dentry *);
    void (*d_prune)(struct dentry *);
    void (*d_iput)(struct dentry *, struct inode *);
    struct dentry *(*d_real)(struct dentry *, const struct inode *);
    char *(*d_dname)(struct dentry *, char *, int);
};
struct super_operations {
    struct inode *(*alloc_inode)(struct super_block *);
    void (*destroy_inode)(struct inode *);
    void (*free_inode)(struct inode *);
    int (*drop_inode)(struct inode *);
    void (*evict_inode)(struct inode *);
    void (*put_super)(struct super_block *);
    int (*sync_fs)(struct super_block *, int);
    int (*statfs)(struct dentry *, struct kstatfs *);
};
struct export_operations { int (*encode_fh)(struct inode *, u32 *, int *, struct inode *); };
struct xattr_handler {
    const char *name, *prefix;
    int flags;
    bool (*list)(struct dentry *);
    int (*get)(const struct xattr_handler *, struct dentry *, struct inode *, const char *, void *, size_t XFLAGS_ARG);
    int (*set)(const struct xattr_handler *, NS_ARG struct dentry *, struct inode *, const char *, const void *, size_t, int);
};
struct address_space_operations {
    int (*read_folio)(struct file *, void *);
    ssize_t (*direct_IO)(struct kiocb *, struct iov_iter *);
};
struct address_space { struct inode *host; const struct address_space_operations *a_ops; };
struct inode {
    umode_t i_mode;
    u16 i_opflags;
    kuid_t i_uid;
    kgid_t i_gid;
    unsigned int i_flags;
    const struct inode_operations *i_op;
    struct super_block *i_sb;
    struct address_space *i_mapping;
    char *i_security; /* the label SELinux keeps for the inode */
    unsigned long i_ino;
    unsigned int i_nlink;
    dev_t i_rdev;
    loff_t i_size;
#if FROM(6, 12)
    s64 i_atime_sec, i_mtime_sec, i_ctime_sec;
    u32 i_atime_nsec, i_mtime_nsec, i_ctime_nsec;
#elif FROM(6, 6)
    struct timespec64 i_atime, i_mtime, __i_ctime;
#else
    struct timespec64 i_atime, i_mtime, i_ctime;
#endif
    spinlock_t i_lock;
    unsigned short i_bytes;
    u64 i_blocks;
    unsigned int i_state;
    struct rw_semaphore i_rwsem;
    struct list_head i_sb_list;
    struct hlist_head i_dentry;
    struct rcu_head i_rcu;
    atomic_t i_count;
    union { const struct file_operations *i_fop; void (*free_inode)(struct inode *); };
    struct address_space i_data;
    char *i_link;
    u32 i_generation;
    void *i_crypt_info;
    void *i_private;
    unsigned long hash_value;
    bool hashed;
    struct inode *next_evicting;
};
struct dentry {
    unsigned int d_flags;
    seqcount_t d_seq;
    struct dentry *d_parent;
    struct qstr d_name;
    struct inode *d_inode;
    int d_count;
    spinlock_t d_lock;
    const struct dentry_operations *d_op;
    struct super_block *d_sb;
    void *d_fsdata;
    bool fs_memory; /* the filesystem keeps memory for it: d_init makes it, d_release frees it */
    struct list_head d_child, d_subdirs, d_all;
    union { struct hlist_node d_alias; struct rcu_head d_rcu; } d_u;
    bool hashed, pinned; /* pinned: a name of a tmpfs, which exists as a dentry only */
};
struct node;
struct super_block {
    struct list_head s_list, s_inodes, s_dentries;
    dev_t s_dev;
    unsigned long s_blocksize, s_magic;
    loff_t s_maxbytes;
    unsigned int s_flags;
    const struct super_operations *s_op;
    const struct export_operations *s_export_op;
#if FROM(6, 7)
    const struct xattr_handler *const *s_xattr;
#else
    const struct xattr_handler **s_xattr;
#endif
    union { const struct dentry_operations *s_d_op, *__s_d_op; }; /* the second name from 6.17 on */
    struct dentry *s_root;
    struct rw_semaphore s_umount;
    struct mutex s_vfs_rename_mutex;
    spinlock_t s_inode_list_lock;
    struct { struct lock lock; bool frozen; } s_writers;
    char s_id[32]; /* name and number, for reports */
    int mounts, kind;
    struct node *root;
    struct path upper, lower; /* overlayfs */
};
struct vfsmount { struct dentry *mnt_root; struct super_block *mnt_sb; int mnt_flags; };
struct mount { struct vfsmount mnt; struct mount *mnt_parent; struct dentry *mnt_mountpoint; int mnt_count; struct mount *next; };
struct file {
#if FROM(6, 18)
    union { struct path f_path, __f_path; }; /* f_path is const there: only the real build sees a write to it */
#else
    struct path f_path;
#endif
    struct inode *f_inode;
    struct address_space *f_mapping;
    const struct file_operations *f_op;
    unsigned int f_flags;
    fmode_t f_mode;
    loff_t f_pos;
    int f_count;
    void *private_data;
    const struct cred *f_cred;
    struct cred cred;
    struct file *next_open, *next_closing;
};
static struct list_head all_sbs = LIST_HEAD_INIT(all_sbs);
static struct mount *all_mounts;
static struct file *open_files;
#define sb_rdonly(sb) ((sb)->s_flags & SB_RDONLY)
#define file_inode(f) ((f)->f_inode)
#define real_mount(m) container_of(m, struct mount, mnt)
#define i_size_read(i) ((i)->i_size)
#define i_size_write(i, s) ((void)((i)->i_size = (s)))
#define set_nlink(i, n) ((void)((i)->i_nlink = (n)))

/* ---- calls through the tables of functions. The model's own tables lie in a section of their own: every other
 * table is the driver's (one of its own or a copy it made), and must not be called or left behind after the unload ---- */
extern char __start_model_ops[], __stop_model_ops[];
#define OPS __attribute__((section("model_ops"), used))
static bool driver_gone;

static bool model_table(const void *t) { return !t || ((const char *)t >= __start_model_ops && (const char *)t < __stop_model_ops); }

static const char *enter_table(const void *t, const char *op)
{
    const char *outer = current->driver_op;
    if (model_table(t)) return outer;
    if (driver_gone) fatal("%s is called through a table of the unloaded driver", op);
    current->in_driver++;
    current->driver_op = op;
    return outer;
}
static void leave_table(const void *t, const char *outer)
{
    if (model_table(t)) return;
    if (driver_gone) fatal("%s returns into the unloaded driver", current->driver_op);
    current->in_driver--;
    current->driver_op = outer;
}
#define CALL(table, op, ...) ({ \
    typeof(table) t_ = (table); \
    const char *o_ = enter_table(t_, #op); \
    typeof(t_->op(__VA_ARGS__)) r_ = t_->op(__VA_ARGS__); \
    leave_table(t_, o_); \
    r_; })
#define CALLV(table, op, ...) do { \
    typeof(table) t_ = (table); \
    const char *o_ = enter_table(t_, #op); \
    t_->op(__VA_ARGS__); \
    leave_table(t_, o_); } while (0)

/* ---- inodes (fs/inode.c) ---- */
static u64 clock_now = 1700000000; /* one second later at each question */
static struct timespec64 current_time(void) { return (struct timespec64){ (s64)clock_now++, 0 }; }
#if FROM(6, 6)
#if FROM(6, 12)
static struct timespec64 inode_get_atime(const struct inode *i) { return (struct timespec64){ i->i_atime_sec, i->i_atime_nsec }; }
static struct timespec64 inode_get_mtime(const struct inode *i) { return (struct timespec64){ i->i_mtime_sec, i->i_mtime_nsec }; }
static struct timespec64 inode_get_ctime(const struct inode *i) { return (struct timespec64){ i->i_ctime_sec, i->i_ctime_nsec }; }
static void inode_set_atime_to_ts(struct inode *i, struct timespec64 t) { i->i_atime_sec = t.tv_sec; i->i_atime_nsec = t.tv_nsec; }
static void inode_set_mtime_to_ts(struct inode *i, struct timespec64 t) { i->i_mtime_sec = t.tv_sec; i->i_mtime_nsec = t.tv_nsec; }
static void inode_set_ctime_to_ts(struct inode *i, struct timespec64 t) { i->i_ctime_sec = t.tv_sec; i->i_ctime_nsec = t.tv_nsec; }
#else
#define inode_get_atime(i) ((i)->i_atime)
#define inode_get_mtime(i) ((i)->i_mtime)
#define inode_get_ctime(i) ((i)->__i_ctime)
#define inode_set_atime_to_ts(i, t) ((void)((i)->i_atime = (t)))
#define inode_set_mtime_to_ts(i, t) ((void)((i)->i_mtime = (t)))
#define inode_set_ctime_to_ts(i, t) ((void)((i)->__i_ctime = (t)))
#endif
#else
#define inode_get_atime(i) ((i)->i_atime)
#define inode_get_mtime(i) ((i)->i_mtime)
#define inode_get_ctime(i) ((i)->i_ctime)
#define inode_set_atime_to_ts(i, t) ((void)((i)->i_atime = (t)))
#define inode_set_mtime_to_ts(i, t) ((void)((i)->i_mtime = (t)))
#define inode_set_ctime_to_ts(i, t) ((void)((i)->i_ctime = (t)))
#endif

static struct inode_operations empty_iops OPS;
static struct file_operations no_open_fops OPS;
static struct address_space_operations empty_aops OPS;
static struct dentry_operations simple_dentry_operations OPS;
static int bad_inode_error(struct inode *inode, struct file *file) { return -EIO; }
static struct dentry *bad_inode_lookup(struct inode *dir, struct dentry *dentry, unsigned int flags) { return ERR_PTR(-EIO); }
static struct inode_operations bad_inode_ops OPS = { .lookup = bad_inode_lookup };
static struct file_operations bad_file_ops OPS = { .open = bad_inode_error };
static bool fs_owns_inode(struct inode *inode);

/* the kinds of i_rwsem that lockdep tells apart; an inode that the driver made is a kind of its own here, as its
 * comments promise that such an inode is always locked before the backing one */
static bool inode_lock_as(struct inode *inode, bool shared, bool try, const char *nested, const char *who)
{
    char name[80];
    if (!try) might_sleep_in(who);
    snprintf(name, sizeof(name), "i_rwsem of a %s%s on %s%s", fs_owns_inode(inode) ? "" : "virtual ",
             S_ISDIR(inode->i_mode) ? "folder" : "file", inode->i_sb->s_id, nested);
    return lock_take(&inode->i_rwsem.lock, name, shared, try, who);
}
#define inode_lock(i) ((void)inode_lock_as(i, false, false, "", __func__))
#define inode_lock_nested(i, sub) ((void)inode_lock_as(i, false, false, " (" sub ")", __func__))
#define inode_lock_shared(i) ((void)inode_lock_as(i, true, false, "", __func__))
#define inode_trylock_shared(i) inode_lock_as(i, true, true, "", __func__)
#define inode_unlock(i) lock_give(&(i)->i_rwsem.lock, false, __func__)
#define inode_unlock_shared(i) lock_give(&(i)->i_rwsem.lock, true, __func__)

#define inode_unhashed(i) (!(i)->hashed)
#define truncate_inode_pages_final(m) ((void)(m))

static void clear_inode(struct inode *inode)
{
    if (!(inode->i_state & I_FREEING) || (inode->i_state & I_CLEAR)) fatal("clear_inode() on an inode that is not being freed");
    inode->i_state = I_FREEING | I_CLEAR;
}

/* alloc_inode(), inode_init_always(). Nobody sets the dates: they are those of the inode that had the memory before */
static struct inode *alloc_inode(struct super_block *sb)
{
    static struct timespec64 old = { 1230768000, 987654321 };
    struct inode *inode = CALL(sb->s_op, alloc_inode, sb);
    if (!inode) return NULL;
    old.tv_sec += 86400;
    inode_set_atime_to_ts(inode, old);
    inode_set_mtime_to_ts(inode, old);
    inode_set_ctime_to_ts(inode, old);
    inode->i_sb = sb;
    inode->i_opflags = sb->s_xattr ? IOP_XATTR : 0;
    inode->i_op = &empty_iops;
    inode->i_fop = &no_open_fops;
    inode->i_nlink = 1;
    inode->i_mapping = &inode->i_data;
    inode->i_data = (struct address_space){ inode, &empty_aops };
    atomic_set(&inode->i_count, 1);
    spin_lock_init(&inode->i_lock);
    inode->i_lock.lock.name = "inode->i_lock";
    init_rwsem(&inode->i_rwsem);
    spin_lock(&sb->s_inode_list_lock);
    list_add(&inode->i_sb_list, &sb->s_inodes);
    spin_unlock(&sb->s_inode_list_lock);
    return inode;
}

static int generic_drop_inode(struct inode *inode) { return !inode->i_nlink || inode_unhashed(inode); }

static void i_callback(struct rcu_head *h)
{
    struct inode *inode = container_of(h, struct inode, i_rcu);
    inode->free_inode(inode);
}

/* evict(), destroy_inode(). Until evict_inode is over the inode can be found by iget5_locked() */
static struct inode *evicting;
static int evictions;
static bool eviction_ended(void *before) { return evictions != *(int *)before; }
static void evict(struct inode *inode)
{
    const struct super_operations *op = inode->i_sb->s_op;
    struct inode **p = &evicting;

    might_sleep();
    inode->i_state |= I_FREEING;
    spin_lock(&inode->i_sb->s_inode_list_lock);
    list_del_init(&inode->i_sb_list);
    spin_unlock(&inode->i_sb->s_inode_list_lock);
    inode->next_evicting = evicting;
    evicting = inode;
    if (op->evict_inode) CALLV(op, evict_inode, inode);
    else { truncate_inode_pages_final(&inode->i_data); clear_inode(inode); }
    while (*p != inode) p = &(*p)->next_evicting;
    *p = inode->next_evicting;
    evictions++;
    inode->hashed = false;
    if (inode->i_state != (I_FREEING | I_CLEAR)) fatal("an inode is freed without clear_inode()");
    if (inode->i_dentry.first) fatal("an inode is freed while a dentry points to it");
    op = inode->i_sb->s_op;
    free(inode->i_security);
    if (op->destroy_inode) CALLV(op, destroy_inode, inode);
    inode->free_inode = op->free_inode;
    queue_rcu(&inode->i_rcu, i_callback, false);
}

/* iput(), iput_final(): an unused inode with links stays cached until drop_caches() or the umount */
static void iput(struct inode *inode)
{
    int drop;
    if (!inode) return;
    if (inode->i_state & I_CLEAR) fatal("iput() on a freed inode");
    if (atomic_read(&inode->i_count) <= 0) fatal("iput() without a reference");
    if (!atomic_dec_and_test(&inode->i_count)) return;
    drop = inode->i_sb->s_op->drop_inode ? CALL(inode->i_sb->s_op, drop_inode, inode) : generic_drop_inode(inode);
    if (!drop && !(inode->i_state & I_DONTCACHE) && (inode->i_sb->s_flags & SB_ACTIVE)) return;
    evict(inode);
}
static void ihold(struct inode *inode)
{
    atomic_inc(&inode->i_count);
    WARN_ON(atomic_read(&inode->i_count) < 2);
}

static struct inode *igrab(struct inode *inode)
{
    if (inode->i_state & (I_FREEING | I_WILL_FREE)) return NULL;
    atomic_inc(&inode->i_count);
    return inode;
}

static bool inode_ready(void *p) { return !(((struct inode *)p)->i_state & I_NEW); }

/* iget5_locked(), find_inode(), __wait_on_freeing_inode(), inode_insert5() */
static struct inode *iget5_locked(struct super_block *sb, unsigned long hash, int (*test)(struct inode *, void *),
                                  int (*set)(struct inode *, void *), void *data)
{
    struct inode *inode;

    might_sleep();
    point("iget5_locked");
again:
    list_for_each_entry(inode, &sb->s_inodes, i_sb_list) {
        if (!inode->hashed || inode->hash_value != hash || !test(inode, data)) continue;
        atomic_inc(&inode->i_count);
        wait_until(inode_ready, inode, "a new inode");
        if (!inode_unhashed(inode)) return inode;
        iput(inode);
        goto again;
    }
    for (inode = evicting; inode; inode = inode->next_evicting) {
        int before = evictions;
        if (inode->i_sb != sb || !inode->hashed || inode->hash_value != hash || !test(inode, data)) continue;
        wait_until(eviction_ended, &before, "an inode that goes away");
        goto again;
    }
    if (!(inode = alloc_inode(sb))) return NULL;
    if (set(inode, data)) { iput(inode); return NULL; }
    inode->hash_value = hash;
    inode->hashed = true;
    inode->i_state = I_NEW;
    return inode;
}

/* new_inode(): on no hash list, it goes away with its last reference */
static inline struct inode *new_inode(struct super_block *sb) { might_sleep(); point("new_inode"); return alloc_inode(sb); }

static void unlock_new_inode(struct inode *inode)
{
    WARN_ON(!(inode->i_state & I_NEW));
    inode->i_state &= ~I_NEW;
}

/* iget_failed(), make_bad_inode() */
static void iget_failed(struct inode *inode)
{
    inode->hashed = false;
    inode->i_mode = S_IFREG;
    inode->i_op = &bad_inode_ops;
    inode->i_opflags &= ~IOP_XATTR;
    inode->i_fop = &bad_file_ops;
    unlock_new_inode(inode);
    iput(inode);
}

/* ---- the dentry cache (fs/dcache.c) ---- */
#define d_inode(d) ((d)->d_inode)
#define d_backing_inode(d) ((d)->d_inode)
#define d_inode_rcu(d) READ_ONCE((d)->d_inode)
#define d_really_is_positive(d) ((d)->d_inode != NULL)
#define d_really_is_negative(d) ((d)->d_inode == NULL)
#define d_entry_type(d) ((d)->d_flags & DCACHE_ENTRY_TYPE)
#define d_is_negative(d) (d_entry_type(d) == 0)
#define d_is_positive(d) (!d_is_negative(d))
#define d_can_lookup(d) (d_entry_type(d) == DCACHE_DIRECTORY_TYPE)
#define d_is_dir(d) (d_can_lookup(d) || d_entry_type(d) == DCACHE_AUTODIR_TYPE)
#define d_is_symlink(d) (d_entry_type(d) == DCACHE_SYMLINK_TYPE)
#define d_is_reg(d) (d_entry_type(d) == DCACHE_REGULAR_TYPE)
#define d_mountpoint(d) ((d)->d_flags & DCACHE_MOUNTED)
#define d_in_lookup(d) ((d)->d_flags & DCACHE_PAR_LOOKUP)
#define d_unhashed(d) (!(d)->hashed)
#define IS_ROOT(d) ((d) == (d)->d_parent)
#define d_unlinked(d) (d_unhashed(d) && !IS_ROOT(d))

/* full_name_hash() (fs/namei.c): the parent is part of the hash */
static u32 full_name_hash(const void *salt, const char *name, unsigned int len)
{
    u64 h = 0xcbf29ce484222325ULL ^ (uintptr_t)salt;
    while (len--) h = (h ^ (u8)*name++) * 0x100000001b3ULL;
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdULL;
    return (u32)(h ^ (h >> 33));
}

static struct dentry *dget(struct dentry *d) { if (d) d->d_count++; return d; }
static struct dentry *dget_parent(struct dentry *d) { return dget(d->d_parent); }

/* d_set_d_op() */
static void d_set_d_op(struct dentry *d, const struct dentry_operations *op)
{
    WARN_ON(d->d_op);
    d->d_op = op;
    if (!op) return;
    if (op->d_hash) d->d_flags |= DCACHE_OP_HASH;
    if (op->d_compare) d->d_flags |= DCACHE_OP_COMPARE;
    if (op->d_revalidate) d->d_flags |= DCACHE_OP_REVALIDATE;
    if (op->d_weak_revalidate) d->d_flags |= DCACHE_OP_WEAK_REVALIDATE;
    if (op->d_delete) d->d_flags |= DCACHE_OP_DELETE;
    if (op->d_prune) d->d_flags |= DCACHE_OP_PRUNE;
    if (op->d_real) d->d_flags |= DCACHE_OP_REAL;
}

/* __d_alloc(), d_alloc(), d_alloc_cursor() */
static struct dentry *d_alloc(struct super_block *sb, struct dentry *parent, const struct qstr *name)
{
    struct dentry *d = calloc(1, sizeof(*d));
    d->d_count = 1;
    d->d_name = (struct qstr){ name->hash, name->len, strndup(name->name, name->len) };
    d->d_sb = sb;
    spin_lock_init(&d->d_lock);
    d->d_lock.lock.name = "dentry->d_lock";
    INIT_LIST_HEAD(&d->d_subdirs);
    INIT_LIST_HEAD(&d->d_child);
    list_add_tail(&d->d_all, &sb->s_dentries);
    d->d_parent = parent ? dget(parent) : d;
    if (parent) list_add(&d->d_child, &parent->d_subdirs);
    if (sb->s_d_op) d_set_d_op(d, sb->s_d_op);
    if (d->d_op && d->d_op->d_init) CALL(d->d_op, d_init, d);
    return d;
}

static void __d_drop(struct dentry *d) { d->hashed = false; }
static void d_drop(struct dentry *d) { spin_lock(&d->d_lock); __d_drop(d); spin_unlock(&d->d_lock); }

static void free_name(struct rcu_head *h) { free(((void **)h)[-1]); free((void **)h - 1); }
static void free_dentry(struct rcu_head *h)
{
    struct dentry *d = container_of(h, struct dentry, d_u.d_rcu);
    free((void *)d->d_name.name);
    free(d);
}

/* dentry_unlink_inode() */
static void dentry_unlink_inode(struct dentry *d)
{
    struct inode *inode = d->d_inode;
    d->d_flags &= ~DCACHE_ENTRY_TYPE;
    d->d_inode = NULL;
    d->d_seq.sequence += 2;
    hlist_unlink(&d->d_u.d_alias);
    if (d->d_op && d->d_op->d_iput) CALLV(d->d_op, d_iput, d, inode);
    else iput(inode);
}

/* __dentry_kill(): without the parent's reference */
static struct dentry *dentry_kill(struct dentry *d)
{
    struct dentry *parent = IS_ROOT(d) ? NULL : d->d_parent;
    if (!list_empty(&d->d_subdirs)) fatal("the dentry %s is freed while it has children", d->d_name.name);
    if (d->d_op && d->d_op->d_prune) CALLV(d->d_op, d_prune, d);
    __d_drop(d);
    list_del_init(&d->d_child);
    if (d->d_inode) dentry_unlink_inode(d);
    if (d->d_op && d->d_op->d_release) CALLV(d->d_op, d_release, d);
    if (d->fs_memory) fault("what the filesystem keeps for the entry %s is never freed", d->d_name.name);
    list_del(&d->d_all);
    queue_rcu(&d->d_u.d_rcu, free_dentry, false);
    return parent;
}

/* dput(), retain_dentry(): an unused hashed dentry stays cached until drop_caches() */
static void dput(struct dentry *d)
{
    while (d) {
        might_sleep();
        if (d->d_count <= 0) fatal("dput() of %s without a reference", d->d_name.name);
        if (d->d_count > 1) { d->d_count--; return; }
        if (!d_unhashed(d) && !((d->d_flags & DCACHE_OP_DELETE) && CALL(d->d_op, d_delete, d)) && !(d->d_flags & DCACHE_DONTCACHE)) {
            d->d_count = 0;
            return;
        }
        d->d_count = 0;
        d = dentry_kill(d);
    }
}

/* __d_lookup(), d_same_name() */
static struct dentry *d_lookup(const struct dentry *parent, const struct qstr *name)
{
    struct dentry *d;
    list_for_each_entry(d, &parent->d_subdirs, d_child) {
        if (d_unhashed(d) || (d->d_flags & DCACHE_DENTRY_CURSOR) || d->d_name.hash != name->hash) continue;
        if (parent->d_flags & DCACHE_OP_COMPARE) {
            if (CALL(parent->d_op, d_compare, d, d->d_name.len, d->d_name.name, name)) continue;
        } else if (d->d_name.len != name->len || memcmp(d->d_name.name, name->name, name->len)) continue;
        return dget(d);
    }
    return NULL;
}

static int hash_name(const struct dentry *dir, struct qstr *q)
{
    q->hash = full_name_hash(dir, q->name, q->len);
    return dir->d_flags & DCACHE_OP_HASH ? CALL(dir->d_op, d_hash, dir, q) : 0;
}

/* d_flags_for_inode() */
static unsigned int d_flags_for_inode(struct inode *inode)
{
    if (!inode) return 0;
    if (S_ISDIR(inode->i_mode)) {
        if (!(inode->i_opflags & IOP_LOOKUP)) {
            if (!inode->i_op->lookup) return DCACHE_AUTODIR_TYPE;
            inode->i_opflags |= IOP_LOOKUP;
        }
        return DCACHE_DIRECTORY_TYPE;
    }
    if (!(inode->i_opflags & IOP_NOFOLLOW)) {
        if (inode->i_op->get_link) return DCACHE_SYMLINK_TYPE;
        inode->i_opflags |= IOP_NOFOLLOW;
    }
    return S_ISREG(inode->i_mode) ? DCACHE_REGULAR_TYPE : DCACHE_SPECIAL_TYPE;
}

static int __vfs_getxattr(struct dentry *, struct inode *, const char *, void *, size_t XFLAGS_ARG);

/* security_d_instantiate(), inode_doinit_with_dentry(): the label is read once, through the xattr handlers */
static void security_d_instantiate(struct dentry *d, struct inode *inode)
{
    char label[128] = "";
    int n;
    if (!inode || IS_PRIVATE(inode) || inode->i_security) return;
    n = __vfs_getxattr(d, inode, XATTR_NAME_SELINUX, label, sizeof(label) - 1 XFLAGS);
    inode->i_security = strdup(n > 0 ? label : "unlabeled");
}

/* __d_instantiate(), d_instantiate(), __d_add(), d_add() */
static void __d_instantiate(struct dentry *d, struct inode *inode)
{
    if (d->d_inode) fatal("the dentry %s gets a second inode", d->d_name.name);
    if (!inode) return;
    hlist_add_head(&d->d_u.d_alias, &inode->i_dentry);
    d->d_seq.sequence += 2;
    d->d_inode = inode;
    d->d_flags = (d->d_flags & ~DCACHE_ENTRY_TYPE) | d_flags_for_inode(inode);
}
static void d_instantiate(struct dentry *d, struct inode *inode) { security_d_instantiate(d, inode); __d_instantiate(d, inode); }
static void d_lookup_done(struct dentry *d) { d->d_flags &= ~DCACHE_PAR_LOOKUP; }
static void __d_add(struct dentry *d, struct inode *inode)
{
    d_lookup_done(d);
    __d_instantiate(d, inode);
    d->hashed = true;
}
static void d_add(struct dentry *d, struct inode *inode) { security_d_instantiate(d, inode); __d_add(d, inode); }

/* behind __d_add() and __d_move() every other task finds the entry, whatever the lookup that made it still has to do: a flow can
 * stop there, at the place "<name> is in the cache" */
static void entry_is_seen(const struct dentry *d)
{
    char place[NAME_MAX + 32];
    snprintf(place, sizeof(place), "%s is in the cache", d->d_name.name);
    point(place);
}

static bool lookup_ended(void *p) { return !d_in_lookup((struct dentry *)p); }

/* d_alloc_parallel(): a second lookup of the same name waits for the first */
static struct dentry *d_alloc_parallel(struct dentry *parent, const struct qstr *name)
{
    struct dentry *d;
retry:
    if ((d = d_lookup(parent, name))) return d;
    list_for_each_entry(d, &parent->d_subdirs, d_child) {
        if (!d_in_lookup(d) || d->d_name.hash != name->hash || d->d_name.len != name->len || memcmp(d->d_name.name, name->name, name->len)) continue;
        dget(d);
        wait_until(lookup_ended, d, "a lookup of the same name");
        if (!d_unhashed(d)) return d;
        dput(d);
        goto retry;
    }
    d = d_alloc(parent->d_sb, parent, name);
    d->d_flags |= DCACHE_PAR_LOOKUP;
    return d;
}

static bool is_subdir(const struct dentry *d, const struct dentry *top)
{
    while (d != top && !IS_ROOT(d)) d = d->d_parent;
    return d == top;
}

/* shrink_dcache_parent(), shrink_dcache_sb(): unused dentries below @top, or of the whole filesystem; the driver's call
 * for a whole filesystem can stop at a place with the name of its s_id, before the first dentry goes */
static void shrink_dcache(struct super_block *sb, struct dentry *top)
{
    struct dentry *d;
again:
    list_for_each_entry(d, &sb->s_dentries, d_all)
        if (!d->d_count && d != top && (!top || is_subdir(d, top))) { dput(dentry_kill(d)); goto again; }
}
#define shrink_dcache_parent(d) shrink_dcache((d)->d_sb, d)
static void shrink_dcache_sb(struct super_block *sb) { point(sb->s_id); shrink_dcache(sb, NULL); }

/* d_prune_aliases(): the names of an inode that nobody uses; the caller has a reference to the inode */
static void d_prune_aliases(struct inode *inode)
{
    struct dentry *d;
    point(inode->i_sb->s_id);
again:
    hlist_for_each_entry(d, &inode->i_dentry, d_u.d_alias) if (!d->d_count) { dput(dentry_kill(d)); goto again; }
}
/* d_mark_dontcache(): the names of an inode, and the inode, go with their last user */
static void d_mark_dontcache(struct inode *inode)
{
    struct dentry *d;
    hlist_for_each_entry(d, &inode->i_dentry, d_u.d_alias) d->d_flags |= DCACHE_DONTCACHE;
    inode->i_state |= I_DONTCACHE;
}

static void detach_mounts(struct dentry *);

/* d_invalidate(): unhashes, drops what is unused below, detaches mounts below */
static void d_invalidate(struct dentry *d)
{
    struct mount *m;
    if (d_unhashed(d)) return;
    d_drop(d);
    if (!d->d_inode) return;
    shrink_dcache_parent(d);
again:
    for (m = all_mounts; m; m = m->next)
        if (m->mnt_mountpoint && is_subdir(m->mnt_mountpoint, d)) { detach_mounts(m->mnt_mountpoint); goto again; }
}

/* d_delete(): a dentry without other users stays as a negative one, else it is unhashed */
static void d_delete(struct dentry *d)
{
    if (d->d_count == 1) dentry_unlink_inode(d);
    else __d_drop(d);
}

/* __d_move(): who holds the d_lock of the entry, or of its folder, keeps folder and name as they are */
static void lock_moved(struct dentry *d, const char *kind) { (void)lock_take(&d->d_lock.lock, kind, false, false, "__d_move"); current->spins++; }
static void __d_move(struct dentry *d, struct dentry *target, bool exchange)
{
    struct dentry *old_parent = d->d_parent, *new_parent = target->d_parent;
    struct qstr old_name;

    if (IS_ROOT(d) || IS_ROOT(target)) fatal("a root is moved");
    lock_moved(new_parent, "dentry->d_lock of a folder");
    if (old_parent != new_parent) lock_moved(old_parent, "dentry->d_lock of a second folder");
    lock_moved(d, "dentry->d_lock of a moved entry");
    lock_moved(target, "dentry->d_lock of its target");
    old_name = d->d_name;
    d_lookup_done(target);
    d->d_seq.sequence += 2;
    target->d_seq.sequence += 2;
    d->d_parent = target->d_parent;
    if (exchange) {
        target->d_parent = old_parent;
        d->d_name = target->d_name;
        target->d_name = old_name;
        list_move(&target->d_child, &target->d_parent->d_subdirs);
        target->hashed = true;
    } else {
        void **old = malloc(sizeof(void *) + sizeof(struct rcu_head));
        *old = (void *)old_name.name;
        queue_rcu((struct rcu_head *)(old + 1), free_name, false);
        d->d_name = target->d_name;
        d->d_name.name = strdup(target->d_name.name);
        target->hashed = false;
        d->d_parent->d_count++;
        old_parent->d_count--;
    }
    list_move(&d->d_child, &d->d_parent->d_subdirs);
    d->hashed = true;
    if (old_parent != new_parent) spin_unlock(&old_parent->d_lock);
    spin_unlock(&new_parent->d_lock);
    spin_unlock(&target->d_lock);
    spin_unlock(&d->d_lock);
}
#define d_move(d, t) __d_move(d, t, false)
#define d_exchange(d, t) __d_move(d, t, true)

/* d_splice_alias(), __d_unalias(): a folder has one dentry; an existing one moves to the new place */
static struct dentry *d_splice_alias(struct inode *inode, struct dentry *d)
{
    struct dentry *alias;

    point("d_splice_alias");
    if (IS_ERR(inode)) return ERR_CAST(inode);
    if (!d_unhashed(d)) fatal("d_splice_alias() on a hashed dentry");
    if (!inode) { __d_add(d, NULL); return NULL; }
    security_d_instantiate(d, inode);
    if (S_ISDIR(inode->i_mode) && inode->i_dentry.first) {
        alias = dget(container_of(inode->i_dentry.first, struct dentry, d_u.d_alias));
        if (is_subdir(d, alias)) {
            dput(alias);
            alias = ERR_PTR(-ELOOP);
        } else if (alias->d_parent == d->d_parent || IS_ROOT(alias)) {
            __d_move(alias, d, false);
        } else if (!mutex_trylock(&d->d_sb->s_vfs_rename_mutex)) {
            dput(alias);
            alias = ERR_PTR(-ESTALE);
        } else {
            struct dentry *old_parent = dget(alias->d_parent);
            struct inode *old_dir = old_parent->d_inode;
            if (inode_trylock_shared(old_dir)) {
                __d_move(alias, d, false);
                inode_unlock_shared(old_dir);
            } else {
                dput(alias);
                alias = ERR_PTR(-ESTALE);
            }
            mutex_unlock(&d->d_sb->s_vfs_rename_mutex);
            dput(old_parent);
        }
        iput(inode);
        if (!IS_ERR(alias)) entry_is_seen(alias);
        return alias;
    }
    __d_add(d, inode);
    entry_is_seen(d);
    return NULL;
}

/* ---- mounts (fs/namespace.c) ---- */
static struct vfsmount *root_mnt;
#define path_equal(a, b) ((a)->mnt == (b)->mnt && (a)->dentry == (b)->dentry)

static void kill_mount(struct mount *);
static struct vfsmount *mntget(struct vfsmount *m) { if (m) real_mount(m)->mnt_count++; return m; }
static void mntput(struct vfsmount *m)
{
    if (!m) return;
    if (real_mount(m)->mnt_count <= 0) fatal("mntput() without a reference");
    if (!--real_mount(m)->mnt_count) kill_mount(real_mount(m));
}
static void path_get(const struct path *p) { mntget(p->mnt); dget(p->dentry); }
static void path_put(const struct path *p) { dput(p->dentry); mntput(p->mnt); }

static struct mount *lookup_mnt(const struct path *p)
{
    struct mount *m = all_mounts;
    while (m && !(m->mnt_mountpoint == p->dentry && &m->mnt_parent->mnt == p->mnt)) m = m->next;
    return m;
}

/* umount_mnt(): the mount leaves the tree; it goes away with its last user */
static void detach_mount(struct mount *m)
{
    struct dentry *at = m->mnt_mountpoint;
    struct mount *parent = m->mnt_parent, *o;
    m->mnt_mountpoint = NULL;
    m->mnt_parent = NULL;
    for (o = all_mounts; o && o->mnt_mountpoint != at; o = o->next) { }
    if (!o) at->d_flags &= ~DCACHE_MOUNTED;
    dput(at);
    mntput(&parent->mnt);
    mntput(&m->mnt);
}
static void detach_mounts(struct dentry *d)
{
    struct mount *m;
again:
    for (m = all_mounts; m; m = m->next) if (m->mnt_mountpoint == d) { detach_mount(m); goto again; }
}

/* mnt_want_write(), sb_start_write(): a second take on one superblock can hang when a freeze waits in between */
static bool sb_thawed(void *sb) { return !((struct super_block *)sb)->s_writers.frozen; }
static bool sb_start_write_as(struct super_block *sb, bool try, const char *who)
{
    char name[48];
    snprintf(name, sizeof(name), "sb_writers of %s", sb->s_id);
    if (try && sb->s_writers.frozen) return false;
    if (!try) { might_sleep_in(who); wait_until(sb_thawed, sb, "a frozen filesystem"); }
    return lock_take(&sb->s_writers.lock, name, true, try, who);
}
#define sb_start_write(sb) ((void)sb_start_write_as(sb, false, __func__))
#define sb_end_write(sb) lock_give(&(sb)->s_writers.lock, true, __func__)
#define file_start_write(f) ((void)(S_ISREG(file_inode(f)->i_mode) && sb_start_write_as(file_inode(f)->i_sb, false, __func__)))
#define file_start_write_trylock(f) (!S_ISREG(file_inode(f)->i_mode) || sb_start_write_as(file_inode(f)->i_sb, true, __func__))
#define file_end_write(f) ((void)(S_ISREG(file_inode(f)->i_mode) && (sb_end_write(file_inode(f)->i_sb), 1)))
static int mnt_want_write(struct vfsmount *m)
{
    sb_start_write(m->mnt_sb);
    if (!(m->mnt_flags & MNT_READONLY) && !sb_rdonly(m->mnt_sb)) return 0;
    sb_end_write(m->mnt_sb);
    return -EROFS;
}
#define mnt_drop_write(m) sb_end_write((m)->mnt_sb)

/* d_path() (fs/d_path.c): built from the end of the buffer */
static char *d_path(const struct path *p, char *buf, int len)
{
    char *s = buf + len, *start;
    struct dentry *d = p->dentry;
    struct mount *m = real_mount(p->mnt);
    bool gone = d_unlinked(d);

    if (d->d_op && d->d_op->d_dname && (!IS_ROOT(d) || d != p->mnt->mnt_root)) return d->d_op->d_dname(d, buf, len);
    if (len < 1) return ERR_PTR(-ENAMETOOLONG);
    *--s = 0;
    if (gone) {
        if (s - buf < 10) return ERR_PTR(-ENAMETOOLONG);
        s -= 10;
        memcpy(s, " (deleted)", 10);
    }
    start = s;
    for (;;) {
        if (d == m->mnt.mnt_root) {
            if (!m->mnt_mountpoint) break;
            d = m->mnt_mountpoint;
            m = m->mnt_parent;
            continue;
        }
        if (IS_ROOT(d)) break;
        if (s - buf < (long)d->d_name.len + 1) return ERR_PTR(-ENAMETOOLONG);
        s -= d->d_name.len;
        memcpy(s, d->d_name.name, d->d_name.len);
        *--s = '/';
        d = d->d_parent;
    }
    if (s != start) return s;
    if (s == buf) return ERR_PTR(-ENAMETOOLONG);
    *--s = '/';
    return s;
}

/* ---- permissions (fs/namei.c) ---- */
/* generic_permission(), acl_permission_check(); uid 0 has every capability */
static int generic_permission(NS_ARG struct inode *inode, int mask)
{
    unsigned int mode = inode->i_mode;
    int want = mask & 7;

    if (uid_eq(current_fsuid(), inode->i_uid)) mode >>= 6;
    else if (gid_eq(current->cred.fsgid, inode->i_gid)) mode >>= 3;
    if (!(want & ~mode)) return 0;
    if (!capable(0)) return -EACCES;
    return S_ISDIR(inode->i_mode) || !(want & MAY_EXEC) || (inode->i_mode & 0111) ? 0 : -EACCES;
}

/* inode_permission() */
static int inode_permission(NS_ARG struct inode *inode, int mask)
{
    if (mask & MAY_WRITE) {
        if (sb_rdonly(inode->i_sb) && (S_ISREG(inode->i_mode) || S_ISDIR(inode->i_mode) || S_ISLNK(inode->i_mode))) return -EROFS;
        if (IS_IMMUTABLE(inode)) return -EPERM;
    }
    if (!(inode->i_opflags & IOP_FASTPERM)) {
        if (inode->i_op->permission) return CALL(inode->i_op, permission, NS_PASS inode, mask);
        inode->i_opflags |= IOP_FASTPERM;
    }
    return generic_permission(NS_PASS inode, mask);
}

/* ---- events (include/linux/fsnotify.h, fs/notify): what an inotify watch on a folder is told about the entries in it ---- */
struct watch { struct inode *dir; char *log; size_t last; struct watch *next; };
static struct watch *all_watches;
#if FROM(6, 14)
static void file_set_fsnotify_mode(struct file *f, fmode_t mode)
{
    f->f_mode &= ~FMODE_FSNOTIFY_MASK;
    f->f_mode |= mode;
}
/* what fsnotify_open_perm_and_set_mode() finds: nobody asks for permission events, or a case sets another value */
static fmode_t perm_watchers = FMODE_NONOTIFY_PERM;
#endif
/* fsnotify_dentry(), __fsnotify_parent(): the parent of the dentry gets the name, also when the name was dropped from the
 * cache. An event like the last one that waits is left out (inotify_merge()) */
static void fsnotify_dentry(struct dentry *d, const char *event)
{
    if (IS_ROOT(d)) return;
    for (struct watch *w = all_watches; w; w = w->next) {
        size_t len = strlen(w->log), more = strlen(event) + d->d_name.len + 5;
        char *one = malloc(more);
        if (w->dir == d->d_parent->d_inode) {
            snprintf(one, more, "%s %.*s%s", event, (int)d->d_name.len, d->d_name.name, S_ISDIR(d->d_inode->i_mode) ? "/" : "");
            if (!len || strcmp(w->log + w->last, one)) {
                w->last = len ? len + 2 : 0;
                w->log = realloc(w->log, len + more + 2);
                sprintf(w->log + len, "%s%s", len ? ", " : "", one);
            }
        }
        free(one);
    }
}
static void fsnotify_file(struct file *f, const char *event)
{
#if FROM(6, 14)
    if (FMODE_FSNOTIFY_NONE(f->f_mode)) return;
#else
    if (f->f_mode & (FMODE_NONOTIFY | FMODE_PATH)) return;
#endif
    fsnotify_dentry(f->f_path.dentry, event);
}
static void fsnotify_open(struct file *f) { fsnotify_file(f, "open"); }
static void fsnotify_access(struct file *f) { fsnotify_file(f, "access"); }
static void fsnotify_modify(struct file *f) { fsnotify_file(f, "modify"); }
static void fsnotify_close(struct file *f) { fsnotify_file(f, f->f_mode & FMODE_WRITE ? "close_write" : "close_nowrite"); }
/* fsnotify_change(): it has the dentry only, no flag of a file counts */
static void fsnotify_change(struct dentry *d, unsigned int valid)
{
    bool both = (valid & (ATTR_ATIME | ATTR_MTIME)) == (ATTR_ATIME | ATTR_MTIME);
    if ((valid & ATTR_SIZE) || (!both && (valid & ATTR_MTIME))) fsnotify_dentry(d, "modify");
    if (!both && (valid & ATTR_ATIME)) fsnotify_dentry(d, "access");
    if (both || (valid & (ATTR_UID | ATTR_GID | ATTR_MODE))) fsnotify_dentry(d, "attrib");
}

/* ---- extended attributes (fs/xattr.c) ---- */
/* xattr_resolve_name() */
static const struct xattr_handler *xattr_resolve_name(struct inode *inode, const char **name)
{
    if (!(inode->i_opflags & IOP_XATTR)) return ERR_PTR(-EOPNOTSUPP);
    for (int i = 0; inode->i_sb->s_xattr[i]; i++) {
        const struct xattr_handler *h = inode->i_sb->s_xattr[i];
        const char *prefix = h->prefix ? h->prefix : h->name;
        size_t n = strlen(prefix);
        if (strncmp(*name, prefix, n)) continue;
        if (!h->prefix && (*name)[n]) continue;
        if (h->prefix && !(*name)[n]) return ERR_PTR(-EINVAL);
        *name += n;
        return h;
    }
    return ERR_PTR(-EOPNOTSUPP);
}
static const char *xattr_full_name(const struct xattr_handler *h, const char *name) { return name - strlen(h->prefix ? h->prefix : h->name); }

static int __vfs_getxattr(struct dentry *d, struct inode *inode, const char *name, void *buf, size_t size XFLAGS_ARG)
{
    const struct xattr_handler *h = xattr_resolve_name(inode, &name);
    if (IS_ERR(h)) return PTR_ERR(h);
    return h->get ? CALL(h, get, h, d, inode, name, buf, size XFLAGS_PASS) : -EOPNOTSUPP;
}

/* vfs_getxattr(): the label comes from the inode, not from the filesystem */
static int vfs_getxattr(struct dentry *d, const char *name, void *buf, size_t size)
{
    struct inode *inode = d->d_inode;
    size_t n;
    if (strcmp(name, XATTR_NAME_SELINUX) || !inode->i_security) return __vfs_getxattr(d, inode, name, buf, size XFLAGS);
    n = strlen(inode->i_security) + 1;
    if (!size) return (int)n;
    if (size < n) return -ERANGE;
    memcpy(buf, inode->i_security, n);
    return (int)n;
}

/* __vfs_setxattr_noperm() and __vfs_removexattr(), without a value */
static int set_xattr(struct dentry *d, const char *name, const void *value, size_t size, int flags)
{
    const char *rest = name;
    struct inode *inode = d->d_inode;
    const struct xattr_handler *h = xattr_resolve_name(inode, &rest);
    int err;
    if (IS_ERR(h)) return PTR_ERR(h);
    if (!h->set) return -EOPNOTSUPP;
    err = CALL(h, set, h, NS d, inode, rest, value, size, flags);
    if (!err && value && !strcmp(name, XATTR_NAME_SELINUX)) {
        free(inode->i_security);
        inode->i_security = strndup(value, size);
    }
    return err;
}

static int vfs_setxattr(NS_ARG struct dentry *d, const char *name, const void *value, size_t size, int flags)
{
    int err;
    inode_lock(d->d_inode);
    if (!(err = IS_IMMUTABLE(d->d_inode) || IS_APPEND(d->d_inode) ? -EPERM : 0) &&
        !(err = strncmp(name, "user.", 5) ? 0 : inode_permission(NS d->d_inode, MAY_WRITE)))
        err = set_xattr(d, name, value ? value : "", size, flags);
    if (!err) fsnotify_dentry(d, "attrib");
    inode_unlock(d->d_inode);
    return err;
}
static int vfs_removexattr(NS_ARG struct dentry *d, const char *name)
{
    int err;
    inode_lock(d->d_inode);
    err = IS_IMMUTABLE(d->d_inode) || IS_APPEND(d->d_inode) ? -EPERM : set_xattr(d, name, NULL, 0, 0);
    if (!err) fsnotify_dentry(d, "attrib");
    inode_unlock(d->d_inode);
    return err;
}

/* ---- attributes (fs/stat.c, fs/attr.c) ---- */
#if FROM(6, 6)
#define FILLATTR_MASK u32 mask,
#define generic_fill(i, s) generic_fillattr(NS STATX_BASIC_STATS, i, s)
#else
#define FILLATTR_MASK
#define generic_fill(i, s) generic_fillattr(NS i, s)
#endif
static void generic_fillattr(NS_ARG FILLATTR_MASK struct inode *inode, struct kstat *stat)
{
    stat->dev = inode->i_sb->s_dev;
    stat->ino = inode->i_ino;
    stat->mode = inode->i_mode;
    stat->nlink = inode->i_nlink;
    stat->uid = inode->i_uid;
    stat->gid = inode->i_gid;
    stat->rdev = inode->i_rdev;
    stat->size = i_size_read(inode);
    stat->atime = inode_get_atime(inode);
    stat->mtime = inode_get_mtime(inode);
    stat->ctime = inode_get_ctime(inode);
    stat->blksize = inode->i_sb->s_blocksize;
    stat->blocks = inode->i_blocks;
}

static int vfs_getattr_nosec(const struct path *path, struct kstat *stat, u32 mask, unsigned int flags)
{
    struct inode *inode = d_backing_inode(path->dentry);
    memset(stat, 0, sizeof(*stat));
    stat->result_mask = STATX_BASIC_STATS;
    stat->attributes_mask = STATX_ATTR_DAX;
    if (inode->i_op->getattr) return CALL(inode->i_op, getattr, NS path, stat, mask, flags);
    generic_fill(inode, stat);
    return 0;
}

/* setattr_prepare() */
static int setattr_prepare(struct inode *inode, struct iattr *attr)
{
    unsigned int valid = attr->ia_valid;
    bool owner = uid_eq(current_fsuid(), inode->i_uid) || capable(0);
    if (valid & ATTR_FORCE) return 0;
    if ((valid & ATTR_UID) && !capable(0) && !(owner && uid_eq(attr->ia_uid, inode->i_uid))) return -EPERM;
    if ((valid & ATTR_GID) && !capable(0) && !(owner && (gid_eq(attr->ia_gid, inode->i_gid) || gid_eq(attr->ia_gid, current->cred.fsgid)))) return -EPERM;
    if ((valid & (ATTR_MODE | ATTR_MTIME_SET | ATTR_ATIME_SET)) && !owner) return -EPERM;
    return 0;
}

static void setattr_copy(struct inode *inode, const struct iattr *attr)
{
    unsigned int valid = attr->ia_valid;
    if (valid & ATTR_UID) inode->i_uid = attr->ia_uid;
    if (valid & ATTR_GID) inode->i_gid = attr->ia_gid;
    if (valid & ATTR_ATIME) inode_set_atime_to_ts(inode, attr->ia_atime);
    if (valid & ATTR_MTIME) inode_set_mtime_to_ts(inode, attr->ia_mtime);
    if (valid & ATTR_CTIME) inode_set_ctime_to_ts(inode, attr->ia_ctime);
    if (valid & ATTR_MODE) inode->i_mode = attr->ia_mode;
}

/* notify_change() */
static int notify_change(NS_ARG struct dentry *d, struct iattr *attr, struct inode **delegated)
{
    struct inode *inode = d->d_inode;
    struct timespec64 now;
    int err;

    WARN_ON(!lock_held(&inode->i_rwsem.lock));
    if ((attr->ia_valid & (ATTR_MODE | ATTR_UID | ATTR_GID)) && (IS_IMMUTABLE(inode) || IS_APPEND(inode))) return -EPERM;
    if ((attr->ia_valid & ATTR_MODE) && S_ISLNK(inode->i_mode)) return -EOPNOTSUPP;
    now = current_time();
    attr->ia_ctime = now;
    if (!(attr->ia_valid & ATTR_ATIME_SET)) attr->ia_atime = now;
    if (!(attr->ia_valid & ATTR_MTIME_SET)) attr->ia_mtime = now;
    if ((attr->ia_valid & (ATTR_KILL_SUID | ATTR_KILL_SGID)) && !(attr->ia_valid & ATTR_MODE) && (inode->i_mode & (S_ISUID | S_ISGID))) {
        attr->ia_valid |= ATTR_MODE;
        attr->ia_mode = inode->i_mode & ~(S_ISUID | (inode->i_mode & 010 ? S_ISGID : 0));
    }
    attr->ia_valid &= ~(ATTR_KILL_SUID | ATTR_KILL_SGID);
    if (!(attr->ia_valid & ~(ATTR_CTIME | ATTR_FILE))) return 0;
    if (inode->i_op->setattr) err = CALL(inode->i_op, setattr, NS d, attr);
    else if (!(err = setattr_prepare(inode, attr))) setattr_copy(inode, attr);
    if (!err) fsnotify_change(d, attr->ia_valid);
    return err;
}

/* ---- files (fs/open.c, fs/file_table.c, fs/read_write.c) ---- */
static struct file *alloc_file(unsigned int flags, const struct cred *cred)
{
    struct file *f = calloc(1, sizeof(*f));
    f->f_count = 1;
    f->f_flags = flags;
    f->f_mode = OPEN_FMODE(flags) | FMODE_LSEEK;
#if FROM(6, 14)
    file_set_fsnotify_mode(f, FMODE_NONOTIFY_PERM);
#endif
    f->cred = *cred;
    f->f_cred = &f->cred;
    f->next_open = open_files;
    open_files = f;
    return f;
}

/* __fput() */
static void close_file(struct file *f)
{
    struct file **p = &open_files;
    if (f->f_mode & FMODE_OPENED) {
        fsnotify_close(f);
        if (f->f_op && f->f_op->release) CALL(f->f_op, release, f->f_inode, f);
        if (f->f_op) module_put(f->f_op->owner);
        path_put(&f->f_path);
    }
    while (*p != f) p = &(*p)->next_open;
    *p = f->next_open;
    free(f);
}

/* fput(): the work is done when the call returns to the program (task_work_add) */
static void fput(struct file *f)
{
    if (f->f_count <= 0) fatal("fput() without a reference");
    if (--f->f_count) return;
    f->next_closing = current->closing;
    current->closing = f;
}
static struct file *get_file(struct file *f) { f->f_count++; return f; }
static void close_files(void)
{
    struct file *f;
    while ((f = current->closing)) { current->closing = f->next_closing; close_file(f); }
}

static struct file_operations empty_fops OPS;

/* do_dentry_open(), f->f_path is set */
static int do_dentry_open(struct file *f, struct inode *inode)
{
    int err;

    path_get(&f->f_path);
    f->f_inode = inode;
    f->f_mapping = inode->i_mapping;
    if (f->f_flags & O_PATH) {
        f->f_mode = FMODE_PATH | FMODE_OPENED;
#if FROM(6, 14)
        file_set_fsnotify_mode(f, FMODE_NONOTIFY);
#endif
        f->f_op = &empty_fops;
        return 0;
    }
    f->f_op = inode->i_fop;
    if (!module_get(f->f_op->owner)) { f->f_op = NULL; path_put(&f->f_path); return -ENODEV; }
#if FROM(6, 14)
    if (!FMODE_FSNOTIFY_NONE(f->f_mode)) file_set_fsnotify_mode(f, perm_watchers);
#endif
    if (f->f_op->open && (err = CALL(f->f_op, open, inode, f))) {
        module_put(f->f_op->owner);
        f->f_op = NULL;
        path_put(&f->f_path);
        return err;
    }
    f->f_mode |= FMODE_OPENED;
    if ((f->f_mode & FMODE_READ) && (f->f_op->read || f->f_op->read_iter)) f->f_mode |= FMODE_CAN_READ;
    if ((f->f_mode & FMODE_WRITE) && f->f_op->write_iter) f->f_mode |= FMODE_CAN_WRITE;
#ifdef FMODE_CAN_ODIRECT
    if (f->f_mapping->a_ops && f->f_mapping->a_ops->direct_IO) f->f_mode |= FMODE_CAN_ODIRECT;
#endif
    f->f_flags &= ~(O_CREAT | O_EXCL | O_NOCTTY | O_TRUNC);
#ifdef FMODE_CAN_ODIRECT
    if ((f->f_flags & O_DIRECT) && !(f->f_mode & FMODE_CAN_ODIRECT)) return -EINVAL;
#else
    if ((f->f_flags & O_DIRECT) && (!f->f_mapping->a_ops || !f->f_mapping->a_ops->direct_IO)) return -EINVAL;
#endif
    if (FROM(6, 6) && !FROM(6, 12)) fsnotify_open(f); /* before, the calls that open do it, afterwards vfs_open() */
    return 0;
}
static int vfs_open(const struct path *path, struct file *f)
{
    int err;
    f->f_path = *path;
    err = do_dentry_open(f, d_backing_inode(path->dentry));
    if (!err && FROM(6, 12)) fsnotify_open(f);
    return err;
}

static struct file *dentry_open(const struct path *path, int flags, const struct cred *cred)
{
    struct file *f = alloc_file(flags, cred);
    int err;
    might_sleep();
    point("dentry_open");
    if (!(err = vfs_open(path, f))) return f;
    fput(f);
    return ERR_PTR(err);
}

#define vfs_setpos(f, o, m) ({ loff_t p_ = (o); if (p_ >= 0 && p_ <= (loff_t)(m)) (f)->f_pos = p_; else p_ = -EINVAL; p_; })
static loff_t vfs_llseek(struct file *f, loff_t offset, int whence)
{
    if (!(f->f_mode & FMODE_LSEEK) || !f->f_op->llseek) return -ESPIPE;
    return CALL(f->f_op, llseek, f, offset, whence);
}
static loff_t generic_file_llseek_size(struct file *f, loff_t offset, int whence, loff_t maxsize, loff_t eof)
{
    switch (whence) {
    case SEEK_END: offset += eof; break;
    case SEEK_CUR: if (!offset) return f->f_pos; offset += f->f_pos; break;
    case SEEK_DATA: if (offset < 0 || offset >= eof) return -ENXIO; break;
    case SEEK_HOLE: if (offset < 0 || offset >= eof) return -ENXIO; offset = eof; break;
    }
    return vfs_setpos(f, offset, maxsize);
}
/* generic_file_llseek(): the size of the page cache's inode */
static loff_t generic_file_llseek(struct file *f, loff_t offset, int whence)
{
    struct inode *inode = f->f_mapping->host;
    return generic_file_llseek_size(f, offset, whence, inode->i_sb->s_maxbytes, i_size_read(inode));
}
static loff_t default_llseek(struct file *f, loff_t offset, int whence)
{
    struct inode *inode = file_inode(f);
    loff_t res = -EINVAL;
    inode_lock(inode);
    if (whence == SEEK_END) offset += i_size_read(inode);
    if (whence == SEEK_CUR) offset += f->f_pos;
    if (offset >= 0) res = f->f_pos = offset;
    inode_unlock(inode);
    return res;
}
static ssize_t generic_read_dir(struct file *f, char *buf, size_t n, loff_t *pos) { return -EISDIR; }
#define is_sync_kiocb(k) ((k)->ki_complete == NULL)
#define iov_iter_count(i) ((i)->count)

static bool dir_emit(struct dir_context *ctx, const char *name, int len, u64 ino, unsigned int type)
{
    return ACTOR_MORE(ctx->actor(ctx, name, len, ctx->pos, ino, type));
}
static bool dir_emit_dots(struct file *f, struct dir_context *ctx)
{
    if (ctx->pos == 0) {
        if (!dir_emit(ctx, ".", 1, file_inode(f)->i_ino, DT_DIR)) return false;
        ctx->pos = 1;
    }
    if (ctx->pos == 1) {
        if (!dir_emit(ctx, "..", 2, d_inode(f->f_path.dentry->d_parent)->i_ino, DT_DIR)) return false;
        ctx->pos = 2;
    }
    return true;
}

/* the page cache of a file is its inode's node: see page_node() in fs.h */
static ssize_t generic_file_read_iter(struct kiocb *, struct iov_iter *);
static ssize_t generic_file_splice_read(struct file *, loff_t *, struct pipe_inode_info *, size_t, unsigned int);
#define filemap_splice_read generic_file_splice_read
static const struct vm_operations_struct generic_file_vm_ops;
static int generic_file_mmap(struct file *f, struct vm_area_struct *vma)
{
    if (!f->f_mapping->a_ops->read_folio) return -ENOEXEC;
    vma->vm_ops = &generic_file_vm_ops;
    return 0;
}
static int generic_file_mmap_prepare(struct vm_area_desc *desc)
{
    if (!desc->file->f_mapping->a_ops->read_folio) return -ENOEXEC;
    desc->vm_ops = &generic_file_vm_ops;
    return 0;
}
#define vm_flags_clear(v, f) ((void)((v)->vm_flags &= ~(f)))
#define fscrypt_get_inode_info(i) ((i)->i_crypt_info)
