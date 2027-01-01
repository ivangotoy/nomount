#include <linux/init.h>
#include <linux/fs.h>
#include <linux/file.h>
#include <linux/namei.h>
#include <linux/cred.h>
#include <linux/xattr.h>
#include <linux/falloc.h>
#include <linux/module.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>
#include <asm/ioctls.h>
#include <linux/sched/signal.h>
#include "nomount.h"

/*** Helpers ***/

/** UID gating **/
static bool nm_block_isolated_uids = false;
static struct static_key_false nm_uid_check_key; /* zero is false; the macro does not build with GCC 4.9 */

static __always_inline bool nm_uid_check_live(void)
{
    return static_branch_unlikely(&nm_uid_check_key);
}

static inline void nm_uid_check_arm(void)
{
    if (!nm_uid_check_live()) static_branch_enable(&nm_uid_check_key);
}

static inline bool nm_uid_gate_needed(void)
{
    return READ_ONCE(nm_block_isolated_uids) || rcu_access_pointer(nm_uids);
}

static inline void nm_uid_check_disarm(void)
{
    if (nm_uid_check_live() && !nm_uid_gate_needed()) static_branch_disable(&nm_uid_check_key);
}

static __always_inline bool nm_is_isolated_uid_blocked(uid_t target_uid)
{
    if (unlikely(READ_ONCE(nm_block_isolated_uids))) {
        uid_t app_id = target_uid % 100000U;
        return app_id >= 90000U && app_id <= 99999U;
    }
    return false;
}

static __always_inline bool nm_is_uid_blocked_rcu(uid_t target_uid)
{
    struct nm_uid_array *arr;

    if (likely(!nm_uid_check_live())) return false;
    if (nm_is_isolated_uid_blocked(target_uid)) return true;

    if (!(arr = rcu_dereference(nm_uids))) return false;
    if (nm_uid_bloom_test(arr, target_uid)) {
        for (int i = 0; i < arr->count; i++) {
            if (arr->uids[i] == target_uid)
                return true;
        }
    }
    return false;
}

static __always_inline bool nm_is_uid_blocked(uid_t target_uid)
{
    bool blocked;

    if (likely(!nm_uid_check_live())) return false;

    rcu_guard();
    blocked = nm_is_uid_blocked_rcu(target_uid);
    return blocked;
}

/** Node and rule lookup **/
static __always_inline bool nm_child_matches(struct nm_node *node, const char *name, size_t len)
{
    if (unlikely(node->name_len != len)) return false;
    const char *child_name = nm_node_name(node);
    return child_name[0] == name[0] && child_name[len - 1] == name[len - 1] && !memcmp(child_name, name, len);
}

static bool nm_rules_overlap(const struct nm_rule *a, const struct nm_rule *b)
{
    unsigned int lo = max(a->target_uid, b->target_uid), hi = min(a->uid_end, b->uid_end);
    if (lo > hi) return false;
    if (a->deny_start > b->deny_start) swap(a, b);
    if (a->deny_start && a->deny_start <= lo && lo <= a->deny_end) {
        if (a->deny_end >= hi) return false;
        lo = a->deny_end + 1;
    }
    return !(b->deny_start && b->deny_start <= lo && b->deny_end >= hi);
}

/* the node whose rules one task leaves out while it looks for the stock folder; written under nm_mutex */
static struct nm_node *nm_ask_node;
static const void *nm_ask_task;
static __always_inline bool nm_asked(const struct nm_node *node)
{
    return unlikely(READ_ONCE(nm_ask_node) == node) && READ_ONCE(nm_ask_task) == current;
}

static struct nm_rule *nm_select_any(struct nm_node *node, unsigned int uid)
{
    struct nm_rule_array *arr = rcu_dereference_check(node->rules, lockdep_is_held(&nm_mutex));
    struct nm_rule *fallback = NULL;
    if (!arr || nm_asked(node)) return NULL;
    if (!arr->uid_count) return arr->rules;

    struct nm_rule *r = arr->rules, *end = r + arr->count;
    if (arr->uid_count != arr->count) fallback = r++;
    while (r < end) {
        if (r->target_uid > uid) break;
        if (uid <= r->uid_end) {
            if (r->deny_start && uid >= r->deny_start && uid <= r->deny_end) { r++; continue; }
            return r;
        }
        r++;
    }
    return fallback;
}

static bool nm_shows_for(struct nm_node *node, unsigned int uid, int depth)
{
    struct nm_child_array *ch = rcu_dereference_check(node->children, lockdep_is_held(&nm_mutex));
    if (depth >= 8) return true;
    for (int i = 0; ch && i < ch->count; i++) {
        struct nm_node *child = nm_entries(ch)[i].node;
        struct nm_rule *r = nm_select_any(child, uid);
        if (!r || (r->flags & NM_FLAG_WHITEOUT)) continue;
        if (!(r->flags & NM_FLAG_VIRTUAL_DIR) || nm_shows_for(child, uid, depth + 1)) return true;
    }
    return false;
}

static struct nm_rule *nm_select_rule(struct nm_node *node, unsigned int uid)
{
    struct nm_rule *r = nm_select_any(node, uid);
    struct nm_rule_array *arr;
    if (likely(!r || !(READ_ONCE(node->flags) & NM_NODE_SCOPED) || !(r->flags & NM_FLAG_VIRTUAL_DIR)) || nm_shows_for(node, uid, 0)) return r;
    arr = rcu_dereference_check(node->rules, lockdep_is_held(&nm_mutex));
    return arr && arr->uid_count != arr->count && !(arr->rules[0].flags & NM_FLAG_VIRTUAL_DIR) ? arr->rules : NULL;
}

/* the same for a name in the hooked stock folder: a placeholder that yields is no rule there, a rule for everybody beside it is */
static struct nm_rule *nm_select_in(struct nm_node *node, unsigned int uid, bool stock)
{
    struct nm_rule *r = nm_select_rule(node, uid);
    struct nm_rule_array *arr;
    if (likely(!r || !stock || !(r->flags & NM_FLAG_VIRTUAL_DIR) || !(READ_ONCE(node->flags) & NM_NODE_YIELDS))) return r;
    arr = rcu_dereference_check(node->rules, lockdep_is_held(&nm_mutex));
    return arr && arr->uid_count != arr->count && !(arr->rules[0].flags & NM_FLAG_VIRTUAL_DIR) ? arr->rules : NULL;
}

static struct nm_node *nm_find_child_h(struct nm_node *parent, const char *name, size_t len, u32 hash)
{
    struct nm_child_array *children;
    struct nm_child *entries;
    u32 bucket, i;

    if (!parent || !(children = rcu_dereference_check(parent->children, lockdep_is_held(&nm_mutex))))
        return NULL;
    entries = nm_entries(children);
    if (!children->bucket_slots) {
        for (i = 0; i < children->count; i++)
            if (nm_child_matches(entries[i].node, name, len))
                return entries[i].node;
        return NULL;
    }
    bucket = nm_child_bucket(children, hash);
    for (i = children->starts[bucket]; i < children->starts[bucket + 1]; i++)
        if (entries[i].hash == hash && nm_child_matches(entries[i].node, name, len))
            return entries[i].node;
    return NULL;
}

static struct nm_node *nm_find_child(struct nm_node *parent, const char *name, size_t len)
{
    return nm_find_child_h(parent, name, len, nm_name_hash(name, len));
}

static struct nm_node *nm_child_lookup(struct nm_node *parent, const char *name, size_t len)
{
    struct nm_child_array *arr;
    u32 hash = 0;

    if (!parent)
        return NULL;
    arr = rcu_dereference(parent->children);
    if (!arr || !nm_child_bloom_maybe(arr, name, len, &hash))
        return NULL;
    return nm_find_child_h(parent, name, len, hash);
}

/* a case-insensitive folder: the cache of the kernel has one entry for all spellings of a name, so a rule holds for all of
 * them. Compared as d_same_name() does it; the filesystem reads only the folder and the superblock of the entry */
static struct nm_node *nm_find_child_folded(struct nm_node *parent, struct dentry *dir, const char *name, size_t len)
{
    struct nm_child_array *children = rcu_dereference_check(parent->children, lockdep_is_held(&nm_mutex));
    struct dentry probe = { .d_parent = dir, .d_sb = dir->d_sb };
    const struct qstr wanted = QSTR_INIT(name, len);
    u32 i;

    if (!children || !(READ_ONCE(dir->d_flags) & DCACHE_OP_COMPARE)) return NULL;
    for (i = 0; i < children->count; i++) {
        struct nm_node *node = nm_entries(children)[i].node;
        if (!dir->d_op->d_compare(&probe, node->name_len, nm_node_name(node), &wanted)) return node;
    }
    return NULL;
}

/* the child for a name in the stock folder dir (inode) */
static __always_inline struct nm_node *nm_child_in(struct nm_node *parent, const struct inode *inode, struct dentry *dir,
                                                   const char *name, size_t len)
{
    struct nm_node *node = nm_child_lookup(parent, name, len);
    if (unlikely(!node && parent && dir && IS_CASEFOLDED(inode))) node = nm_find_child_folded(parent, dir, name, len);
    return node;
}

static bool nm_resolve_rule_from_node(struct nm_node *node, uid_t fsuid, struct nm_rule_info *out, bool stock)
{
    struct nm_rule *rule = nm_select_in(node, fsuid, stock);
    if (!rule) return false;

    out->flags = rule->flags;
    out->dir = rule->dir ? dget(rule->dir) : NULL;
    out->v_ino = node->v_ino;
    out->r_path = rule->r_path;
    out->key = (unsigned long)node;
    out->node = (rule->flags & NM_FLAG_WHITEOUT) ? NULL : node;
    if (out->node) atomic_inc(&out->node->refs);
    if (out->r_path.dentry) path_get(&out->r_path);
    return true;
}

/** Inode initialization **/
#ifndef FMODE_CAN_ODIRECT
/* only tested by an O_DIRECT open, never called: a file with its own mapping forwards reads and writes to its backing file */
static ssize_t nm_direct_IO(struct kiocb *iocb, struct iov_iter *iter) { return -EINVAL; }
static const struct address_space_operations nm_odirect_aops = { .direct_IO = nm_direct_IO };
#endif

static void nm_init_prealloc_inode(struct inode *inode, struct nm_inode_info *info, unsigned long v_ino)
{
    struct inode *r_inode = info->r_path.dentry ? d_backing_inode(info->r_path.dentry) : NULL;

    if (r_inode) {
        inode->i_mode = nm_visible_mode(r_inode->i_mode);
        inode->i_size = i_size_read(r_inode);
        inode->i_blocks = r_inode->i_blocks;
        inode->i_bytes = r_inode->i_bytes;
        inode->i_uid = r_inode->i_uid;
        inode->i_gid = r_inode->i_gid;
        inode->i_rdev = r_inode->i_rdev;
        if (S_ISLNK(r_inode->i_mode)) inode->i_link = r_inode->i_link;
        set_nlink(inode, S_ISDIR(r_inode->i_mode) ? 2 : 1);
        nm_sync_inode_times(inode, r_inode);
        if (!nm_backing_mapping_unsafe(r_inode->i_sb)) inode->i_mapping = r_inode->i_mapping;
#ifndef FMODE_CAN_ODIRECT
        /* an O_DIRECT open checks the virtual file's a_ops: its own mapping answers as the backing's does */
        else if (S_ISREG(r_inode->i_mode) && r_inode->i_mapping->a_ops && r_inode->i_mapping->a_ops->direct_IO)
            inode->i_data.a_ops = &nm_odirect_aops;
#endif
        inode->i_generation = r_inode->i_generation;
        inode->i_op = (!S_ISDIR(r_inode->i_mode)) ? &nm_file_iops : &nm_dir_iops;
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 16, 0)
        inode->i_fop = S_ISDIR(r_inode->i_mode) ? &nm_dir_fops : ((r_inode->i_fop && r_inode->i_fop->mmap_prepare) ? &nm_file_fops_mmap_prepare : &nm_file_fops);
#else
        inode->i_fop = S_ISDIR(r_inode->i_mode) ? &nm_dir_fops : &nm_file_fops;
#endif
        inode->i_flags |= (r_inode->i_flags & NM_BACKING_IFLAGS);
        info->direct_ok = S_ISREG(inode->i_mode) && inode->i_sb->s_magic != OVERLAYFS_SUPER_MAGIC && nm_is_direct_fs_supported(r_inode->i_sb);
    } else {
        info->direct_ok = false;
        inode->i_mode = (S_IFDIR | 0755);
        inode->i_size = 4096;
        inode->i_blocks = 8;
        inode->i_uid = GLOBAL_ROOT_UID;
        inode->i_gid = GLOBAL_ROOT_GID;
        set_nlink(inode, 2);
        inode->i_op = &nm_dir_iops;
        inode->i_fop = &nm_dir_fops;
        inode->i_flags |= S_PRIVATE;
    }

    info->r_inode = r_inode;
    inode->i_ino = v_ino;
    inode->i_private = info;
    inode->i_flags |= S_NOATIME | S_NOCMTIME;
    if (!S_ISLNK(inode->i_mode)) inode->i_opflags |= IOP_NOFOLLOW;
}

/** Backing inode check helpers **/
static bool nm_backing_gone(struct dentry *d)
{
    struct inode *inode = READ_ONCE(d->d_inode);
    return !inode || inode->i_nlink == 0;
}

/** Backing name validation **/
static __always_inline bool nm_backing_name_matches(struct dentry *dentry, struct dentry *parent, const struct qstr *name, unsigned int *hash)
{
    const char *wanted;
    unsigned int len, seq;
    bool valid;

    rcu_read_lock();
    wanted = READ_ONCE(name->name);
    len = READ_ONCE(name->len);
    seq = raw_seqcount_begin(&dentry->d_seq);
    valid = READ_ONCE(dentry->d_parent) == parent && !d_unlinked(dentry) &&
            READ_ONCE(dentry->d_name.len) == len && !memcmp(READ_ONCE(dentry->d_name.name), wanted, len);
    *hash = READ_ONCE(dentry->d_name.hash);
    if (read_seqcount_retry(&dentry->d_seq, seq)) valid = false;
    rcu_read_unlock();
    return valid;
}

/** Inode attribute helpers **/
/* the flags a virtual inode copies at creation: a chattr of the backing afterwards (an immutable flag removed, say)
 * makes the binding stale, so the next lookup builds a virtual inode with the backing's current flags */
static __always_inline bool nm_inode_flags_match(struct inode *inode, struct inode *r_inode)
{
    return !((READ_ONCE(inode->i_flags) ^ READ_ONCE(r_inode->i_flags)) & NM_BACKING_IFLAGS);
}

static bool nm_inode_matches_attrs(struct inode *inode, struct inode *r_inode)
{
    return !r_inode || nm_inode_is_new(inode) || (inode->i_mode == nm_visible_mode(r_inode->i_mode) && uid_eq(inode->i_uid, r_inode->i_uid) && gid_eq(inode->i_gid, r_inode->i_gid) && nm_inode_flags_match(inode, r_inode));
}

static bool nm_inode_matches_binding(struct inode *inode, const struct path *path, const void *node, bool opaque)
{
    struct nm_inode_info *info = READ_ONCE(inode->i_private);

    if (!info || info->node != node || !path_equal(&info->r_path, path) || (node && info->opaque != opaque))
        return false;
    return nm_inode_matches_attrs(inode, info->r_inode);
}

/* the folder of an entry, held, and a copy of its name (the caller frees it), as they belong together: whoever moves the
 * entry meanwhile frees both */
static struct dentry *nm_hold_place(struct dentry *dentry, struct qstr *name)
{
    u32 room = READ_ONCE(dentry->d_name.len) + 1;
    struct dentry *parent;
    char *copy;
    bool same;

    while ((copy = kmalloc(room, GFP_KERNEL))) {
        parent = dget_parent(dentry);
        spin_lock(&dentry->d_lock);
        *name = dentry->d_name;
        same = dentry->d_parent == parent && name->len < room;
        if (same) memcpy(copy, name->name, name->len + 1);
        spin_unlock(&dentry->d_lock);
        if (same) {
            name->name = copy;
            return parent;
        }
        dput(parent);
        kfree(copy);
        room = name->len + 1;
    }
    return ERR_PTR(-ENOMEM);
}

/* what has the name now in the folder dir; without dir, the name that the real file dentry has or had in its own folder */
static struct dentry *nm_lookup_backing(struct dentry *dentry, struct dentry *dir, const char *name, u16 len, umode_t mode)
{
    struct qstr own = { .name = NULL };
    struct dentry *parent = dir ? dget(dir) : nm_hold_place(dentry, &own), *new;
    struct inode *inode;

    if (IS_ERR(parent)) return parent;
    if (!dir) {
        name = own.name;
        len = own.len;
    }

    new = d_backing_inode(parent) ? nm_lookup_one_len_unlocked(name, parent, len) : ERR_PTR(-ENOENT);
    dput(parent);
    kfree(own.name);
    if (IS_ERR(new)) return new;

    inode = d_backing_inode(new);
    if (!d_is_positive(new) || new->d_sb != dentry->d_sb || !inode || nm_inode_is_virtual(inode)
        || d_mountpoint(new) || ((inode->i_mode ^ mode) & S_IFMT)) {
        dput(new);
        return ERR_PTR(-ENOENT);
    }
    return new;
}

/* an editor saves by renaming the file to a backup and writing a new one: the rule means the name, not the old file */
static __always_inline bool nm_has_name(struct dentry *dentry, struct dentry *dir, const char *name, size_t len)
{
    unsigned int hash;
    return nm_backing_name_matches(dentry, dir, &(struct qstr)QSTR_INIT(name, len), &hash);
}

/* renamed: the file is not the one with the name of the rule now, it matches as long as there is no such file */
static bool nm_binding_matches_rule(struct inode *inode, const struct nm_rule *rule, struct nm_node *node, bool *renamed)
{
    struct nm_inode_info *info = READ_ONCE(inode->i_private);
    struct dentry *d, *rd;
    struct inode *r_inode;

    if (unlikely(!info || info->backing_child || inode->i_op != &nm_file_iops || info->opaque))
        return false;
    if (unlikely(!(r_inode = READ_ONCE(info->r_inode)) || !r_inode->i_nlink || !(d = READ_ONCE(info->r_path.dentry))))
        return false;
    bool named = rule->dir && nm_has_name(d, rule->dir, nm_node_name(node), node->name_len);
    *renamed = rule->dir && !named;
    if (likely(named || d == READ_ONCE(rule->r_path.dentry))) {
        if (likely(nm_inode_matches_attrs(inode, r_inode))) return true;
        if (!nm_inode_flags_match(inode, r_inode)) return false;
        /* a chmod or chown of the backing goes into the inode in use: a new one would take a
         * mount off the name */
        WRITE_ONCE(inode->i_mode, nm_visible_mode(r_inode->i_mode));
        inode->i_uid = r_inode->i_uid;
        inode->i_gid = r_inode->i_gid;
        return true;
    }
    if (unlikely(!(rd = READ_ONCE(rule->r_path.dentry)) || d->d_parent != rd->d_parent ||
              d->d_name.len != rd->d_name.len || memcmp(d->d_name.name, rd->d_name.name, rd->d_name.len)))
        return false;
    return nm_inode_matches_attrs(inode, r_inode);
}

/** RCU node/inode lifecycle **/
static atomic_t nm_node_rcu_pending = ATOMIC_INIT(0);

static void nm_node_rcu_free(struct rcu_head *head)
{
    struct nm_node *node = container_of(head, struct nm_node, rcu);
    kfree(rcu_dereference_raw(node->children));
    nm_node_put(node->parent);
    kfree(node);
    atomic_dec(&nm_node_rcu_pending);
}

static void nm_node_put(struct nm_node *node)
{
    if (node && atomic_dec_and_test(&node->refs)) {
        atomic_inc(&nm_node_rcu_pending);
        call_rcu(&node->rcu, nm_node_rcu_free);
    }
}

static inline void nm_destroy_virtual_inode(struct inode *inode)
{
    struct nm_inode_info *info = READ_ONCE(inode->i_private);
    if (!info) return;

    WRITE_ONCE(inode->i_private, NULL);
    nm_node_put(info->node);
    if (info->r_path.dentry) path_put(&info->r_path);
    kfree_rcu(info, rcu);
}

static inline struct nm_dir_ops *nm_get_dir_ops(struct inode *inode)
{
    struct nm_dir_ops *ops = nm_get_nm_iop(smp_load_acquire(&inode->i_op));
    return ops ? ops : nm_get_nm_fop(smp_load_acquire(&inode->i_fop));
}

static inline void nm_destroy_hijacked_inode(struct inode *inode)
{
    struct nm_dir_ops *ops = nm_get_dir_ops(inode);
    struct nm_node *node;

    if (!ops || !(node = xchg(&ops->node, NULL))) return;

    if (inode->i_op == &ops->fake_iop) smp_store_release(&inode->i_op, ops->orig_iop);
    if (inode->i_fop == &ops->fake_fop) smp_store_release(&inode->i_fop, ops->orig_fop);
    nm_node_put(node);
    kfree_rcu(ops, rcu);
}

/** Dentry revalidation **/
static __always_inline int nm_revalidate_backing_child(struct inode *parent_inode, struct inode *inode,
                                       const struct qstr *name, struct dentry *dentry,
                                       struct nm_inode_info *info, unsigned int flags)
{
    struct nm_inode_info *pinfo = READ_ONCE(parent_inode->i_private);
    struct inode *b_dir = pinfo ? pinfo->r_inode : NULL;
    struct dentry *backing_parent, *pinned, *backing;
    int mask = MAY_EXEC, ret;
    unsigned int hash;
    bool valid;

    if (!b_dir) return nm_drop_dentry(dentry, flags);
    backing_parent = pinfo->r_path.dentry;
    if ((READ_ONCE(backing_parent->d_flags) & (DCACHE_OP_HASH | DCACHE_OP_COMPARE)) &&
        !nm_backing_exact_names(b_dir))
        goto slow_lookup;

    if (flags & LOOKUP_RCU) mask |= MAY_NOT_BLOCK;
    if ((ret = nm_inode_permission(b_dir, mask))) return (flags & LOOKUP_RCU) ? -ECHILD : ret;

    if (!(pinned = READ_ONCE(info->r_path.dentry)) || !nm_backing_name_matches(pinned, backing_parent, name, &hash))
        goto slow_lookup;

    ret = 1;
    if (unlikely(READ_ONCE(pinned->d_flags) & DCACHE_OP_REVALIDATE)) {
        const struct dentry_operations *dops = READ_ONCE(pinned->d_op);

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 14, 0)
        ret = nm_call_orig_revalidate(dops, b_dir,
            &(struct qstr){ .name = name->name, .len = name->len, .hash = hash },
            pinned, flags & LOOKUP_RCU);
#else
        ret = nm_call_orig_revalidate(dops, b_dir, name, pinned, flags & LOOKUP_RCU);
#endif
    }
    if (ret > 0) {
        if (pinned != READ_ONCE(info->r_path.dentry)) goto slow_lookup;
        valid = d_is_positive(pinned) && nm_inode_matches_attrs(inode, info->r_inode);
        return valid ? 1 : nm_drop_dentry(dentry, flags);
    }
    if (flags & LOOKUP_RCU) return -ECHILD;
    if (ret < 0) return ret;
    d_invalidate(pinned);

slow_lookup:
    if (flags & LOOKUP_RCU) return -ECHILD;
    backing = nm_lookup_one_len_unlocked(name->name, backing_parent, name->len);
    if (IS_ERR(backing)) return PTR_ERR(backing);
    valid = backing == READ_ONCE(info->r_path.dentry) && d_is_positive(backing) && nm_inode_matches_attrs(inode, info->r_inode);
    dput(backing);
    return valid ? 1 : nm_drop_dentry(dentry, flags);
}

static int nm_d_revalidate_common(struct inode *parent_inode, const struct qstr *name, struct dentry *dentry, unsigned int flags)
{
    struct nm_node *parent_node = NULL;
    struct inode *inode = READ_ONCE(dentry->d_inode);
    struct nm_dir_ops *iop = NULL;
    struct nm_rule *rule = NULL;
    bool has_rule = false, whiteout = false, match_rule = false, uid_blocked = false, renamed = false;
    struct dentry *rule_dir = NULL;
    uid_t fsuid;

    if (unlikely(!parent_inode)) return 1;

    rcu_read_lock();
    const struct inode_operations *parent_iop = rcu_dereference(parent_inode->i_op);
    if (parent_iop == &nm_dir_iops) {
        struct nm_inode_info *pinfo = rcu_dereference(parent_inode->i_private);
        parent_node = pinfo ? pinfo->node : NULL;
    } else if ((iop = nm_get_nm_iop(parent_iop))) {
        parent_node = rcu_dereference(iop->node);
    }

    struct nm_inode_info *bound = inode && nm_inode_is_virtual(inode) ? rcu_dereference(inode->i_private) : NULL;
    if (unlikely(!bound && (!parent_node || !rcu_access_pointer(parent_node->children)))) {
        rcu_read_unlock();
        return nm_call_orig_revalidate(nm_get_orig_dops(iop, dentry), parent_inode, name, dentry, flags);
    }

    struct nm_node *node = bound ? bound->node : NULL;
    if (!node || READ_ONCE(node->parent) != parent_node || !nm_child_matches(node, name->name, name->len) || !rcu_access_pointer(node->rules))
        node = (parent_node && rcu_access_pointer(parent_node->children)) ? nm_child_in(parent_node, parent_inode, READ_ONCE(dentry->d_parent), name->name, name->len) : NULL;
    if (node) {
        struct nm_rule_array *arr = rcu_dereference(node->rules);
        if (likely(!nm_uid_check_live()) && arr && !arr->uid_count && !(READ_ONCE(node->flags) & (NM_NODE_SCOPED | NM_NODE_YIELDS)) && !nm_asked(node)) rule = arr->rules;
        else if (!(uid_blocked = nm_is_uid_blocked_rcu((fsuid = current_fsuid().val)))) rule = nm_select_in(node, fsuid, parent_iop != &nm_dir_iops);
        if (rule) {
            has_rule = true;
            if (rule->flags & NM_FLAG_WHITEOUT) whiteout = true;
            else if (inode && nm_inode_is_virtual(inode)) {
                if (rule->flags & NM_FLAG_IS_DIR)
                    match_rule = nm_inode_matches_binding(inode, &rule->r_path, node, rule->flags & NM_FLAG_OPAQUE) &&
                                 (!rule->r_path.dentry || !nm_backing_gone(rule->r_path.dentry));
                else {
                    match_rule = nm_binding_matches_rule(inode, rule, node, &renamed);
                    if (unlikely(renamed && match_rule) && !(flags & (LOOKUP_RCU | LOOKUP_RENAME_TARGET))) rule_dir = dget(rule->dir);
                }
            }
        }
    }
    rcu_read_unlock();

    /* nothing is renamed onto a file of the driver by whom its rule is for, nor in a folder of the driver. Who is left out
     * gets the stock file below */
    if (unlikely((flags & LOOKUP_RENAME_TARGET) && bound) && (has_rule || parent_iop == &nm_dir_iops))
        return (flags & LOOKUP_RCU) ? -ECHILD : -EPERM;

    if (unlikely(renamed && match_rule)) {
        if (flags & LOOKUP_RCU) return -ECHILD;
        struct dentry *now = nm_lookup_backing(bound->r_path.dentry, rule_dir, nm_node_name(bound->node), bound->node->name_len, inode->i_mode);
        dput(rule_dir);
        if (!IS_ERR(now)) {
            match_rule = now == bound->r_path.dentry;
            dput(now);
        }
    }
    if ((whiteout && !inode) || match_rule) return 1;
    if (inode && nm_inode_is_virtual(inode)) {
        if (!has_rule && bound && bound->backing_child)
            return nm_revalidate_backing_child(parent_inode, inode, name, dentry, bound, flags);
        return nm_drop_dentry(dentry, flags);
    }

    /* a file mounted on a name of sysfs or cgroup stays: a dropped entry would take the mount from everybody */
    if (has_rule && !(d_mountpoint(dentry) && !d_is_dir(dentry) && nm_is_kernfs(dentry->d_sb)))
        return nm_drop_dentry(dentry, flags);
    return nm_call_orig_revalidate(nm_get_orig_dops(iop, dentry), parent_inode, name, dentry, flags);
}


/** Inode cache **/
static int nm_cached_inode_set(struct inode *inode, void *data) { return 0; }
static int nm_cached_inode_test(struct inode *inode, void *data)
{
    struct nm_rule_info *rule = data;
    struct nm_inode_info *info = nm_inode_is_virtual(inode) ? READ_ONCE(inode->i_private) : NULL;
    return info && info->place == rule->place && nm_inode_matches_binding(inode, &rule->r_path, rule->node, rule->flags & NM_FLAG_OPAQUE);
}

/** Path rebinding **/
static int nm_rebind_path(struct nm_rule_info *rule_info)
{
    struct dentry *dentry = rule_info->r_path.dentry;
    struct inode *old_inode = READ_ONCE(dentry->d_inode);
    bool there = old_inode && old_inode->i_nlink;
    struct dentry *new = ERR_PTR(-ENOENT);
    umode_t mode;

    if (there && !rule_info->dir) return 0;

    if (old_inode) mode = old_inode->i_mode;
    else if (rule_info->flags & NM_FLAG_WHITEOUT) return -ENOENT;
    else if (rule_info->flags & NM_FLAG_IS_DIR) mode = S_IFDIR;
    else mode = S_IFREG;

    if (rule_info->dir) {
        const char *name = nm_node_name(rule_info->node);
        u16 len = rule_info->node->name_len;
        if (there && nm_has_name(dentry, rule_info->dir, name, len)) return 0;
        new = nm_lookup_backing(dentry, rule_info->dir, name, len, mode);
        /* renamed and nothing in its place: the file of the rule, as long as it is there */
        if (IS_ERR(new) && there) return 0;
    }
    if (IS_ERR(new)) new = nm_lookup_backing(dentry, NULL, NULL, 0, mode);
    if (IS_ERR(new)) return PTR_ERR(new);

    dput(dentry);
    rule_info->r_path.dentry = new;
    return 0;
}

/** Rule materialization **/
static struct dentry *nm_materialize_rule(struct inode *dir, struct dentry *dentry, struct nm_rule_info *rule_info, unsigned int flags)
{
    struct nm_inode_info *info = NULL;
    struct inode *inode;
    struct dentry *res = ERR_PTR(-ENOMEM);

    if (rule_info->flags & NM_FLAG_WHITEOUT) {
        if (!(flags & (LOOKUP_CREATE | LOOKUP_RENAME_TARGET)) || sb_rdonly(dir->i_sb)) goto negative_dentry;
        /* f2fs and ext4 trust this lookup and would add the hidden name a second time; without write access
         * to the dir the answer stays that of any missing name */
        int err = nm_inode_permission(dir, MAY_WRITE | MAY_EXEC);
        res = ERR_PTR(err ? err : -EPERM);
        goto out;
    }
    if (flags & LOOKUP_RENAME_TARGET) { res = ERR_PTR(-EPERM); goto out; }
    /* kernfs keeps its own s_op: its evict_inode would kernfs_put() a virtual inode's i_private */
    if (!nm_get_nm_sop(smp_load_acquire(&dir->i_sb->s_op))) { res = ERR_PTR(-EOPNOTSUPP); goto out; }
    if (rule_info->r_path.dentry && !rule_info->backing_child) {
        int err = nm_rebind_path(rule_info);
        if (err == -ENOENT) goto negative_dentry;
        if (err) { res = ERR_PTR(err); goto out; }
    }
    dput(rule_info->dir);
    rule_info->dir = NULL;

    inode = iget5_locked(dir->i_sb, rule_info->key, nm_cached_inode_test, nm_cached_inode_set, rule_info);
    if (!inode) goto out;

    if (nm_inode_is_new(inode)) {
        if (!(info = kmalloc(sizeof(*info), GFP_KERNEL))) { iget_failed(inode); goto out; }
        *info = (struct nm_inode_info){
            .r_path = rule_info->r_path, .node = rule_info->node,
            .opaque = rule_info->flags & NM_FLAG_OPAQUE,
            .backing_child = rule_info->backing_child, .place = rule_info->place,
        };
        nm_init_prealloc_inode(inode, info, rule_info->v_ino);
        unlock_new_inode(inode);
    }
    /* from here on others find the entry: it has its check of the uid before */
    nm_hijack_dentry_ops(dir, dentry, true);
    res = d_splice_alias(inode, dentry);
    if (!IS_ERR_OR_NULL(res)) nm_hijack_dentry_ops(dir, res, true);
    if (info) return res;
    goto out;

negative_dentry:
    nm_hijack_dentry_ops(dir, dentry, true);
    d_drop(dentry);
    res = NULL;
out:
    nm_node_put(rule_info->node);
    dput(rule_info->dir);
    if (rule_info->r_path.dentry) path_put(&rule_info->r_path);
    return res;
}

/** Iterate / Readdir **/
/* per open directory stream cursor state, keyed by the file: no field of a real dir's file is ours */
struct nm_rd_entry {
    struct hlist_node node;
    const struct file *file;
    struct nm_rd_state st;
    struct rcu_head rcu;
};
static DEFINE_HASHTABLE(nm_rd_ht, 6);
static DEFINE_SPINLOCK(nm_rd_lock);
static atomic_t nm_rd_entries = ATOMIC_INIT(0);

/* lookup is RCU; create and forget run for the file's own calls, which f_pos_lock serializes */
static struct nm_rd_state *nm_rd_get(const struct file *file, bool create)
{
    struct nm_rd_entry *e;

    if (atomic_read(&nm_rd_entries)) {
        rcu_read_lock();
        hash_for_each_possible_rcu(nm_rd_ht, e, node, (unsigned long)file) {
            if (e->file == file) {
                rcu_read_unlock();
                return &e->st;
            }
        }
        rcu_read_unlock();
    }
    if (!create || !(e = kzalloc(sizeof(*e), GFP_KERNEL))) return NULL;
    e->file = file;
    spin_lock(&nm_rd_lock);
    hash_add_rcu(nm_rd_ht, &e->node, (unsigned long)file);
    atomic_inc(&nm_rd_entries);
    spin_unlock(&nm_rd_lock);
    return &e->st;
}

static void nm_rd_forget(const struct file *file)
{
    struct nm_rd_entry *e, *found = NULL;

    if (!atomic_read(&nm_rd_entries)) return;
    spin_lock(&nm_rd_lock);
    hash_for_each_possible(nm_rd_ht, e, node, (unsigned long)file) {
        if (e->file == file) {
            hash_del_rcu(&e->node);
            atomic_dec(&nm_rd_entries);
            found = e;
            break;
        }
    }
    spin_unlock(&nm_rd_lock);
    if (found) kfree_rcu(found, rcu);
}

struct nm_proxy_ctx {
    struct dir_context ctx;
    struct dir_context *orig_ctx;
    struct nm_node *dir_node;
    struct dentry *dir; /* the stock folder that is listed */
    struct nm_rd_state *rd;
    uid_t fsuid;
    bool emitted;
    bool native_view;
    bool compat;
};

static bool nm_rule_needs_readdir(struct nm_node *node, struct nm_rule *rule)
{
    struct inode *i = rule->r_path.dentry ? d_backing_inode(rule->r_path.dentry) : NULL;
    if (rule->flags & NM_FLAG_WHITEOUT)
        return !(node->flags & NM_NODE_STOCK_ABSENT);
    return !(node->flags & NM_NODE_NATIVE_FILE) || rule->flags || !i || !S_ISREG(i->i_mode);
}

static NM_ACTOR_RET nm_actor_proxy(struct dir_context *ctx, const char *name, int namelen, loff_t offset, u64 ino, unsigned int d_type)
{
    struct nm_proxy_ctx *proxy = container_of(ctx, struct nm_proxy_ctx, ctx);
    struct dir_context *orig_ctx = proxy->orig_ctx;
    NM_ACTOR_RET ret;

    if (likely(namelen > 0 && !(namelen <= 2 && name[0] == '.' && (namelen == 1 || name[1] == '.')))) {
        rcu_guard();
        struct nm_node *node = nm_child_in(proxy->dir_node, proxy->dir ? d_inode(proxy->dir) : NULL, proxy->dir, name, namelen);
        struct nm_rule *rule = node ? nm_select_in(node, proxy->fsuid, proxy->native_view) : NULL;
        if (unlikely(rule && (!proxy->native_view || nm_rule_needs_readdir(node, rule)))) {
            proxy->ctx.pos = offset;
            return NM_ACTOR_CONTINUE;
        }
    }

    nm_rd_note_real(proxy->rd, offset, proxy->compat);
    orig_ctx->pos = proxy->ctx.pos;
    ret = orig_ctx->actor(orig_ctx, name, namelen, offset, ino, d_type);
    proxy->ctx.pos = orig_ctx->pos;
    proxy->emitted = true;

    return ret;
}

static inline unsigned char nm_mode_to_dtype(umode_t mode)
{
	switch (mode & S_IFMT) {
	case S_IFREG:  return DT_REG;
	case S_IFDIR:  return DT_DIR;
	case S_IFLNK:  return DT_LNK;
	case S_IFCHR:  return DT_CHR;
	case S_IFBLK:  return DT_BLK;
	case S_IFIFO:  return DT_FIFO;
	case S_IFSOCK: return DT_SOCK;
	default:       return DT_UNKNOWN;
	}
}

static inline void nm_emit_virtual_children(struct dir_context *ctx, struct nm_node *dir_node, uid_t fsuid, bool native_view,
                                            struct nm_rd_state *rd, bool compat)
{
    if (unlikely(!dir_node)) return;

    u32 index = 0;
    if (nm_rd_is_virtual(rd, ctx->pos, compat)) {
        index = nm_rd_unpack_id(ctx->pos, compat);
        u32 frag = nm_rd_unpack_frag(ctx->pos, compat);
        if (frag) {
            rcu_guard();
            struct nm_child_array *array = rcu_dereference(dir_node->children);
            if (array && (index >= (u32)array->count || nm_child_frag(nm_entries(array)[index].hash) != frag)) {
                for (u32 i = 0; i < (u32)array->count; i++) {
                    if (nm_child_frag(nm_entries(array)[i].hash) == frag) {  index = i; break; }
                }
            }
        }
    }

    char name_buf[NAME_MAX + 1];
    for (u32 id = index; ; id++) {
        int name_len = 0;
        unsigned long v_ino = 0;
        unsigned char d_type = DT_UNKNOWN;
        bool do_emit = false, has_more = false;
        u32 cur_frag = 0, next_frag = 0;

        rcu_read_lock();
        struct nm_child_array *array = rcu_dereference(dir_node->children);
        if (array && id < (u32)array->count) {
            struct nm_node *node = nm_entries(array)[id].node;
            struct nm_rule *rule = nm_select_in(node, fsuid, native_view);
            cur_frag = nm_child_frag(nm_entries(array)[id].hash);
            has_more = true;
            if (rule && !(rule->flags & NM_FLAG_WHITEOUT) && (!native_view || nm_rule_needs_readdir(node, rule))) {
                name_len = node->name_len;
                if (likely(name_len <= NAME_MAX)) {
                    memcpy(name_buf, nm_node_name(node), name_len);
                    v_ino = node->v_ino;
                    d_type = rule->r_path.dentry ? rule->d_type : DT_DIR;
                    do_emit = true;
                }
            }
            if (id + 1 < (u32)array->count) next_frag = nm_child_frag(nm_entries(array)[id + 1].hash);
        }
        rcu_read_unlock();
        if (!has_more) break;

        if (do_emit) {
            ctx->pos = nm_rd_pack(rd, id, cur_frag, compat);
            if (unlikely(!dir_emit(ctx, name_buf, name_len, v_ino, d_type))) break;
        }
        ctx->pos = nm_rd_pack(rd, id + 1, next_frag, compat);
    }
}

/* pass-through that notes every real position it hands out, so a cursor tag chosen later never matches one */
static int nm_iterate_noted(struct file *file, struct file *real_file, struct dir_context *ctx, const struct file_operations *fop)
{
    struct nm_proxy_ctx proxy_ctx = { .orig_ctx = ctx, .native_view = true, .compat = nm_rd_compat() };
    struct nm_rd_state *rd = nm_rd_get(file, false);
    int res;

    if (!rd && !(rd = nm_rd_get(file, true))) return nm_call_iterate(real_file, ctx, fop);
    proxy_ctx.ctx = *ctx;
    proxy_ctx.ctx.actor = nm_actor_proxy;
    proxy_ctx.rd = rd;
    res = nm_call_iterate(real_file, &proxy_ctx.ctx, fop);
    ctx->pos = proxy_ctx.ctx.pos;
    if (real_file != file) real_file->f_pos = ctx->pos; /* as in nm_iterate_view */
    nm_rd_note_real(rd, ctx->pos, proxy_ctx.compat);
    return res;
}

static int nm_iterate_view(struct file *file, struct dir_context *ctx, const struct file_operations *fop,
                           struct nm_node *dir_node, bool native_view, bool opaque)
{
    struct file *real_file = native_view ? file : file->private_data;
    uid_t fsuid = current_fsuid().val;
    bool uid_blocked = nm_is_uid_blocked(fsuid), compat = nm_rd_compat();
    struct nm_rd_state *rd = nm_rd_get(file, false);
    int res = 0;

    if (unlikely(nm_rd_is_virtual(rd, ctx->pos, compat)))
        goto emit_virtual;
    if ((opaque && !uid_blocked) || !real_file) {
        if (!rd && !(rd = nm_rd_get(file, true))) return -ENOMEM;
        if (ctx->pos < 2 && !dir_emit_dots(file, ctx)) return 0;
        if (!nm_rd_enter_virtual(rd)) return 0;
        ctx->pos = nm_rd_pack(rd, 0, 0, compat);
        goto emit_virtual;
    }
    if (unlikely(uid_blocked || !dir_node)) return nm_iterate_noted(file, real_file, ctx, fop);
    if (!rd && !(rd = nm_rd_get(file, true))) return -ENOMEM;

    struct nm_proxy_ctx proxy_ctx = {
        .ctx.actor = nm_actor_proxy, .ctx.pos = ctx->pos, .orig_ctx = ctx,
        .dir_node = dir_node, .dir = native_view ? file->f_path.dentry : NULL, .rd = rd, .fsuid = fsuid, .native_view = native_view, .compat = compat,
    };
    loff_t before;
    do {
        before = proxy_ctx.ctx.pos;
        res = nm_call_iterate(real_file, &proxy_ctx.ctx, fop);
    } while (nm_rd_read_on(res, proxy_ctx.emitted, before, proxy_ctx.ctx.pos) && !fatal_signal_pending(current));
    ctx->pos = proxy_ctx.ctx.pos;
    /* as iterate_dir() does: overlayfs moves its cursor only on a seek away from its file's own position */
    if (!native_view) real_file->f_pos = ctx->pos;
    nm_rd_note_real(rd, ctx->pos, compat);
    if (res < 0 || proxy_ctx.emitted) return res;
    /* stopped by a fatal signal before the end of the real entries: no virtual phase yet */
    if (nm_rd_read_on(res, false, before, ctx->pos)) return -EINTR;
    if (!nm_rd_enter_virtual(rd)) return res;
    ctx->pos = nm_rd_pack(rd, 0, 0, compat);

emit_virtual:
    if (likely(!uid_blocked))
        nm_emit_virtual_children(ctx, dir_node, fsuid, native_view && !opaque, rd, compat);
    return res;
}

/*** i_op / s_op / f_op Hijacking Hooks ***/
/* an entry of the filesystem itself, for a name with a rule: without memory for its table the next one looks it up */
static void nm_take_dentry(struct inode *dir, struct dentry *d)
{
    nm_hijack_dentry_ops(dir, d, false);
    if (unlikely(!nm_is_our_dops(nm_get_nm_iop(smp_load_acquire(&dir->i_op)), READ_ONCE(d->d_op)))) d_drop(d);
}

/* d is about to get the name of the entry to in dir, past the lookup below: with a rule for that name it needs the check too */
static int nm_take_renamed(struct inode *dir, struct dentry *to, struct dentry *d)
{
    struct nm_dir_ops *iop;
    bool has_node;

    rcu_read_lock();
    iop = nm_get_nm_iop(smp_load_acquire(&dir->i_op));
    has_node = iop && !iop->sb_pseudo && nm_child_in(rcu_dereference(iop->node), dir, to->d_parent, to->d_name.name, to->d_name.len);
    rcu_read_unlock();
    if (likely(!has_node)) return 0;
    nm_hijack_dentry_ops(dir, d, false);
    return nm_is_our_dops(iop, READ_ONCE(d->d_op)) ? 0 : -ENOMEM;
}

static struct dentry *nm_hijacked_lookup(struct inode *dir, struct dentry *dentry, unsigned int flags)
{
    const struct inode_operations *orig_iop;
    struct nm_rule_info rule_info = {0};
    struct nm_dir_ops *nm_iop = NULL;
    struct dentry *res, *target;
    bool found = false, has_node = false, sb_pseudo = false;

    rcu_read_lock();
    orig_iop = rcu_dereference(dir->i_op);
    if (likely((nm_iop = nm_get_nm_iop(orig_iop)))) {
        orig_iop = nm_iop->orig_iop;
        sb_pseudo = nm_iop->sb_pseudo;
        struct nm_node *dir_node = rcu_dereference(nm_iop->node);
        struct nm_node *node = nm_child_in(dir_node, dir, dentry->d_parent, dentry->d_name.name, dentry->d_name.len);
        has_node = node != NULL;
        if (has_node) {
            uid_t fsuid = current_fsuid().val;
            if (likely(!nm_is_uid_blocked_rcu(fsuid))) found = nm_resolve_rule_from_node(node, fsuid, &rule_info, true);
        }
    }
    rcu_read_unlock();

    if (found)
        return nm_materialize_rule(dir, dentry, &rule_info, flags);

    if (likely(orig_iop && orig_iop->lookup)) {
        target = (res = orig_iop->lookup(dir, dentry, flags)) ? res : dentry;
        if (likely(!IS_ERR(target)) && has_node && !sb_pseudo)
            nm_take_dentry(dir, target);
        return res;
    }
    return ERR_PTR(-EOPNOTSUPP);
}

/* FUSE looks a name up itself when it is opened: a path with a rule goes through the lookup above, as on other filesystems */
static int nm_hijacked_atomic_open(struct inode *dir, struct dentry *dentry, struct file *file, unsigned int open_flag, umode_t mode OPENED_ARG)
{
    const struct inode_operations *orig_iop;
    struct nm_dir_ops *nm_iop;
    struct nm_node *node = NULL;
    struct dentry *res = NULL;
    uid_t fsuid = current_fsuid().val;
    bool ruled = false;

    rcu_read_lock();
    orig_iop = rcu_dereference(dir->i_op);
    if (likely((nm_iop = nm_get_nm_iop(orig_iop)))) {
        orig_iop = nm_iop->orig_iop;
        node = nm_child_in(rcu_dereference(nm_iop->node), dir, dentry->d_parent, dentry->d_name.name, dentry->d_name.len);
        ruled = node && !nm_is_uid_blocked_rcu(fsuid) && nm_select_rule(node, fsuid);
    }
    rcu_read_unlock();

    if (unlikely(node)) {
        if (d_in_lookup(dentry) && IS_ERR(res = nm_hijacked_lookup(dir, dentry, 0))) return PTR_ERR(res);
        /* finish_no_open(): the caller opens what was found. Only a name that is free goes on to be made */
        if (ruled || res || d_really_is_positive(dentry) || !(open_flag & O_CREAT)) {
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 18, 0)
            file->__f_path.dentry = res;
#else
            file->f_path.dentry = res;
#endif
            return NM_NO_OPEN;
        }
    }
    return orig_iop->atomic_open(dir, dentry, file, open_flag, mode OPENED_VAL);
}

/* FUSE puts the names it lists into the cache itself, past the lookup above: those with a rule need its check too. It also
 * drops the entries of the driver, which are not its own: before the listing they are dropped here, with their path kept */
static void nm_check_listed(struct dentry *dir, bool before)
{
    struct nm_child_array *children, *seen = NULL;
    struct nm_node *node, *child;
    struct nm_dir_ops *ops;
    struct dentry *d;
    u32 i = 0;

    if (likely(dir->d_sb->s_magic != 0x65735546 /* FUSE */)) return;
    for (;; i++) {
        rcu_read_lock();
        ops = nm_get_dir_ops(d_inode(dir));
        node = ops ? rcu_dereference(ops->node) : NULL;
        children = node ? rcu_dereference(node->children) : NULL;
        if (children != seen) i = 0;
        seen = children;
        if (!children || i >= children->count) break;
        child = nm_entries(children)[i].node;
        if (!atomic_inc_not_zero(&child->refs)) child = NULL;
        rcu_read_unlock();
        if (!child) continue;

        if ((d = nm_hash_and_lookup(dir, &(struct qstr)QSTR_INIT(nm_node_name(child), child->name_len)))) {
            if (before) {
                if (d_really_is_positive(d) && !d_is_dir(d) && nm_inode_is_virtual(d_inode(d))) nm_drop_dentry(d, 0);
                dput(d);
                nm_node_put(child);
                continue;
            }
            nm_take_dentry(d_inode(dir), d);
            dput(d);
        }
        nm_node_put(child);
    }
    rcu_read_unlock();
}

static int nm_iterate_stock_dir(struct file *file, struct dir_context *ctx)
{
    const struct file_operations *orig_fop;
    struct nm_node *n, *dir_node = NULL;
    struct nm_dir_ops *nm_fop;
    bool opaque = false;
    int res;

    rcu_read_lock();
    orig_fop = rcu_dereference(file->f_op);
    if ((nm_fop = nm_get_nm_fop(orig_fop))) {
        orig_fop = nm_fop->orig_fop;
        if ((n = rcu_dereference(nm_fop->node)) && rcu_access_pointer(n->children) && (READ_ONCE(n->readdir_count) || nm_rd_is_virtual(nm_rd_get(file, false), ctx->pos, nm_rd_compat())) && atomic_inc_not_zero(&n->refs))
            dir_node = n;
    }
    rcu_read_unlock();

    if (unlikely(!orig_fop || !dir_node)) {
        /* the stream sits on its own cursor but the dir has no virtual children left: the listing ends here */
        if (orig_fop && nm_rd_is_virtual(nm_rd_get(file, false), ctx->pos, nm_rd_compat())) return 0;
        return orig_fop ? nm_iterate_noted(file, file, ctx, orig_fop) : -ENOTDIR;
    }

    if (unlikely(dir_node->flags & NM_NODE_HAS_OPAQUE)) {
        struct nm_rule *rule;
        uid_t fsuid = current_fsuid().val;
        rcu_guard();
        if (!nm_is_uid_blocked(fsuid) && (rule = nm_select_rule(dir_node, fsuid)) && (rule->flags & NM_FLAG_OPAQUE))
            opaque = true;
    }
    res = nm_iterate_view(file, ctx, orig_fop, dir_node, true, opaque);
    nm_node_put(dir_node);
    return res;
}

static int nm_hijacked_iterate_dir(struct file *file, struct dir_context *ctx)
{
    int res;
    nm_check_listed(file->f_path.dentry, true);
    res = nm_iterate_stock_dir(file, ctx);
    nm_check_listed(file->f_path.dentry, false);
    return res;
}

static int nm_hijacked_unlink(struct inode *dir, struct dentry *dentry)
{
    const struct inode_operations *orig_iop;
    struct nm_dir_ops *nm_iop;
    struct nm_node *dir_node, *node;
    struct nm_rule *rule;
    struct inode *inode = d_inode(dentry);
    uid_t fsuid = current_fsuid().val;
    bool covered;
    int ret;

    if (unlikely(!inode))
        return -ENOENT;

    orig_iop = smp_load_acquire(&dir->i_op);
    if ((nm_iop = nm_get_nm_iop(orig_iop)))
        orig_iop = nm_iop->orig_iop;
    if (unlikely(!nm_iop || !nm_inode_is_virtual(inode) || nm_is_uid_blocked(fsuid)))
        goto do_real_unlink;

    if (!mutex_trylock(&nm_mutex)) return -EBUSY;
    dir_node = rcu_dereference_protected(nm_iop->node, lockdep_is_held(&nm_mutex));
    node = nm_find_child(dir_node, dentry->d_name.name, dentry->d_name.len);
    if (!node && dir_node && IS_CASEFOLDED(dir)) node = nm_find_child_folded(dir_node, dentry->d_parent, dentry->d_name.name, dentry->d_name.len);
    if (unlikely(!node || !(rule = nm_select_rule(node, fsuid)) || (!rule->target_uid && !rule->uid_end) ||
                 /* FUSE lets its server judge who may delete: an app cannot remove a rule that other uids have too */
                 (fsuid && dir->i_sb->s_magic == 0x65735546 /* FUSE */ &&
                  rule->uid_end - rule->target_uid > (rule->deny_start ? rule->deny_end - rule->deny_start + 1 : 0)))) {
        mutex_unlock(&nm_mutex);
        goto do_real_unlink;
    }

    ret = nm_del_one_rule_locked(node->path, node->path_len, rule->target_uid, rule->uid_end, rule->deny_start, rule->deny_end, true, &covered);
    mutex_unlock(&nm_mutex);
    if (ret)
        return ret;

    d_drop(dentry);
    return 0;

do_real_unlink:
    if (nm_inode_is_virtual(inode)) return -ENOENT;
    if (orig_iop && orig_iop->unlink)
        return orig_iop->unlink(dir, dentry);
    return -EPERM;
}

static inline const struct inode_operations *nm_get_real_iop(struct inode *dir)
{
    const struct inode_operations *iop = smp_load_acquire(&dir->i_op);
    struct nm_dir_ops *ops = nm_get_nm_iop(iop);
    return ops ? ops->orig_iop : iop;
}

static int nm_hijacked_rename(IDMAP_ARG struct inode *old_dir, struct dentry *old_dentry,
                               struct inode *new_dir, struct dentry *new_dentry, unsigned int flags)
{
    const struct inode_operations *orig_iop;
    struct inode *old_inode = d_inode(old_dentry);
    struct inode *new_inode = d_inode(new_dentry);
    int err;

    if ((old_inode && nm_inode_is_virtual(old_inode)) || (new_inode && nm_inode_is_virtual(new_inode)))
        return -EPERM;

    if ((err = nm_take_renamed(new_dir, new_dentry, old_dentry))) return err;
    if ((flags & RENAME_EXCHANGE) && (err = nm_take_renamed(old_dir, old_dentry, new_dentry))) return err;

    orig_iop = nm_get_real_iop(old_dir);
    if (orig_iop && orig_iop->rename)
        return orig_iop->rename(IDMAP_CALL old_dir, old_dentry, new_dir, new_dentry, flags);
    return -EPERM;
}

static int nm_hijacked_rmdir(struct inode *dir, struct dentry *dentry)
{
    const struct inode_operations *orig_iop;
    struct inode *inode = d_inode(dentry);
    if (inode && nm_inode_is_virtual(inode))
        return -EPERM;
    orig_iop = nm_get_real_iop(dir);
    if (orig_iop && orig_iop->rmdir)
        return orig_iop->rmdir(dir, dentry);
    return -EPERM;
}

static int nm_hijacked_link(struct dentry *old_dentry, struct inode *dir, struct dentry *new_dentry)
{
    const struct inode_operations *orig_iop;
    struct inode *inode = d_inode(old_dentry);

    if (inode && nm_inode_is_virtual(inode))
        return -EPERM;
    orig_iop = nm_get_real_iop(dir);
    if (orig_iop && orig_iop->link)
        return orig_iop->link(old_dentry, dir, new_dentry);
    return -EPERM;
}

static int nm_hijacked_drop_inode(struct inode *inode)
{
    struct nm_sop *nm_sop;
    if (nm_inode_is_virtual(inode)) return 1;

    nm_sop = nm_get_nm_sop(smp_load_acquire(&inode->i_sb->s_op));
    if (nm_sop && nm_sop->orig_sop && nm_sop->orig_sop->drop_inode)
        return nm_sop->orig_sop->drop_inode(inode);

    return !inode->i_nlink || inode_unhashed(inode);
}

static void nm_hijacked_evict_inode(struct inode *inode)
{
    struct nm_sop *nm_sop;

    if (nm_inode_is_virtual(inode)) {
        nm_destroy_virtual_inode(inode);
        truncate_inode_pages_final(&inode->i_data);
        clear_inode(inode);
        /* tmpfs frees by type (a link's text, a folder's name tree), and it set up neither for this inode; the permission
         * bits stay for an RCU path walk, a block device's type for evict(), which on 5.10 puts i_bdev by it */
        if ((inode->i_mode & S_IFMT) != S_IFBLK) inode->i_mode &= ~S_IFMT;
        return;
    }
    nm_destroy_hijacked_inode(inode);
    nm_sop = nm_get_nm_sop(smp_load_acquire(&inode->i_sb->s_op));
    if (nm_sop && nm_sop->orig_sop && nm_sop->orig_sop->evict_inode) {
        nm_sop->orig_sop->evict_inode(inode);
    } else {
        truncate_inode_pages_final(&inode->i_data);
        clear_inode(inode);
    }
}

static void nm_hijacked_put_super(struct super_block *sb)
{
    const struct super_operations *orig_sop;
    struct nm_sop *nm_sop;

    mutex_lock(&nm_mutex);
    orig_sop = smp_load_acquire(&sb->s_op);
    if ((nm_sop = nm_get_nm_sop(orig_sop))) {
        orig_sop = nm_sop->orig_sop;
        if (nm_sop->sb == sb) nm_unhook_superblock_locked(nm_sop);
    }
    mutex_unlock(&nm_mutex);

    if (orig_sop && orig_sop->put_super)
        orig_sop->put_super(sb);
}

/*** file / inode / superblock operations ***/

/** File operations **/
static int nm_open(struct inode *inode, struct file *file)
{
    struct nm_inode_info *info = inode->i_private;
    struct inode *r_inode;
    struct file *real_file;

    if (unlikely(!info)) return -ENODEV;
    /* an excluded app can watch the stock folder: a name that is not there for it gives no events. The kernel looks at this
     * after the open (before 5.7 not for the event of the open itself); the backing open below can wait, and the rule can go meanwhile */
    if (info->node && (READ_ONCE(info->node->flags) & NM_NODE_STOCK_ABSENT)) {
#ifdef FMODE_FSNOTIFY_MASK
        file->f_mode &= ~FMODE_FSNOTIFY_MASK; /* from 6.14 on a field of two bits */
#endif
        file->f_mode |= FMODE_NONOTIFY;
    }
    if (unlikely(!info->r_path.dentry)) {
        file->private_data = NULL;
        return 0;
    }

    r_inode = d_backing_inode(info->r_path.dentry);
    /* a direct read runs on the virtual inode's mapping: only where that is the backing's own page cache */
    /* a direct read skips the backing open and the LSM file-open checks it runs on the backing file: read permission is
     * checked on the backing inode instead */
    if (r_inode && r_inode->i_nlink && !nm_own_mapping(inode) && nm_can_read_direct(file, info, r_inode) && !nm_inode_permission(r_inode, MAY_READ)) {
        nm_sync_inode_size(inode, r_inode);
        file->private_data = NULL;
#ifdef FMODE_CAN_ODIRECT
        /* fcntl(O_DIRECT) is checked against this bit: ext4 and f2fs set it in their own open, which did not run */
        if (r_inode->i_sb->s_magic == EXT4_SUPER_MAGIC || r_inode->i_sb->s_magic == F2FS_SUPER_MAGIC) file->f_mode |= FMODE_CAN_ODIRECT;
#endif
        return 0;
    }

    real_file = dentry_open(&info->r_path, (file->f_flags & ~(O_CREAT | O_EXCL | O_NOCTTY)), file->f_cred);
    if (IS_ERR(real_file)) return PTR_ERR(real_file);
#ifdef FMODE_CAN_ODIRECT
    /* O_DIRECT is checked against this file after the open: the backing filesystem sets the bit in its own open */
    if (real_file->f_mode & FMODE_CAN_ODIRECT) file->f_mode |= FMODE_CAN_ODIRECT;
#endif

    if (!S_ISDIR(inode->i_mode)) nm_sync_inode_size(inode, file_inode(real_file));
    file->private_data = real_file;
    return 0;
}

/* a direct read has no backing file: a call that needs the backing filesystem's own file opens one, as nm_open does */
static struct file *nm_open_backing_file(struct file *file)
{
    struct nm_inode_info *info = READ_ONCE(file_inode(file)->i_private);

    if (!info || !info->r_path.dentry) return NULL;
    return dentry_open(&info->r_path, file->f_flags & ~(O_CREAT | O_EXCL | O_NOCTTY), file->f_cred);
}

static int nm_release(struct inode *inode, struct file *file)
{
    nm_rd_forget(file);
    if (file->private_data) fput(file->private_data);
    file->private_data = NULL;
    return 0;
}

static loff_t nm_llseek(struct file *file, loff_t offset, int whence)
{
    struct file *real_file = file->private_data;
    struct inode *inode = file_inode(file), *r_inode;
    struct nm_inode_info *info;
    loff_t ret;

    if (real_file) {
        /* reads and writes move this file's position only: SEEK_CUR counts from it */
        real_file->f_pos = file->f_pos;
        ret = vfs_llseek(real_file, offset, whence);
        if (ret >= 0) file->f_pos = real_file->f_pos;
        r_inode = file_inode(real_file);
    } else {
        ret = generic_file_llseek(file, offset, whence);
        info = READ_ONCE(inode->i_private);
        r_inode = info ? READ_ONCE(info->r_inode) : NULL;
    }
    if (ret >= 0 && r_inode && (whence == SEEK_END || whence == SEEK_DATA || whence == SEEK_HOLE))
        nm_sync_inode_size(inode, r_inode);
    return ret;
}

/* the VFS answers FIONREAD and bounds copy_file_range by the virtual inode's size: each read brings it up to date */
static ssize_t nm_read_iter(struct kiocb *iocb, struct iov_iter *to)
{
    struct file *file = iocb->ki_filp;
    struct file *real_file = file->private_data;
    ssize_t ret;

    if (!real_file) {
        struct file *tmp;

        if (likely(!(iocb->ki_flags & IOCB_DIRECT))) {
            ret = generic_file_read_iter(iocb, to);
            if (ret >= 0) nm_sync_inode_size(file_inode(file), file->f_mapping->host);
            return ret;
        }
        /* O_DIRECT set by fcntl after the open: the backing filesystem's direct read, on a backing file opened for the call */
        if (!is_sync_kiocb(iocb)) return -EOPNOTSUPP;
        tmp = nm_open_backing_file(file);
        if (IS_ERR_OR_NULL(tmp)) return tmp ? PTR_ERR(tmp) : -EINVAL;
        ret = -EINVAL;
        if (tmp->f_op->read_iter) {
            iocb->ki_filp = tmp;
            ret = tmp->f_op->read_iter(iocb, to);
            iocb->ki_filp = file;
        }
        if (ret >= 0) nm_sync_inode_size(file_inode(file), file_inode(tmp));
        fput(tmp);
        return ret;
    }
    ssize_t (*read_iter)(struct kiocb *, struct iov_iter *) = real_file->f_op->read_iter;
    if (!read_iter) return -EINVAL;
    if (unlikely(!is_sync_kiocb(iocb) && (iocb->ki_flags & IOCB_DIRECT))) return -EOPNOTSUPP;

    iocb->ki_filp = real_file;
    ret = read_iter(iocb, to);
    iocb->ki_filp = file;
    if (ret >= 0) nm_sync_inode_size(file_inode(file), file_inode(real_file));

    return ret;
}

/* the VFS takes freeze protection on the virtual file's superblock only (file_start_write, mnt_want_write): a call that
 * writes through the backing filesystem also holds the backing superblock's, as overlayfs does for its upper layer;
 * never twice on one superblock, and a rule's backing is never a virtual inode (nm_prepare_rule) */
static ssize_t nm_write_iter(struct kiocb *iocb, struct iov_iter *from)
{
    struct file *file = iocb->ki_filp;
    struct file *real_file = file->private_data;
    ssize_t ret;
    bool held;
    ssize_t (*write_iter)(struct kiocb *, struct iov_iter *) = real_file ? real_file->f_op->write_iter : NULL;
    if (!write_iter) return -EINVAL;
    if (unlikely(!is_sync_kiocb(iocb) && (iocb->ki_flags & IOCB_DIRECT))) return -EOPNOTSUPP;

    held = file_inode(real_file)->i_sb != file_inode(file)->i_sb;
    /* a NOWAIT write never waits for a frozen backing filesystem: EAGAIN, as io_uring's trylock on the virtual one */
    if (held && (iocb->ki_flags & IOCB_NOWAIT)) {
        if (!file_start_write_trylock(real_file)) return -EAGAIN;
    } else if (held) file_start_write(real_file);
    iocb->ki_filp = real_file;
    ret = write_iter(iocb, from);
    iocb->ki_filp = file;
    if (held) file_end_write(real_file);
    if (ret > 0) nm_sync_inode_size(file_inode(file), file_inode(real_file));

    return ret;
}

static inline void nm_clear_inode_private(struct inode *inode)
{
    unsigned int old, flags = READ_ONCE(inode->i_flags);
    while (unlikely(flags & S_PRIVATE)) {
        old = cmpxchg(&inode->i_flags, flags, flags & ~S_PRIVATE);
        if (likely(old == flags))
            break;
        flags = old;
    }
}

/* a shared mapping of the virtual file dirties the backing page cache through generic_file_vm_ops, never through the
 * backing filesystem's page_mkwrite: ext4 then drops pages without buffers and f2fs pages without a block at writeback.
 * The vma keeps the virtual file (the backing path never shows in /proc maps), so a shared mapping is read-only */
static int nm_mmap(struct file *file, struct vm_area_struct *vma)
{
    int ret;
    if (nm_own_mapping(file_inode(file))) return -ENODEV;
    if (vma->vm_flags & VM_SHARED) {
        if (vma->vm_flags & VM_WRITE) return -EACCES;
#ifdef NM_HAS_VM_FLAGS_CLEAR
        vm_flags_clear(vma, VM_MAYWRITE);
#else
        vma->vm_flags &= ~VM_MAYWRITE;
#endif
    }
    ret = generic_file_mmap(file, vma);
    if (!ret) nm_clear_inode_private(file_inode(file));
    return ret;
}

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 16, 0)
static int nm_mmap_prepare(struct vm_area_desc *desc)
{
    int ret;
    if (nm_own_mapping(file_inode(desc->file))) return -ENODEV;
    if (desc->vm_flags & VM_SHARED) {
        if (desc->vm_flags & VM_WRITE) return -EACCES;
        desc->vm_flags &= ~VM_MAYWRITE;
    }
    ret = generic_file_mmap_prepare(desc);
    if (!ret) nm_clear_inode_private(file_inode(desc->file));
    return ret;
}
#endif

static long nm_ioctl(struct file *filp, unsigned int cmd, unsigned long arg, bool compat)
{
    struct inode *inode = file_inode(filp);
    struct nm_inode_info *info = inode->i_private;
    struct file *real_file = filp->private_data;
    if (real_file) return nm_call_ioctl(real_file, cmd, arg, compat);

    switch (cmd) {
    case FIONREAD: {
        loff_t avail = i_size_read(inode) - filp->f_pos;
        if (avail < 0) avail = 0;
        int bytes = (avail > INT_MAX) ? INT_MAX : (int)avail;
        return put_user(bytes, (int __user *)arg);
    }

    case FIOQSIZE: {
        loff_t res = ((loff_t)inode->i_blocks << 9) + inode->i_bytes;
        return copy_to_user((void __user *)arg, &res, sizeof(res)) ? -EFAULT : 0;
    }

#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 13, 0)
    /* only a backing without fileattr_get gets here from 5.13; before, the backing ioctl reports all its flags */
    case FS_IOC_GETFLAGS: {
        struct inode *r_inode = info ? info->r_inode : NULL;
        unsigned int flags = 0;
        if (r_inode) {
            if (IS_SYNC(r_inode)) flags |= FS_SYNC_FL;
            if (IS_APPEND(r_inode)) flags |= FS_APPEND_FL;
            if (IS_IMMUTABLE(r_inode)) flags |= FS_IMMUTABLE_FL;
            if (IS_NOATIME(r_inode)) flags |= FS_NOATIME_FL;
            #ifdef FS_VERITY_FL
            if (IS_VERITY(r_inode)) flags |= FS_VERITY_FL;
            #endif
        }
        return put_user(flags, (int __user *)arg);
    }
#endif

    case FS_IOC_GETVERSION:
        return put_user(inode->i_generation, (int __user *)arg);

#ifdef CONFIG_COMPAT
#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 13, 0)
    case FS_IOC32_GETFLAGS: {
        struct inode *r_inode = info ? info->r_inode : NULL;
        unsigned int flags = 0;
        if (r_inode) {
            if (IS_SYNC(r_inode)) flags |= FS_SYNC_FL;
            if (IS_APPEND(r_inode)) flags |= FS_APPEND_FL;
            if (IS_IMMUTABLE(r_inode)) flags |= FS_IMMUTABLE_FL;
            if (IS_NOATIME(r_inode)) flags |= FS_NOATIME_FL;
            #ifdef FS_VERITY_FL
            if (IS_VERITY(r_inode)) flags |= FS_VERITY_FL;
            #endif
        }
        return put_user(flags, (compat_uint_t __user *)arg);
    }
#endif

    case FS_IOC32_GETVERSION:
        return put_user(inode->i_generation, (compat_uint_t __user *)arg);
#endif

    case FIGETBSZ:
        return put_user(inode->i_sb->s_blocksize, (int __user *)arg);

    default:
        break;
    }

    if (info && info->r_path.dentry) {
        struct file *target_filp = dentry_open(&info->r_path, (filp->f_flags & ~O_ACCMODE) | O_LARGEFILE, filp->f_cred);
        if (IS_ERR(target_filp)) return PTR_ERR(target_filp);
        long ret = nm_call_ioctl(target_filp, cmd, arg, compat);
        fput(target_filp);
        return ret;
    }

    return -ENOTTY;
}

static long nm_unlocked_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
    return nm_ioctl(file, cmd, arg, false);
}

#ifdef CONFIG_COMPAT
static long nm_compat_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
    return nm_ioctl(file, cmd, arg, true);
}
#endif

static ssize_t nm_splice_read(struct file *in, loff_t *ppos, struct pipe_inode_info *pipe,
                              size_t len, unsigned int flags)
{
    struct file *real_file = in->private_data;
    ssize_t ret;

    if (!real_file) {
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 5, 0)
        ret = filemap_splice_read(in, ppos, pipe, len, flags);
#else
        ret = generic_file_splice_read(in, ppos, pipe, len, flags);
#endif
    } else {
        if (!real_file->f_op->splice_read) return -EINVAL;
        ret = real_file->f_op->splice_read(real_file, ppos, pipe, len, flags);
    }
    if (ret >= 0) nm_sync_inode_size(file_inode(in), real_file ? file_inode(real_file) : in->f_mapping->host);
    return ret;
}

static ssize_t nm_splice_write(struct pipe_inode_info *pipe, struct file *out,
                               loff_t *ppos, size_t len, unsigned int flags)
{
    struct file *real_file = out->private_data;
    ssize_t ret;
    bool held;
    if (!real_file) return 0;
    if (!real_file->f_op->splice_write) return -EINVAL;
    held = file_inode(real_file)->i_sb != file_inode(out)->i_sb;
    if (held) file_start_write(real_file);
    ret = real_file->f_op->splice_write(pipe, real_file, ppos, len, flags);
    if (held) file_end_write(real_file);
    if (ret > 0) nm_sync_inode_size(file_inode(out), file_inode(real_file));
    return ret;
}

static int nm_fsync(struct file *file, loff_t start, loff_t end, int datasync)
{
    struct file *real_file = file->private_data;
    if (!real_file) {
        /* the backing filesystem's fsync, not only a page cache writeback: journal commit, device flush */
        struct file *tmp = nm_open_backing_file(file);
        int ret;

        if (IS_ERR_OR_NULL(tmp)) return tmp ? PTR_ERR(tmp) : -EINVAL;
        ret = tmp->f_op->fsync ? tmp->f_op->fsync(tmp, start, end, datasync) : -EINVAL;
        fput(tmp);
        return ret;
    }
    if (!real_file->f_op->fsync) return -EINVAL;
    return real_file->f_op->fsync(real_file, start, end, datasync);
}

/* forwarded as writes are; vfs_fallocate checked the virtual inode, whose flags are not the backing inode's */
static long nm_fallocate(struct file *file, int mode, loff_t offset, loff_t len)
{
    struct file *real_file = file->private_data;
    struct inode *r_inode;
    long ret;
    bool held;

    if (!real_file) return -EOPNOTSUPP;
    r_inode = file_inode(real_file);
    if ((mode & ~FALLOC_FL_KEEP_SIZE) && IS_APPEND(r_inode)) return -EPERM;
    if (IS_IMMUTABLE(r_inode)) return -EPERM;
    if (IS_SWAPFILE(r_inode)) return -ETXTBSY;
    /* vfs_fallocate ruled out a wrap through zero, against the virtual inode's superblock */
    if (offset + len > r_inode->i_sb->s_maxbytes) return -EFBIG;
    if (!real_file->f_op->fallocate) return -EOPNOTSUPP;
    held = r_inode->i_sb != file_inode(file)->i_sb;
    if (held) file_start_write(real_file);
    ret = real_file->f_op->fallocate(real_file, mode, offset, len);
    if (held) file_end_write(real_file);
    if (!ret) nm_sync_inode_size(file_inode(file), r_inode);
    return ret;
}

/** Inode operations **/
static ssize_t nm_listxattr(struct dentry *dentry, char *buffer, size_t size)
{
    struct nm_inode_info *info = d_backing_inode(dentry)->i_private;
    struct inode *r_inode;

    if (unlikely(!info)) return -EIO;
    if (!(r_inode = info->r_inode) || !r_inode->i_op->listxattr) return 0;
    return r_inode->i_op->listxattr(info->r_path.dentry, buffer, size);
}

#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 13, 0)
/* FS_IOC_GETFLAGS/FS_IOC_FSGETXATTR come here, not to the backing ioctl: answered by the backing inode, as stat is */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 17, 0)
static int nm_fileattr_get(struct dentry *dentry, struct file_kattr *fa)
#else
static int nm_fileattr_get(struct dentry *dentry, struct fileattr *fa)
#endif
{
    struct nm_inode_info *info = d_inode(dentry)->i_private;
    struct inode *r_inode;

    if (unlikely(!info) || !info->r_path.dentry) return -ENOIOCTLCMD;
    r_inode = d_backing_inode(info->r_path.dentry);
    if (!r_inode->i_op->fileattr_get) return -ENOIOCTLCMD;
    return r_inode->i_op->fileattr_get(info->r_path.dentry, fa);
}
#endif

/* FS_IOC_FIEMAP calls the inode's fiemap, never the file's ioctl: the backing inode maps its own extents (as ovl_fiemap) */
static int nm_fiemap(struct inode *inode, struct fiemap_extent_info *fieinfo, u64 start, u64 len)
{
    struct nm_inode_info *info = inode->i_private;
    struct inode *r_inode;

    if (unlikely(!info) || !info->r_path.dentry) return -EOPNOTSUPP;
    r_inode = d_backing_inode(info->r_path.dentry);
    if (!r_inode->i_op->fiemap) return -EOPNOTSUPP;
    return r_inode->i_op->fiemap(r_inode, fieinfo, start, len);
}

/* a dir with nothing but whiteouts has no dates of its own: those of the dir above */
static void nm_fill_node_dates(struct nm_node *node, struct kstat *stat)
{
    rcu_guard();
    while (node && !smp_load_acquire(&node->has_dates)) node = READ_ONCE(node->parent);
    if (!node) return;
    stat->atime = node->atime;
    stat->mtime = node->mtime;
    stat->ctime = node->ctime;
}

#if LINUX_VERSION_CODE < KERNEL_VERSION(4, 11, 0) && !defined(NM_HAS_GETATTR_REQUEST_MASK)
static int nm_getattr(struct vfsmount *mnt, struct dentry *dentry, struct kstat *stat)
#else
static int nm_getattr(IDMAP_ARG const struct path *path, struct kstat *stat, u32 request_mask, unsigned int query_flags)
#endif
{
#if LINUX_VERSION_CODE >= KERNEL_VERSION(4, 11, 0) || defined(NM_HAS_GETATTR_REQUEST_MASK)
    struct dentry *dentry = path->dentry;
#endif
    struct inode *v_inode = d_backing_inode(dentry);
    struct nm_inode_info *info = v_inode->i_private;
#if defined(NM_HAS_KSTAT_ATTRIBUTES) && defined(NM_HAS_KSTAT_ATTRIBUTES_MASK)
    u64 attributes = stat->attributes, attributes_mask = stat->attributes_mask;
#endif
    int res = 0;

    if (unlikely(!info)) return -EIO;
    if (unlikely(!info->r_path.dentry)) {
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 3, 0)
        generic_fillattr(IDMAP_CALL request_mask, v_inode, stat);
#else
        generic_fillattr(IDMAP_CALL v_inode, stat);
#endif
        nm_fill_node_dates(info->node, stat);
    } else
#if LINUX_VERSION_CODE < KERNEL_VERSION(4, 11, 0) && !defined(NM_HAS_GETATTR_REQUEST_MASK)
        res = vfs_getattr_nosec(&info->r_path, stat);
#else
        /* statx copies a field to the caller whatever the mask says: what is cut from the mask below is not asked for */
        res = vfs_getattr_nosec(&info->r_path, stat, nm_is_immutable_fs(v_inode->i_sb) ? request_mask & STATX_BASIC_STATS : request_mask, query_flags);
#endif

    if (likely(res == 0)) {
        stat->ino = v_inode->i_ino;
        stat->dev = v_inode->i_sb->s_dev;
        stat->mode = nm_visible_mode(stat->mode);
        if (S_ISREG(v_inode->i_mode) && info->r_inode) nm_sync_inode_size(v_inode, info->r_inode);
        if (info->r_inode) nm_sync_inode_bytes(v_inode, info->r_inode);
#if defined(NM_HAS_KSTAT_ATTRIBUTES) && defined(NM_HAS_KSTAT_ATTRIBUTES_MASK)
        /* nothing the backing filesystem adds, but what a stock erofs file reports; squashfs has no getattr of its own */
        if (nm_is_immutable_fs(v_inode->i_sb)) {
            bool erofs = v_inode->i_sb->s_magic != SQUASHFS_MAGIC;
            stat->result_mask &= STATX_BASIC_STATS;
            stat->btime.tv_sec = stat->btime.tv_nsec = 0; /* f2fs fills it unasked */
            stat->attributes = attributes | (erofs ? STATX_ATTR_IMMUTABLE : 0);
            stat->attributes_mask = attributes_mask | (erofs ? STATX_ATTR_IMMUTABLE | STATX_ATTR_COMPRESSED : 0);
        }
#endif
    }
    return res;
}

static int nm_setattr(IDMAP_ARG struct dentry *dentry, struct iattr *attr)
{
    struct inode *v_inode = d_inode(dentry);
    struct nm_inode_info *info = v_inode->i_private;
    struct inode *r_inode;
    struct super_block *r_sb;
    int err;
    bool held;

    if (unlikely(!info)) return -EIO;
    if (!info->r_path.dentry) return 0;

    r_inode = d_backing_inode(info->r_path.dentry);
    /* notify_change() does not take the backing mount for writing: honour a read-only backing here */
    if ((info->r_path.mnt->mnt_flags & MNT_READONLY) || sb_rdonly(r_inode->i_sb)) return -EROFS;
    /* ia_file is the virtual file, whose private_data is not the backing filesystem's (as ovl_setattr does) */
    attr->ia_valid &= ~ATTR_FILE;
    r_sb = r_inode->i_sb;
    held = r_sb != v_inode->i_sb;
    if (held) sb_start_write(r_sb);
    inode_lock(r_inode);
    err = notify_change(IDMAP_CALL info->r_path.dentry, attr, NULL);
    inode_unlock(r_inode);
    if (held) sb_end_write(r_sb);

    if (likely(!err)) {
        if (attr->ia_valid & ATTR_SIZE) nm_sync_inode_size(v_inode, r_inode);
        if (attr->ia_valid & ATTR_MODE) v_inode->i_mode = nm_visible_mode(r_inode->i_mode);
        if (attr->ia_valid & ATTR_UID)  v_inode->i_uid = r_inode->i_uid;
        if (attr->ia_valid & ATTR_GID)  v_inode->i_gid = r_inode->i_gid;
        nm_sync_inode_times(v_inode, r_inode);
    }
    return err;
}

static const char *nm_get_link(struct dentry *dentry, struct inode *inode, struct delayed_call *done)
{
    struct nm_inode_info *info = inode->i_private;
    struct inode *real_inode;
    if (unlikely(!info || !info->r_path.dentry)) return ERR_PTR(-ECHILD);

    real_inode = info->r_inode;
    if (unlikely(!real_inode || !real_inode->i_nlink)) return ERR_PTR(-EINVAL);
    if (real_inode->i_op->get_link)
        return real_inode->i_op->get_link(dentry ? info->r_path.dentry : NULL, real_inode, done);

    return ERR_PTR(-EINVAL);
}

/** Directory operations **/
static int nm_dir_iterate_dir(struct file *file, struct dir_context *ctx)
{
    struct nm_inode_info *info = READ_ONCE(file_inode(file)->i_private);
    struct file *real_file = file->private_data;
    struct inode *r_dir = real_file ? file_inode(real_file) : NULL;
    bool shared = real_file && real_file->f_op->iterate_shared;
    int res;

    if (unlikely(!info)) return -ENODEV;
    /* iterate_dir() locked this inode only: the backing filesystem expects its own dir lock, taken as there */
    if (r_dir) { if (shared) inode_lock_shared(r_dir); else inode_lock(r_dir); }
    res = nm_iterate_view(file, ctx, real_file ? real_file->f_op : NULL, info->node, false, info->opaque);
    if (r_dir) { if (shared) inode_unlock_shared(r_dir); else inode_unlock(r_dir); }
    return res;
}

static struct dentry *nm_dir_lookup(struct inode *dir, struct dentry *dentry, unsigned int flags)
{
    struct nm_inode_info *info = dir->i_private;
    struct nm_rule_info rule_info = {0};
    struct inode *r_dir;
    struct nm_node *node;
    uid_t fsuid;
    bool uid_blocked = false, found = false, have_uid = false;

    if (unlikely(!info))
        goto negative_dentry;

    rcu_read_lock();
    node = nm_child_lookup(READ_ONCE(info->node), dentry->d_name.name, dentry->d_name.len);
    if (node) {
        uid_blocked = nm_is_uid_blocked_rcu((fsuid = current_fsuid().val));
        have_uid = true;
        if (!uid_blocked) found = nm_resolve_rule_from_node(node, fsuid, &rule_info, false);
    }
    rcu_read_unlock();
    if (found) return nm_materialize_rule(dir, dentry, &rule_info, flags);

    if (info->opaque) {
        if (!have_uid) uid_blocked = nm_is_uid_blocked(current_fsuid().val);
        if (!uid_blocked) goto negative_dentry;
    }

    if (!info->r_path.dentry)
        goto negative_dentry;
    if (!(r_dir = info->r_inode) || !r_dir->i_op || !r_dir->i_op->lookup) return ERR_PTR(-EOPNOTSUPP);
    {
        struct dentry *backing;

        if (IS_ERR((backing = nm_lookup_one_len_unlocked(dentry->d_name.name, info->r_path.dentry, dentry->d_name.len))))
            return backing;
        if (d_is_negative(backing)) {
            dput(backing);
            goto negative_dentry;
        }
        if (nm_inode_is_virtual(d_inode(backing))) {
            dput(backing);
            return ERR_PTR(-ELOOP);
        }
        rule_info = (struct nm_rule_info){
            .r_path = { .mnt = info->r_path.mnt },
            .v_ino = d_inode(backing)->i_ino,
            .key = (unsigned long)backing,
            .backing_child = true,
        };
        /* a folder has one dentry for each inode: two virtual folders with one backing would take the subfolder from each other.
         * The place tells them apart by path, not by inode: the folder above can be made again while the subfolder is in use */
        if (d_is_dir(backing)) rule_info.place = info->node ? info->node->path_hash : info->place;
        rule_info.r_path.dentry = backing;
        path_get(&rule_info.r_path);
        dput(backing);
        return nm_materialize_rule(dir, dentry, &rule_info, flags);
    }

negative_dentry:
    /* the filesystem below would take this folder for one of its own */
    if (flags & LOOKUP_RENAME_TARGET) {
        int err = nm_inode_permission(dir, MAY_WRITE | MAY_EXEC);
        return ERR_PTR(err ? err : -EPERM);
    }
    nm_hijack_dentry_ops(dir, dentry, true);
    d_drop(dentry);
    return NULL;
}

/** xattr proxying **/
struct nm_xattr_proxy {
    struct xattr_handler fake;
    const struct xattr_handler *orig;
};

static int nm_xattr_get(const struct xattr_handler *handler, struct dentry *dentry, struct inode *inode, const char *name, void *buffer, size_t size FLAGS_ARG)
{
    struct nm_xattr_proxy *proxy = container_of(handler, struct nm_xattr_proxy, fake);
    if (nm_inode_is_virtual(inode)) {
        struct nm_inode_info *info = inode->i_private;
        if (unlikely(!info || !info->r_path.dentry)) return -ENODATA;
        return __vfs_getxattr(info->r_path.dentry, info->r_inode, xattr_full_name(handler, name), buffer, size FLAGS_VAL);
    }

    return proxy->orig->get(proxy->orig, dentry, inode, name, buffer, size FLAGS_VAL);
}

#ifdef NM_HAS_XATTR__GET
static int nm_xattr__get(const struct xattr_handler *handler, struct dentry *dentry,
                         struct inode *inode, const char *name, void *buffer, size_t size)
{
    struct nm_xattr_proxy *proxy = container_of(handler, struct nm_xattr_proxy, fake);
    if (nm_inode_is_virtual(inode)) {
        struct nm_inode_info *info = inode->i_private;
        if (unlikely(!info || !info->r_path.dentry)) return -ENODATA;
        return __vfs_getxattr(info->r_path.dentry, info->r_inode, xattr_full_name(handler, name), buffer, size);
    }

    if (proxy->orig->__get)
        return proxy->orig->__get(proxy->orig, dentry, inode, name, buffer, size);
    return proxy->orig->get(proxy->orig, dentry, inode, name, buffer, size);
}
#endif

static int nm_xattr_set(const struct xattr_handler *handler, IDMAP_ARG struct dentry *dentry,
                        struct inode *inode, const char *name, const void *buffer, size_t size, int flags)
{
    struct nm_xattr_proxy *proxy = container_of(handler, struct nm_xattr_proxy, fake);
    if (nm_inode_is_virtual(inode)) {
        struct nm_inode_info *info = inode->i_private;
        struct super_block *r_sb;
        const char *full_name;
        int err;
        bool held;

        if (unlikely(!info || !info->r_path.dentry)) return -ENODATA;
        r_sb = d_backing_inode(info->r_path.dentry)->i_sb;
        /* vfs_setxattr() does not take the backing mount for writing: honour a read-only backing here, as nm_setattr */
        if ((info->r_path.mnt->mnt_flags & MNT_READONLY) || sb_rdonly(r_sb)) return -EROFS;
        full_name = xattr_full_name(handler, name);
        held = r_sb != inode->i_sb;
        if (held) sb_start_write(r_sb);
        if (buffer)
            err = vfs_setxattr(IDMAP_PATH(info->r_path) info->r_path.dentry, full_name, buffer, size, flags);
        else
            err = vfs_removexattr(IDMAP_PATH(info->r_path) info->r_path.dentry, full_name);
        if (held) sb_end_write(r_sb);
        return err;
    }
    return proxy->orig->set(proxy->orig, IDMAP_CALL dentry, inode, name, buffer, size, flags);
}

/** Superblock hooks **/
static int nm_shutdown_sync_fs(struct super_block *sb, int wait)
{
    struct nm_sop *nm_sop = nm_get_nm_sop(smp_load_acquire(&sb->s_op));
    if (current->pid == 1) nm_shutdown_release();
    if (nm_sop && nm_sop->orig_sop && nm_sop->orig_sop->sync_fs)
        return nm_sop->orig_sop->sync_fs(sb, wait);
    return 0;
}

static int nm_encode_fh(struct inode *inode, __u32 *fh, int *max_len, struct inode *parent)
{
    struct nm_sop *nm_sop;
    if (nm_inode_is_virtual(inode)) return -ESTALE;
    nm_sop = nm_get_nm_sop(smp_load_acquire(&inode->i_sb->s_op));
    if (!nm_sop || !nm_sop->orig_export_op || !nm_sop->orig_export_op->encode_fh)
        return -EOPNOTSUPP;
    return nm_sop->orig_export_op->encode_fh(inode, fh, max_len, parent);
}

/** Dentry revalidation **/
static int nm_d_revalidate_wrapper(struct dentry *dentry, unsigned int flags) {
    struct dentry *parent;
    struct qstr name;
    int ret;

    /* in RCU mode neither is freed before the walk ends */
    if (flags & LOOKUP_RCU) return nm_d_revalidate_common(d_inode(READ_ONCE(dentry->d_parent)), &dentry->d_name, dentry, flags);
    parent = nm_hold_place(dentry, &name);
    if (IS_ERR(parent)) return PTR_ERR(parent);
    ret = nm_d_revalidate_common(d_inode(parent), &name, dentry, flags);
    dput(parent);
    kfree(name.name);
    return ret;
}

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 14, 0)
    #define nm_d_revalidate_fn nm_d_revalidate_common
#else
    #define nm_d_revalidate_fn nm_d_revalidate_wrapper
#endif

/* after the shutdown release a virtual dentry goes with its last user: a cached one keeps the backing mount busy */
static int nm_d_delete(const struct dentry *dentry) { return READ_ONCE(nm_shutdown_released); }

/* what the filesystem made for the entry (its d_init) is freed by the table that made it: FUSE of Android has such memory */
static void nm_d_release(struct dentry *dentry)
{
    const struct dentry_operations *orig = dentry->d_sb->__s_d_op;
    if (orig && orig->d_release) orig->d_release(dentry);
}

static const struct dentry_operations nm_dops = {
    .d_revalidate = nm_d_revalidate_fn,
    .d_weak_revalidate = nm_d_revalidate_wrapper,
    .d_delete = nm_d_delete,
    .d_release = nm_d_release,
};

static bool nm_prepend(char *buf, char **at, const char *s, size_t len)
{
    if ((size_t)(*at - buf) < len) return false;
    *at -= len;
    memcpy(*at, s, len);
    return true;
}

/* the path of a dropped dentry for /proc, from the names up to the root of the mount; "(deleted)" only when the file is */
static char *nm_dname(struct dentry *dentry, char *buf, int len)
{
    struct inode *inode = d_inode(dentry);
    const struct nm_mount_at *mounts = NULL, *m;
    struct nm_inode_info *info;
    struct dentry *d, *parent;
    struct nm_sop *nm_sop;
    char *at = buf + len;
    bool fits, gone;

    rcu_read_lock();
    list_for_each_entry_rcu(nm_sop, &nm_sb_list, list)
        if (nm_sop->sb == dentry->d_sb) {
            mounts = smp_load_acquire(&nm_sop->mounts);
            break;
        }
    info = inode && nm_inode_is_virtual(inode) ? rcu_dereference(inode->i_private) : NULL;
    gone = !inode || (info ? info->r_path.dentry && nm_backing_gone(info->r_path.dentry) : !inode->i_nlink);
    fits = len > 0 && nm_prepend(buf, &at, "", 1) && (!gone || nm_prepend(buf, &at, " (deleted)", 10));
    for (d = dentry; fits; d = parent) {
        char *end = at;
        unsigned int seq;

        inode = READ_ONCE(d->d_inode);
        for (m = mounts; m && !(m->root == d && inode && m->ino == inode->i_ino); m = m->next);
        if (m) fits = nm_prepend(buf, &at, m->path, m->len);
        if (m || IS_ROOT(d)) break;
        do {
            at = end;
            seq = raw_seqcount_begin(&d->d_seq);
            parent = READ_ONCE(d->d_parent);
            fits = nm_prepend(buf, &at, READ_ONCE(d->d_name.name), READ_ONCE(d->d_name.len)) && nm_prepend(buf, &at, "/", 1);
        } while (read_seqcount_retry(&d->d_seq, seq));
    }
    rcu_read_unlock();
    return fits ? at : ERR_PTR(-ENAMETOOLONG);
}

static const struct dentry_operations nm_dropped_dops = {
    .d_revalidate = nm_d_revalidate_fn,
    .d_weak_revalidate = nm_d_revalidate_wrapper,
    .d_delete = nm_d_delete,
    .d_release = nm_d_release,
    .d_dname = nm_dname,
};

/** Ops tables **/
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 16, 0)
static const struct file_operations nm_file_fops_mmap_prepare = {
    .owner = THIS_MODULE,
    .llseek = nm_llseek,
    .open = nm_open,
    .release = nm_release,
    .read_iter = nm_read_iter,
    .write_iter = nm_write_iter,
    .mmap_prepare = nm_mmap_prepare,
    .unlocked_ioctl = nm_unlocked_ioctl,
#ifdef CONFIG_COMPAT
    .compat_ioctl = nm_compat_ioctl,
#endif
    .splice_read = nm_splice_read,
    .splice_write = nm_splice_write,
    .fsync = nm_fsync,
    .fallocate = nm_fallocate,
};
#endif

static const struct file_operations nm_file_fops = {
    .owner = THIS_MODULE,
    .llseek = nm_llseek,
    .open = nm_open,
    .release = nm_release,
    .read_iter = nm_read_iter,
    .write_iter = nm_write_iter,
    .mmap = nm_mmap,
    .unlocked_ioctl = nm_unlocked_ioctl,
#ifdef CONFIG_COMPAT
    .compat_ioctl = nm_compat_ioctl,
#endif
    .splice_read = nm_splice_read,
    .splice_write = nm_splice_write,
    .fsync = nm_fsync,
    .fallocate = nm_fallocate,
};

static const struct inode_operations nm_file_iops = {
    .getattr = nm_getattr,
    .setattr = nm_setattr,
    .listxattr = nm_listxattr,
    .get_link = nm_get_link,
    .fiemap = nm_fiemap,
#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 13, 0)
    .fileattr_get = nm_fileattr_get,
#endif
};

#if LINUX_VERSION_CODE < KERNEL_VERSION(5, 13, 0)
/* before 5.13 lsattr -d reaches the directory's ioctl, not fileattr_get: only the two read-only flag queries are passed
 * to the backing directory, which answers them without a lock or write access; every other ioctl stays ENOTTY */
static long nm_dir_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
    struct file *real_file = file->private_data;

    if (cmd != FS_IOC_GETFLAGS && cmd != FS_IOC_FSGETXATTR) return -ENOTTY;
    if (!real_file || !real_file->f_op->unlocked_ioctl) return -ENOTTY;
    return real_file->f_op->unlocked_ioctl(real_file, cmd, arg);
}

#ifdef CONFIG_COMPAT
static long nm_dir_compat_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
    struct file *real_file = file->private_data;

    if (cmd != FS_IOC32_GETFLAGS && cmd != FS_IOC_FSGETXATTR) return -ENOTTY;
    if (!real_file || !real_file->f_op->compat_ioctl) return -ENOTTY;
    return real_file->f_op->compat_ioctl(real_file, cmd, arg);
}
#endif
#endif

/* overlayfs keeps a place of its own that only its llseek moves: a real position goes on to the backing directory, a
 * virtual cursor never does. The backing's answer does not count: it may bound offsets that its iterate takes */
static loff_t nm_dir_llseek(struct file *file, loff_t offset, int whence)
{
    struct file *real_file = file->private_data;
    loff_t ret = default_llseek(file, offset, whence);

    if (ret >= 0 && real_file && !nm_rd_is_virtual(nm_rd_get(file, false), ret, nm_rd_compat()))
        vfs_llseek(real_file, ret, SEEK_SET);
    return ret;
}

static const struct file_operations nm_dir_fops = {
    .owner = THIS_MODULE,
    .open = nm_open,
    .release = nm_release,
    .llseek = nm_dir_llseek,
    .read = generic_read_dir,
    .iterate_shared = nm_dir_iterate_dir,
#if defined(NM_HAS_ITERATE)
    .iterate = nm_dir_iterate_dir,
#endif
#if LINUX_VERSION_CODE < KERNEL_VERSION(5, 13, 0)
    .unlocked_ioctl = nm_dir_ioctl,
#ifdef CONFIG_COMPAT
    .compat_ioctl = nm_dir_compat_ioctl,
#endif
#endif
};

static const struct inode_operations nm_dir_iops = {
    .lookup = nm_dir_lookup,
    .getattr = nm_getattr,
    .setattr = nm_setattr,
    .listxattr = nm_listxattr,
    .fiemap = nm_fiemap,
#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 13, 0)
    .fileattr_get = nm_fileattr_get,
#endif
};

/* --- Hijacking Management --- */

static void nm_install_export_hook(struct nm_sop *nm_sop)
{
    struct super_block *sb = nm_sop->sb;
    if (!sb->s_export_op || !sb->s_export_op->encode_fh || nm_sop->orig_export_op) return;
    nm_sop->orig_export_op = sb->s_export_op;
    nm_sop->fake_export_op = *sb->s_export_op;
    nm_sop->fake_export_op.encode_fh = nm_encode_fh;
    smp_store_release(&sb->s_export_op, &nm_sop->fake_export_op);
    nm_debug("export_ops hijacked for dev: 0x%x\n", sb->s_dev);
}

static int nm_hijack_superblock(struct super_block *sb, bool with_xattr)
{
    struct nm_sop *nm_sop = nm_get_nm_sop(smp_load_acquire(&sb->s_op));
    lockdep_assert_held(&nm_mutex);

    if (!nm_sop) {
        if (!with_xattr && (sb_rdonly(sb) || nm_is_pseudo_fs(sb))) return 0;
        bool kernfs = with_xattr && nm_is_kernfs(sb);
        if (kernfs) {
            list_for_each_entry(nm_sop, &nm_sb_list, list)
                if (nm_sop->sb == sb) return 0;
        }
        if (!(nm_sop = kzalloc(sizeof(*nm_sop), GFP_KERNEL))) return -ENOMEM;
        nm_sop->orig_sop = sb->s_op;
        nm_sop->sb = sb;
        if (!kernfs) {
            nm_sop->fake_sop = *sb->s_op;
            nm_sop->fake_sop.put_super = nm_hijacked_put_super;
            if (with_xattr) {
                nm_sop->fake_sop.drop_inode = nm_hijacked_drop_inode;
                nm_sop->fake_sop.evict_inode = nm_hijacked_evict_inode;
            }
            if (!sb_rdonly(sb) && !nm_is_pseudo_fs(sb))
                nm_sop->fake_sop.sync_fs = nm_shutdown_sync_fs;
            smp_store_release(&sb->s_op, &nm_sop->fake_sop);
            if (with_xattr) nm_install_export_hook(nm_sop);
        }
        list_add_tail_rcu(&nm_sop->list, &nm_sb_list);
        nm_debug("Superblock successfully hijacked for dev: 0x%x\n", sb->s_dev);
    } else if (!with_xattr || nm_sop->fake_xattr) {
        return 0;
    } else {
        WRITE_ONCE(nm_sop->fake_sop.drop_inode, nm_hijacked_drop_inode);
        WRITE_ONCE(nm_sop->fake_sop.evict_inode, nm_hijacked_evict_inode);
        nm_install_export_hook(nm_sop);
    }

    if (with_xattr && sb->s_xattr) {
        const struct xattr_handler **new_array;
        struct nm_xattr_proxy *proxies;
        int count = 0;

        while (sb->s_xattr[count]) count++;
        if (!(new_array = kmalloc((count + 1) * sizeof(void *) + (count * sizeof(*proxies)), GFP_KERNEL))) return -ENOMEM;
        proxies = (void *)(new_array + count + 1);
        new_array[count] = NULL;
        for (int i = 0; i < count; i++) {
            proxies[i].orig = sb->s_xattr[i];
            proxies[i].fake = *sb->s_xattr[i];
            if (proxies[i].fake.get) proxies[i].fake.get = nm_xattr_get;
#ifdef NM_HAS_XATTR__GET
            if (proxies[i].fake.__get) proxies[i].fake.__get = nm_xattr__get;
#endif
            if (proxies[i].fake.set) proxies[i].fake.set = nm_xattr_set;
            new_array[i] = &proxies[i].fake;
        }
        nm_sop->orig_xattr = (const struct xattr_handler **)sb->s_xattr;
        nm_sop->fake_xattr = new_array;
        smp_store_release((const struct xattr_handler ***)&sb->s_xattr, new_array);
        nm_debug("xattr handlers successfully hijacked for dev: 0x%x\n", sb->s_dev);
    }

    return 0;
}

/* the filesystem's llseek may bound offsets below the virtual cursors (s_maxbytes) */
static loff_t nm_hijacked_dir_llseek(struct file *file, loff_t offset, int whence)
{
    struct nm_dir_ops *ops = nm_get_nm_fop(file->f_op);

    if (whence == SEEK_SET && nm_rd_is_virtual(nm_rd_get(file, false), offset, nm_rd_compat()))
        return vfs_setpos(file, offset, OFFSET_MAX);
    return ops->orig_fop->llseek(file, offset, whence);
}

static int nm_hijacked_dir_release(struct inode *inode, struct file *file)
{
    struct nm_dir_ops *ops = nm_get_nm_fop(file->f_op);

    nm_rd_forget(file);
    return ops && ops->orig_fop && ops->orig_fop->release ? ops->orig_fop->release(inode, file) : 0;
}

/* the names of a dropped dentry end at the root of its filesystem: nm_dname needs the place of that */
static int nm_note_mount(const struct path *in)
{
    const struct dentry *root = in->mnt->mnt_root;
    const unsigned long ino = d_backing_inode(root)->i_ino;
    struct path at = { .mnt = in->mnt, .dentry = in->mnt->mnt_root };
    struct nm_mount_at *m;
    struct nm_sop *nm_sop;
    char *buf, *p;
    int err = 0;
    size_t len;

    lockdep_assert_held(&nm_mutex);
    list_for_each_entry(nm_sop, &nm_sb_list, list)
        if (nm_sop->sb == root->d_sb) break;
    if (&nm_sop->list == &nm_sb_list) return 0;
    for (m = nm_sop->mounts; m; m = m->next)
        if (m->root == root && m->ino == ino) return 0;

    if (!(buf = kmalloc(PATH_MAX, GFP_KERNEL))) return -ENOMEM;
    p = d_path(&at, buf, PATH_MAX);
    if (!IS_ERR(p)) {
        len = strlen(p);
        /* a rule for the mounted folder itself drops its entry, and d_path() says so */
        if (d_unhashed(root) && len > 10 && !strcmp(p + len - 10, " (deleted)")) len -= 10;
        if (len == 1 && *p == '/') len = 0;
        if ((m = kmalloc(sizeof(*m) + len, GFP_KERNEL))) {
            m->next = nm_sop->mounts;
            m->root = root;
            m->ino = ino;
            m->len = len;
            memcpy(m->path, p, len);
            smp_store_release(&nm_sop->mounts, m);
        } else err = -ENOMEM;
    }
    kfree(buf);
    return err;
}

static inline int nm_hijack_dir_ops(struct nm_node *node, const struct path *at)
{
    struct inode *inode = d_backing_inode(at->dentry);
    const struct inode_operations *iop = smp_load_acquire(&inode->i_op);
    const struct file_operations *fop = smp_load_acquire(&inode->i_fop);
    struct nm_dir_ops *ops = nm_get_nm_iop(iop);
    int err;

    if (!ops) ops = nm_get_nm_fop(fop);
    if (ops) {
        struct nm_node *old = rcu_dereference_protected(ops->node, lockdep_is_held(&nm_mutex));
        if (old == node) return 0;
        if (old && !rcu_access_pointer(old->children) && !rcu_access_pointer(old->rules)) {
            atomic_inc(&node->refs);
            old = xchg(&ops->node, node);
            nm_node_put(old);
            return 0;
        }
        return -EBUSY;
    }
    bool iterate = fop && (fop->iterate_shared
#if defined(NM_HAS_ITERATE)
        || fop->iterate
#endif
    );

    if (!iop && !iterate) return -EOPNOTSUPP;
    if (!(ops = kmalloc(sizeof(*ops), GFP_KERNEL))) return -ENOMEM;
    if ((err = nm_hijack_superblock(inode->i_sb, true)) || (err = nm_note_mount(at))) {
        kfree(ops);
        return err;
    }

    ops->orig_iop = iop;
    ops->orig_fop = fop;
    ops->orig_dops = NULL;
    ops->node = node;
    /* these keep the stock entry an excluded uid looked up: it needs the revalidation, or everybody gets that entry */
    ops->sb_pseudo = nm_is_pseudo_fs(inode->i_sb) && !nm_has_own_tree(inode->i_sb);
    if (iop) {
        ops->fake_iop = *iop;
        ops->fake_iop.lookup = nm_hijacked_lookup;
        if (iop->atomic_open) ops->fake_iop.atomic_open = nm_hijacked_atomic_open;
        ops->fake_iop.unlink = nm_hijacked_unlink;
        ops->fake_iop.rename = nm_hijacked_rename;
        ops->fake_iop.rmdir  = nm_hijacked_rmdir;
        if (iop->link) ops->fake_iop.link = nm_hijacked_link;
    }
    if (fop) {
        ops->fake_fop = *fop;
        ops->fake_fop.owner = THIS_MODULE;
        if (iterate) {
            ops->fake_fop.release = nm_hijacked_dir_release;
            if (fop->llseek) ops->fake_fop.llseek = nm_hijacked_dir_llseek;
        }
        if (fop->iterate_shared) ops->fake_fop.iterate_shared = nm_hijacked_iterate_dir;
#if defined(NM_HAS_ITERATE)
        if (fop->iterate) ops->fake_fop.iterate = nm_hijacked_iterate_dir;
#endif
    }
    atomic_inc(&node->refs);
    if (iop) smp_store_release(&inode->i_op, &ops->fake_iop);
    if (fop) smp_store_release(&inode->i_fop, &ops->fake_fop);

    nm_debug("Successfully hijacked VFS ops for parent dir (ino: %lu)\n", (unsigned long)inode->i_ino);
    return 0;
}

#define DCACHE_OPS (DCACHE_OP_HASH | DCACHE_OP_COMPARE | DCACHE_OP_DELETE | DCACHE_OP_PRUNE | DCACHE_OP_REAL)

/* a kernfs keeps its own s_op: it is found in the list only */
static struct nm_sop *nm_sop_of_rcu(struct super_block *sb)
{
    struct nm_sop *nm_sop = nm_get_nm_sop(smp_load_acquire(&sb->s_op));

    if (nm_sop) return nm_sop;
    list_for_each_entry_rcu(nm_sop, &nm_sb_list, list)
        if (nm_sop->sb == sb) return nm_sop;
    return NULL;
}

/* the superblock's copy of @orig with nm_d_revalidate; copies are never freed before the superblock is unhooked,
 * so a dentry renamed out of a hijacked dir keeps a valid d_op, and there is one copy per original table */
static const struct dentry_operations *nm_sb_fake_dops(struct super_block *sb, const struct dentry_operations *orig)
{
    struct nm_fake_dops *f, *head, *n;
    struct nm_sop *nm_sop;

    rcu_read_lock();
    nm_sop = nm_sop_of_rcu(sb);
    for (f = nm_sop ? smp_load_acquire(&nm_sop->fake_dops_list) : NULL; f; f = f->next)
        if (f->orig == orig) break;
    rcu_read_unlock();
    if (f || !nm_sop) return f ? &f->fake : NULL;

    if (!(n = kmalloc(sizeof(*n), GFP_KERNEL))) return NULL;
    n->fake = *orig;
    n->fake.d_revalidate = nm_d_revalidate_fn;
    n->dropped = n->fake;
    if (!orig->d_dname) n->dropped.d_dname = nm_dname;
    n->orig = orig;
    rcu_read_lock();
    if (!(nm_sop = nm_sop_of_rcu(sb))) {
        rcu_read_unlock();
        kfree(n);
        return NULL;
    }
    do {
        head = smp_load_acquire(&nm_sop->fake_dops_list);
        for (f = head; f; f = f->next)
            if (f->orig == orig) break;
        if (f) break;
        n->next = head;
    } while (cmpxchg(&nm_sop->fake_dops_list, head, n) != head);
    rcu_read_unlock();
    if (f) {
        kfree(n);
        return &f->fake;
    }
    return &n->fake;
}

static void nm_hijack_dentry_ops(struct inode *dir, struct dentry *dentry, bool injected)
{
    const struct dentry_operations *orig, *fake = NULL;
    struct nm_dir_ops *iop;
    typeof(dentry->d_flags) new_flags;

    if (unlikely(!dentry || !dir)) return;
    if (likely(READ_ONCE(dentry->d_op) == &nm_dops)) return;
    iop = nm_get_nm_iop(smp_load_acquire(&dir->i_op));
    orig = READ_ONCE(dentry->d_op);
    if (unlikely(!injected && !iop && orig) || nm_is_our_dops(iop, orig)) return;
    /* allocated before d_lock; a failed allocation leaves the dentry's own d_op */
    if (!injected && orig && !(fake = nm_sb_fake_dops(dir->i_sb, orig))) return;

    spin_lock(&dentry->d_lock);
    orig = dentry->d_op;
    if (nm_is_our_dops(iop, orig)) {
        spin_unlock(&dentry->d_lock);
        return;
    }

    if (injected || !orig) {
        new_flags = dentry->d_flags & ~DCACHE_OPS;
        new_flags |= (DCACHE_OP_REVALIDATE | DCACHE_OP_WEAK_REVALIDATE);
        if (injected) new_flags |= DCACHE_OP_DELETE;
        dentry->d_op = &nm_dops;
        smp_store_release(&dentry->d_flags, new_flags);
    } else if (iop && fake && container_of(fake, struct nm_fake_dops, fake)->orig == orig) {
        /* the dir's first original table: the one its revalidate falls back to, as before */
        if (!smp_load_acquire(&iop->orig_dops)) cmpxchg(&iop->orig_dops, NULL, orig);
        new_flags = dentry->d_flags | DCACHE_OP_REVALIDATE;
        dentry->d_op = fake;
        smp_store_release(&dentry->d_flags, new_flags);
    }

    spin_unlock(&dentry->d_lock);
}

static void nm_clear_dops_sb(struct super_block *sb)
{
    struct inode *inode;
    struct dentry *dentry;
    spin_lock(&sb->s_inode_list_lock);
    list_for_each_entry(inode, &sb->s_inodes, i_sb_list) {
        bool is_virtual = nm_inode_is_virtual(inode);
        spin_lock(&inode->i_lock);
        for_each_alias(dentry, inode) {
            const struct dentry_operations *dop, *orig = NULL;
            spin_lock(&dentry->d_lock);
            dop = dentry->d_op;
            if (dop && dop->d_revalidate == nm_d_revalidate_fn) {
                orig = nm_dops_orig(dop);
                if (orig) {
                    dentry->d_op = orig;
                    if (!orig->d_revalidate)
                        dentry->d_flags &= ~DCACHE_OP_REVALIDATE;
                } else {
                    /* no operation is called but the one that frees the filesystem's memory for it */
                    orig = sb->__s_d_op;
                    dentry->d_op = orig && orig->d_release && !orig->d_iput ? orig : NULL;
                    dentry->d_flags &= ~(DCACHE_OP_REVALIDATE | DCACHE_OP_WEAK_REVALIDATE |
                                         DCACHE_OPS | DCACHE_DONTCACHE);
                }
            }
            spin_unlock(&dentry->d_lock);

            if (is_virtual)
                d_drop(dentry);
        }
        spin_unlock(&inode->i_lock);
    }
    spin_unlock(&sb->s_inode_list_lock);
}

static void nm_sop_rcu_free(struct rcu_head *head)
{
    struct nm_sop *nm_sop = container_of(head, struct nm_sop, rcu);
    struct nm_fake_dops *f, *next;
    struct nm_mount_at *m;

    kfree(nm_sop->fake_xattr);
    while ((m = nm_sop->mounts)) {
        nm_sop->mounts = m->next;
        kfree(m);
    }
    /* the superblock's dentries are gone (put_super) or reset (nm_clear_dops_sb at exit) */
    for (f = nm_sop->fake_dops_list; f; f = next) {
        next = f->next;
        kfree(f);
    }
    kfree(nm_sop);
}

static void nm_unhook_superblock_locked(struct nm_sop *nm_sop)
{
    struct super_block *sb = nm_sop->sb;

    if (READ_ONCE(sb->s_op) == &nm_sop->fake_sop)
        smp_store_release(&sb->s_op, nm_sop->orig_sop);
    if (nm_sop->orig_export_op && READ_ONCE(sb->s_export_op) == &nm_sop->fake_export_op)
        smp_store_release(&sb->s_export_op, nm_sop->orig_export_op);
    if (nm_sop->fake_xattr && READ_ONCE(sb->s_xattr) == nm_sop->fake_xattr)
        smp_store_release((const struct xattr_handler ***)&sb->s_xattr, nm_sop->orig_xattr);
    list_del_rcu(&nm_sop->list);
    call_rcu(&nm_sop->rcu, nm_sop_rcu_free);
}

static void nm_restore_superblocks(void)
{
    struct nm_sop *nm_sop, *tmp;
    struct inode *inode;
    list_for_each_entry_safe(nm_sop, tmp, &nm_sb_list, list) {
        struct super_block *sb = nm_sop->sb;

        nm_clear_dops_sb(sb);
        shrink_dcache_sb(sb);
        spin_lock(&sb->s_inode_list_lock);
        list_for_each_entry(inode, &sb->s_inodes, i_sb_list)
            nm_destroy_hijacked_inode(inode);
        spin_unlock(&sb->s_inode_list_lock);
        nm_unhook_superblock_locked(nm_sop);
        nm_debug("Successfully cured superblock for dev: 0x%x\n", sb->s_dev);
    }
}

/*** Module Management ***/

/** Allocations **/
static struct nm_child_array *nm_alloc_child_array(int count)
{
    u16 slots = nm_child_slots_for(count);
    size_t sz = ALIGN(sizeof(struct nm_child_array) + slots * sizeof(u32), 8) + count * sizeof(struct nm_child);
    struct nm_child_array *array = kmalloc(sz, GFP_KERNEL);
    if (array) {
        array->count = count;
        array->bucket_slots = slots;
    }
    return array;
}

static struct nm_rule_array *nm_alloc_rule_array(int count)
{
    struct nm_rule_array *arr = kmalloc(sizeof(struct nm_rule_array) + count * sizeof(struct nm_rule), GFP_KERNEL);
    if (arr) arr->count = count;
    return arr;
}

static struct nm_node *nm_alloc_node(const char *path, u16 len, u32 hash)
{
    struct nm_node *node = kzalloc(sizeof(*node) + len + 1, GFP_KERNEL);
    if (!node) return ERR_PTR(-ENOMEM);

    atomic_set(&node->refs, 1);
    memcpy(node->path, path, len);
    node->path_len = len;
    node->own_names = len;
    node->path_hash = hash;
    node->v_ino = hash;
    return node;
}

/** Child array operations **/
static void nm_rebuild_children(struct nm_child_array *array, struct nm_child_array *old, struct nm_child extra, int skip)
{
    int count = old ? old->count : 0;
    struct nm_child *entries = nm_entries(array);
    u16 b;

    if (!array->bucket_slots) {
        int at = 0;
        for (int i = 0; i < count; i++)
            if (i != skip) entries[at++] = nm_entries(old)[i];
        if (extra.node) entries[at] = extra;
        return;
    }

    memset(array->starts, 0, array->bucket_slots * sizeof(u32));
    for (int i = 0; i < count; i++)
        if (i != skip) array->starts[nm_child_bucket(array, nm_entries(old)[i].hash)]++;
    if (extra.node) array->starts[nm_child_bucket(array, extra.hash)]++;

    for (b = 1; b < array->bucket_slots; b++)
        array->starts[b] += array->starts[b - 1];

    for (int i = count - 1; i >= 0; i--) {
        if (i == skip) continue;
        struct nm_child *child = &nm_entries(old)[i];
        entries[--array->starts[nm_child_bucket(array, child->hash)]] = *child;
    }
    if (extra.node)
        entries[--array->starts[nm_child_bucket(array, extra.hash)]] = extra;
}

static bool nm_rules_need_readdir(struct nm_node *node, struct nm_rule_array *rules)
{
    if (!rules) return false;
    for (int i = 0; i < rules->count; i++)
        if (nm_rule_needs_readdir(node, &rules->rules[i])) return true;
    return false;
}

static inline bool nm_node_needs_proxy(struct nm_node *node, struct nm_rule_array *rules)
{
    bool known;
    if (!rules) return false;
    known = (node->flags & NM_NODE_STOCK_ABSENT) ||
            ((node->flags & NM_NODE_STOCK_EXISTS) && (node->flags & NM_NODE_STOCK_SAME_TYPE) &&
             node->v_ino == node->stock_ino);
    for (int i = 0; i < rules->count; i++) {
        struct nm_rule *r = &rules->rules[i];
        if (r->flags & NM_FLAG_WHITEOUT) {
            if (!(node->flags & NM_NODE_STOCK_ABSENT)) return true;
            continue;
        }
        if ((r->flags & NM_FLAG_IS_DIR) && !known) return true;
        if (r->r_path.dentry) {
            struct inode *inode = d_backing_inode(r->r_path.dentry);
            if (inode && !S_ISREG(inode->i_mode) && !known) return true;
            if (!known && nm_rule_needs_readdir(node, r)) return true;
        }
    }
    return false;
}

/* compares the path of node with the names of its folder dentry, from the end up to the name that ends at stop. Returns where
 * the first other name ends, below stop (or 0) without one */
static u16 nm_own_names(struct dentry *dentry, struct nm_node *node, u16 stop)
{
    struct dentry *d = dget(dentry), *up;
    int end = node->path_len, start;
    bool same = true;

    while (end >= stop && end > 0) {
        /* the root of a mount has no name to compare; one in memory is mounted where it is seen, no link leads there from above */
        if (IS_ROOT(d) && (d->d_sb->s_magic == TMPFS_MAGIC || d->d_sb->s_magic == RAMFS_MAGIC)) { end = 0; break; }
        for (start = end; node->path[start - 1] != '/'; start--) {}
        spin_lock(&d->d_lock);
        same = d->d_name.len == end - start && !memcmp(d->d_name.name, node->path + start, end - start);
        spin_unlock(&d->d_lock);
        if (!same) break;
        up = dget_parent(d);
        dput(d);
        d = up;
        end = start - 1;
    }
    dput(d);
    return end;
}

static void nm_put_pinned_path_locked(struct nm_node *node)
{
    if (node->pinned_path.dentry) {
        struct path pinned = node->pinned_path;
        node->own_names = nm_own_names(pinned.dentry, node, 1);
        node->pinned_path = (struct path){ .mnt = NULL, .dentry = NULL };
        path_put(&pinned);
    }
}

static void nm_publish_child_view_locked(struct nm_node *node, struct nm_child_array *children)
{
    struct nm_child_array *old = rcu_dereference_protected(node->children, lockdep_is_held(&nm_mutex));

    if (children) {
        struct nm_child *ents = nm_entries(children);
        int i;

        children->bloom[0] = 0;
        children->bloom[1] = 0;
        for (i = 0; i < children->count; i++) {
            children->bloom[0] |= 1ull << (ents[i].hash & 63);
            children->bloom[1] |= 1ull << ((ents[i].hash >> 6) & 63);
        }
    }
    rcu_assign_pointer(node->children, children);
    if (!children) {
        WRITE_ONCE(node->readdir_count, 0);
        WRITE_ONCE(node->needs_proxy_count, 0);
        nm_put_pinned_path_locked(node);
    }
    if (old) kfree_rcu(old, rcu);
}

static int nm_inject_child_locked(struct nm_node *parent, struct nm_node *child_node, const char *name, size_t name_len)
{
    struct nm_child_array *array, *old = rcu_dereference_protected(parent->children, lockdep_is_held(&nm_mutex));
    int count = old ? old->count : 0;

    if (unlikely(!name_len || name_len > NAME_MAX)) return -EINVAL;
    if (nm_find_child(parent, name, name_len)) return -EEXIST;
    child_node->name_len = name_len;
    struct nm_child child = { .node = child_node, .hash = nm_name_hash(name, name_len) };
    child_node->name_hash = (u16)child.hash;

    if (!(array = nm_alloc_child_array(count + 1))) return -ENOMEM;
    if (old && old->bucket_slots && array->bucket_slots == old->bucket_slots) {
        u32 bucket = nm_child_bucket(array, child.hash), pos = old->starts[bucket + 1];
        u16 i;
        for (i = 0; i <= bucket; i++) array->starts[i] = old->starts[i];
        for (; i < array->bucket_slots; i++) array->starts[i] = old->starts[i] + 1;
        memcpy(nm_entries(array), nm_entries(old), pos * sizeof(struct nm_child));
        nm_entries(array)[pos] = child;
        memcpy(nm_entries(array) + pos + 1, nm_entries(old) + pos, (count - pos) * sizeof(struct nm_child));
    } else nm_rebuild_children(array, old, child, -1);

    WRITE_ONCE(child_node->parent, parent);
    atomic_inc(&parent->refs);
    if (nm_rules_need_readdir(child_node, rcu_dereference_protected(child_node->rules, lockdep_is_held(&nm_mutex))))
        WRITE_ONCE(parent->readdir_count, parent->readdir_count + 1);
    if (nm_node_needs_proxy(child_node, rcu_dereference_protected(child_node->rules, lockdep_is_held(&nm_mutex))))
        WRITE_ONCE(parent->needs_proxy_count, parent->needs_proxy_count + 1);
    nm_publish_child_view_locked(parent, array);
    return 0;
}

static struct nm_node *nm_delete_child_locked(struct nm_node *node, bool clear)
{
    struct nm_node *parent = node->parent;
    struct nm_child_array *old, *array = NULL;

    if (!parent) return NULL;
    if (!(old = rcu_dereference_protected(parent->children, lockdep_is_held(&nm_mutex)))) return parent;
    if (!clear) {
        u32 bucket = 0;
        int pos = 0, end = old->count;
        if (old->bucket_slots) {
            bucket = nm_child_bucket(old, node->name_hash);
            pos = old->starts[bucket];
            end = old->starts[bucket + 1];
        }
        for (; pos < end && nm_entries(old)[pos].node != node; pos++) {}
        if (pos == end) return parent;
        if (old->count > 1) {
            int new_count = old->count - 1;
            if (!(array = nm_alloc_child_array(new_count))) return ERR_PTR(-ENOMEM);
            if (array->bucket_slots && array->bucket_slots == old->bucket_slots) {
                u16 i;
                for (i = 0; i <= bucket; i++) array->starts[i] = old->starts[i];
                for (; i < array->bucket_slots; i++) array->starts[i] = old->starts[i] - 1;
                memcpy(nm_entries(array), nm_entries(old), pos * sizeof(struct nm_child));
                memcpy(nm_entries(array) + pos, nm_entries(old) + pos + 1, (new_count - pos) * sizeof(struct nm_child));
            } else nm_rebuild_children(array, old, (struct nm_child){0}, pos);
        }
    }
    nm_publish_child_view_locked(parent, array);
    if (array && nm_rules_need_readdir(node, rcu_dereference_protected(node->rules, lockdep_is_held(&nm_mutex))))
        WRITE_ONCE(parent->readdir_count, parent->readdir_count - 1);
    if (array && nm_node_needs_proxy(node, rcu_dereference_protected(node->rules, lockdep_is_held(&nm_mutex))))
        WRITE_ONCE(parent->needs_proxy_count, parent->needs_proxy_count - 1);
    return parent;
}

/** Node / Rules array management **/

static struct nm_node *nm_find_node(const char *path, u16 len, u32 hash)
{
    struct nm_node *node;
    hash_for_each_possible(nm_nodes_ht, node, ht_node, hash) {
        if (node->path_hash == hash && node->path_len == len && !memcmp(node->path, path, len)) return node;
    }
    return NULL;
}

/* a dir without a backing shows the dates of the real dir its first rule comes from, a stock dir its own: copied once, so
 * they stay when the inode is made again and nothing holds the real dir */
static void nm_set_node_dates(struct nm_node *node, const struct path *real)
{
    struct kstat stat;

    if (node->has_dates || !real->dentry) return;
#if LINUX_VERSION_CODE < KERNEL_VERSION(4, 11, 0) && !defined(NM_HAS_GETATTR_REQUEST_MASK)
    if (vfs_getattr_nosec(real, &stat)) return;
#else
    if (vfs_getattr_nosec(real, &stat, STATX_BASIC_STATS, 0)) return;
#endif
    node->atime = stat.atime;
    node->mtime = stat.mtime;
    node->ctime = stat.ctime;
    smp_store_release(&node->has_dates, true);
}

static void nm_resolve_anchor_locked(struct nm_node *node, bool hidden)
{
    struct path anchor;
    struct inode *inode;

    if (kern_path(node->path, hidden ? 0 : LOOKUP_FOLLOW, &anchor)) return;
    inode = d_backing_inode(anchor.dentry);
    if (!S_ISDIR(inode->i_mode) || (hidden && nm_is_pseudo_fs(inode->i_sb))) {
        path_put(&anchor);
        return;
    }

    node->v_ino = inode->i_ino;
    nm_set_node_dates(node, &anchor);
    if (!nm_inode_is_virtual(inode)) {
        node->flags |= NM_NODE_HAS_ANCHOR;
        node->own_names = nm_own_names(anchor.dentry, node, 1);
    }
    if (!hidden) d_drop(anchor.dentry);
    path_put(&anchor);
}

static struct nm_rule_array nm_virtual_parent_rules = {
    .count = 1,
    .rules = { { .flags = NM_FLAG_IS_DIR | NM_FLAG_VIRTUAL_DIR } },
};

static void nm_publish_rules_locked(struct nm_node *node, struct nm_rule_array *array, struct nm_rule_array *old)
{
    struct nm_node *parent = node->parent;
    bool before = nm_rules_need_readdir(node, old);
    bool after = nm_rules_need_readdir(node, array);
    bool proxy_before = nm_node_needs_proxy(node, old);
    bool proxy_after;

    if (!array)
        node->flags &= ~(NM_NODE_STOCK_EXISTS | NM_NODE_STOCK_ABSENT | NM_NODE_STOCK_SAME_TYPE | NM_NODE_NATIVE_FILE | NM_NODE_YIELDS | NM_NODE_SCOPED);

    if ((node->flags & NM_NODE_STOCK_EXISTS) && array) {
        bool same = true;
        for (int i = 0; i < array->count; i++) {
            struct nm_rule *r = &array->rules[i];
            u8 want;
            if (r->flags & NM_FLAG_WHITEOUT) continue;
            want = (r->flags & NM_FLAG_VIRTUAL_DIR) ? DT_DIR : r->d_type;
            if (want != node->stock_dtype) { same = false; break; }
        }
        if (same) node->flags |= NM_NODE_STOCK_SAME_TYPE;
        else node->flags &= ~NM_NODE_STOCK_SAME_TYPE;
    }
    if (node->flags & NM_NODE_NATIVE_FILE) {
        bool nativable = array && !array->rules[0].flags && array->rules[0].r_path.dentry;
        if (nativable) {
            struct inode *bi = d_backing_inode(array->rules[0].r_path.dentry);
            nativable = bi && S_ISREG(bi->i_mode);
        }
        if (!nativable) node->flags &= ~NM_NODE_NATIVE_FILE;
    }
    proxy_after = nm_node_needs_proxy(node, array);

    if (parent && !before && after) WRITE_ONCE(parent->readdir_count, parent->readdir_count + 1);
    if (parent && !proxy_before && proxy_after) WRITE_ONCE(parent->needs_proxy_count, parent->needs_proxy_count + 1);
    rcu_assign_pointer(node->rules, array);
    if (parent && before && !after) WRITE_ONCE(parent->readdir_count, parent->readdir_count - 1);
    if (parent && proxy_before && !proxy_after) WRITE_ONCE(parent->needs_proxy_count, parent->needs_proxy_count - 1);
    if (old && old != &nm_virtual_parent_rules) nm_retire_array_locked(old);
}

static void nm_retire_array_locked(struct nm_rule_array *arr)
{
    arr->next = nm_retired_arrays;
    nm_retired_arrays = arr;
    schedule_work(&nm_reclaim_work);
}

static void nm_retire_node_locked(struct nm_node *node)
{
    struct nm_rule_array *array = rcu_dereference_protected(node->rules, lockdep_is_held(&nm_mutex));
    nm_put_pinned_path_locked(node);
    RCU_INIT_POINTER(node->rules, NULL);
    node->next = nm_retired_nodes;
    nm_retired_nodes = node;
    if (array && array != &nm_virtual_parent_rules) nm_retire_array_locked(array);
    else schedule_work(&nm_reclaim_work);
}

static void nm_drop_placeholder_locked(struct nm_node *node);

static int nm_unlink_branch_locked(struct nm_node *node, bool keep_anchor)
{
    struct nm_node *top = node, *parent, *above;
    while ((parent = top->parent)) {
        struct nm_child_array *ch = rcu_dereference_protected(parent->children, lockdep_is_held(&nm_mutex));
        struct nm_rule_array *rules = rcu_dereference_protected(parent->rules, lockdep_is_held(&nm_mutex));
        if (!ch || ch->count != 1) break;
        if (rules) {
            int i;
            for (i = 0; i < rules->count; i++)
                if (!(rules->rules[i].flags & NM_FLAG_VIRTUAL_DIR)) break;
            if (i < rules->count) break;
        }
        top = parent;
    }
    above = top->parent;
    parent = nm_delete_child_locked(top, false);
    if (IS_ERR(parent)) return PTR_ERR(parent);
    for (;;) {
        parent = node->parent;
        if (node != top) nm_publish_child_view_locked(parent, NULL);
        if (keep_anchor) {
            WRITE_ONCE(node->parent, NULL);
            nm_node_put(parent);
            keep_anchor = false;
        } else {
            hash_del(&node->ht_node);
            nm_retire_node_locked(node);
        }
        if (node == top) break;
        node = parent;
     }
    if (above) nm_drop_placeholder_locked(above);
    return 0;
}

/* true when something is mounted on a name in dir: without its entry in the cache nobody comes to the mount any more */
static bool nm_mounted_on(struct dentry *dir, const char *name, size_t len)
{
    struct dentry *d = nm_hash_and_lookup(dir, &(struct qstr)QSTR_INIT(name, len));
    bool mounted = d && d_mountpoint(d);

    dput(d);
    return mounted;
}

static void nm_drop_child_dentry(struct dentry *dir, const char *name, size_t len)
{
    struct dentry *d = nm_hash_and_lookup(dir, &(struct qstr)QSTR_INIT(name, len));
    if (d) { d_drop(d); nm_name_dropped(d); dput(d); }
}

/* a name whose rule came while its stock folder was covered: only now it can be asked whether that has it, for nm_open */
static void nm_note_absent_locked(struct nm_node *child, struct dentry *dir)
{
    struct nm_rule_array *rules = rcu_dereference_protected(child->rules, lockdep_is_held(&nm_mutex));
    struct dentry *stock;
    bool before = nm_rules_need_readdir(child, rules);

    if ((child->flags & (NM_NODE_STOCK_EXISTS | NM_NODE_STOCK_ABSENT)) || !sb_rdonly(dir->d_sb) || nm_is_pseudo_fs(dir->d_sb)) return;
    WRITE_ONCE(nm_ask_task, current);
    WRITE_ONCE(nm_ask_node, child);
    stock = nm_lookup_one_len_unlocked(nm_node_name(child), dir, child->name_len);
    WRITE_ONCE(nm_ask_node, NULL);
    WRITE_ONCE(nm_ask_task, NULL);
    if (IS_ERR(stock)) return;
    if (d_is_negative(stock)) child->flags |= NM_NODE_STOCK_ABSENT;
    dput(stock);
    /* a name that is only hidden: the listing has nothing to leave out any more */
    if (before && !nm_rules_need_readdir(child, rules)) WRITE_ONCE(child->parent->readdir_count, child->parent->readdir_count - 1);
}

/* the names below node that its stock folder has cached from before their rules */
static void nm_drop_child_dentries(struct nm_node *node, struct dentry *dir)
{
    struct nm_child_array *ch = rcu_dereference_protected(node->children, lockdep_is_held(&nm_mutex));
    for (int i = 0; ch && i < ch->count; i++) {
        struct nm_node *child = nm_entries(ch)[i].node;
        nm_note_absent_locked(child, dir);
        nm_drop_child_dentry(dir, nm_node_name(child), child->name_len);
    }
}

static int nm_open_native_dir(const char *path, struct path *out)
{
    int err = kern_path(path, LOOKUP_FOLLOW, out);
    if (err) return err;
    struct inode *inode = d_backing_inode(out->dentry);
    if (inode && !nm_inode_is_virtual(inode) && S_ISDIR(inode->i_mode))
        return 0;
    path_put(out);
    return -ENOTDIR;
}

/* the stock folder of node, asked without its rules; for the other tasks they hold */
static int nm_open_stock_dir(struct nm_node *node, struct path *out)
{
    int err;
    WRITE_ONCE(nm_ask_task, current);
    WRITE_ONCE(nm_ask_node, node);
    err = nm_open_native_dir(node->path, out);
    WRITE_ONCE(nm_ask_node, NULL);
    WRITE_ONCE(nm_ask_task, NULL);
    return err;
}

static bool nm_stock_hooked(struct nm_node *node, bool dir_locked)
{
    struct path stock;
    struct nm_dir_ops *ops;
    bool hooked;
    if (dir_locked) return node->pinned_path.dentry;
    if (nm_open_stock_dir(node, &stock)) return false;
    ops = nm_get_dir_ops(d_backing_inode(stock.dentry));
    hooked = ops && rcu_access_pointer(ops->node) == node;
    path_put(&stock);
    return hooked;
}

/* a stock file on a tmpfs or ramfs is in the name cache only: with its name dropped for a rule it is gone for good */
static bool nm_hides_tmpfs_file(struct nm_node *node, struct dentry *dir)
{
    struct nm_child_array *ch = rcu_dereference_protected(node->children, lockdep_is_held(&nm_mutex));
    bool hides = false;

    if (dir->d_sb->s_magic != TMPFS_MAGIC && dir->d_sb->s_magic != RAMFS_MAGIC) return false;
    for (int i = 0; ch && i < ch->count && !hides; i++) {
        struct nm_node *child = nm_entries(ch)[i].node;
        struct dentry *stock = nm_hash_and_lookup(dir, &(struct qstr)QSTR_INIT(nm_node_name(child), child->name_len));
        hides = stock && d_is_positive(stock) && !nm_inode_is_virtual(d_inode(stock));
        dput(stock);
    }
    return hides;
}

static int nm_revert_to_anchor_locked(struct nm_node *node, struct nm_rule_array *old, bool dir_locked)
{
    struct path anchor;
    int err;

    if (dir_locked) {
        /* a lookup would wait for that lock for ever, the folder is known from before the rule */
        if (!node->pinned_path.dentry) return -EBUSY;
        anchor = node->pinned_path;
        path_get(&anchor);
    } else {
        RCU_INIT_POINTER(node->rules, NULL);
        err = nm_open_native_dir(node->path, &anchor);
        rcu_assign_pointer(node->rules, old);
        if (err) return err;
    }
    if (nm_hides_tmpfs_file(node, anchor.dentry)) {
        path_put(&anchor);
        return -ENOTDIR;
    }
    err = nm_hijack_dir_ops(node, &anchor);
    if (!err) err = nm_unlink_branch_locked(node, true);
    if (err) {
        d_drop(anchor.dentry);
        path_put(&anchor);
        return err;
    }
    nm_publish_rules_locked(node, NULL, old);
    nm_put_pinned_path_locked(node);
    node->pinned_path = anchor;
    node->flags |= NM_NODE_HAS_ANCHOR;
    nm_drop_child_dentries(node, anchor.dentry);
    return 0;
}

static void nm_rule_array_free(struct nm_rule_array *arr)
{
    for (int i = 0; i < arr->count; i++) {
        dput(arr->rules[i].dir);
        if (arr->rules[i].r_path.dentry) path_put(&arr->rules[i].r_path);
    }
    kfree(arr);
}

static void nm_reclaim(struct work_struct *work)
{
    struct nm_rule_array *arrays;
    struct nm_node *nodes;
    mutex_lock(&nm_mutex);
    arrays = nm_retired_arrays;
    nodes = nm_retired_nodes;
    nm_retired_arrays = NULL;
    nm_retired_nodes = NULL;
    mutex_unlock(&nm_mutex);
    if (!arrays && !nodes) return;

    synchronize_rcu();
    while (arrays) {
        struct nm_rule_array *arr = arrays;
        arrays = arr->next;
        nm_rule_array_free(arr);
    }
    while (nodes) {
        struct nm_node *node = nodes;
        nodes = node->next;
        nm_node_put(node);
    }
}

static void nm_shutdown_release(void)
{
    struct nm_sop *nm_sop;

    if (READ_ONCE(nm_shutdown_released)) return;
    WRITE_ONCE(nm_shutdown_released, true);
    nm_clear_state(NM_CLEAR_UIDS | NM_CLEAR_RULES);
    flush_work(&nm_reclaim_work);

    /* unused virtual dentries still pin their backing; nm_mutex keeps each superblock: its put_super waits for it.
     * Only one with our evict_inode has virtual inodes; a kernfs one has no put_super hook and may be gone */
    mutex_lock(&nm_mutex);
    list_for_each_entry(nm_sop, &nm_sb_list, list)
        if (nm_sop->fake_sop.evict_inode == nm_hijacked_evict_inode) shrink_dcache_sb(nm_sop->sb);
    mutex_unlock(&nm_mutex);
}


/** Rule preparation (validate from userspace) **/
static int nm_unwrap_virtual_backing(struct path *path)
{
    struct inode *inode = d_backing_inode(path->dentry);
    struct nm_inode_info *info;
    struct path backing;

    if (!nm_inode_is_virtual(inode)) return 0;
    info = READ_ONCE(inode->i_private);
    if (!info || !info->r_path.dentry || !info->r_path.mnt) return -EINVAL;

    backing = info->r_path;
    path_get(&backing);
    path_put(path);
    *path = backing;
    return 0;
}

/* The first rule keeps the driver loaded until the next boot. A process can be inside a hook (a lookup that waits for the disk)
 * or stand in an injected folder without a use count, and the exit cannot wait for either */
static int nm_pin_driver_locked(void)
{
#ifdef MODULE
    if (nm_pinned) return 0;
    if (!try_module_get(THIS_MODULE)) return -ESHUTDOWN; /* rmmod is on its way */
#endif
    nm_pinned = true;
    return 0;
}

static int nm_prepare_rule(const char *r_path, u32 flags, unsigned int uid, unsigned int uid_end,
                           unsigned int deny_start, unsigned int deny_end, struct nm_rule *out)
{
    if (flags & ~(NM_FLAG_VIRTUAL_DIR | NM_FLAG_WHITEOUT | NM_FLAG_OPAQUE)) return -EINVAL;
    if ((flags & NM_FLAG_WHITEOUT) && (flags & (NM_FLAG_VIRTUAL_DIR | NM_FLAG_OPAQUE))) return -EINVAL;
    bool backed = !(flags & (NM_FLAG_WHITEOUT | NM_FLAG_VIRTUAL_DIR));
    if (backed && !r_path) return -EINVAL;
    if (flags & NM_FLAG_VIRTUAL_DIR) flags |= NM_FLAG_IS_DIR;

    memset(out, 0, sizeof(*out));
    out->flags = flags;
    out->target_uid = uid;
    out->uid_end = uid_end;
    out->deny_start = deny_start;
    out->deny_end = deny_end;
    if (backed) {
        /* a final symlink is the backing itself, except for an opaque (directory) rule: a module directory reached
         * through a directory symlink is replaced by the directory it points to */
        int err = kern_path(r_path, (flags & NM_FLAG_OPAQUE) ? LOOKUP_FOLLOW : 0, &out->r_path);
        if (err) return err;
        err = nm_unwrap_virtual_backing(&out->r_path);
        if (err) {
            path_put(&out->r_path);
            return err;
        }
        struct inode *inode = d_backing_inode(out->r_path.dentry);
        if (!inode || nm_inode_is_virtual(inode) || (!S_ISDIR(inode->i_mode) && (flags & NM_FLAG_OPAQUE))) {
            path_put(&out->r_path);
            return -EINVAL;
        }
        if ((err = nm_pin_driver_locked()) || (err = nm_hijack_superblock(out->r_path.dentry->d_sb, false))) {
            path_put(&out->r_path);
            return err;
        }
        if (S_ISDIR(inode->i_mode)) out->flags |= NM_FLAG_IS_DIR;
        out->d_type = nm_mode_to_dtype(inode->i_mode);
        return 0;
    }
    return nm_pin_driver_locked();
}

static inline void nm_copy_rule(struct nm_rule *dst, const struct nm_rule *src)
{
    *dst = *src;
    if (dst->r_path.dentry) path_get(&dst->r_path);
    if (dst->dir) dget(dst->dir);
}

static void nm_prepare_native_file(struct nm_node *node, struct nm_node *parent_node, const struct path *parent, const char *name)
{
    struct nm_rule_array *rules;
    bool record, nativable, native = nm_is_native_fs_supported(parent->dentry->d_sb);

    if (READ_ONCE(node->parent) != parent_node)
        node->flags &= ~(NM_NODE_STOCK_EXISTS | NM_NODE_STOCK_ABSENT | NM_NODE_STOCK_SAME_TYPE | NM_NODE_NATIVE_FILE);

    /* another read-only filesystem, such as overlayfs: only that there is no stock entry is noted, for nm_open */
    if (!native && (!sb_rdonly(parent->dentry->d_sb) || nm_is_pseudo_fs(parent->dentry->d_sb))) return;

    rules = rcu_dereference_protected(node->rules, lockdep_is_held(&nm_mutex));
    {
        struct inode *pi = d_backing_inode(parent->dentry);
        record = pi && !IS_ENCRYPTED(pi);
    }
    nativable = rules && !rules->rules[0].flags && rules->rules[0].r_path.dentry &&
                !rcu_access_pointer(parent_node->rules);
    if (nativable) {
        struct inode *bi = d_backing_inode(rules->rules[0].r_path.dentry);
        nativable = bi && S_ISREG(bi->i_mode);
    }
    if (!record && !nativable) return;
    if (record && rules) {
        bool emitting = false, has_whiteout = false;
        for (int i = 0; i < rules->count; i++) {
            if (rules->rules[i].flags & NM_FLAG_WHITEOUT) has_whiteout = true;
            else emitting = true;
        }
        if (!emitting && !has_whiteout) return;
    }

    struct path path;
    int err = vfs_path_lookup(parent->dentry, parent->mnt, name, 0, &path);
    if (err == -ENOENT) {
        if (record) node->flags |= NM_NODE_STOCK_ABSENT;
        return;
    }
    if (err) return;

    struct inode *inode = d_backing_inode(path.dentry);
    if (native && path.dentry->d_parent == parent->dentry) {
        if (record) {
            u8 stock = nm_mode_to_dtype(inode->i_mode);
            bool same = true;
            node->stock_dtype = stock;
            node->stock_ino = inode->i_ino;
            if (inode->i_nlink == 1) node->v_ino = inode->i_ino;
            node->flags |= NM_NODE_STOCK_EXISTS;
            for (int i = 0; rules && i < rules->count; i++) {
                struct nm_rule *r = &rules->rules[i];
                u8 want;
                if (r->flags & NM_FLAG_WHITEOUT) continue;
                want = (r->flags & NM_FLAG_VIRTUAL_DIR) ? DT_DIR : r->d_type;
                if (want != stock) { same = false; break; }
            }
            if (same) node->flags |= NM_NODE_STOCK_SAME_TYPE;
        }
        if (nativable && S_ISREG(inode->i_mode) && inode->i_nlink == 1) {
            node->v_ino = inode->i_ino;
            node->flags |= NM_NODE_NATIVE_FILE;
        }
    }
    path_put(&path);
}

/** Virtual topology generation **/
/* from the real dir behind a virtual one to the one above it, as long as both paths have the same names */
static void nm_real_dir_up(struct path *real, const char *name, int name_len)
{
    struct dentry *up = dget_parent(real->dentry);
    unsigned int hash;

    if (nm_backing_name_matches(real->dentry, up, &(struct qstr)QSTR_INIT(name, name_len), &hash)) swap(real->dentry, up);
    dput(up);
}

static int nm_cover_uids_locked(struct nm_node *node, struct nm_rule_array *old);
static bool nm_new_folder_has(struct nm_node *node);

/* a rule came to target. For single uids: the placeholders above it are there only for whom something below shows. For everybody: a new
 * folder above it that has rules for single uids only gets a placeholder for the others, up to the first with a folder of its own */
static void nm_scope_above_locked(struct nm_node *target, bool everybody)
{
    for (struct nm_node *above = target->parent; above; above = above->parent) {
        struct nm_rule_array *rules = rcu_dereference_protected(above->rules, lockdep_is_held(&nm_mutex));
        bool placeholder = false;

        for (int i = 0; rules && i < rules->count; i++) placeholder |= !!(rules->rules[i].flags & NM_FLAG_VIRTUAL_DIR);
        if (everybody && rules && rules->uid_count == rules->count) {
            if ((above->flags & NM_NODE_HAS_ANCHOR) || nm_new_folder_has(above) || nm_cover_uids_locked(above, rules)) break;
        } else if (everybody || !placeholder) break;
        above->flags |= NM_NODE_SCOPED;
    }
}

/* true when a uid that the rules of a folder above leave out sees a stock folder at node: a placeholder would take it away */
static bool nm_left_out_sees(struct nm_node *node)
{
    struct nm_rule_array *own = rcu_dereference_protected(node->rules, lockdep_is_held(&nm_mutex));

    for (int len = node->path_len - 1; len > 1; len--) {
        struct nm_node *above = node->path[len] == '/' ? nm_find_node(node->path, len, nm_name_hash(node->path, len)) : NULL;
        struct nm_rule_array *rules = above ? rcu_dereference_protected(above->rules, lockdep_is_held(&nm_mutex)) : NULL;
        struct path there;
        bool stock;

        if (!rules || (above->flags & NM_NODE_YIELDS)) continue;
        if (rules->uid_count != rules->count) return false;
        RCU_INIT_POINTER(node->rules, NULL);
        WRITE_ONCE(nm_ask_task, current);
        WRITE_ONCE(nm_ask_node, above);
        stock = !kern_path(node->path, LOOKUP_FOLLOW, &there);
        WRITE_ONCE(nm_ask_node, NULL);
        WRITE_ONCE(nm_ask_task, NULL);
        rcu_assign_pointer(node->rules, own);
        if (!stock) continue;
        stock = !nm_inode_is_virtual(d_backing_inode(there.dentry));
        path_put(&there);
        if (stock) return true;
    }
    return false;
}

/* a folder that is hidden for some uids and has no other rule: the others see the stock one */
static bool nm_only_hidden(struct nm_rule_array *rules)
{
    for (int i = 0; i < rules->count; i++) if (!(rules->rules[i].flags & NM_FLAG_WHITEOUT)) return false;
    return rules->uid_count == rules->count;
}

static int nm_generate_virtual_topology(struct nm_node *target, unsigned int uid)
{
    struct nm_node *anc, *child = target, *parent;
    struct path real = rcu_dereference_protected(target->rules, lockdep_is_held(&nm_mutex))->rules[0].r_path;
    struct hlist_node *h_tmp;
    int len = target->path_len, err = 0, vbase_len = 0;
    int slash = 0, p_len = 0;
    HLIST_HEAD(pending);

    for (int plen = len; plen > 1;) {
        slash = plen - 1;
        while (slash > 0 && target->path[slash] != '/') slash--;
        p_len = slash ? slash : 1;
        if ((anc = nm_find_node(target->path, p_len, nm_name_hash(target->path, p_len)))) {
            if (rcu_dereference_protected(anc->rules, lockdep_is_held(&nm_mutex)) == &nm_virtual_parent_rules)
                vbase_len = p_len;
            break;
        }
        plen = p_len;
    }

    if (real.dentry) real.dentry = dget_parent(real.dentry);
    while (len > 1) {
        slash = len - 1;
        while (slash > 0 && target->path[slash] != '/') slash--;
        p_len = slash ? slash : 1;
        const char *name = child->path + slash + 1; /* ends there, in the path of target more can follow */
        int name_len = len - slash - 1;
        u32 hash = nm_name_hash(target->path, p_len);
        if (real.dentry && child != target) nm_real_dir_up(&real, name, name_len);

        if ((parent = nm_find_node(target->path, p_len, hash))) {
            struct nm_rule_array *prules = rcu_dereference_protected(parent->rules, lockdep_is_held(&nm_mutex));
            if (!prules) {
                if (!parent->pinned_path.dentry) { err = -ENOENT; break; }
                if (IS_DEADDIR(d_backing_inode(parent->pinned_path.dentry))) {
                    struct path again;
                    if (!nm_open_native_dir(parent->path, &again)) {
                        if (!nm_hijack_dir_ops(parent, &again)) {
                            swap(parent->pinned_path, again);
                            nm_drop_child_dentries(parent, parent->pinned_path.dentry);
                        }
                        path_put(&again);
                    }
                }
                nm_prepare_native_file(child, parent, &parent->pinned_path, name);
                if (!(err = nm_hijack_dir_ops(parent, &parent->pinned_path)) &&
                    !(err = nm_inject_child_locked(parent, child, name, name_len)))
                    nm_drop_child_dentry(parent->pinned_path.dentry, name, name_len);
                break;
            }

            struct nm_rule *rule = nm_select_rule(parent, uid);
            struct path anchor;
            bool have_anchor = false, parent_is_dir = !!(parent->flags & NM_NODE_HAS_ANCHOR);

            for (int i = 0; !parent_is_dir && i < prules->count; i++)
                if (prules->rules[i].flags & NM_FLAG_IS_DIR) parent_is_dir = true;
            if (!parent_is_dir && (!rule || (rule->flags & NM_FLAG_IS_DIR)) && nm_only_hidden(prules)) {
                nm_resolve_anchor_locked(parent, true);
                parent_is_dir = !!(parent->flags & NM_NODE_HAS_ANCHOR);
                /* a new folder, or one that is not in the replaced folder above */
                if (!parent_is_dir && !nm_new_folder_has(parent) && !nm_left_out_sees(parent) && !nm_cover_uids_locked(parent, prules)) {
                    parent->flags |= NM_NODE_SCOPED;
                    prules = rcu_dereference_protected(parent->rules, lockdep_is_held(&nm_mutex));
                    rule = nm_select_rule(parent, uid);
                    parent_is_dir = true;
                }
            }
            if ((rule && !(rule->flags & NM_FLAG_IS_DIR)) || !parent_is_dir) { err = -ENOTDIR; break; }

            bool left_out = false;
            int there = (parent->flags & NM_NODE_HAS_ANCHOR) ? nm_open_native_dir(parent->path, &anchor) : -ENOENT;
            if (there == -ENOTDIR && prules->uid_count == prules->count && !(there = nm_open_stock_dir(parent, &anchor))) {
                left_out = nm_is_native_fs_supported(anchor.dentry->d_sb);
                if (!left_out) { path_put(&anchor); there = -ENOTDIR; }
            }
            have_anchor = !there;
            if (have_anchor) {
                nm_prepare_native_file(child, parent, &anchor, name);
                err = nm_hijack_dir_ops(parent, &anchor);
                if (err == -EBUSY && left_out) { path_put(&anchor); have_anchor = left_out = false; err = 0; }
                else if (err) { path_put(&anchor); break; }
                if (left_out && (child->flags & NM_NODE_STOCK_EXISTS)) child->flags |= NM_NODE_YIELDS;
            }

            nm_set_node_dates(parent, &real);
            if (!(err = nm_inject_child_locked(parent, child, name, name_len)) && have_anchor) {
                if (left_out && child != target && nm_mounted_on(anchor.dentry, name, name_len)) child->flags |= NM_NODE_YIELDS;
                else nm_drop_child_dentry(anchor.dentry, name, name_len);
            }
            if (!err && have_anchor && !nm_is_pseudo_fs(anchor.dentry->d_sb) && anchor.dentry != anchor.mnt->mnt_root && !path_equal(&parent->pinned_path, &anchor)) {
                if (parent->pinned_path.dentry) nm_drop_child_dentries(parent, anchor.dentry);
                swap(parent->pinned_path, anchor);
                if (anchor.dentry) path_put(&anchor);
            } else if (have_anchor) path_put(&anchor);
            break;
        }

        struct path path;
        int found = -ENOENT;
        if (!vbase_len) {
            char saved = target->path[p_len];
            target->path[p_len] = '\0';
            found = kern_path(target->path, LOOKUP_FOLLOW, &path);
            target->path[p_len] = saved;
        }
        if (!found) {
            struct inode *inode = d_backing_inode(path.dentry);
            struct nm_node *anchor = NULL;
            bool virtual = inode->i_op == &nm_dir_iops;
            bool anchor_fresh = false;
            if (!S_ISDIR(inode->i_mode)) {
                err = -ENOTDIR;
            } else if (virtual) {
                struct nm_inode_info *pinfo = READ_ONCE(inode->i_private);
                anchor = pinfo ? pinfo->node : NULL;
                if (anchor) atomic_inc(&anchor->refs);
                else err = -EOPNOTSUPP;
            } else {
                struct nm_dir_ops *ops = nm_get_dir_ops(inode);
                anchor = ops ? rcu_dereference_protected(ops->node, lockdep_is_held(&nm_mutex)) : NULL;
                if (anchor && (rcu_access_pointer(anchor->children) || rcu_access_pointer(anchor->rules))) {
                    atomic_inc(&anchor->refs);
                } else {
                    anchor = nm_alloc_node(target->path, p_len, hash);
                    if (IS_ERR(anchor)) {
                        err = PTR_ERR(anchor);
                        anchor = NULL;
                    } else {
                        anchor->v_ino = inode->i_ino;
                        anchor->flags = NM_NODE_HAS_ANCHOR;
                        nm_set_node_dates(anchor, &path);
                        anchor_fresh = true;
                    }
                }
            }
            if (!err && !virtual) {
                nm_prepare_native_file(child, anchor, &path, name);
                err = nm_hijack_dir_ops(anchor, &path);
            }
            if (!err && !(err = nm_inject_child_locked(anchor, child, name, name_len))) {
                if (anchor_fresh) {
                    anchor->pinned_path = path;
                    path_get(&anchor->pinned_path);
                    hash_add(nm_nodes_ht, &anchor->ht_node, anchor->path_hash);
                }
                nm_drop_child_dentry(path.dentry, name, name_len);
            }
            if (anchor && (!anchor_fresh || err)) nm_node_put(anchor);
            path_put(&path);
            break;
        }

        parent = nm_alloc_node(target->path, p_len, hash);
        if (IS_ERR(parent)) { err = PTR_ERR(parent); break; }
        RCU_INIT_POINTER(parent->rules, &nm_virtual_parent_rules);
        nm_set_node_dates(parent, &real);

        hlist_add_head(&parent->ht_node, &pending);
        err = nm_inject_child_locked(parent, child, name, name_len);
        if (err) break;
        child = parent;
        len = p_len;
    }

    hlist_for_each_entry_safe(parent, h_tmp, &pending, ht_node) {
        hlist_del(&parent->ht_node);
        if (!err) hash_add(nm_nodes_ht, &parent->ht_node, parent->path_hash);
        else {
            nm_delete_child_locked(parent, false);
            nm_publish_child_view_locked(parent, NULL);
            if (target->parent == parent) {
                WRITE_ONCE(target->parent, NULL);
                nm_node_put(parent);
            }
            nm_retire_node_locked(parent);
        }
    }
    dput(real.dentry);
    return err;
}

/*** Rule Operations ***/

/* a rename between a virtual dir and its own backing on one mount deadlocks in the backing lookup of nm_dir_lookup
 * (lock_rename holds both dirs), and a rename between a virtual file and its own backing locks both inodes by address
 * against nm_setattr's virtual-then-backing order: a rule whose backing is on the superblock of the nearest existing
 * ancestor of its path, where the virtual inode lives, is refused */
static int nm_check_dir_rule_sb(const char *v_path, u16 v_len, const struct nm_rule *rule)
{
    struct path host;
    char *buf;
    int len = v_len, err;

    if (!rule->r_path.dentry) return 0;
    if (!(buf = kmemdup_nul(v_path, v_len, GFP_KERNEL))) return -ENOMEM;
    do {
        while (len > 1 && buf[len - 1] != '/') len--;
        if (len > 1) len--;
        buf[len] = '\0';
        err = kern_path(buf, LOOKUP_FOLLOW, &host);
    } while (err && len > 1);
    kfree(buf);
    if (err) return 0;
    err = host.dentry->d_sb == rule->r_path.dentry->d_sb ? -EXDEV : 0;
    path_put(&host);
    return err;
}

/* a name on tmpfs or ramfs is its dentry and nothing else: dropped for a rule it never comes back, so a rule for a name
 * that is there already is refused */
static int nm_check_tmpfs_name(const char *v_path, u16 v_len)
{
    struct path parent;
    struct dentry *stock;
    char *buf;
    int name = v_len, err;

    while (v_path[name - 1] != '/') name--;
    if (!(buf = kmemdup_nul(v_path, name, GFP_KERNEL))) return -ENOMEM;
    err = kern_path(buf, LOOKUP_FOLLOW, &parent);
    kfree(buf);
    if (err) return 0;
    if (parent.dentry->d_sb->s_magic == TMPFS_MAGIC || parent.dentry->d_sb->s_magic == RAMFS_MAGIC) {
        stock = nm_hash_and_lookup(parent.dentry, &(struct qstr)QSTR_INIT(v_path + name, v_len - name));
        if (stock && d_is_positive(stock) && !nm_inode_is_virtual(d_inode(stock))) err = -EOPNOTSUPP;
        dput(stock);
    }
    path_put(&parent);
    return err;
}

static void nm_invalidate_cached_child(const char *path, u16 len)
{
    char *buf;
    const char *slash = NULL;
    struct path parent;

    for (u16 i = 0; i < len; i++)
        if (path[i] == '/') slash = path + i;
    if (!slash || slash == path) return;

    buf = kmemdup_nul(path, (size_t)(slash - path), GFP_KERNEL);
    if (!buf) return;
    if (kern_path(buf, LOOKUP_FOLLOW, &parent)) {
        kfree(buf);
        return;
    }
    kfree(buf);

    nm_drop_child_dentry(parent.dentry, slash + 1, len - (u16)(slash - path) - 1);
    path_put(&parent);
}

/* true when the stock folder of node lies below the one of top by its own names, not through a link */
static bool nm_lies_below(struct nm_node *node, struct nm_node *top)
{
    return (node->pinned_path.dentry ? nm_own_names(node->pinned_path.dentry, node, top->path_len) : node->own_names) < top->path_len;
}

/* true when a rule in the folder of node shows something; hidden names alone need no folder */
static bool nm_shows_files(struct nm_node *node)
{
    struct nm_node *below;
    struct hlist_node *tmp;
    int bkt;

    hash_for_each_safe(nm_nodes_ht, bkt, tmp, below, ht_node) {
        struct nm_rule_array *rules = rcu_dereference_protected(below->rules, lockdep_is_held(&nm_mutex));
        if (!rules || below->path_len <= node->path_len || below->path[node->path_len] != '/' || memcmp(below->path, node->path, node->path_len)) continue;
        for (int i = 0; i < rules->count; i++)
            if (!(rules->rules[i].flags & (NM_FLAG_WHITEOUT | NM_FLAG_VIRTUAL_DIR))) return true;
    }
    return false;
}

/* node came into a folder that yields to its stock one for who is left out of the rule above: the stock folders on the way to node are hooked
 * too, as far as they exist. Without memory only node is not seen there */
static void nm_follow_stock_locked(struct nm_node *node)
{
    struct nm_node *n = NULL, *up;

    for (up = node->parent; up; up = up->parent) if (up->flags & NM_NODE_YIELDS) n = up;
    while (n && n != node && rcu_dereference_protected(n->rules, lockdep_is_held(&nm_mutex)) == &nm_virtual_parent_rules && n->parent->pinned_path.dentry) {
        struct path stock;
        struct inode *inode;
        int err;

        WRITE_ONCE(nm_ask_task, current);
        WRITE_ONCE(nm_ask_node, n);
        err = vfs_path_lookup(n->parent->pinned_path.dentry, n->parent->pinned_path.mnt, nm_node_name(n), 0, &stock);
        WRITE_ONCE(nm_ask_node, NULL);
        WRITE_ONCE(nm_ask_task, NULL);
        if (err) return;
        inode = d_backing_inode(stock.dentry);
        if (!S_ISDIR(inode->i_mode) || nm_inode_is_virtual(inode) || stock.dentry->d_parent != n->parent->pinned_path.dentry || nm_hijack_dir_ops(n, &stock)) {
            path_put(&stock);
            /* a mount, a link or a file: who is left out sees that, without node */
            n->flags |= NM_NODE_YIELDS;
            if (!nm_mounted_on(n->parent->pinned_path.dentry, nm_node_name(n), n->name_len)) nm_drop_child_dentry(n->parent->pinned_path.dentry, nm_node_name(n), n->name_len);
            return;
        }
        nm_put_pinned_path_locked(n);
        n->pinned_path = stock;
        n->flags |= NM_NODE_YIELDS;
        nm_drop_child_dentries(n, stock.dentry);
        nm_drop_child_dentry(n->parent->pinned_path.dentry, nm_node_name(n), n->name_len);
        for (up = node; up->parent != n; up = up->parent) {}
        n = up;
    }
}

/* true when node has a rule for everybody that is a folder in the place of the stock one, rules for single uids beside it or not */
static bool nm_covers_all(struct nm_node *node)
{
    struct nm_rule_array *rules = rcu_dereference_protected(node->rules, lockdep_is_held(&nm_mutex));
    return rules && rules->count == rules->uid_count + 1 && (rules->rules[0].flags & NM_FLAG_IS_DIR) && !(rules->rules[0].flags & NM_FLAG_VIRTUAL_DIR);
}

/* true when the folder that covers node has one of that name itself: asked without the rules of node */
static bool nm_new_folder_has(struct nm_node *node)
{
    struct nm_rule_array *rules = rcu_dereference_protected(node->rules, lockdep_is_held(&nm_mutex));
    struct path there;
    bool keep = false;
    int err;

    RCU_INIT_POINTER(node->rules, NULL);
    err = kern_path(node->path, LOOKUP_FOLLOW, &there);
    rcu_assign_pointer(node->rules, rules);
    if (!err) {
        keep = !nm_inode_is_virtual(d_backing_inode(there.dentry));
        path_put(&there);
    }
    /* a name on a tmpfs is its dentry: one that is there and no file of the driver stays */
    if (rules && !keep) nm_invalidate_cached_child(node->path, node->path_len);
    return !err;
}

/* node has rules for single uids only and its stock folder is covered: the others get a folder with the names of the rules */
static int nm_cover_uids_locked(struct nm_node *node, struct nm_rule_array *old)
{
    struct nm_rule_array *array = nm_alloc_rule_array(old->count + 1);

    if (!array) return -ENOMEM;
    nm_copy_rule(&array->rules[0], &nm_virtual_parent_rules.rules[0]);
    for (int i = 0; i < old->count; i++) nm_copy_rule(&array->rules[i + 1], &old->rules[i]);
    array->uid_count = old->count;
    nm_publish_rules_locked(node, array, old);
    nm_invalidate_cached_child(node->path, node->path_len);
    return 0;
}

/* top replaces its folder for everybody. A stock folder below it with rules in it stands alone (nothing above it had a
 * rule): it becomes a folder of top, else its files are gone with the stock ones */
static void nm_cover_locked(struct nm_node *top)
{
    struct nm_node *node;
    struct nm_rule_array *rules;
    struct hlist_node *tmp;
    int bkt;

again:
    hash_for_each_safe(nm_nodes_ht, bkt, tmp, node, ht_node) {
        if (node->path_len <= top->path_len || node->path[top->path_len] != '/' || memcmp(node->path, top->path, top->path_len)) continue;
        rules = rcu_dereference_protected(node->rules, lockdep_is_held(&nm_mutex));
        if (rules ? rules->uid_count != rules->count || !(node->flags & NM_NODE_HAS_ANCHOR) : !!node->parent) continue;
        if (!rcu_access_pointer(node->children) || (!rules && !node->pinned_path.dentry)) continue;
        if (!nm_lies_below(node, top) || !nm_shows_files(node)) continue;
        if (nm_new_folder_has(node)) continue;
        if (rules) {
            if (nm_cover_uids_locked(node, rules)) continue;
            node->flags |= NM_NODE_SCOPED;
            goto again;
        }
        rcu_assign_pointer(node->rules, &nm_virtual_parent_rules);
        /* this put nodes into the table */
        if (!nm_generate_virtual_topology(node, 0)) {
            node->flags |= NM_NODE_SCOPED;
            nm_scope_above_locked(node, false);
            goto again;
        }
        RCU_INIT_POINTER(node->rules, NULL);
    }
}

static int nm_add_rule_locked(const char *v_path, const char *r_path, u16 v_len, u16 r_len, u32 flags,
                              unsigned int uid, unsigned int uid_end, unsigned int deny_start, unsigned int deny_end)
{
    struct nm_rule new_rule;
    struct nm_node *node;
    struct nm_rule_array *old, *array;
    int pos = 0, count, new_count, err = 0, j = 0;
    bool fresh, attach_parent, replace = false;

    if (READ_ONCE(nm_shutdown_released))
        return -ESHUTDOWN;

    while (v_len > 1 && v_path[v_len - 1] == '/') v_len--;
    if (v_len <= 1 || v_path[0] != '/' || uid > uid_end) return -EINVAL;
    for (u16 i = 1; i < v_len; i++) {
        u16 start = i;
        while (i < v_len && v_path[i] != '/') {
            if (!v_path[i]) return -EINVAL;
            i++;
        }
        u16 len = i - start;
        if (!len || (len <= 2 && v_path[start] == '.' && (len == 1 || v_path[start + 1] == '.'))) return -EINVAL;
    }

    if (deny_start || deny_end) {
        if (!deny_start || !deny_end) return -EINVAL;
        if (deny_start > deny_end) { unsigned int t = deny_start; deny_start = deny_end; deny_end = t; }
        if (deny_start < uid || deny_end > uid_end) return -EINVAL;
    }

    char *r_buf = NULL;
    if (r_path && r_len && !(r_buf = kmemdup_nul(r_path, r_len, GFP_KERNEL))) return -ENOMEM;

    err = nm_prepare_rule(r_buf, flags, uid, uid_end, deny_start, deny_end, &new_rule);
    kfree(r_buf);
    if (err) return err;
    if ((err = nm_check_dir_rule_sb(v_path, v_len, &new_rule))) goto out_rule;
    if ((err = nm_check_tmpfs_name(v_path, v_len))) goto out_rule;

    u32 hash = nm_name_hash(v_path, v_len);
    fresh = !(node = nm_find_node(v_path, v_len, hash));
    if (fresh && IS_ERR((node = nm_alloc_node(v_path, v_len, hash)))) {
        err = PTR_ERR(node);
        goto out_rule;
    }

    if (fresh && (new_rule.flags & NM_FLAG_IS_DIR))
        nm_resolve_anchor_locked(node, false);

    if (new_rule.flags & NM_FLAG_OPAQUE)
        node->flags |= NM_NODE_HAS_OPAQUE;
    if (new_rule.r_path.dentry && !(new_rule.flags & NM_FLAG_IS_DIR)) {
        const char *name = v_path + v_len;
        while (name[-1] != '/') name--;
        new_rule.dir = dget_parent(new_rule.r_path.dentry);
        if (!nm_has_name(new_rule.r_path.dentry, new_rule.dir, name, v_path + v_len - name)) {
            dput(new_rule.dir);
            new_rule.dir = NULL;
        }
    }

    old = rcu_dereference_protected(node->rules, lockdep_is_held(&nm_mutex));
    attach_parent = !old;
    count = old ? old->count : 0;

    if (uid == 0 && uid_end == 0) {
        replace = count && old->uid_count != count;
    } else {
        while (pos < count && (old->rules[pos].target_uid < uid || (old->rules[pos].target_uid == uid && old->rules[pos].uid_end < uid_end))) pos++;
        replace = pos < count && old->rules[pos].target_uid == uid && old->rules[pos].uid_end == uid_end;
        if (old) {
            for (int i = count - old->uid_count; i < count; i++) {
                /* a replacement can exclude less than before; the placeholder of a deleted folder rule is not in its way */
                if (replace && (i == pos || (old->rules[i].flags & NM_FLAG_VIRTUAL_DIR))) continue;
                if (nm_rules_overlap(&old->rules[i], &new_rule)) { err = -EEXIST; goto out_node; }
            }
        }
    }

    new_count = count + !replace;
    if (!(array = nm_alloc_rule_array(new_count))) {
        err = -ENOMEM;
        goto out_node;
    }

    for (int i = 0; i < pos; i++, j++) nm_copy_rule(&array->rules[j], &old->rules[i]);
    array->rules[j++] = new_rule;
    for (int i = pos + replace; i < count; i++, j++) nm_copy_rule(&array->rules[j], &old->rules[i]);
    array->uid_count = new_count - (!array->rules[0].target_uid && !array->rules[0].uid_end);

    if (attach_parent) {
        rcu_assign_pointer(node->rules, array);
        if ((err = nm_generate_virtual_topology(node, uid))) {
            if (fresh) {
                nm_delete_child_locked(node, false);
                nm_retire_node_locked(node);
            } else {
                RCU_INIT_POINTER(node->rules, NULL);
                nm_retire_array_locked(array);
            }
            return err;
        }
        if (fresh) hash_add(nm_nodes_ht, &node->ht_node, node->path_hash);
    } else {
        nm_publish_rules_locked(node, array, old);
    }

    if (!attach_parent || !node->parent || rcu_dereference_protected(node->parent->rules, lockdep_is_held(&nm_mutex)) != &nm_virtual_parent_rules)
        nm_invalidate_cached_child(node->path, node->path_len);
    if (uid || uid_end || !(new_rule.flags & NM_FLAG_WHITEOUT)) nm_scope_above_locked(node, !uid && !uid_end);
    if (nm_covers_all(node)) nm_cover_locked(node);
    if (!(new_rule.flags & NM_FLAG_WHITEOUT)) {
        /* the first file in a stock folder that stood alone because it had hidden names only, or rules for single uids only */
        struct nm_rule_array *rules = NULL;
        struct nm_node *top = node->parent;
        for (; top; top = top->parent) {
            rules = rcu_dereference_protected(top->rules, lockdep_is_held(&nm_mutex));
            if (rules ? rules->uid_count == rules->count : !top->parent) break;
        }
        for (int len = top ? top->path_len - 1 : 0; len > 1; len--) {
            struct nm_node *above = top->path[len] == '/' ? nm_find_node(top->path, len, nm_name_hash(top->path, len)) : NULL;
            if (!above || !nm_covers_all(above)) continue;
            /* a stock folder behind a link does not lie in the replaced one; who sees nothing below does not see the folder */
            if (!rules) nm_cover_locked(above);
            else if ((!(top->flags & NM_NODE_HAS_ANCHOR) || nm_lies_below(top, above)) && !nm_new_folder_has(top) && !nm_cover_uids_locked(top, rules)) top->flags |= NM_NODE_SCOPED;
            break;
        }
    }
    nm_follow_stock_locked(node);
    return 0;

out_node: if (fresh) kfree(node);
out_rule: dput(new_rule.dir);
          if (new_rule.r_path.dentry) path_put(&new_rule.r_path);
          return err;
}

/* rules for single uids behind a placeholder for the others: the same without that one, NULL without memory */
static struct nm_rule_array *nm_without_placeholder(struct nm_rule_array *old)
{
    struct nm_rule_array *array = nm_alloc_rule_array(old->count - 1);

    if (!array) return NULL;
    for (int i = 1; i < old->count; i++) nm_copy_rule(&array->rules[i - 1], &old->rules[i]);
    array->uid_count = array->count;
    return array;
}

/* the last name below node is gone: a placeholder of the folder, for everybody or for the uid of a deleted rule, has nothing to hold any more */
static void nm_drop_placeholder_locked(struct nm_node *node)
{
    struct nm_rule_array *old = rcu_dereference_protected(node->rules, lockdep_is_held(&nm_mutex)), *array;
    int keep = 0, j = 0;

    if (rcu_access_pointer(node->children) || !old) return;
    for (int i = 0; i < old->count; i++) keep += !(old->rules[i].flags & NM_FLAG_VIRTUAL_DIR);
    if (!keep || keep == old->count || !(array = nm_alloc_rule_array(keep))) return;
    for (int i = 0; i < old->count; i++)
        if (!(old->rules[i].flags & NM_FLAG_VIRTUAL_DIR)) nm_copy_rule(&array->rules[j++], &old->rules[i]);
    array->uid_count = keep - (!array->rules[0].target_uid && !array->rules[0].uid_end);
    nm_publish_rules_locked(node, array, old);
    nm_invalidate_cached_child(node->path, node->path_len);
}

/* the folder of a node with rules for single uids is there again for the others: their placeholder goes */
static int nm_uncover_uids_locked(struct nm_node *node, struct nm_rule_array *old)
{
    struct nm_rule_array *array;
    struct path stock;
    int err;

    if (!(array = nm_without_placeholder(old))) return -ENOMEM;
    RCU_INIT_POINTER(node->rules, NULL);
    err = nm_open_native_dir(node->path, &stock);
    rcu_assign_pointer(node->rules, old);
    if (!err) {
        err = nm_hides_tmpfs_file(node, stock.dentry) ? -ENOTDIR : nm_hijack_dir_ops(node, &stock);
        if (err) path_put(&stock);
    }
    if (err) {
        nm_rule_array_free(array);
        return err;
    }
    nm_put_pinned_path_locked(node);
    node->pinned_path = stock;
    node->flags |= NM_NODE_HAS_ANCHOR;
    nm_publish_rules_locked(node, array, old);
    nm_drop_child_dentries(node, stock.dentry);
    nm_invalidate_cached_child(node->path, node->path_len);
    return 0;
}

/* a rule for path went that covered what lies below: folders that only have rules below them get their stock folder back.
 * The nodes there need not hang on the one of path: a stock folder lies between them */
static void nm_uncover_locked(const char *path, u16 len, bool attached)
{
    struct nm_node *node, *up;
    struct nm_rule_array *rules;
    struct hlist_node *tmp;
    int bkt;

again:
    hash_for_each_safe(nm_nodes_ht, bkt, tmp, node, ht_node) {
        if (node->path_len <= len || memcmp(node->path, path, len) || (node->path[len] != '/' && len > 1)) continue;
        rules = rcu_dereference_protected(node->rules, lockdep_is_held(&nm_mutex));
        if (!rules || !(rules->rules[0].flags & NM_FLAG_VIRTUAL_DIR) || rules->uid_count != rules->count - 1 || !rcu_access_pointer(node->children)) continue;
        /* rules for single uids that stay at path need what hangs on it */
        for (up = attached ? NULL : node->parent; up && up->path_len > len; up = up->parent) {}
        if (up && up->path_len == len && rcu_access_pointer(up->rules)) continue;
        /* one below it can be looked up now; this took nodes out of the table */
        if (!(rules->uid_count ? nm_uncover_uids_locked(node, rules) : nm_revert_to_anchor_locked(node, rules, false))) goto again;
    }
}

/* true when the stock folder of node lies in a folder that a rule for everybody covers, false when only its path leads there, through a link */
static bool nm_stock_covered(struct nm_node *node)
{
    for (int len = node->path_len - 1; len > 1; len--) {
        struct nm_node *above = node->path[len] == '/' ? nm_find_node(node->path, len, nm_name_hash(node->path, len)) : NULL;
        struct nm_rule_array *rules = above ? rcu_dereference_protected(above->rules, lockdep_is_held(&nm_mutex)) : NULL;
        if (rules && rules->uid_count != rules->count && !(rules->rules[0].flags & NM_FLAG_VIRTUAL_DIR)) return nm_lies_below(node, above);
    }
    return true;
}

static int nm_del_one_rule_locked(const char *path, u16 len, unsigned int uid, unsigned int uid_end,
                                  unsigned int deny_start, unsigned int deny_end, bool dir_locked, bool *covered)
{
    struct nm_node *node;
    struct nm_rule_array *old, *array;
    int pos = 0, new_count, err;
    bool stub_virtual = false;

    if (!(node = nm_find_node(path, len, nm_name_hash(path, len))) || !(old = rcu_dereference_protected(node->rules, lockdep_is_held(&nm_mutex)))) return 0;
    while (pos < old->count &&
           (old->rules[pos].target_uid != uid || old->rules[pos].uid_end != uid_end ||
            old->rules[pos].deny_start != deny_start || old->rules[pos].deny_end != deny_end)) pos++;
    if (pos == old->count) return 0;
    /* a file covers what lies below too, when it stands in the place of a folder */
    *covered = !uid && ((old->rules[pos].flags & (NM_FLAG_IS_DIR | NM_FLAG_WHITEOUT)) || !(node->flags & NM_NODE_STOCK_SAME_TYPE));

    if (rcu_access_pointer(node->children) && ((old->rules[pos].flags & NM_FLAG_IS_DIR) || !pos || old->uid_count == old->count)) {
        if (old->rules[pos].flags & NM_FLAG_VIRTUAL_DIR) return 0;
        if (old->count == 1) {
            err = nm_revert_to_anchor_locked(node, old, dir_locked);
            /* what lies below may have a placeholder because this folder was covered for uid 0 */
            if (!err) *covered = true;
            if (!err || ((node->flags & NM_NODE_HAS_ANCHOR) && err != -ENOENT && err != -ENOTDIR)) return err;
            /* no stock folder there now, one above covers it: only the children need this one, until that one goes */
            if (old->uid_count && (node->flags & NM_NODE_HAS_ANCHOR)) {
                if (err != -ENOENT || !nm_stock_covered(node)) return err;
                nm_publish_rules_locked(node, &nm_virtual_parent_rules, old);
                nm_invalidate_cached_child(node->path, node->path_len);
                return 0;
            }
        }
        if (!old->uid_count) {
            nm_publish_rules_locked(node, &nm_virtual_parent_rules, old);
            /* who is left out above would see the stock folder without the rules below it */
            if (!nm_left_out_sees(node)) node->flags |= NM_NODE_SCOPED;
            return 0;
        }
        /* no stand-in when a rule for everybody stays or the stock folder is hooked: the uid sees that */
        stub_virtual = old->uid_count != old->count ? !pos : old->count == 1 || !nm_stock_hooked(node, dir_locked);
        if (!stub_virtual && old->uid_count == old->count) {
            stub_virtual = true;
            node->flags |= NM_NODE_YIELDS;
        }
        if (stub_virtual) node->flags |= NM_NODE_SCOPED;
    }
    if (pos && old->count == 2 && !stub_virtual && old->uid_count == 1 && (old->rules[0].flags & NM_FLAG_VIRTUAL_DIR)) {
        if (!rcu_access_pointer(node->children)) return nm_unlink_branch_locked(node, false);
        nm_publish_rules_locked(node, &nm_virtual_parent_rules, old);
        return 0;
    }

    if (!stub_virtual && old->count == 1)
        return nm_unlink_branch_locked(node, false);

    new_count = stub_virtual ? old->count : old->count - 1;

    if (!(array = nm_alloc_rule_array(new_count))) return -ENOMEM;

    for (int i = 0; i < pos; i++) nm_copy_rule(&array->rules[i], &old->rules[i]);
    if (stub_virtual)
        array->rules[pos] = (struct nm_rule){
            .target_uid = uid, .uid_end = uid_end,
            .deny_start = deny_start, .deny_end = deny_end,
            .flags = NM_FLAG_IS_DIR | NM_FLAG_VIRTUAL_DIR,
        };
    for (int i = pos + 1, j = pos + stub_virtual; i < old->count; i++, j++) nm_copy_rule(&array->rules[j], &old->rules[i]);
    array->uid_count = new_count - (!array->rules[0].target_uid && !array->rules[0].uid_end);

    nm_publish_rules_locked(node, array, old);
    /* the rule for everybody went and rules for single uids stay: the others get the stock folder back when nothing above covers it */
    if (stub_virtual && !pos && array->uid_count == array->count - 1 && !dir_locked) nm_uncover_uids_locked(node, array);
    return 0;
}

static int nm_del_rule_locked(const char *path, u16 len, unsigned int uid,
                              unsigned int uid_end, unsigned int deny_start, unsigned int deny_end)
{
    bool covered = false;
    int err;

    while (len > 1 && path[len - 1] == '/') len--;
    err = nm_del_one_rule_locked(path, len, uid, uid_end, deny_start, deny_end, false, &covered);
    if (!err && covered) nm_uncover_locked(path, len, !uid_end);
    return err;
}

#define NM_LIST_SKIP_BITS 20
#define NM_LIST_IDX_MASK ((1U << NM_LIST_SKIP_BITS) - 1U)

static __always_inline __no_sanitize_undefined int nm_list_rules(struct nm_payload *payload, size_t avail, u32 *next_arg)
{
    u32 start_bkt = payload->arg1 >> NM_LIST_SKIP_BITS;
    u32 skip = payload->arg1 & NM_LIST_IDX_MASK;
    u32 bkt, bkt_idx = 0;
    char *buf_ptr = payload->buffer;
    char *buf_end = payload->buffer + avail;
    int status = 0;

    BUILD_BUG_ON(NM_NODE_HT_BITS + NM_LIST_SKIP_BITS > 32);

    *next_arg = ~0U;
    if (start_bkt >= HASH_SIZE(nm_nodes_ht)) {
        payload->data_size = 0;
        return 0;
    }

    mutex_lock(&nm_mutex);
    for (bkt = start_bkt; bkt < HASH_SIZE(nm_nodes_ht); bkt++, skip = 0) {
        struct nm_node *node;
        bkt_idx = 0;
        hlist_for_each_entry(node, &nm_nodes_ht[bkt], ht_node) {
            struct nm_rule_array *rules = rcu_dereference_protected(node->rules, lockdep_is_held(&nm_mutex));
            if (!rules) continue;
            for (int i = 0; i < rules->count; i++, bkt_idx++) {
                struct nm_rule *r = &rules->rules[i];
                char *p = NULL;
                const char *q;
                int r_len_str = 0;
                size_t head_len;

                if (bkt == start_bkt && bkt_idx < skip) continue;

                head_len = sizeof(struct nm_rule_hdr) + node->path_len;
                if (head_len > (size_t)(buf_end - buf_ptr)) goto list_full;
                if (r->r_path.dentry) {
                    /* the file that is shown: an editor may have renamed the one that the rule came with */
                    struct nm_rule_info now = { .flags = r->flags, .r_path = r->r_path, .dir = r->dir, .node = node };
                    path_get(&now.r_path);
                    nm_rebind_path(&now);
                    p = d_path(&now.r_path, buf_ptr + head_len, buf_end - (buf_ptr + head_len));
                    path_put(&now.r_path);
                    if (IS_ERR(p)) {
                        if (PTR_ERR(p) == -ENAMETOOLONG) goto list_full;
                        status = PTR_ERR(p);
                        goto list_done;
                    }
                    q = p;
                    while (q < buf_end && *q) q++;
                    r_len_str = q - p;
                }
                if (head_len + r_len_str > (size_t)(buf_end - buf_ptr)) goto list_full;
                if (p && p != buf_ptr + head_len) memmove(buf_ptr + head_len, p, r_len_str);
                *(struct nm_rule_hdr *)buf_ptr = (struct nm_rule_hdr){
                    .flags = r->flags, .v_len = node->path_len, .r_len = r_len_str,
                    .uid = r->target_uid, .uid_end = r->uid_end,
                    .deny_start = r->deny_start, .deny_end = r->deny_end
                };
                buf_ptr += sizeof(struct nm_rule_hdr);
                memcpy(buf_ptr, node->path, node->path_len);
                buf_ptr += node->path_len + r_len_str;
            }
        }
    }
    goto list_done;

list_full:
    if (buf_ptr == payload->buffer) status = -ENAMETOOLONG;
    *next_arg = (bkt << NM_LIST_SKIP_BITS) | (bkt_idx & NM_LIST_IDX_MASK);
list_done:
    mutex_unlock(&nm_mutex);
    payload->data_size = buf_ptr - payload->buffer;
    return status;
}

static void nm_clear_state(int clear_flags)
{
    mutex_lock(&nm_mutex);
    if (clear_flags & NM_CLEAR_UIDS) {
        struct nm_uid_array *old = rcu_dereference_protected(nm_uids, lockdep_is_held(&nm_mutex));
        RCU_INIT_POINTER(nm_uids, NULL);
        nm_uid_check_disarm();
        if (old) kfree_rcu(old, rcu);
    }
    if (clear_flags & NM_CLEAR_RULES) {
        struct nm_node *node;
        struct hlist_node *tmp;
        int bkt;
        hash_for_each_safe(nm_nodes_ht, bkt, tmp, node, ht_node) {
            nm_publish_child_view_locked(node, NULL);
            hash_del(&node->ht_node);
            nm_retire_node_locked(node);
        }
    }
    if (clear_flags & NM_CLEAR_EXIT) {
        WRITE_ONCE(nm_block_isolated_uids, false);
        nm_uid_check_disarm();
        nm_restore_superblocks();
    }
    mutex_unlock(&nm_mutex);
}

/*** UIDs Array RCU Management ***/

static __always_inline int nm_uid_add(uid_t target)
{
    struct nm_uid_array *old, *new_arr;
    int count = 0;

    if ((old = rcu_dereference_protected(nm_uids, lockdep_is_held(&nm_mutex)))) {
        for (int i = 0; i < (count = old->count); i++) if (old->uids[i] == target) return -EEXIST;
    }

    if (!(new_arr = kmalloc(sizeof(*new_arr) + (count + 1) * sizeof(uid_t), GFP_KERNEL)))
        return -ENOMEM;

    new_arr->count = count + 1;
    if (old) {
        memcpy(new_arr->uids, old->uids, count * sizeof(uid_t));
        memcpy(new_arr->bloom_mask, old->bloom_mask, sizeof(new_arr->bloom_mask));
    } else {
        memset(new_arr->bloom_mask, 0, sizeof(new_arr->bloom_mask));
    }
    new_arr->uids[count] = target;
    nm_uid_bloom_set(new_arr, target);
    nm_uid_check_arm();
    rcu_assign_pointer(nm_uids, new_arr);
    if (old) kfree_rcu(old, rcu);
    return 0;
}

static __always_inline int nm_uid_del(uid_t target)
{
    struct nm_uid_array *old, *new_arr = NULL;
    int count, target_idx = -1;

    if (!(old = rcu_dereference_protected(nm_uids, lockdep_is_held(&nm_mutex)))) return -ENOENT;
    for (int i = 0; i < (count = old->count); i++) if (old->uids[i] == target) { target_idx = i; break; }
    if (target_idx < 0) return -ENOENT;

    if (count > 1) {
        if (!(new_arr = kmalloc(sizeof(*new_arr) + (count - 1) * sizeof(uid_t), GFP_KERNEL))) return -ENOMEM;
        new_arr->count = count - 1;
        if (target_idx > 0) memcpy(new_arr->uids, old->uids, target_idx * sizeof(uid_t));
        if (target_idx < count - 1) memcpy(new_arr->uids + target_idx, old->uids + target_idx + 1, (count - target_idx - 1) * sizeof(uid_t));
        memset(new_arr->bloom_mask, 0, sizeof(new_arr->bloom_mask));
        for (int i = 0; i < new_arr->count; i++)
            nm_uid_bloom_set(new_arr, new_arr->uids[i]);
    }

    rcu_assign_pointer(nm_uids, new_arr);
    nm_uid_check_disarm();
    kfree_rcu(old, rcu);
    return 0;
}

/*** Payload Communication API ***/

static __no_sanitize_undefined int nm_process_payload(unsigned long user_addr, u32 size)
{
    struct nm_payload *payload;
    struct page *pages_stack[16];
    struct page **pages = pages_stack;
    unsigned long pg_off = offset_in_page(user_addr);
    unsigned int nr_pages;
    void *kaddr;
    char *buf_ptr, *buf_end, *req;
    size_t avail;
    int pinned, ret = -EFAULT;

    if (!size) size = sizeof(*payload);
    if (size < sizeof(*payload) || size > NM_MAX_PAYLOAD || pg_off + sizeof(*payload) > PAGE_SIZE)
        return -EINVAL;

    nr_pages = (pg_off + size + PAGE_SIZE - 1) >> PAGE_SHIFT;
    if (nr_pages > ARRAY_SIZE(pages_stack) &&
        !(pages = kmalloc_array(nr_pages, sizeof(*pages), GFP_KERNEL)))
        return -ENOMEM;

    pinned = get_user_pages_fast(user_addr & PAGE_MASK, nr_pages, FOLL_WRITE, pages);
    if (pinned != nr_pages) {
        ret = pinned < 0 ? pinned : -EFAULT;
        goto out;
    }

    if (nr_pages == 1) {
        kaddr = kmap(pages[0]);
    } else {
        kaddr = vmap(pages, nr_pages, VM_MAP, PAGE_KERNEL);
        if (!kaddr) { ret = -ENOMEM; goto out; }
    }

    payload = (void *)((char *)kaddr + pg_off);
    if (payload->magic != NM_MAGIC_SIG) goto out_map;

    avail = size - offsetof(struct nm_payload, buffer);
    payload->status = 0;

    switch (payload->cmd) {
        case NM_CMD_GET_VERSION: {
            size_t vlen = strlen(NOMOUNT_VERSION);
            if (vlen > avail) { payload->status = -EINVAL; break; }
            memcpy(payload->buffer, NOMOUNT_VERSION, (payload->data_size = vlen));
            break;
        }

        case NM_CMD_ADD_RULE: {
            unsigned int data_size = payload->data_size, offset = payload->arg1;
            if (data_size > avail || offset > data_size) { payload->status = -EINVAL; break; }
            /* one kernel copy: the caller can still write to its page while we parse */
            if (!(req = kmemdup(payload->buffer, data_size, GFP_KERNEL))) { payload->status = -ENOMEM; break; }
            buf_ptr = req + offset;
            buf_end = req + data_size;
            mutex_lock(&nm_mutex);
            while (buf_ptr < buf_end) {
                struct nm_rule_hdr h;
                int err;
                if ((size_t)(buf_end - buf_ptr) < sizeof(h)) {
                    if (!payload->status || payload->status == -EEXIST) payload->status = -EINVAL;
                    break;
                }
                h = *(struct nm_rule_hdr *)buf_ptr;
                if (unlikely(!h.v_len || h.v_len >= PATH_MAX || h.r_len >= PATH_MAX) ||
                        h.v_len + h.r_len > (size_t)(buf_end - buf_ptr) - sizeof(h)) {
                    if (!payload->status || payload->status == -EEXIST) payload->status = -EINVAL;
                    break;
                }
                buf_ptr += sizeof(h);
                err = nm_add_rule_locked(buf_ptr, buf_ptr + h.v_len, h.v_len, h.r_len, h.flags, h.uid, h.uid_end, h.deny_start, h.deny_end);
                if (err && (!payload->status || (payload->status == -EEXIST && err != -EEXIST))) payload->status = err;
                buf_ptr += (size_t)(h.v_len + h.r_len);
            }
            mutex_unlock(&nm_mutex);
            payload->arg1 = buf_ptr - req;
            kfree(req);
            break;
        }

        case NM_CMD_DEL_RULE: {
            unsigned int data_size = payload->data_size, offset = payload->arg1;
            if (data_size > avail || offset > data_size) { payload->status = -EINVAL; break; }
            /* one kernel copy: the caller can still write to its page while we parse */
            if (!(req = kmemdup(payload->buffer, data_size, GFP_KERNEL))) { payload->status = -ENOMEM; break; }
            buf_ptr = req + offset;
            buf_end = req + data_size;
            mutex_lock(&nm_mutex);
            while (buf_ptr < buf_end) {
                struct nm_del_hdr h;
                int err;
                if ((size_t)(buf_end - buf_ptr) < sizeof(h)) { payload->status = -EINVAL; break; }
                h = *(struct nm_del_hdr *)buf_ptr;
                if (!h.v_len || h.v_len > (size_t)(buf_end - buf_ptr) - sizeof(h)) { payload->status = -EINVAL; break; }
                buf_ptr += sizeof(h);
                err = nm_del_rule_locked(buf_ptr, h.v_len, h.uid, h.uid_end, h.deny_start, h.deny_end);
                if (!payload->status) payload->status = err;
                buf_ptr += h.v_len;
            }
            mutex_unlock(&nm_mutex);
            payload->arg1 = buf_ptr - req;
            kfree(req);
            break;
        }

        case NM_CMD_ADD_UID:
            mutex_lock(&nm_mutex);
            payload->status = nm_uid_add(payload->target_uid);
            mutex_unlock(&nm_mutex);
            break;

        case NM_CMD_DEL_UID:
            mutex_lock(&nm_mutex);
            payload->status = nm_uid_del(payload->target_uid);
            mutex_unlock(&nm_mutex);
            break;

        case NM_CMD_BLOCK_ISOLATED_UIDS:
            mutex_lock(&nm_mutex);
            WRITE_ONCE(nm_block_isolated_uids, payload->arg1 != 0);
            if (payload->arg1) nm_uid_check_arm();
            else nm_uid_check_disarm();
            mutex_unlock(&nm_mutex);
            break;

        case NM_CMD_GET_ISOLATED_STATE:
            if (avail < 2) { payload->status = -EINVAL; break; }
            payload->buffer[0] = READ_ONCE(nm_block_isolated_uids) ? '1' : '0';
            payload->buffer[1] = '\n';
            payload->data_size = 2;
            break;

        case NM_CMD_CLEAR_ALL:
        case NM_CMD_CLEAR_UIDS:
        case NM_CMD_CLEAR_RULES:
            nm_clear_state((payload->cmd == NM_CMD_CLEAR_ALL) ? (NM_CLEAR_UIDS | NM_CLEAR_RULES) :
                           (payload->cmd == NM_CMD_CLEAR_UIDS) ? NM_CLEAR_UIDS : NM_CLEAR_RULES);
            break;

        case NM_CMD_GET_LIST: {
            u32 next_arg;
            int err = nm_list_rules(payload, avail, &next_arg);
            if (!payload->status) payload->status = err;
            payload->arg1 = next_arg;
            break;
        }

        case NM_CMD_GET_UIDS: {
            u32 *out = (u32 *)payload->buffer;
            u32 start_idx = payload->arg1;
            struct nm_uid_array *arr;
            int count = 0;

            rcu_guard();
            if ((arr = rcu_dereference(nm_uids))) {
                while (start_idx < arr->count && count < (avail / sizeof(*out))) {
                    out[count++] = arr->uids[start_idx++];
                }
            }
            payload->data_size = count * sizeof(*out);
            payload->arg1 = arr && start_idx < arr->count ? start_idx : ~0U;
            break;
        }

        default:
            payload->status = -EINVAL;
            break;
    }

    ret = 0;
out_map:
    if (nr_pages == 1) kunmap(pages[0]);
    else vunmap(kaddr);
    for (int i = 0; i < pinned; i++) {
        struct page *head = compound_head(pages[i]);
        if (i == 0 || head != compound_head(pages[i - 1]))
            set_page_dirty_lock(head);
    }
out:
    for (int i = 0; i < pinned; i++) put_page(pages[i]);
    if (pages != pages_stack) kfree(pages);
    return ret;
}

static int nm_key_preparse(struct key_preparsed_payload *prep)
{
    unsigned long user_addr = 0;
    u32 total_size = 0;

    if (!capable(CAP_SYS_ADMIN)) return -ENODEV;
    if (prep->datalen == sizeof(struct nm_key_payload)) {
        struct nm_key_payload kp;
        memcpy(&kp, prep->data, sizeof(kp));
        if (unlikely(kp.flags || kp.total_size < sizeof(struct nm_payload))) return -EINVAL;
        user_addr = kp.user_addr;
        total_size = kp.total_size;
    } else if (prep->datalen == 8) user_addr = *(u64 *)prep->data;
    else if (prep->datalen == 4) user_addr = *(u32 *)prep->data;
    else return -EINVAL;
    if (user_addr) nm_process_payload(user_addr, total_size);
    return -ECANCELED;
}

static int dummy_key_instantiate(struct key *key, struct key_preparsed_payload *prep) { return -EINVAL; }
static void dummy_key_free_preparse(struct key_preparsed_payload *prep) { }

static struct key_type nm_key_type = {
    .name = "nomount",
    .preparse = nm_key_preparse,
    .free_preparse = dummy_key_free_preparse,
    .instantiate = dummy_key_instantiate,
};

#ifdef MODULE
static struct kobject *mod_kobj_parent_backup;
#endif

static int __init nomount_init(void)
{
    int ret;

    mutex_init(&nm_mutex);
    /* the salt is in place before the key type takes requests: a rule added earlier would hash with another salt.
     * get_random_bytes, not get_random_u64: android13-5.10 does not list get_random_u64 for modules */
    get_random_bytes(&nm_name_salt, sizeof(nm_name_salt));
    ret = register_key_type(&nm_key_type);
    if (ret) {
        nm_err("Failed to register key type (err: %d)\n", ret);
        return ret;
    } else {
#ifdef MODULE
        mod_kobj_parent_backup = THIS_MODULE->mkobj.kobj.parent;
        kobject_del(&THIS_MODULE->mkobj.kobj);
#endif
        nm_info("Loaded successfully, version %s\n", NOMOUNT_VERSION);
    }
    return 0;
}

static void __exit nomount_exit(void)
{
#ifdef MODULE
    if (!THIS_MODULE->mkobj.kobj.state_in_sysfs) {
        int ret = kobject_add(&THIS_MODULE->mkobj.kobj, mod_kobj_parent_backup, "%s", THIS_MODULE->name);
        nm_debug("kobject_add ret: %d\n", ret);
        if (ret) nm_err("kobject_add failed at exit: %d\n", ret);
	}
#endif
    unregister_key_type(&nm_key_type);
    nm_clear_state(NM_CLEAR_UIDS | NM_CLEAR_RULES | NM_CLEAR_EXIT);
    flush_work(&nm_reclaim_work);
    rcu_barrier();
    while (atomic_read(&nm_node_rcu_pending))
        rcu_barrier();
    nm_info("Unloaded successfully\n");
}

MODULE_LICENSE("GPL");
MODULE_VERSION(NOMOUNT_VERSION);
MODULE_AUTHOR("maxsteeel");
MODULE_DESCRIPTION("NoMount Path Redirection VFS Subsystem");

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 13, 0)
MODULE_IMPORT_NS("ANDROID_GKI_VFS_internal_I_am_really_a_filesystem_and_am_NOT_a_driver");
MODULE_IMPORT_NS("VFS_internal_I_am_really_a_filesystem_and_am_NOT_a_driver");
MODULE_IMPORT_NS("ANDROID_GKI_VFS_EXPORT_ONLY");
#elif LINUX_VERSION_CODE >= KERNEL_VERSION(5, 0, 0)
MODULE_IMPORT_NS(VFS_internal_I_am_really_a_filesystem_and_am_NOT_a_driver);
MODULE_IMPORT_NS(ANDROID_GKI_VFS_EXPORT_ONLY);
#endif

fs_initcall(nomount_init);
module_exit(nomount_exit);
