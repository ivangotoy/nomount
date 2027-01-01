#ifndef _LINUX_NOMOUNT_H
#define _LINUX_NOMOUNT_H

#include <linux/types.h>
#include <linux/idr.h>
#include <linux/list.h>
#include <linux/hashtable.h>
#include <linux/rcupdate.h>
#include <linux/workqueue.h>
#include <linux/rwsem.h>
#include <linux/atomic.h>
#include <linux/file.h>
#include <linux/mount.h>
#include <linux/magic.h>
#include <linux/exportfs.h>
#include <linux/key-type.h>
#include <linux/highmem.h>
#include <linux/jump_label.h>
#include <linux/random.h>
#include <linux/version.h>
#include <linux/compat.h>
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 18, 0)
#include <linux/fscrypt.h>
#endif

#define NOMOUNT_BASE_VERSION "24"
#ifdef NOMOUNT_COMMIT_COUNT
    #define NOMOUNT_VERSION ""NOMOUNT_BASE_VERSION" ("NOMOUNT_COMMIT_COUNT")"
#else
    #define NOMOUNT_VERSION NOMOUNT_BASE_VERSION
#endif

#define NM_MAGIC_SIG 0x4E4F4D4F554E54ULL /* "NOMOUNT" in hex */
/* atomic_open() before 4.19: one argument more, and finish_no_open() answers 1 */
#if LINUX_VERSION_CODE < KERNEL_VERSION(4, 19, 0)
#define OPENED_ARG , int *opened
#define OPENED_VAL , opened
#define NM_NO_OPEN 1
#else
#define OPENED_ARG
#define OPENED_VAL
#define NM_NO_OPEN 0
#endif
/* from 5.2 on, and in some kernels of Android before that */
#ifndef IS_CASEFOLDED
#define IS_CASEFOLDED(inode) false
#endif

#if LINUX_VERSION_CODE < KERNEL_VERSION(6, 17, 0)
#define __s_d_op s_d_op
#endif

#define NM_FLAG_IS_DIR      (1 << 0)
#define NM_FLAG_VIRTUAL_DIR (1 << 1)
#define NM_FLAG_WHITEOUT    (1 << 2)
#define NM_FLAG_OPAQUE      (1 << 3)

/* flags for cleanup */
#define NM_CLEAR_UIDS  (1 << 0)
#define NM_CLEAR_RULES (1 << 1)
#define NM_CLEAR_EXIT  (1 << 2)

/* node flags */
#define NM_NODE_NATIVE_FILE (1 << 0)
#define NM_NODE_HAS_ANCHOR  (1 << 1)
#define NM_NODE_HAS_OPAQUE (1 << 2)
#define NM_NODE_STOCK_EXISTS (1 << 3)
#define NM_NODE_STOCK_ABSENT (1 << 4)
#define NM_NODE_STOCK_SAME_TYPE (1 << 5)
#define NM_NODE_YIELDS (1 << 6) /* its placeholder is no rule in the hooked stock folder */
#define NM_NODE_SCOPED (1 << 7) /* its placeholder is there only for a uid for which something below shows */

/* logs */
#define nm_debug(fmt, ...) printk(KERN_DEBUG "NoMount: [DEBUG] " fmt, ##__VA_ARGS__)
#define nm_info(fmt, ...) printk(KERN_INFO "NoMount: " fmt, ##__VA_ARGS__)
#define nm_warn(fmt, ...) printk(KERN_WARNING "NoMount: [WARN] " fmt, ##__VA_ARGS__)
#define nm_err(fmt, ...)  printk(KERN_ERR "NoMount: [ERROR] " fmt, ##__VA_ARGS__)

#define NM_NODE_HT_BITS 10
static struct nm_uid_array __rcu *nm_uids = NULL;
static DEFINE_HASHTABLE(nm_nodes_ht, NM_NODE_HT_BITS);
static struct mutex nm_mutex;
static LIST_HEAD(nm_sb_list);
static u64 nm_name_salt;
static struct nm_rule_array *nm_retired_arrays;
static struct nm_node *nm_retired_nodes;
static bool nm_shutdown_released;
static bool nm_pinned;

static void nm_reclaim(struct work_struct *work);
static DECLARE_WORK(nm_reclaim_work, nm_reclaim);

/* * Helpers to dynamically calculate the memory address of the strings / structs */
#define nm_node_name(node) ((node)->path + (node)->path_len - (node)->name_len)

struct nm_dir_ops {
    const struct inode_operations *orig_iop;
    const struct file_operations *orig_fop;
    struct nm_node *node;
    const struct dentry_operations *orig_dops;
    bool sb_pseudo;

    struct inode_operations fake_iop;
    struct file_operations fake_fop;
    struct rcu_head rcu;
};

/* the d_op NoMount gives a real dentry: its original table with nm_d_revalidate, one per table and superblock */
struct nm_fake_dops {
    struct dentry_operations fake;
    struct dentry_operations dropped; /* the same with nm_dname */
    const struct dentry_operations *orig;
    struct nm_fake_dops *next;
};

/* where a mounted filesystem with rules lies: the root of the mount and its path, "" for /; ino: the pointer alone is no
 * proof, the dentry is not held */
struct nm_mount_at {
    struct nm_mount_at *next;
    const struct dentry *root;
    unsigned long ino;
    size_t len;
    char path[];
};

struct nm_sop {
    struct super_operations fake_sop; /* MUST be exactly at offset 0 */
    const struct super_operations *orig_sop;
    const struct xattr_handler **orig_xattr;
    const struct xattr_handler **fake_xattr;
    struct export_operations fake_export_op;
    const struct export_operations *orig_export_op;
    struct super_block *sb;
    struct rcu_head rcu;
    struct list_head list;
    struct nm_fake_dops *fake_dops_list; /* a dentry may hold one until the superblock goes */
    struct nm_mount_at *mounts; /* only added to, under nm_mutex */
};

struct nm_inode_info {
    struct path r_path;
    struct inode *r_inode;
    struct nm_node *node;
    u32 place; /* a subfolder without a rule: path_hash of the folder with the rule above it */
    bool opaque;
    bool backing_child;
    bool direct_ok;
    struct rcu_head rcu;
};

struct nm_child {
    struct nm_node *node;
    u32 hash;
};

struct nm_child_array {
    struct rcu_head rcu;
    int count;
    u16 bucket_slots;
    u64 bloom[2];
    u32 starts[] __aligned(4);
};

struct nm_rule {
    struct path r_path;
    unsigned int target_uid;
    unsigned int uid_end;
    unsigned int deny_start;
    unsigned int deny_end;
    u16 flags;
    u8 d_type;
    struct dentry *dir; /* the folder of the real file, when that has the name of the virtual one: the rule means the name in it */
};

struct nm_rule_array {
    struct nm_rule_array *next;
    int count;
    int uid_count;
    struct nm_rule rules[];
};

struct nm_node {
    struct nm_rule_array __rcu *rules;
    struct nm_child_array __rcu *children;
    struct nm_node *parent;
    struct path pinned_path;
    unsigned long v_ino;
    unsigned long stock_ino;
    int readdir_count;
    u32 path_hash;
    u16 path_len;
    u16 name_len;
    u16 name_hash;
    u16 own_names;      /* path[0..own_names] can lead through a link, what follows is the stock folder's own names */
    u8 flags;
    u8 stock_dtype;
    bool has_dates;
    int needs_proxy_count;
    atomic_t refs;
    typeof(((struct kstat *)0)->mtime) atime, mtime, ctime; /* what stat of the dir shows while it has no backing: see nm_set_node_dates */
    union { struct hlist_node ht_node; struct nm_node *next; struct rcu_head rcu; };
    char path[];
};

struct nm_rule_info {
    u16 flags;
    bool backing_child;
    u32 place;
    struct dentry *dir;
    unsigned long v_ino;
    unsigned long key;
    struct path r_path;
    struct nm_node *node;
};

static inline struct nm_child *nm_entries(struct nm_child_array *arr)
{
    uintptr_t p = (uintptr_t)arr->starts + arr->bucket_slots * sizeof(u32);
    return (struct nm_child *)((p + 7) & ~(uintptr_t)7);
}

static inline u16 nm_child_slots_for(int count)
{
    if (count <= 2)   return 0;
    if (count <= 16)  return 9;
    if (count <= 64)  return 33;
    if (count <= 256) return 129;
    if (count <= 1024) return 257;
    return 513;
}

static inline u32 nm_child_bucket(struct nm_child_array *arr, u32 hash)
{
    return (hash >> 5) & (arr->bucket_slots - 2);
}

#define NM_UID_BLOOM_WORDS 16

struct nm_uid_array {
    struct rcu_head rcu;
    int count;
    u64 bloom_mask[NM_UID_BLOOM_WORDS];
    uid_t uids[];
};

static __always_inline void nm_uid_bloom_set(struct nm_uid_array *arr, uid_t uid)
{
    arr->bloom_mask[(uid >> 6) & (NM_UID_BLOOM_WORDS - 1)] |= 1ULL << (uid & 63);
}
static __always_inline bool nm_uid_bloom_test(struct nm_uid_array *arr, uid_t uid)
{
    return !!(arr->bloom_mask[(uid >> 6) & (NM_UID_BLOOM_WORDS - 1)] & (1ULL << (uid & 63)));
}

/*** Operaction Vectors ***/
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 16, 0)
static const struct file_operations nm_file_fops_mmap_prepare;
#endif
static const struct file_operations nm_file_fops;
static const struct inode_operations nm_file_iops;
static const struct file_operations nm_dir_fops;
static const struct inode_operations nm_dir_iops;
static const struct dentry_operations nm_dops, nm_dropped_dops;

/* inode flags a virtual inode takes from its backing inode (nm_init_prealloc_inode, compared by nm_inode_flags_match) */
#define NM_BACKING_IFLAGS (S_IMMUTABLE | S_SYNC | S_DIRSYNC | S_APPEND | S_VERITY)

/*** forward declarations ***/
extern int vfs_path_lookup(struct dentry *, struct vfsmount *, const char *, unsigned int, struct path *);
static struct dentry *nm_hijacked_lookup(struct inode *dir, struct dentry *dentry, unsigned int flags);
static int nm_hijacked_iterate_dir(struct file *file, struct dir_context *ctx);
static void nm_hijacked_put_super(struct super_block *sb);
static void nm_hijack_dentry_ops(struct inode *dir, struct dentry *dentry, bool injected);
static void nm_unhook_superblock_locked(struct nm_sop *nm_sop);
static void nm_node_put(struct nm_node *node);
static void nm_retire_array_locked(struct nm_rule_array *arr);
static void nm_shutdown_release(void);
static int nm_del_one_rule_locked(const char *path, u16 len, unsigned int uid, unsigned int uid_end, unsigned int deny_start, unsigned int deny_end, bool dir_locked, bool *covered);
static int nm_del_rule_locked(const char *path, u16 len, unsigned int uid, unsigned int uid_end, unsigned int deny_start, unsigned int deny_end);
static void nm_clear_state(int clear_flags);

/* readdir cursors: see nomount_readdir.h; 32-bit callers get 32-bit positions */
#include "nomount_readdir.h"
static inline bool nm_rd_compat(void) {
#ifdef CONFIG_COMPAT
    return in_compat_syscall();
#else
    return false;
#endif
}

static __always_inline u32 nm_child_frag(u32 hash) {
    return (hash >> 16) & 0xFFFF;
}

/* ============================ */
/* NOMOUNT PAYLOAD PROTOCOL     */
/* ============================ */

enum {
    NM_CMD_UNSPEC = 0,
    NM_CMD_GET_VERSION,
    NM_CMD_ADD_RULE,
    NM_CMD_DEL_RULE,
    NM_CMD_ADD_UID,
    NM_CMD_DEL_UID,
    NM_CMD_CLEAR_ALL,
    NM_CMD_CLEAR_RULES,
    NM_CMD_CLEAR_UIDS,
    NM_CMD_GET_LIST,
    NM_CMD_GET_UIDS,
    NM_CMD_BLOCK_ISOLATED_UIDS,
    NM_CMD_GET_ISOLATED_STATE,
};

struct nm_payload {
    u64 magic;
    u32 cmd;
    u32 target_uid;
    int status;
    u32 arg1;
    u32 data_size;
    char buffer[4068];
} __attribute__((packed));

struct nm_key_payload {
    u64 user_addr;
    u32 total_size;
    u32 flags;
} __attribute__((packed));

#define NM_MAX_PAYLOAD (1024U * 1024U)

struct nm_rule_hdr {
    u32 flags;
    u32 uid;
    u32 uid_end;
    u32 deny_start;
    u32 deny_end;
    u16 v_len;
    u16 r_len;
} __attribute__((packed));

struct nm_del_hdr {
    u32 uid;
    u32 uid_end;
    u32 deny_start;
    u32 deny_end;
    u16 v_len;
} __attribute__((packed));

/* * Compat macros * */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 3, 0)
    #define IDMAP_PATH(path) mnt_idmap((path).mnt),
    #define IDMAP_ARG struct mnt_idmap *idmap,
    #define IDMAP_CALL idmap,
#elif LINUX_VERSION_CODE >= KERNEL_VERSION(5, 12, 0)
    #define IDMAP_PATH(path) mnt_user_ns((path).mnt),
    #define IDMAP_ARG struct user_namespace *mnt_userns,
    #define IDMAP_CALL mnt_userns,
#else
    #define IDMAP_PATH(path)/* Nothing */
    #define IDMAP_ARG /* Nothing */
    #define IDMAP_CALL /* Nothing */
#endif

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 1, 0)
    #define NM_ACTOR_RET bool
    #define NM_ACTOR_CONTINUE true
#else
    #define NM_ACTOR_RET int
    #define NM_ACTOR_CONTINUE 0
#endif

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 19, 0)
    #define nm_inode_is_new(inode) (inode_state_read_once(inode) & I_NEW)
#else
    #define nm_inode_is_new(inode) (inode->i_state & I_NEW)
#endif

#if LINUX_VERSION_CODE < KERNEL_VERSION(4, 13, 0)
#define sb_rdonly(sb) ((sb)->s_flags & MS_RDONLY)
#endif

#if LINUX_VERSION_CODE < KERNEL_VERSION(5, 12, 0) && LINUX_VERSION_CODE >= KERNEL_VERSION(5, 2, 0)
    #define FLAGS_ARG , int flags
    #define FLAGS_VAL , flags
#else
    #define FLAGS_ARG /* Nothing */
    #define FLAGS_VAL /* Nothing */
#endif

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 3, 0)
# define nm_inode_permission(inode, mask) inode_permission(&nop_mnt_idmap, inode, mask)
#elif LINUX_VERSION_CODE >= KERNEL_VERSION(5, 12, 0)
# define nm_inode_permission(inode, mask) inode_permission(&init_user_ns, inode, mask)
#else
# define nm_inode_permission(inode, mask) inode_permission(inode, mask)
#endif

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 16, 0)
# define nm_lookup_one_len_unlocked(name, dentry, len) lookup_one_unlocked(&nop_mnt_idmap, &(struct qstr)QSTR_INIT((name), (len)), dentry)
#else
# define nm_lookup_one_len_unlocked lookup_one_len_unlocked
#endif

#ifndef for_each_alias
#define for_each_alias(dentry, inode) \
    hlist_for_each_entry(dentry, &(inode)->i_dentry, d_u.d_alias)
#endif

#if LINUX_VERSION_CODE < KERNEL_VERSION(4, 13, 0)
#define file_write_and_wait_range(file, lstart, lend) \
	filemap_write_and_wait_range((file)->f_mapping, (lstart), (lend))
#endif

#ifndef __no_sanitize_undefined
# define __no_sanitize_undefined
#endif

#ifndef DCACHE_DONTCACHE
# define DCACHE_DONTCACHE 0
#endif

#ifndef S_VERITY
# define S_VERITY 0
#endif
#ifndef IS_ENCRYPTED
# define IS_ENCRYPTED(inode) false
#endif

static inline void nm_sync_inode_size(struct inode *v_inode, struct inode *r_inode)
{
    loff_t size = i_size_read(r_inode);
    if (likely(i_size_read(v_inode) == size))
        return;
#if BITS_PER_LONG == 32 && defined(CONFIG_SMP)
    spin_lock(&v_inode->i_lock);
    size = i_size_read(r_inode);
#endif
    if (i_size_read(v_inode) != size)
        i_size_write(v_inode, size);
#if BITS_PER_LONG == 32 && defined(CONFIG_SMP)
    spin_unlock(&v_inode->i_lock);
#endif
}

/* FIOQSIZE is answered by the VFS from the virtual inode. The fields themselves: inode_get_bytes() is not in the symbol
 * list of android12-5.10 */
static inline void nm_sync_inode_bytes(struct inode *v_inode, struct inode *r_inode)
{
    u64 blocks = READ_ONCE(r_inode->i_blocks);
    unsigned short bytes = READ_ONCE(r_inode->i_bytes);

    if (likely(READ_ONCE(v_inode->i_blocks) == blocks && READ_ONCE(v_inode->i_bytes) == bytes)) return;
    spin_lock(&v_inode->i_lock);
    v_inode->i_blocks = blocks;
    v_inode->i_bytes = bytes;
    spin_unlock(&v_inode->i_lock);
}

static inline void nm_sync_inode_times(struct inode *v_inode, struct inode *r_inode)
{
    if (!r_inode) return;
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 12, 0)
    v_inode->i_atime_sec = r_inode->i_atime_sec;
    v_inode->i_atime_nsec = r_inode->i_atime_nsec;
    v_inode->i_mtime_sec = r_inode->i_mtime_sec;
    v_inode->i_mtime_nsec = r_inode->i_mtime_nsec;
    v_inode->i_ctime_sec = r_inode->i_ctime_sec;
    v_inode->i_ctime_nsec = r_inode->i_ctime_nsec;
#elif LINUX_VERSION_CODE >= KERNEL_VERSION(6, 6, 0)
    v_inode->i_atime = r_inode->i_atime;
    v_inode->i_mtime = r_inode->i_mtime;
    inode_set_ctime_to_ts(v_inode, inode_get_ctime(r_inode));
#else
    v_inode->i_atime = r_inode->i_atime;
    v_inode->i_mtime = r_inode->i_mtime;
    v_inode->i_ctime = r_inode->i_ctime;
#endif
}

static inline int nm_call_iterate(struct file *file, struct dir_context *ctx, const struct file_operations *fop)
{
    if (fop->iterate_shared)
        return fop->iterate_shared(file, ctx);
#if defined(NM_HAS_ITERATE)
    else if (fop->iterate)
        return fop->iterate(file, ctx);
#endif
    return -ENOTDIR;
}

static inline u32 nm_name_hash(const char *name, size_t len) {
    return full_name_hash((const void *)(unsigned long)nm_name_salt, name, len);
}

static inline bool nm_child_bloom_maybe(const struct nm_child_array *arr, const char *name, size_t len, u32 *hash_out)
{
    u32 h = nm_name_hash(name, len);

    *hash_out = h;
    if (!arr || !arr->count || arr->count > 128)
        return true;
    return (arr->bloom[0] >> (h & 63)) & 1 && (arr->bloom[1] >> ((h >> 6) & 63)) & 1;
}

static inline struct dentry *nm_hash_and_lookup(struct dentry *dir, struct qstr *n) {
    n->hash = full_name_hash(dir, n->name, n->len);
    return (unlikely(dir->d_flags & DCACHE_OP_HASH) && dir->d_op->d_hash(dir, n) < 0) ? NULL : d_lookup(dir, n);
}

static inline struct nm_dir_ops *nm_get_nm_iop(const struct inode_operations *iop) {
    if (likely(iop) && iop->lookup == nm_hijacked_lookup)
        return container_of(iop, struct nm_dir_ops, fake_iop);
    return NULL;
}

static inline struct nm_dir_ops *nm_get_nm_fop(const struct file_operations *fop) {
    if (unlikely(!fop)) return NULL;
    if (fop->iterate_shared == nm_hijacked_iterate_dir)
        return container_of(fop, struct nm_dir_ops, fake_fop);
#if defined(NM_HAS_ITERATE)
    if (fop->iterate == nm_hijacked_iterate_dir)
        return container_of(fop, struct nm_dir_ops, fake_fop);
#endif
    return NULL;
}

static inline struct nm_sop *nm_get_nm_sop(const struct super_operations *sop) {
    if (likely(sop) && sop->put_super == nm_hijacked_put_super)
        return container_of(sop, struct nm_sop, fake_sop);
    return NULL;
}

/* the original table behind one that NoMount gave a dentry, NULL when it had none */
static inline const struct dentry_operations *nm_dops_orig(const struct dentry_operations *dop)
{
    if (dop == &nm_dops || dop == &nm_dropped_dops) return NULL;
    return dop->d_dname == nm_dropped_dops.d_dname ? container_of(dop, struct nm_fake_dops, dropped)->orig
                                                   : container_of(dop, struct nm_fake_dops, fake)->orig;
}

/* the dentry's own table where it has a copy: one folder of proc holds entries of several tables (kernel files, pids) */
static inline const struct dentry_operations *nm_get_orig_dops(struct nm_dir_ops *iop, const struct dentry *dentry)
{
    const struct dentry_operations *dop = READ_ONCE(dentry->d_op);

    /* also in a folder without rules: a rename takes the entry there with its table */
    if (dop && dop->d_revalidate == nm_dops.d_revalidate && (dop = nm_dops_orig(dop))) return dop;
    return iop ? smp_load_acquire(&iop->orig_dops) : NULL;
}

static inline int nm_call_orig_revalidate(const struct dentry_operations *dops, struct inode *parent_inode,
                                          const struct qstr *name, struct dentry *dentry, unsigned int flags)
{
    if (!dops || !dops->d_revalidate) return 1;
    /* overlayfs has the check off for an entry without an inode and answers -ECHILD; only the table of the driver put it on */
    if (!READ_ONCE(dentry->d_inode) && dentry->d_sb->s_magic == OVERLAYFS_SUPER_MAGIC) return 1;
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 14, 0)
    return dops->d_revalidate(parent_inode, name, dentry, flags);
#else
    return dops->d_revalidate(dentry, flags);
#endif
}

/* page-cache reads on a virtual file pass the virtual struct file to the backing a_ops: FUSE takes its fuse_file
 * from file->private_data, incfs refuses a file that is not its own; tmpfs and overlayfs mappings have no
 * readpage/read_folio at all */
static bool nm_backing_mapping_unsafe(struct super_block *sb)
{
    switch (sb->s_magic) {
    case 0x65735546: /* FUSE_SUPER_MAGIC, not in every kernel's magic.h */
    case 0x5346434e49ULL & ULONG_MAX: /* INCFS_MAGIC_NUMBER, Android only */
    case TMPFS_MAGIC:
    case OVERLAYFS_SUPER_MAGIC:
        return true;
    default:
        return false;
    }
}

/* the virtual inode kept its own (empty) mapping: there is no page cache to map */
static inline bool nm_own_mapping(struct inode *inode) { return inode->i_mapping == &inode->i_data; }

static inline long nm_call_ioctl(struct file *f, unsigned int cmd, unsigned long arg, bool compat) {
#ifdef CONFIG_COMPAT
    if (compat) {
        if (!f->f_op || !f->f_op->compat_ioctl) return -ENOTTY;
        return f->f_op->compat_ioctl(f, cmd, arg);
    }
#endif
    if (!f->f_op || !f->f_op->unlocked_ioctl) return -ENOTTY;
    return f->f_op->unlocked_ioctl(f, cmd, arg);
}

static inline bool nm_inode_is_virtual(struct inode *inode) {
    return inode->i_op == &nm_file_iops || inode->i_op == &nm_dir_iops;
}

static bool nm_is_our_dops(struct nm_dir_ops *iop, const struct dentry_operations *dop) {
    return dop == &nm_dops || dop == &nm_dropped_dops || (iop && dop && dop->d_revalidate == nm_dops.d_revalidate);
}

static inline umode_t nm_visible_mode(umode_t mode) {
    return mode & ~(S_ISUID | S_ISGID);
}

static inline bool nm_fscrypt_has_encryption_key(const struct inode *inode)
{
#if IS_ENABLED(CONFIG_FS_ENCRYPTION)
 #if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 18, 0)
    return fscrypt_get_inode_info(inode) != NULL;
 #else
    return READ_ONCE(inode->i_crypt_info) != NULL;
 #endif
#else
    return false;
#endif
}

static bool nm_is_direct_fs_supported(struct super_block *sb)
{
    unsigned long m = sb->s_magic;
    return m == EXT4_SUPER_MAGIC || m == F2FS_SUPER_MAGIC || m == SQUASHFS_MAGIC
#if defined(EROFS_SUPER_MAGIC_V1) && BITS_PER_LONG == 64
        || m == EROFS_SUPER_MAGIC_V1
#endif
        || m == RAMFS_MAGIC;
}

/* the folder tells upper and lower case apart. Where the filesystem can fold case (the feature of ext4 and f2fs), the entries of
 * all its folders have d_hash and d_compare, also those of a folder that does not fold */
static inline bool nm_backing_exact_names(struct inode *dir)
{
    unsigned long m = dir->i_sb->s_magic;
    return (m == EXT4_SUPER_MAGIC || m == F2FS_SUPER_MAGIC) && !IS_CASEFOLDED(dir);
}

static bool nm_can_read_direct(struct file *file, struct nm_inode_info *info, struct inode *r_inode)
{
    if (!info->direct_ok || (file->f_flags & (O_ACCMODE | O_DIRECT | O_TRUNC)) != O_RDONLY || (IS_ENCRYPTED(r_inode) && !nm_fscrypt_has_encryption_key(r_inode)))
        return false;
    /* the backing open's large-file check (EOVERFLOW): a direct read would skip it */
    if (!(file->f_flags & O_LARGEFILE) && i_size_read(r_inode) > MAX_NON_LFS) return false;
    /* only an open loads the verity info that ext4/f2fs verify reads with: unopened, pages go unverified into the cache */
#ifdef IS_VERITY
    if (IS_VERITY(r_inode)) return false;
#endif

    return true;
}

static bool nm_is_native_fs_supported(struct super_block *sb)
{
    unsigned long m = sb->s_magic;
    if (m == SQUASHFS_MAGIC
#if defined(EROFS_SUPER_MAGIC_V1) && BITS_PER_LONG == 64
     || m == EROFS_SUPER_MAGIC_V1
#endif
     || ((m == EXT4_SUPER_MAGIC || m == F2FS_SUPER_MAGIC) && sb_rdonly(sb)))
        return true;

    return false;
}

static inline bool nm_is_immutable_fs(struct super_block *sb)
{
    unsigned long m = sb->s_magic;
    return m == SQUASHFS_MAGIC
#if defined(EROFS_SUPER_MAGIC_V1) && BITS_PER_LONG == 64
        || m == EROFS_SUPER_MAGIC_V1
#endif
        ;
}

static bool nm_is_pseudo_fs(struct super_block *sb)
{
    switch (sb->s_magic) {
    case PROC_SUPER_MAGIC:
    case SYSFS_MAGIC:
    case DEVPTS_SUPER_MAGIC:
    case DEBUGFS_MAGIC:
    case TRACEFS_MAGIC:
    case SECURITYFS_MAGIC:
    case CGROUP_SUPER_MAGIC:
#ifdef CGROUP2_SUPER_MAGIC
    case CGROUP2_SUPER_MAGIC:
#endif
    case SELINUX_MAGIC:
    case BPF_FS_MAGIC:
        return true;
    default:
        return false;
    }
}

/* pseudo filesystems that make a dropped entry again from their own tree; on the others it is the only copy of the name */
static bool nm_has_own_tree(struct super_block *sb)
{
    switch (sb->s_magic) {
    case PROC_SUPER_MAGIC:
    case SYSFS_MAGIC:
    case CGROUP_SUPER_MAGIC:
#ifdef CGROUP2_SUPER_MAGIC
    case CGROUP2_SUPER_MAGIC:
#endif
        return true;
    default:
        return false;
    }
}

static bool nm_is_kernfs(struct super_block *sb)
{
    switch (sb->s_magic) {
    case SYSFS_MAGIC:
    case CGROUP_SUPER_MAGIC:
#ifdef CGROUP2_SUPER_MAGIC
    case CGROUP2_SUPER_MAGIC:
#endif
    case TRACEFS_MAGIC:
    case SECURITYFS_MAGIC:
    case BPF_FS_MAGIC:
    case DEBUGFS_MAGIC:
        return true;
    default:
        return false;
    }
}

/* one name has one cache entry: an excluded app and another one that take turns with a path drop each other's. Whoever has
 * the file open would see it as "(deleted)" in /proc: a dropped file gets the table that names it */
static inline void nm_name_dropped(struct dentry *dentry)
{
    const struct dentry_operations *dop;

    if (!d_inode(dentry) || d_is_dir(dentry)) return;
    spin_lock(&dentry->d_lock);
    dop = dentry->d_op;
    if (dop == &nm_dops) WRITE_ONCE(dentry->d_op, &nm_dropped_dops);
    else if (dop && dop->d_revalidate == nm_dops.d_revalidate && !dop->d_dname)
        WRITE_ONCE(dentry->d_op, &container_of(dop, struct nm_fake_dops, fake)->dropped);
    spin_unlock(&dentry->d_lock);
}

static inline int nm_drop_dentry(struct dentry *dentry, unsigned int flags)
{
    if (flags & LOOKUP_RCU) return -ECHILD;
    d_drop(dentry);
    nm_name_dropped(dentry);
    return 0;
}

/* RCU read lock scope guard */
static __always_inline void __nm_rcu_unlock(int *g) { (void)g; rcu_read_unlock(); }
#define rcu_guard() rcu_read_lock(); int __attribute__((cleanup(__nm_rcu_unlock), unused)) __UNIQUE_ID(rcug)

#endif /* _LINUX_NOMOUNT_H */
