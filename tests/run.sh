#!/bin/sh
# NoMount checks: script syntax, data files, nm build with the release flags,
# and the real module scripts run against stubs in a fake module root.
# usage: sh tests/run.sh   (writes only under $TMPDIR; tools that are missing are skipped)
set -u
R=$(cd "$(dirname "$0")/.." && pwd)
W=$(mktemp -d "${TMPDIR:-/tmp}/nm-tests.XXXXXX") || exit 1
trap 'rm -rf "$W"' EXIT
pass=0 fail=0 skip=0
ok()   { pass=$((pass + 1)); echo "ok   $*"; }
bad()  { fail=$((fail + 1)); echo "FAIL $*"; }
skp()  { skip=$((skip + 1)); echo "skip $*"; }
have() { command -v "$1" >/dev/null 2>&1; }
check() { name=$1; shift; if "$@" > "$W/out" 2>&1; then ok "$name"; else bad "$name"; sed 's/^/     /' "$W/out"; fi; }

# --- shell syntax, by interpreter
find "$R" -name .git -prune -o -type f -name '*.sh' -print | sort > "$W/sh-files"
echo "$R/.forgejo/module-ci.conf" >> "$W/sh-files"
while IFS= read -r f; do
    rel=${f#"$R"/}
    case $f in *.conf) shell=bash ;; *) case $(head -n 1 "$f") in *bash*) shell=bash ;; *) shell=sh ;; esac ;; esac
    if have "$shell"; then check "$shell -n $rel" "$shell" -n "$f"; else skp "$shell -n $rel ($shell missing)"; fi
done < "$W/sh-files"

# --- data files
# a key twice in one file (a merge of two translations): only the last one counts, the other text is lost without a word
json_ok() {
    if have python3; then python3 -I -c '
import json, sys
def once(pairs):
    keys = [k for k, _ in pairs]
    twice = sorted({k for k in keys if keys.count(k) > 1})
    twice and sys.exit("twice: " + " ".join(twice))
    return dict(pairs)
json.load(open(sys.argv[1], encoding="utf-8"), object_pairs_hook=once)' "$1"
    else node -e 'JSON.parse(require("fs").readFileSync(process.argv[1], "utf8"))' "$1"; fi
}
for f in "$R"/module/webroot/locales/*.json "$R/update.json" "$R/.forgejo/update.json"; do
    if have python3 || have node; then check "json ${f#"$R"/}" json_ok "$f"; else skp "json ${f#"$R"/} (python3/node missing)"; fi
done
have python3 || skp "json: a key twice in one file (python3 missing)"
for f in "$R"/.forgejo/workflows/*.yml "$R"/.github/workflows/*.yml "$R/module.yaml" "$R/crowdin.yml"; do
    if have python3 && python3 -I -c 'import yaml' 2>/dev/null; then
        check "yaml ${f#"$R"/}" python3 -I -c 'import sys, yaml; yaml.safe_load(open(sys.argv[1], encoding="utf-8"))' "$f"
    else skp "yaml ${f#"$R"/} (python3 yaml missing)"; fi
done
if have node; then check "node --check module/webroot/index.js" node --check "$R/module/webroot/index.js"
else skp "node --check module/webroot/index.js (node missing)"; fi
if have node; then check "WebUI: shell commands quote or number-check every value, writers, translation keys, start-up locale" node "$R/tests/webui_exec.js" "$R/module/webroot/index.js"
    # the rows that webui_exec.js prints by name
    grep '^row-' "$W/out" > "$W/rows"
    while read -r row text; do case $row in row-ok) ok "WebUI: $text" ;; row-skip) skp "WebUI: $text" ;; *) bad "WebUI: $text" ;; esac; done < "$W/rows"
    [ -s "$W/rows" ] || bad "WebUI: webui_exec.js ended before its named rows"
else skp "WebUI shell command check (node missing)"; fi

# --- build() downloads are pinned and hash-checked
C="$R/.forgejo/module-ci.conf"
grep -q 'master' "$C" && bad "module-ci.conf: zig master lookup present" || ok "module-ci.conf: no zig master lookup"
grep -n 'curl ' "$C" | grep -v '^[0-9]*:fetch() ' > "$W/curls"
[ ! -s "$W/curls" ] && ok "module-ci.conf: every download goes through fetch()" || bad "module-ci.conf: curl outside fetch(): $(cat "$W/curls")"
grep '^fetch() ' "$C" | grep -q -- '--connect-timeout [0-9]' && grep '^fetch() ' "$C" | grep -qE -- '--speed-limit [0-9]+ --speed-time [0-9]+' &&
    ok "module-ci.conf: fetch() fails a stalled download" || bad "module-ci.conf: fetch() has no connect/stall bound"
n=$(grep -c '^ *fetch https://' "$C"); h=$(grep -cE '^ *fetch https://[^ ]+ [^ ]+ [0-9a-f]{64}$' "$C")
[ "$n" -ge 3 ] && [ "$n" -eq "$h" ] && ok "module-ci.conf: $n downloads pinned by sha256" || bad "module-ci.conf: $h of $n downloads carry a sha256"
grep -qE 'git -C "\$T/lkmloader" checkout -q [0-9a-f]{40}$' "$C" && ok "module-ci.conf: lkmloader pinned to a commit" || bad "module-ci.conf: lkmloader not pinned"
if have bash && grep -q '^fetch() ' "$C"; then
    mkdir -p "$W/fstub"; printf '#!/bin/sh
while [ "$1" != -o ]; do shift; done; echo payload > "$2"
' > "$W/fstub/curl"; chmod +x "$W/fstub/curl"
    good=$(echo payload | sha256sum | cut -d' ' -f1)
    PATH="$W/fstub:$PATH" bash -c 'set -euo pipefail; eval "$(grep "^fetch() " "$1")"; fetch https://x/f "$2/f1" "$3"; echo reached' sh "$C" "$W" "$good" > "$W/f.out" 2>&1 &&
        grep -q reached "$W/f.out" && ok "fetch(): matching sha256 accepted" || bad "fetch() good hash: $(cat "$W/f.out")"
    PATH="$W/fstub:$PATH" bash -c 'set -euo pipefail; eval "$(grep "^fetch() " "$1")"; fetch https://x/f "$2/f2" 0000000000000000000000000000000000000000000000000000000000000000; echo reached' sh "$C" "$W" > "$W/f.out" 2>&1
    rc=$?; [ "$rc" -ne 0 ] && ! grep -q reached "$W/f.out" && ok "fetch(): sha256 mismatch stops the build" || bad "fetch() bad hash (rc=$rc)"
else skp "fetch() sha256 checks (bash or fetch() missing)"
fi

# build()'s locale minify loop (cut from module-ci.conf) under the build's set -euo pipefail: a jq that fails
# stops the build and leaves no .json.tmp for the zip
if have bash && grep -q 'jq -c \. ' "$C"; then
    mkdir -p "$W/jq/bin" "$W/jq/M/webroot/locales"; echo '{"a": 1}' > "$W/jq/M/webroot/locales/en.json"
    printf '#!/bin/sh\necho "jq: error" >&2\nexit 3\n' > "$W/jq/bin/jq"; chmod +x "$W/jq/bin/jq"
    # the line goes into the script text (eval would turn its status into a failed simple command)
    { printf 'set -euo pipefail\nminify() {\nM=$1\n'; grep 'jq -c \. ' "$C"; printf ': the rest of build\n}\nminify "$1"\necho reached\n'; } > "$W/jq/build.sh"
    PATH="$W/jq/bin:$PATH" bash "$W/jq/build.sh" "$W/jq/M" > "$W/jq.out" 2>&1
    rc=$?; [ "$rc" -ne 0 ] && ! grep -q reached "$W/jq.out" && [ -z "$(ls "$W/jq/M/webroot/locales" | grep '\.tmp$')" ] &&
        ok "module-ci.conf: failed locale minify stops build(), no temp file" || bad "module-ci.conf: failed locale minify (rc=$rc): $(ls "$W/jq/M/webroot/locales" | tr '\n' ' ')"
else skp "module-ci.conf locale minify check (bash or the jq line missing)"
fi

# --- lkmloader: make names the arm64 build lkmloader-aarch64, customize.sh moves bin/lkmloader-$ARCH_BIN (arm64)
for f in "$R/.github/workflows/build.yml" "$R/.forgejo/module-ci.conf"; do
    if grep -q 'make TARGET=aarch64' "$f"; then
        # exactly once: a second mv of the already renamed file fails the build step
        [ "$(grep -c 'mv .*lkmloader-aarch64.* .*lkmloader-arm64' "$f")" -eq 1 ] && ok "${f#"$R"/}: arm64 lkmloader renamed once for customize.sh" ||
            bad "${f#"$R"/}: lkmloader-aarch64 not renamed exactly once, customize.sh expects lkmloader-arm64"
    else skp "${f#"$R"/} lkmloader rename (no arm64 lkmloader build there)"
    fi
done
grep -q 'mv "$MODPATH/bin/lkmloader-$ARCH_BIN"' "$R/module/customize.sh" && ok "customize.sh takes lkmloader-\$ARCH_BIN" || bad "customize.sh lkmloader name changed"

# --- nomount-lkm.sh: an arm64 .ko the kernel would refuse stops the release build. The build loop, check_imports and
# check_builtin are cut from the script and run under its set -euo pipefail; stub make installs the fixture .ko (the
# built-in compile, CONFIG_NOMOUNT=y, warns with LKM_BUILTIN=warn, warns before 300 KB of output with LKM_BUILTIN=warnlong and
# fails with LKM_BUILTIN=fail), stub llvm-nm and
# modinfo print the fixture's undefined symbols (<fixture>.u) and imported namespaces (<fixture>.ns)
if have bash; then
    K="$W/lkm"; L="$R/.forgejo/nomount-lkm.sh"; mkdir -p "$K/bin" "$K/src"
    printf '#!/bin/sh\nfor a; do case $a in M=*) cp "$LKM_FIX" "${a#M=}/nomount.ko" ;; esac; done\n%s\n%s\n' \
        '[ "$CONFIG_NOMOUNT" = y ] && [ "$LKM_BUILTIN" = warn ] && echo "nomount.c:1:1: warning: unused variable x"
[ "$CONFIG_NOMOUNT" = y ] && [ "$LKM_BUILTIN" = warnlong ] && { echo "nomount.c:1:1: warning: unused variable x"; i=0; while [ $i -lt 3000 ]; do printf "%099d\\n" $i; i=$((i + 1)); done; }' \
        '[ "$CONFIG_NOMOUNT" = y ] && [ "$LKM_BUILTIN" = fail ] && exit 2; exit 0' > "$K/bin/make"
    printf '#!/bin/sh\ncat "$LKM_FIX.u"\n' > "$K/bin/llvm-nm"; printf '#!/bin/sh\ncat "$LKM_FIX.ns"\n' > "$K/bin/modinfo"
    printf '#!/bin/sh\n:\n' > "$K/bin/llvm-strip"; chmod +x "$K/bin/"*
    printf '0x00000000\tdput\tvmlinux\tEXPORT_SYMBOL\t\n0x00000000\tiget5_locked\tvmlinux\tEXPORT_SYMBOL\tVFS_NS\n' > "$K/Module.symvers"
    for f in good nons unexp; do printf '                 U dput\n                 U iget5_locked\n' > "$K/$f.ko.u"; echo VFS_NS > "$K/$f.ko.ns"; echo "$f" > "$K/$f.ko"; done
    : > "$K/nons.ko.ns"; echo '                 U not_exported' >> "$K/unexp.ko.u"
    { printf 'set -euo pipefail\n'; sed -n '/^check_imports() {/,/^}/p; /^check_builtin() {/,/^}/p' "$L"
      printf 'kmi=android99-9.9 src=%s out=$1 KDIR=%s KDIR_X64=%s\n' "$K/src" "$K" "$K"; sed -n '/^for arch in arm64 x86_64; do/,/^done/p' "$L"; echo 'echo reached'; } > "$K/build.sh"
    lkm_build() { rm -rf "$K/out-$1"; mkdir -p "$K/out-$1"; LKM_FIX="$K/$1.ko" PATH="$K/bin:$PATH" bash "$K/build.sh" "$K/out-$1" > "$K/$1.out" 2>&1; }
    lkm_build good && grep -q reached "$K/good.out" && [ -s "$K/out-good/nomount-android99-9.9.ko" ] && [ -s "$K/out-good/nomount-android99-9.9-x86_64.ko" ] &&
        ok "nomount-lkm.sh: a .ko whose symbols the kernel exports and whose namespaces it imports is built for both arches" ||
        bad "nomount-lkm.sh: good .ko not built: $(cat "$K/good.out")"
    lkm_build nons; rc=$?
    [ "$rc" -ne 0 ] && ! grep -q reached "$K/nons.out" && [ "$(grep -c 'iget5_locked: namespace VFS_NS not imported' "$K/nons.out")" -eq 1 ] && ! grep -q 'dput:' "$K/nons.out" &&
        ok "nomount-lkm.sh: a .ko using a namespaced symbol without importing the namespace stops the build" || bad "nomount-lkm.sh: missing namespace import (rc=$rc): $(cat "$K/nons.out")"
    lkm_build unexp; rc=$?
    [ "$rc" -ne 0 ] && ! grep -q reached "$K/unexp.out" && [ "$(grep -c 'not_exported: not exported by the kernel' "$K/unexp.out")" -eq 1 ] &&
        ok "nomount-lkm.sh: a .ko using a symbol the kernel does not export stops the build" || bad "nomount-lkm.sh: unexported symbol (rc=$rc): $(cat "$K/unexp.out")"
    # the built-in compile (as kernels with NoMount built in use the source) stops the build on a warning or a failure
    for b in warn warnlong fail; do
        LKM_BUILTIN=$b lkm_build good; rc=$?
        [ "$rc" -ne 0 ] && ! grep -q reached "$K/good.out" && grep -q "built-in compile of .* \(has warnings\|failed\)" "$K/good.out" &&
            { [ "$b" = fail ] || grep -q 'warning: unused variable x' "$K/good.out"; } &&
            ok "nomount-lkm.sh: a built-in compile that $(case $b in warn) echo warns ;; warnlong) echo 'warns before 300 KB of output' ;; *) echo fails ;; esac) stops the build" ||
            bad "nomount-lkm.sh: built-in compile $b (rc=$rc): $(tail -c 2000 "$K/good.out")"
    done
    # an empty Module.symvers (a broken image) checks nothing: the build stops instead of passing every symbol
    cp "$K/Module.symvers" "$K/Module.symvers.keep"; : > "$K/Module.symvers"
    lkm_build good; rc=$?; mv "$K/Module.symvers.keep" "$K/Module.symvers"
    [ "$rc" -ne 0 ] && ! grep -q reached "$K/good.out" && grep -q 'Module.symvers is missing or empty' "$K/good.out" &&
        ok "nomount-lkm.sh: an empty Module.symvers stops the build" || bad "nomount-lkm.sh: empty Module.symvers passes every symbol (rc=$rc): $(cat "$K/good.out")"
else skp "nomount-lkm.sh import check (bash missing)"
fi

# --- driver commands: every command nm sends has a case, anything else is -EINVAL
K_SRC="$R/kernel/src/nomount.c"
grep -o 'NM_CMD_[A-Z_]*' "$R/userspace/src/nm.c" "$R/userspace/src/nm.h" | sed 's/.*://' | grep -v '^NM_CMD_UNSPEC$' | sort -u > "$W/sent"
missing=$(while read -r c; do grep -q "case $c:" "$K_SRC" || echo "$c"; done < "$W/sent")
[ -s "$W/sent" ] && [ -z "$missing" ] && ok "driver handles all $(wc -l < "$W/sent") commands nm sends" || bad "driver lacks cases: $missing"
awk '/switch \(payload->cmd\)/,/^    }$/' "$K_SRC" | grep -A1 'default:' | grep -q 'payload->status = -EINVAL' &&
    ok "driver: unknown command answers -EINVAL" || bad "driver: unknown command reports success"

# --- driver: needs_proxy_count is bookkeeping only (static check). Upstream's readdir skips the pass-through when it
# is 0; the fork does not take that skip (it would note no real positions, list hidden entries and end the real phase
# on a getdents without room). Any reader of it needs the fork's readdir check first: then change this case.
grep -n 'needs_proxy_count' "$R"/kernel/src/*.c "$R"/kernel/src/*.h | grep -v 'int needs_proxy_count;' |
    grep -vE 'WRITE_ONCE\((node|parent)->needs_proxy_count, (0|(node|parent)->needs_proxy_count [+-] 1)\);' > "$W/proxy-readers"
grep -q 'needs_proxy_count' "$R/kernel/src/nomount.h" && [ ! -s "$W/proxy-readers" ] && ok "driver: needs_proxy_count is only written, never read" ||
    bad "driver: needs_proxy_count read (needs the readdir check): $(cat "$W/proxy-readers")"

# --- driver: an opaque rule follows a final symlink (nm sends the module path of a .replace directory reached through a
# directory symlink, see the walk test); other rules expose the symlink itself (static check)
awk '/^static int nm_prepare_rule\(/,/^}$/' "$K_SRC" | grep -q 'kern_path(r_path, (flags & NM_FLAG_OPAQUE) ? LOOKUP_FOLLOW : 0, &out->r_path)' &&
    ok "driver: an opaque rule on a symlinked directory takes the directory it points to" || bad "driver: an opaque rule on a symlinked directory is refused (the symlink is no directory)"

# --- driver: a virtual inode copies the backing's immutable/append/sync flags at creation; a later chattr of the backing
# makes the binding stale (file rules too, also when the rule's dentry is the bound one), so the next lookup builds a
# virtual inode with the current flags; before, a removed immutable flag kept failing write opens (static check; that a
# file rule follows each flag at the next open, on and off, is run by the chattr case of tests/driver/metadata.c)
awk '/^static void nm_init_prealloc_inode\(/,/^}$/' "$K_SRC" | grep -q 'inode->i_flags |= (r_inode->i_flags & NM_BACKING_IFLAGS);' &&
    awk '/nm_inode_flags_match\(struct inode \*inode, struct inode \*r_inode\)$/,/^}$/' "$K_SRC" | grep -q '& NM_BACKING_IFLAGS);' &&
    awk '/^static bool nm_inode_matches_attrs\(/,/^}$/' "$K_SRC" | grep -q '&& nm_inode_flags_match(inode, r_inode));' &&
    ok "driver: a chattr of the backing after the virtual inode exists rebinds it with the new flags" || bad "driver: a virtual inode keeps the backing's flags of its creation time"

# --- driver: ADD_RULE/DEL_RULE parse one kernel copy of the request, never the caller's shared page
for c in ADD_RULE DEL_RULE; do
    awk -v c="case NM_CMD_$c:" 'index($0, c) { on = 1 } on { print } on && /^        }$/ { exit }' "$K_SRC" > "$W/case"
    grep -q 'kmemdup(payload->buffer' "$W/case" && ! grep -q 'buf_ptr = payload->buffer' "$W/case" && grep -q 'kfree(req)' "$W/case" &&
        ok "driver: $c parses a kernel copy of the request" || bad "driver: $c parses the shared user page"
done

# --- driver: a stream on its own virtual cursor whose dir lost its virtual children ends there (static check)
awk '/^static int nm_iterate_stock_dir\(/,/^}$/' "$K_SRC" | awk '/if \(unlikely\(!orig_fop \|\| !dir_node\)\)/,/nm_iterate_noted/' > "$W/passthru"
grep -q 'nm_rd_is_virtual(nm_rd_get(file, false), ctx->pos, nm_rd_compat())) return 0;' "$W/passthru" &&
    ok "driver: pass-through never hands the stream's virtual cursor to the filesystem" || bad "driver: pass-through hands a virtual cursor to the filesystem"

# --- driver: every pass-through of a stream notes the real positions it hands out, from the first getdents on (static check)
awk '/^static int nm_iterate_noted\(/,/^}$/' "$K_SRC" > "$W/noted"
grep -q 'nm_rd_get(file, true))) return nm_call_iterate(real_file, ctx, fop);' "$W/noted" && grep -q 'nm_rd_note_real(rd, ctx->pos' "$W/noted" &&
    awk '/^static int nm_iterate_view\(/,/^}$/' "$K_SRC" | grep -q 'uid_blocked || !dir_node)) return nm_iterate_noted(file, real_file, ctx, fop);' &&
    awk '/^static int nm_iterate_stock_dir\(/,/^}$/' "$K_SRC" | grep -q 'return orig_fop ? nm_iterate_noted(file, file, ctx, orig_fop) : -ENOTDIR;' &&
    ok "driver: pass-through positions are noted, allocation failure falls back to a plain pass-through" || bad "driver: pass-through hands out positions it does not note"

# --- driver: a filesystem that reads a page per call (FUSE) passing on no entry is read on, not taken as the end (static check;
# the decision itself is nm_rd_read_on() in the readdir model)
awk '/^static int nm_iterate_view\(/,/^}$/' "$K_SRC" > "$W/view"
grep -q 'while (nm_rd_read_on(res, proxy_ctx.emitted, before, proxy_ctx.ctx.pos)' "$W/view" &&
    grep -q 'if (nm_rd_read_on(res, false, before, ctx->pos)) return -EINTR;' "$W/view" &&
    ok "driver: a page of hidden real entries is read on before the virtual phase" || bad "driver: a page of hidden real entries ends the real phase early"

# --- driver: an opaque dir listed through its native inode hides the real entries, so it lists its native-file children itself (static check)
grep -q 'nm_emit_virtual_children(ctx, dir_node, fsuid, native_view && !opaque, rd, compat);' "$W/view" &&
    ok "driver: an opaque dir's native view lists the children that are native files" || bad "driver: an opaque dir's native view lists its native-file children nowhere"

# --- driver: a failed inode or info allocation for a rule lookup is -ENOMEM (static check)
awk '/^static struct dentry \*nm_materialize_rule\(/,/^}$/' "$K_SRC" > "$W/materialize"
grep -q 'struct dentry \*res = ERR_PTR(-ENOMEM);' "$W/materialize" && ! grep -q 'ENODATA' "$W/materialize" &&
    ok "driver: rule lookup reports a failed allocation as -ENOMEM" || bad "driver: rule lookup reports a failed allocation as another error"
# a virtual inode only on a superblock whose evict_inode is NoMount's: kernfs keeps its own s_op, and its
# kernfs_evict_inode() would kernfs_put() the inode's i_private (static check: the refusal comes before iget5_locked)
awk '/nm_get_nm_sop\(smp_load_acquire\(&dir->i_sb->s_op\)\)/ { g = NR } /iget5_locked\(/ { i = NR } END { exit !(g && i && g < i) }' "$W/materialize" &&
    ok "driver: no virtual inode on a superblock NoMount does not evict from" || bad "driver: virtual inodes on superblocks whose eviction NoMount does not hook"
# a cached directory rule whose backing dir was deleted is dropped, as a file rule's is (static check)
awk '/^static int nm_d_revalidate_common\(/,/^}$/' "$K_SRC" | grep -A2 'if (rule->flags & NM_FLAG_IS_DIR)' | grep -q 'nm_backing_gone(rule->r_path.dentry)' &&
    ok "driver: a directory rule with a deleted backing is looked up again" || bad "driver: a directory rule keeps serving a deleted backing dir"
# a setattr of a virtual file never writes through a read-only backing mount or superblock (static check)
awk '/^static int nm_setattr\(/,/^}$/' "$K_SRC" | awk '/MNT_READONLY/ && /sb_rdonly/ && /-EROFS/ { r = NR } /notify_change\(/ { n = NR } END { exit !(r && n && r < n) }' &&
    ok "driver: setattr refuses a read-only backing" || bad "driver: setattr writes through a read-only backing"
# the virtual file is not the backing filesystem's file: an ftruncate's ATTR_FILE is not passed on (static check)
awk '/^static int nm_setattr\(/,/^}$/' "$K_SRC" | awk '/attr->ia_valid &= ~ATTR_FILE;/ { c = NR } /notify_change\(/ { n = NR } END { exit !(c && n && c < n) }' &&
    ok "driver: setattr does not hand the virtual file to the backing filesystem" || bad "driver: setattr hands the virtual file to the backing filesystem"
# the dentry ops NoMount gives a real dentry are one copy per original table, owned by the superblock and freed with
# it: a renamed dentry can never hold freed ops, and evicted dirs free their own ops at once (no growth per reload)
awk '/^static inline void nm_destroy_hijacked_inode\(/,/^}$/' "$K_SRC" > "$W/destroy"
[ -s "$W/destroy" ] && ! grep -q 'retired' "$W/destroy" && fdops= || fdops=retired-or-missing
awk '/^static void nm_hijack_dentry_ops\(/,/^}$/' "$K_SRC" | grep -q 'dentry->d_op = fake;' &&
    awk '/^static void nm_sop_rcu_free\(/,/^}$/' "$K_SRC" | grep -q 'fake_dops_list' && [ -z "$fdops" ] &&
    ! grep -q 'struct dentry_operations fake_dops;' "$R/kernel/src/nomount.h" &&
    ok "driver: dentry ops a moved dentry can hold are per superblock, one per original table" || bad "driver: per-dir dentry ops a moved dentry can hold (freed early or kept per reload)"
# page-cache I/O on a virtual file hands the backing filesystem the virtual struct file: the backing mapping is
# shared only where the filesystem's read path can take that (FUSE reads its own data from the file, tmpfs and
# overlayfs have no readpage), and mmap needs the shared mapping (static check, both mmap entry points)
awk '/^static void nm_init_prealloc_inode\(/,/^}$/' "$K_SRC" | grep -q 'if (!nm_backing_mapping_unsafe(r_inode->i_sb)) inode->i_mapping = r_inode->i_mapping;' &&
    awk '/^static bool nm_backing_mapping_unsafe\(/,/^}$/' "$R/kernel/src/nomount.h" > "$W/unsafe" && grep -q 'case 0x65735546:' "$W/unsafe" &&
    grep -q 'case TMPFS_MAGIC:' "$W/unsafe" && grep -q 'case OVERLAYFS_SUPER_MAGIC:' "$W/unsafe" &&
    [ "$(grep -c 'if (nm_own_mapping(file_inode(desc->file))) return -ENODEV;\|if (nm_own_mapping(file_inode(file))) return -ENODEV;' "$K_SRC")" -eq 2 ] &&
    ok "driver: no backing mapping shared with FUSE, tmpfs or overlayfs, no mmap without it" || bad "driver: backing mapping shared with a filesystem that misuses the virtual file"
# a direct read (no backing file) runs the page cache of the virtual inode's mapping: a virtual inode that kept
# its own empty mapping (tmpfs backing) opens the backing file instead (static check)
awk '/^static int nm_open\(/,/^}$/' "$K_SRC" | grep 'nm_can_read_direct(' | grep -q '!nm_own_mapping(inode)' &&
    ok "driver: no direct read through a virtual inode's own empty mapping" || bad "driver: direct read through a virtual inode's own empty mapping"
# a direct read never opens the backing file, so fsverity_file_open() never loads the verity info: ext4/f2fs then read
# a verity file's pages unverified into the shared page cache; verity files open the backing file (static check)
awk '/^static bool nm_can_read_direct\(/,/^}$/' "$R/kernel/src/nomount.h" | awk '/!info->direct_ok \|\|/ { d = NR } /IS_VERITY\(r_inode\)/ && /return false/ { v = NR } /return true;/ { t = NR } END { exit !(d && v && t && d < v && v < t) }' &&
    awk '/^static void nm_init_prealloc_inode\(/,/^}$/' "$K_SRC" | grep -q 'info->direct_ok = .*nm_is_direct_fs_supported(r_inode->i_sb);' &&
    ok "driver: no direct read of an fs-verity file" || bad "driver: direct read of an fs-verity file skips its verification"
# reads and writes move the virtual file's position only: the backing file's f_pos is stale, so a SEEK_CUR answered by
# the backing file counted from the wrong place; it gets the virtual position first (static check)
awk '/^static loff_t nm_llseek\(/,/^}$/' "$K_SRC" | awk '/real_file->f_pos = file->f_pos;/ { s = NR } /vfs_llseek\(real_file/ { v = NR } END { exit !(s && v && s < v) }' &&
    ok "driver: lseek of a backed file counts SEEK_CUR from the virtual position" || bad "driver: lseek SEEK_CUR of a backed file uses the backing file's stale position"
# fsync of a direct-read file (no backing file) only wrote back the shared page cache: the backing filesystem's own
# fsync (journal commit, device flush) never ran; it now runs on a backing file opened for the call (static check)
awk '/^static struct file \*nm_open_backing_file\(/,/^}$/' "$K_SRC" | grep -q 'dentry_open(&info->r_path, file->f_flags' &&
    awk '/^static int nm_fsync\(/,/^}$/' "$K_SRC" > "$W/fsync" && grep -q 'nm_open_backing_file(file)' "$W/fsync" &&
    grep -q 'tmp->f_op->fsync(tmp, start, end, datasync)' "$W/fsync" && grep -q 'fput(tmp);' "$W/fsync" && ! grep -q 'file_write_and_wait_range' "$W/fsync" &&
    ok "driver: fsync of a direct-read file runs the backing filesystem's fsync" || bad "driver: fsync of a direct-read file skips the backing filesystem's fsync"
# an ioctl on a direct-read file (no backing file) failed with ENOTTY where a backed open forwards it to the backing
# filesystem; both ioctl entries now forward it on a backing file opened for the call (static check)
awk '/^static long nm_unlocked_ioctl\(/,/^}$/' "$K_SRC" | grep -q 'return nm_ioctl(file, cmd, arg, false);' &&
    awk '/^static long nm_compat_ioctl\(/,/^}$/' "$K_SRC" | grep -q 'return nm_ioctl(file, cmd, arg, true);' &&
    awk '/^static long nm_ioctl\(/,/^}$/' "$K_SRC" > "$W/ioctl" && grep -q 'if (real_file) return nm_call_ioctl(real_file, cmd, arg, compat);' "$W/ioctl" &&
    grep -q 'dentry_open(&info->r_path,' "$W/ioctl" && grep -q 'nm_call_ioctl(target_filp, cmd, arg, compat);' "$W/ioctl" && grep -q 'fput(target_filp);' "$W/ioctl" &&
    ok "driver: an ioctl on a direct-read file reaches the backing filesystem" || bad "driver: an ioctl on a direct-read file fails with ENOTTY"
# before 5.13 FS_IOC_GETFLAGS reaches the file's ioctl, where the backing filesystem reports all its flags: the
# flags made up from the backing inode's S_* bits are answered only from 5.13 (static check)
awk '/^#if LINUX_VERSION_CODE >= KERNEL_VERSION\(5, 13, 0\)/ { g = 1 } /^#endif/ || /^#else/ { g = 0 }
     /case FS_IOC_GETFLAGS:/ || /case FS_IOC32_GETFLAGS:/ { n++; if (!g) bad++ } /case FS_IOC_GETVERSION:/ || /case FS_IOC32_GETVERSION:/ { if (g) bad++ }
     END { exit !(n == 2 && !bad) }' "$W/ioctl" &&
    ok "driver: lsattr through a direct-read file before 5.13 reports every flag of the backing file" || bad "driver: lsattr through a direct-read file before 5.13 reports a made-up subset of the flags"
# a read with O_DIRECT set by fcntl after a direct-read open failed with EINVAL where a backed open reads directly
# from the backing filesystem; it now reads on a backing file opened for the call (static check)
awk '/^static ssize_t nm_read_iter\(/,/^}$/' "$K_SRC" > "$W/read" && grep -q 'nm_open_backing_file(file)' "$W/read" &&
    grep -q 'tmp->f_op->read_iter(iocb, to)' "$W/read" && grep -q 'fput(tmp);' "$W/read" && ! grep -q 'IOCB_DIRECT)) return -EINVAL' "$W/read" &&
    ok "driver: an O_DIRECT read on a direct-read file reads from the backing filesystem" || bad "driver: an O_DIRECT read on a direct-read file fails with EINVAL"
# from 6.1 the kernel checks O_DIRECT against FMODE_CAN_ODIRECT after the open, which ext4/f2fs/tmpfs set in their own
# open: open(O_DIRECT) of a redirected file failed with EINVAL there; the backing file's bit now carries over (static check)
awk '/^static int nm_open\(/,/^}$/' "$K_SRC" | grep -q 'if (real_file->f_mode & FMODE_CAN_ODIRECT) file->f_mode |= FMODE_CAN_ODIRECT;' &&
    ok "driver: open with O_DIRECT of a redirected file works where the backing filesystem allows it" || bad "driver: open with O_DIRECT of a redirected file fails with EINVAL"
# a direct-read open skips the backing open and the LSM file-open check it runs on the backing file for the opener:
# the direct path needs read permission on the backing inode, else the open is backed
awk '/^static int nm_open\(/,/^}$/' "$K_SRC" | grep 'nm_can_read_direct(file, info, r_inode)' | grep -q '!nm_inode_permission(r_inode, MAY_READ)' &&
    ok "driver: a direct-read open checks read permission on the backing inode" || bad "driver: a direct-read open skips the backing inode's permission check"
# before FMODE_CAN_ODIRECT the kernel checks O_DIRECT against the opened file's a_ops: a virtual file with its own mapping
# (FUSE, overlayfs) had none and open(O_DIRECT) failed with EINVAL; that mapping now has a direct_IO where the backing's has
awk '/^static void nm_init_prealloc_inode\(/,/^}$/' "$K_SRC" | grep -q 'inode->i_data.a_ops = &nm_odirect_aops;' &&
    grep -q 'nm_odirect_aops = { .direct_IO = nm_direct_IO }' "$K_SRC" &&
    ok "driver: open with O_DIRECT of a FUSE or overlayfs backed file works before FMODE_CAN_ODIRECT" || bad "driver: open with O_DIRECT of a FUSE or overlayfs backed file fails with EINVAL before FMODE_CAN_ODIRECT"
# ext4/f2fs refuse an open without O_LARGEFILE of a file over the non-LFS limit (EOVERFLOW) in their own open, which a
# direct-read open skipped; such an open is now backed, so that check decides (static check)
awk '/^static bool nm_can_read_direct\(/,/^}$/' "$R/kernel/src/nomount.h" | grep -q 'if (!(file->f_flags & O_LARGEFILE) && i_size_read(r_inode) > MAX_NON_LFS) return false;' &&
    ok "driver: a direct-read open keeps the backing filesystem's large-file check" || bad "driver: a direct-read open skips the backing filesystem's large-file check"
# from 5.13 FS_IOC_GETFLAGS and FS_IOC_FSGETXATTR go to the inode's fileattr_get and no longer reach any ioctl of
# ext4/f2fs: lsattr of a redirected file failed with ENOTTY; the virtual inode asks the backing inode (static check)
awk '/^static int nm_fileattr_get\(/,/^}$/' "$K_SRC" > "$W/fattr" && grep -q 'r_inode->i_op->fileattr_get(info->r_path.dentry, fa)' "$W/fattr" &&
    grep -q 'return -ENOIOCTLCMD;' "$W/fattr" && awk '/^static const struct inode_operations nm_file_iops/,/^};$/' "$K_SRC" | grep -q '\.fileattr_get = nm_fileattr_get,' &&
    ok "driver: lsattr of a redirected file reads the backing file's flags" || bad "driver: lsattr of a redirected file fails with ENOTTY"
# FS_IOC_FIEMAP goes to the inode's fiemap, never to the file's ioctl: the extent map of a redirected file failed with
# EOPNOTSUPP; the virtual inode asks the backing inode, as overlayfs does (static check)
awk '/^static int nm_fiemap\(/,/^}$/' "$K_SRC" > "$W/fiemap" && grep -q 'r_inode->i_op->fiemap(r_inode, fieinfo, start, len)' "$W/fiemap" &&
    grep -q 'return -EOPNOTSUPP;' "$W/fiemap" && awk '/^static const struct inode_operations nm_file_iops/,/^};$/' "$K_SRC" | grep -q '\.fiemap = nm_fiemap,' &&
    ok "driver: the extent map of a redirected file is the backing file's" || bad "driver: the extent map of a redirected file fails with EOPNOTSUPP"
# a redirected directory had neither: lsattr -d failed with ENOTTY from 5.13 and FIEMAP with EOPNOTSUPP; its virtual
# inode asks the backing directory as a redirected file does (static check)
awk '/^static const struct inode_operations nm_dir_iops/,/^};$/' "$K_SRC" > "$W/diriops" && grep -q '\.fiemap = nm_fiemap,' "$W/diriops" &&
    grep -q '\.fileattr_get = nm_fileattr_get,' "$W/diriops" &&
    ok "driver: lsattr -d and the extent map of a redirected directory are the backing directory's" || bad "driver: lsattr -d or the extent map of a redirected directory fails"
# before 5.13 lsattr -d reaches the directory's ioctl and a redirected directory had none: ENOTTY; only the two
# read-only flag queries are passed to the backing directory, every other ioctl stays refused (static check)
awk '/^static long nm_dir_ioctl\(/,/^}$/' "$K_SRC" | grep -q 'if (cmd != FS_IOC_GETFLAGS && cmd != FS_IOC_FSGETXATTR) return -ENOTTY;' &&
    awk '/^static long nm_dir_compat_ioctl\(/,/^}$/' "$K_SRC" | grep -q 'if (cmd != FS_IOC32_GETFLAGS && cmd != FS_IOC_FSGETXATTR) return -ENOTTY;' &&
    awk '/^static const struct file_operations nm_dir_fops/,/^};$/' "$K_SRC" > "$W/dirfops" && grep -q '\.unlocked_ioctl = nm_dir_ioctl,' "$W/dirfops" &&
    grep -q '\.compat_ioctl = nm_dir_compat_ioctl,' "$W/dirfops" &&
    ok "driver: lsattr -d of a redirected directory before 5.13 reads the backing directory's flags, no other ioctl" || bad "driver: lsattr -d of a redirected directory fails before 5.13, or other directory ioctls pass"
# a redirected file open for writing forwards writes to the backing file but had no fallocate: EOPNOTSUPP; it now
# forwards fallocate too, after the append-only, immutable, swapfile and size checks vfs_fallocate made on the virtual
# inode are repeated on the backing inode, and never without a backing file (direct read) (static check)
awk '/^static long nm_fallocate\(/,/^}$/' "$K_SRC" > "$W/falloc" && grep -q 'if (!real_file) return -EOPNOTSUPP;' "$W/falloc" &&
    grep -q 'IS_APPEND(r_inode)) return -EPERM;' "$W/falloc" && grep -q 'IS_IMMUTABLE(r_inode)) return -EPERM;' "$W/falloc" &&
    grep -q 'IS_SWAPFILE(r_inode)) return -ETXTBSY;' "$W/falloc" && grep -q 'r_inode->i_sb->s_maxbytes) return -EFBIG;' "$W/falloc" && grep -q 'real_file->f_op->fallocate(real_file, mode, offset, len)' "$W/falloc" &&
    [ "$(grep -c '\.fallocate = nm_fallocate,' "$K_SRC")" -eq 2 ] &&
    ok "driver: fallocate of a redirected file reaches the backing file" || bad "driver: fallocate of a redirected file fails with EOPNOTSUPP"
# vfs_setxattr/vfs_removexattr on the backing do not take its mount for writing (the caller took the virtual one):
# an xattr change through a redirected file whose backing is on a read-only mount of a writable filesystem went
# through; the proxy honours a read-only backing mount as nm_setattr does (static check)
awk '/^static int nm_xattr_set\(/,/^}$/' "$K_SRC" | grep -q 'if ((info->r_path.mnt->mnt_flags & MNT_READONLY) || sb_rdonly(r_sb)) return -EROFS;' &&
    ok "driver: an xattr change through a redirected file honours a read-only backing mount" || bad "driver: an xattr change through a redirected file writes through a read-only backing mount"
# the VFS takes freeze protection on the virtual file's superblock only (file_start_write, mnt_want_write): a write,
# splice, fallocate, setattr or xattr change forwarded to the backing filesystem ran while that filesystem could be
# frozen; each now holds the backing superblock's protection around the backing call, once, and only where the
# backing is on another superblock (static check)
for fn in 'static ssize_t nm_write_iter(' 'static ssize_t nm_splice_write(' 'static long nm_fallocate(' 'static int nm_setattr(' 'static int nm_xattr_set('; do
    awk -v f="$fn" 'index($0, f) == 1 { p = 1 } p { print } p && /^}$/ { exit }' "$K_SRC" > "$W/frz"
    case $fn in
    *nm_setattr*|*nm_xattr_set*) s='sb_start_write(r_sb);' e='sb_end_write(r_sb);' ;;
    *) s='file_start_write(real_file);' e='file_end_write(real_file);' ;;
    esac
    [ "$(grep -c "if (held) $s" "$W/frz")" -eq 1 ] && [ "$(grep -c "if (held) $e" "$W/frz")" -eq 1 ] &&
        grep -q 'held = .* != .*i_sb;' "$W/frz" || { echo "freeze: $fn" > "$W/frz.bad"; break; }
done
[ ! -e "$W/frz.bad" ] && ok "driver: writes forwarded to the backing filesystem hold its freeze protection" ||
    bad "driver: a write forwarded to the backing filesystem runs without its freeze protection ($(cat "$W/frz.bad" 2>/dev/null))"
# a NOWAIT write through a redirected file waited for a frozen backing filesystem; io_uring only trylocks the virtual
# one for NOWAIT, so the backing hold is a trylock too and fails with EAGAIN (static check)
awk '/^static ssize_t nm_write_iter\(/,/^}$/' "$K_SRC" > "$W/nowait" && grep -q 'if (held && (iocb->ki_flags & IOCB_NOWAIT)) {' "$W/nowait" &&
    grep -q 'if (!file_start_write_trylock(real_file)) return -EAGAIN;' "$W/nowait" &&
    ok "driver: a NOWAIT write through a redirected file never waits for a frozen backing filesystem" || bad "driver: a NOWAIT write through a redirected file waits for a frozen backing filesystem"
# a shared writable mapping of a redirected file dirtied the backing page cache through generic_file_vm_ops, never
# through the backing filesystem's page_mkwrite: ext4 drops pages without buffers at writeback, f2fs pages without a
# block. Both mmap hooks refuse PROT_WRITE on a shared mapping and drop VM_MAYWRITE so mprotect cannot add it; the
# vma keeps the virtual file, so the backing path never shows in /proc maps (static check)
awk '/^static int nm_mmap\(/,/^}$/' "$K_SRC" > "$W/mmap" && grep -q 'if (vma->vm_flags & VM_WRITE) return -EACCES;' "$W/mmap" &&
    grep -q 'vm_flags_clear(vma, VM_MAYWRITE);' "$W/mmap" && grep -q 'vma->vm_flags &= ~VM_MAYWRITE;' "$W/mmap" &&
    awk '/^static int nm_mmap_prepare\(/,/^}$/' "$K_SRC" > "$W/mmapp" && grep -q 'if (desc->vm_flags & VM_WRITE) return -EACCES;' "$W/mmapp" &&
    grep -q 'desc->vm_flags &= ~VM_MAYWRITE;' "$W/mmapp" && ! cat "$K_SRC" "$R"/kernel/src/*.h | grep -q 'vma_set_file\|vm_file =' &&
    ok "driver: a shared mapping of a redirected file is read-only and keeps the virtual file" || bad "driver: a shared mapping of a redirected file can be written past the backing filesystem's page_mkwrite"
# a rename between a virtual dir and its own backing on one mount deadlocks in the backing lookup (lock_rename holds
# both): ADD_RULE refuses a directory rule whose backing is on the superblock of the nearest existing ancestor of
# its path (where the virtual dir lives) with EXDEV, before any node is touched (static check)
awk '/^static int nm_check_dir_rule_sb\(/,/^}$/' "$K_SRC" > "$W/dirsb" && grep -q 'kern_path(buf, LOOKUP_FOLLOW, &host)' "$W/dirsb" &&
    grep -q 'host.dentry->d_sb == rule->r_path.dentry->d_sb ? -EXDEV : 0' "$W/dirsb" &&
    awk '/^static int nm_add_rule_locked\(/,/^}$/' "$K_SRC" | awk '/err = nm_prepare_rule\(/ { p = NR } /nm_check_dir_rule_sb\(v_path, v_len, &new_rule\)/ { c = NR } /nm_find_node\(/ { f = NR } END { exit !(p && c && f && p < c && c < f) }' &&
    ok "driver: a directory rule backed on the target's own filesystem is refused (EXDEV)" || bad "driver: a directory rule backed on the target's own filesystem is accepted"
# a file rule backed on the target's own filesystem: chmod/truncate of the virtual file locks the virtual inode, then
# the backing inode (nm_setattr), while a rename between the two locks them by address before the hooked rename
# refuses it, so the two can deadlock; ADD_RULE refuses file rules there with EXDEV as it does directory rules
# (only a whiteout, which has no backing, is exempt) (static check)
awk '/^static int nm_check_dir_rule_sb\(/,/^}$/' "$K_SRC" > "$W/filesb" && grep -q 'if (!rule->r_path.dentry) return 0;' "$W/filesb" &&
    ! grep -q 'NM_FLAG_IS_DIR' "$W/filesb" && grep -q 'nm: a rule was refused: its backing is on the same filesystem as its target' "$R/userspace/src/nm.h" &&
    ok "driver: a file rule backed on the target's own filesystem is refused (EXDEV)" || bad "driver: a file rule backed on the target's own filesystem is accepted (setattr/rename lock inversion)"
# a virtual directory lists its backing directory under that directory's lock, the lock iterate_dir() takes
# for a real directory: shared for iterate_shared, exclusive otherwise (static check)
awk '/^static int nm_dir_iterate_dir\(/,/^}$/' "$K_SRC" > "$W/viterate"
grep -q 'inode_lock_shared(r_dir)' "$W/viterate" && grep -q 'inode_unlock_shared(r_dir)' "$W/viterate" &&
    grep -q 'inode_lock(r_dir)' "$W/viterate" && grep -q 'inode_unlock(r_dir)' "$W/viterate" &&
    ok "driver: a virtual directory lists its backing under the backing's lock" || bad "driver: a virtual directory lists its backing without the backing's lock"
# the rule-name hash salt is set before the key type takes requests (a rule added before it would hash with salt 0
# and never be found again), with get_random_bytes: get_random_u64 is not in android13-5.10's GKI symbol list (static check)
awk '/^static int __init nomount_init\(/,/^}$/' "$K_SRC" | awk '/get_random_bytes\(&nm_name_salt, sizeof\(nm_name_salt\)\);/ { s = NR } /register_key_type\(/ { r = NR } END { exit !(s && r && s < r) }' &&
    ! cat "$K_SRC" "$R"/kernel/src/*.h | grep -q 'get_random_u64(' &&
    ok "driver: the name-hash salt is set before the driver takes requests, from a symbol every KMI lists" || bad "driver: the name-hash salt is set after the driver takes requests, or from get_random_u64"
# unloading the driver never crashes the device: a failed re-add of the module's sysfs node at exit is logged, not a
# panic (static check)
awk '/^static void __exit nomount_exit\(/,/^}$/' "$K_SRC" > "$W/exit" && grep -q 'kobject_add(' "$W/exit" && ! grep -q 'panic(' "$W/exit" &&
    ok "driver: a failed sysfs re-add at unload is logged, the device does not panic" || bad "driver: unload panics when the module's sysfs node cannot be added back"

# --- nm with the three zig command lines of build() in .forgejo/module-ci.conf
if have zig; then
    export ZIG_GLOBAL_CACHE_DIR="${TMPDIR:-$W}/nm-zig-cache" ZIG_LOCAL_CACHE_DIR="${TMPDIR:-$W}/nm-zig-cache"
    mkdir -p "$W/bin"
    awk '{ if (sub(/\\$/, "")) { buf = buf $0; next } print buf $0; buf = "" }' "$R/.forgejo/module-ci.conf" |
        grep 'zig cc ' | sed -e 's/^[[:space:]]*//' -e 's/) >&2$//' -e "s|-o \.\./\.\./bin/|-o $W/bin/|" > "$W/zig-lines"
    if [ "$(wc -l < "$W/zig-lines")" -eq 3 ]; then ok "build() has 3 zig cc lines"; else bad "build() zig cc lines: $(wc -l < "$W/zig-lines")"; fi
    while IFS= read -r line; do
        out=${line##*-o "$W"/bin/}
        check "zig cc $out" sh -c 'cd "$1" && eval "$2"' sh "$R/userspace/src" "$line"
    done < "$W/zig-lines"
    if [ "$(uname -m)" = x86_64 ] && [ -x "$W/bin/nm-x86_64" ]; then
        "$W/bin/nm-x86_64" > "$W/usage" 2>&1
        if grep -q 'NoMount CLI' "$W/usage"; then ok "nm-x86_64 runs (usage)"; else bad "nm-x86_64 usage"; fi
        # two holders of one lock file: the second gets "busy" (1) while the first holds it, the lock after it is gone
        lk="$W/lockfile"; : > "$lk"
        ( exec 9>>"$lk"; "$W/bin/nm-x86_64" --try-lock <&9 && : > "$W/held"; i=0
          while [ ! -e "$W/release" ] && [ "$i" -lt 300 ]; do sleep 0.1; i=$((i + 1)); done ) & holder=$!
        i=0; while [ ! -e "$W/held" ] && [ "$i" -lt 300 ]; do sleep 0.1; i=$((i + 1)); done
        "$W/bin/nm-x86_64" --try-lock < "$lk"; busy=$?
        : > "$W/release"; wait "$holder"
        "$W/bin/nm-x86_64" --try-lock < "$lk"; free=$?
        [ -e "$W/held" ] && [ "$busy" -eq 1 ] && [ "$free" -eq 0 ] && ok "nm --try-lock: second holder busy, lock free after the first exits" ||
            bad "nm --try-lock two holders (held=$([ -e "$W/held" ] && echo y) busy=$busy free=$free)"
    else
        skp "nm-x86_64 usage and nm --try-lock (not an x86_64 host)"
    fi
else
    skp "zig cc nm (zig missing)"
fi

# --- module scripts in a fake module root: bin/nm and lkm/lkmloader are stubs, PATH stubs for the rest
M="$W/mod"; D="$W/data"; S="$W/stubs"; L="$W/nm.log"
mkdir -p "$M/bin" "$M/lkm" "$S"
cp "$R"/module/*.sh "$R/module/module.prop" "$M/"
cat > "$M/bin/nm" <<'EOF'
#!/bin/sh
echo "$*" >> "$NM_STUB_LOG"
case $1 in --try-lock) [ -n "${NM_STUB_LOCK_BUSY:-}" ] && exit 1; exit 0 ;; esac
case $1 in version) [ -n "${NM_STUB_NO_DRIVER:-}" ] && [ ! -e "$NM_STUB_LOG.loaded" ] && exit 1; [ -n "${NM_STUB_OLD_PROTO:-}" ] && exit 1; echo "${NM_STUB_VER:-23}"; exit 0 ;; esac
# as nm: a uid it cannot parse fails the whole call, before any uid reaches the driver
case " $* " in *" ${NM_STUB_BAD_UID:-none} "*) exit 1 ;; esac
exit "${NM_STUB_RC:-0}"
EOF
printf '#!/bin/sh\necho "lkmloader $*" >> "$NM_STUB_LOG"\n[ -n "${LKM_RACE:-}" ] && { touch "$NM_STUB_LOG.loaded"; echo "lkmloader: File exists"; }\nexit 1\n' > "$M/lkm/lkmloader"
printf '#!/bin/sh\necho "rmmod $*" >> "$NM_STUB_LOG"\nrm -f "$NM_STUB_LOG.loaded"\n' > "$S/rmmod"
printf '#!/bin/sh\necho "log $*" >> "$NM_STUB_LOG"\n' > "$S/log"
chmod +x "$M/bin/nm" "$M/lkm/lkmloader" "$S"/*
export NM_STUB_LOG="$L" NOMOUNT_DATA="$D" PATH="$S:$PATH"
reset_state() { rm -rf "$D" "$L" "$L.loaded" "$W/modules"; mkdir -p "$D"; : > "$L"; cp "$R/module/module.prop" "$M/module.prop"; unset NM_STUB_NO_DRIVER NM_STUB_RC NM_STUB_BAD_UID NM_STUB_VER; }
run_script() { sh "$M/$1" > "$W/script.out" 2>&1; }

reset_state
run_script post-fs-data.sh; rc=$?
if [ "$rc" -eq 0 ] && [ "$(cat "$D/.booting")" = "$(cat /proc/sys/kernel/random/boot_id)" ] && [ ! -e "$D/disable" ] &&
   grep -qx version "$L"; then ok "post-fs-data.sh: driver present, semaphore holds boot_id"
else bad "post-fs-data.sh driver present (rc=$rc)"; cat "$W/script.out" "$L"; fi

reset_state; export NM_STUB_NO_DRIVER=1
run_script post-fs-data.sh; rc=$?
if [ "$rc" -eq 1 ] && [ ! -e "$D/disable" ] && [ ! -e "$D/.booting" ] && grep -q 'Kernel not patched' "$M/module.prop" &&
   grep -q "lkmloader $M/lkm/nomount.ko" "$L"; then ok "post-fs-data.sh: no driver stops this boot, sets no safe mode flag"
else bad "post-fs-data.sh no driver (rc=$rc)"; cat "$W/script.out" "$L"; fi

# a boot without the driver (another kernel) and then a boot with it: the second boot injects the enabled modules
reset_state; export NOMOUNT_MODULES_DIR="$W/modules" NM_STUB_NO_DRIVER=1; mkdir -p "$W/modules/alpha"
run_script post-fs-data.sh; run_script metamount.sh; rc1=$?
unset NM_STUB_NO_DRIVER; : > "$L"
run_script post-fs-data.sh; run_script metamount.sh; rc2=$?
if [ "$rc1" -eq 1 ] && [ "$rc2" -eq 0 ] && [ "$(grep '^module' "$L")" = "module load $W/modules/alpha" ] && [ ! -e "$D/disable" ] &&
   grep -q '^description=A kernel-level VFS' "$M/module.prop"; then ok "post-fs-data.sh + metamount.sh: a boot without the driver does not block the next boot's injection"
else bad "boot without driver, then with it (rc1=$rc1 rc2=$rc2)"; cat "$W/script.out" "$L"; fi
unset NOMOUNT_MODULES_DIR

reset_state; echo other-boot > "$D/.booting"
run_script post-fs-data.sh; rc=$?
if [ "$rc" -eq 1 ] && [ -e "$D/disable" ] && grep -q 'Bootloop Prevented' "$M/module.prop"; then ok "post-fs-data.sh: unfinished previous boot disables the module"
else bad "post-fs-data.sh bootloop (rc=$rc)"; cat "$W/script.out"; fi

reset_state; export NOMOUNT_MODULES_DIR="$W/modules"
for m in nomount alpha beta gamma delta; do mkdir -p "$W/modules/$m"; done
touch "$W/modules/beta/disable" "$W/modules/gamma/skip_mount" "$W/modules/delta/remove"
sed -i 's/^description=.*/description=[old status] x/' "$M/module.prop"
echo alpha > "$D/.skipped_modules"
run_script metamount.sh; rc=$?
if [ "$(cat "$D/.skipped_modules")" = "$(printf 'beta\ndelta\ngamma')" ]; then ok "metamount.sh: writes down the modules it leaves out, the list of the boot before is gone"
else bad "metamount.sh, the modules it leaves out: $(tr '\n' ' ' < "$D/.skipped_modules")"; fi
if [ "$rc" -eq 0 ] && [ "$(grep '^module' "$L")" = "module load $W/modules/alpha" ] &&
   grep -q '^description=A kernel-level VFS' "$M/module.prop"; then ok "metamount.sh: loads enabled modules only, resets description"
else bad "metamount.sh (rc=$rc)"; cat "$W/script.out" "$L"; fi

reset_state; export NM_STUB_RC=1
for m in alpha beta; do mkdir -p "$W/modules/$m"; done
run_script metamount.sh; rc=$?
if [ "$rc" -eq 1 ] && [ "$(grep -c '^module load' "$L")" -eq 2 ]; then ok "metamount.sh: load failure keeps going, exits 1"
else bad "metamount.sh load failure (rc=$rc)"; cat "$W/script.out" "$L"; fi

reset_state; echo some-boot > "$D/.booting"; touch "$D/dump_rules"
run_script boot-completed.sh; rc=$?
if [ "$rc" -eq 0 ] && [ ! -e "$D/.booting" ] &&
   grep -qx 'rule list' "$L" && grep -q '^log .*rules dump end' "$L"; then ok "boot-completed.sh: clears semaphore, dumps rules when flagged"
else bad "boot-completed.sh (rc=$rc)"; cat "$W/script.out" "$L"; fi

# service.sh re-applies the exclusions in the shape the WebUI writes (compact JSON, uid strings) and the isolated flag
reset_state
printf '%s' '[{"uid":"10123","label":"a \"uid\":\"5\" b","pkg":"p.a"},{"uid":"10456","label":"B","pkg":"p.b"}]' > "$D/.exclusion_list.json"
touch "$D/.block_isolated_uids"
run_script service.sh; rc=$?
if [ "$rc" -eq 0 ] && [ "$(grep '^uid' "$L")" = "$(printf 'uid add 10123 10456\nuid block_isolated on')" ]; then ok "service.sh: re-applies excluded UIDs and isolated blocking"
else bad "service.sh (rc=$rc)"; cat "$W/script.out" "$L"; fi
# in Safe Mode no rule, not nothing: a driver that is built into the kernel gets the exclusions there too, or an app that is excluded
# sees the files of a module that is loaded once Safe Mode is off again, without a reboot (the rows on Safe Mode further down)
reset_state; echo '[{"uid":"10123"}]' > "$D/.exclusion_list.json"; touch "$D/.block_isolated_uids" "$D/disable"
run_script service.sh; rc=$?
if [ "$rc" -eq 0 ] && ! grep -qE '^(rule (add|del|clear)|module (load|unload)|clear|lkmloader|rmmod)' "$L" && [ -e "$D/disable" ]; then ok "service.sh: in Safe Mode no rule is sent and no driver is loaded"
else bad "service.sh in Safe Mode (rc=$rc)"; cat "$W/script.out" "$L"; fi
# a failing nm call is logged and the next one still runs; the script ends with the last call's status
reset_state; echo '[{"uid":"10123"}]' > "$D/.exclusion_list.json"; touch "$D/.block_isolated_uids"; export NM_STUB_RC=1
run_script service.sh; rc=$?
if [ "$rc" -eq 1 ] && [ "$(grep '^uid' "$L")" = "$(printf 'uid add 10123\nuid block_isolated on')" ]; then ok "service.sh: a failing nm call does not stop the next one"
else bad "service.sh failing nm (rc=$rc)"; cat "$W/script.out" "$L"; fi
# one saved uid nm refuses fails the one-call re-apply of the list: each uid is then applied on its own, so the
# others still reach the driver
reset_state; printf '%s' '[{"uid":"10123"},{"uid":"99999999999"},{"uid":"10456"}]' > "$D/.exclusion_list.json"
export NM_STUB_BAD_UID=99999999999
run_script service.sh
if [ "$(grep '^uid' "$L")" = "$(printf 'uid add 10123 99999999999 10456\nuid add 10123\nuid add 99999999999\nuid add 10456')" ]; then
    ok "service.sh: one uid nm refuses does not drop the other saved exclusions"
else bad "service.sh with a uid nm refuses"; cat "$W/script.out" "$L"; fi

# an app that is installed again has another uid: service.sh takes the one Android has for the package now
# (packages.list: name, uid without the user) and saves it, so the page shows and removes the right one
ex_run() { # packages, saved list, uid calls, saved list after it
    reset_state; printf '%s' "$2" > "$D/.exclusion_list.json"
    if [ -n "$1" ]; then printf "$1" > "$W/packages.list"; else rm -f "$W/packages.list"; fi
    PACKAGES_LIST="$W/packages.list" $ex_sh "$M/service.sh" > "$W/script.out" 2>&1
    ex_uid=$(grep '^uid' "$L"); ex_list=$(cat "$D/.exclusion_list.json"); ex_rest=$(find "$D" -name '.exclusion_list.json?*')
    [ "$ex_uid" = "$(printf "$3")" ] && [ "$ex_list" = "$4" ] && [ -z "$ex_rest" ] ||
        ex_bad="$ex_bad [$at: sent '$ex_uid', saved '$ex_list' $ex_rest]"
}
ex_end() { if [ -z "$ex_bad" ]; then ok "$1"; else bad "$1:$ex_bad"; fi; ex_bad=; }
ex_bad=
# the phone runs it in the BusyBox of the root manager, awk and all: there as well when this machine has one
for ex_sh in sh "env ASH_STANDALONE=1 busybox ash"; do
[ "$ex_sh" = sh ] || have busybox || { skp "service.sh: new uids in BusyBox (busybox missing)"; continue; }
ex_in=; [ "$ex_sh" = sh ] || ex_in=' (BusyBox)'
ex_pk='p.bank 10301 0 /data/user/0/p.bank default 3003 0 1 1 @null\np.game 10234 0 /data/user/0/p.game default none 0 1 1 @null\n'
at='one app'; ex_run "$ex_pk" '[{"uid":"10234","label":"Bank","pkg":"p.bank"}]' 'uid del 10234\nuid add 10301' '[{"uid":"10301","label":"Bank","pkg":"p.bank"}]'
at='second user'; ex_run "$ex_pk" '[{"uid":"1010234","label":"Bank","pkg":"p.bank"}]' 'uid del 1010234\nuid add 1010301' '[{"uid":"1010301","label":"Bank","pkg":"p.bank"}]'
at='the new owner of the old uid is excluded too'; ex_run "$ex_pk" '[{"uid":"10234","label":"Bank","pkg":"p.bank"},{"uid":"10234","label":"Game","pkg":"p.game"}]' \
    'uid add 10301 10234' '[{"uid":"10301","label":"Bank","pkg":"p.bank"},{"uid":"10234","label":"Game","pkg":"p.game"}]'
at='excluded again by hand meanwhile'; ex_run "$ex_pk" '[{"uid":"10234","label":"Bank","pkg":"p.bank"},{"uid":"10301","label":"Bank","pkg":"p.bank"}]' \
    'uid del 10234\nuid add 10301' '[{"uid":"10301","label":"Bank","pkg":"p.bank"},{"uid":"10301","label":"Bank","pkg":"p.bank"}]'
ex_end "service.sh: an excluded app that was installed again is excluded under its new uid, and saved with it$ex_in"
ex_l='[{"uid":"10234","label":"a \"uid\":\"5\"},{\"uid\":\"6\" & \\ \u0001 b","pkg":"p.bank"},{"uid":"10400","label":"Бг","pkg":"p.x"}]'
at='label'; ex_run "$ex_pk" "$ex_l" 'uid del 10234\nuid add 10301 10400' "$(printf '%s' "$ex_l" | sed 's/10234/10301/')"
for ex_n in '},{' 'x\"},{' '\"},{\"uid\":\"7\",\"label\":\"' '\\'; do
    ex_l='[{"uid":"10234","label":"'$ex_n'","pkg":"p.bank"},{"uid":"10234","label":"'$ex_n'","pkg":"p.bank"},{"uid":"10400","label":"x","pkg":"p.x"}]'
    at="label $ex_n"; ex_run "$ex_pk" "$ex_l" 'uid del 10234\nuid add 10301 10400' "$(printf '%s' "$ex_l" | sed 's/10234/10301/g')"
done
ex_end "service.sh: a new uid leaves the names in the saved list as they are$ex_in"
ex_l='[{"uid":"10234","label":"Bank","pkg":"p.bank"}]'
at='no packages.list'; ex_run '' "$ex_l" 'uid add 10234' "$ex_l"
at='app not installed'; ex_run 'p.bank2 10301 0 /d\nxp.bank 10302 0 /d\n' "$ex_l" 'uid add 10234' "$ex_l"
at='same uid'; ex_run 'p.bank 10234 0 /d\n' "$ex_l" 'uid add 10234' "$ex_l"
at='no uid in the line'; ex_run 'p.bank\np.bank x 0\n' "$ex_l" 'uid add 10234' "$ex_l"
at='typed by hand'; ex_l='[{"uid":"10234","label":"UID: 10234","pkg":"System/Manual"}]'; ex_run "$ex_pk" "$ex_l" 'uid add 10234' "$ex_l"
at='another shape'; ex_l='[ {"pkg": "p.bank", "uid":"10234"} ]'; ex_run "$ex_pk" "$ex_l" 'uid add 10234' "$ex_l"
ex_end "service.sh: a saved exclusion stays as it is when Android names no other uid for the app$ex_in"
done
# a power cut after the rename must not leave the new list empty: its text is on the disk before
reset_state; printf '%s' '[{"uid":"10234","label":"Bank","pkg":"p.bank"}]' > "$D/.exclusion_list.json"; printf "$ex_pk" > "$W/packages.list"
printf '#!/bin/sh\necho "sync $(cat "%s"/.exclusion_list.json.tmp* 2>&1)" >> "%s"\n' "$D" "$W/order" > "$S/sync"
printf '#!/bin/sh\necho mv >> "%s"\nPATH="%s" exec mv "$@"\n' "$W/order" "${PATH#"$S:"}" > "$S/mv"; chmod +x "$S/sync" "$S/mv"; : > "$W/order"
PACKAGES_LIST="$W/packages.list" run_script service.sh; rm -f "$S/sync" "$S/mv"
if [ "$(cat "$W/order")" = "$(printf '%s\nmv' 'sync [{"uid":"10301","label":"Bank","pkg":"p.bank"}]')" ]; then ok "service.sh: the list with a new uid is on the disk before it replaces the old one"
else bad "service.sh writes the list without a sync"; cat "$W/order"; fi
reset_state; echo keep > "$D/.exclusion_list.json"; : > "$D/.exclusion_list.json.tmp77"; run_script boot-completed.sh
if [ "$(cat "$D/.exclusion_list.json")" = keep ] && [ ! -e "$D/.exclusion_list.json.tmp77" ]; then ok "boot-completed.sh: clears a new list that service.sh could not finish"
else bad "boot-completed.sh leaves .exclusion_list.json.tmp77"; ls -A "$D"; fi
# the list cannot be written: the new uid is sent all the same, the saved list stays whole
reset_state; printf '%s' '[{"uid":"10234","label":"Bank","pkg":"p.bank"}]' > "$D/.exclusion_list.json"; printf "$ex_pk" > "$W/packages.list"
printf '#!/bin/sh\nexit 1\n' > "$S/mv"; chmod +x "$S/mv"; PACKAGES_LIST="$W/packages.list" run_script service.sh; rm -f "$S/mv"
if [ "$(grep '^uid' "$L")" = "$(printf 'uid del 10234\nuid add 10301')" ] && [ "$(ls -A "$D")" = .exclusion_list.json ] &&
   [ "$(cat "$D/.exclusion_list.json")" = '[{"uid":"10234","label":"Bank","pkg":"p.bank"}]' ]; then ok "service.sh: a new uid is excluded also when it cannot be saved"
else bad "service.sh with a list that cannot be written"; cat "$W/script.out" "$L"; ls -A "$D"; fi

# what service.sh says of the saved exclusions: a list that a power cut left empty, full of zero bytes or without a whole entry
# is an error in the kernel log, else nothing is. $X is the module with a file for /dev/kmsg; the kernel refuses a longer write
# there than 976 bytes (devkmsg_write in 5.10: 1024 less the prefix of 48), then the line is lost
X="$W/exmod"; cp -R "$M" "$X"
for f in service common; do sed "s|>>* */dev/kmsg|>> \"$W/ex.kmsg\"|" "$M/$f.sh" > "$X/$f.sh"; done
xl_boot() { : > "$L"; : > "$W/ex.kmsg"; LC_ALL=C PACKAGES_LIST="$W/packages.list" $ex_sh "$X/service.sh" > "$W/script.out" 2>&1; xl_sent=$(grep '^uid' "$L" | tr '\n' ' '); }
xl_list() { reset_state; rm -f "$W/packages.list"; printf "$1" > "$D/.exclusion_list.json"; } # the text is a format: \0 is a zero byte
xl_said() { LC_ALL=C awk '/^<3>nomount: ./ && length($0) < 976 { n = 1 } END { exit !n }' "$W/ex.kmsg"; }
xl_is() { # what is sent, then "silent" when nothing may be in the log
    [ "$xl_sent" = "$1" ] && { [ "${2:-}" != silent ] || [ ! -s "$W/ex.kmsg" ]; } || ex_bad="$ex_bad [$at: sent '$(printf %s "$xl_sent" | cut -c 1-80)', log '$(cut -c 1-120 "$W/ex.kmsg")']"
}
xl_a='[{"uid":"10123","label":"A ] \320\221","pkg":"p.a"}'; xl_b="$xl_a"',{"uid":"10456","label":"B","pkg":"p.b"}'
xl_zero=$(printf '%060d' 0 | sed 's/0/\\0/g'); xl_long=$(printf '%05000d' 0)
for ex_sh in sh "env ASH_STANDALONE=1 busybox ash" mksh; do
case $ex_sh in *busybox*) xl_t=busybox ex_in=' (BusyBox)' ;; mksh) xl_t=mksh ex_in=' (mksh)' ;; *) xl_t=sh ex_in= ;; esac
have "$xl_t" || { skp "service.sh: what it says of the saved exclusions in $xl_t ($xl_t missing)"; continue; }
for xl in "empty|" "zero bytes|$xl_zero" "a page of zero bytes|$xl_zero$xl_zero$xl_zero$xl_zero$xl_zero" 'the first byte|[' 'cut off in the first uid|[{"uid":"101' "other text|$xl_long"; do
    at=${xl%%|*}
    for xl_p in '' "$ex_pk"; do
        xl_list "${xl#*|}"; [ -z "$xl_p" ] || printf "$xl_p" > "$W/packages.list"
        xl_boot; xl_said || ex_bad="$ex_bad [$at${xl_p:+, packages.list there}: log '$(cut -c 1-120 "$W/ex.kmsg")']"
    done
done
ex_end "service.sh: saved exclusions that are no list are an error in the kernel log$ex_in"
for xl in "empty|" "zero bytes|$xl_zero" 'cut off in the first uid|[{"uid":"101' "other text|$xl_long"; do
    at=${xl%%|*}; xl_list "${xl#*|}"; touch "$D/.block_isolated_uids"; xl_boot; xl_is 'uid block_isolated on '
done
ex_end "service.sh: saved exclusions that are no list: no uid is sent, the isolated switch is$ex_in"
# the driver answers here: in Safe Mode it gets what it gets without
for xl in "empty|" "zero bytes|$xl_zero" 'cut off in the first uid|[{"uid":"101' "other text|$xl_long"; do
    at="${xl%%|*}, Safe Mode"; xl_list "${xl#*|}"; touch "$D/.block_isolated_uids" "$D/disable"; xl_boot
    # a question to the driver is none of it
    xl_sent=$(grep -E '^uid (add|del|clear|block_isolated o)' "$L" | tr '\n' ' '); xl_is 'uid block_isolated on '
done
ex_end "service.sh: saved exclusions that are no list, in Safe Mode: no uid is sent, the isolated switch is$ex_in"
# at every boot, not only at the first one, and the file stays: the page can still read a list of another shape
for xl in "empty|" 'the first byte|[' 'cut off in the first uid|[{"uid":"101' 'another shape|[ { "uid": "10123", "label": "Bank", "pkg": "p.bank" } ]'; do
    xl_list "${xl#*|}"; cp "$D/.exclusion_list.json" "$W/ex.before"
    for n in 1 2; do
        at="${xl%%|*}, boot $n"; xl_boot
        [ -n "$xl_sent" ] || xl_said || ex_bad="$ex_bad [$at: no uid is sent, log '$(cut -c 1-120 "$W/ex.kmsg")']"
        cmp -s "$D/.exclusion_list.json" "$W/ex.before" || ex_bad="$ex_bad [$at: the file is '$(cut -c 1-80 "$D/.exclusion_list.json" 2>&1)']"
    done
done
ex_end "service.sh: saved exclusions that are no list are an error at the second boot too, and the file stays as it is$ex_in"
at='[]'; xl_list '[]'; xl_boot; xl_is '' silent
at='[] and a newline'; xl_list '[]\n'; xl_boot; xl_is '' silent
at='[] with packages.list'; xl_list '[]'; printf "$ex_pk" > "$W/packages.list"; xl_boot; xl_is '' silent
at='no file'; reset_state; xl_boot; xl_is '' silent
ex_end "service.sh: a list without entries and no list at all are no error$ex_in"
at='two entries'; xl_list "$xl_b]"; xl_boot; xl_is 'uid add 10123 10456 ' silent
at='one entry and a newline'; xl_list '[{"uid":"10123"}]\n'; xl_boot; xl_is 'uid add 10123 ' silent
at='names'; xl_list '[{"uid":"10123","label":"[]","pkg":"p.a"},{"uid":"10456","label":"\\"}]","pkg":"p.b"},{"uid":"10789","label":"[{ \\\\ 銀行 بنك 🏦","pkg":"p.c"}]'
xl_boot; xl_is 'uid add 10123 10456 10789 ' silent
at='new uid'; xl_list '[{"uid":"10234","label":"[","pkg":"p.bank"}]'; printf "$ex_pk" > "$W/packages.list"; xl_boot; xl_is 'uid del 10234 uid add 10301 ' silent
at='400 entries'; reset_state; awk 'BEGIN { for (i = 0; i < 400; i++) printf "%s{\"uid\":\"%d\",\"label\":\"App %d\",\"pkg\":\"p.app%d\"}", (i ? "," : "["), 10100 + i, i, i; printf "]" }' > "$D/.exclusion_list.json"
xl_boot; xl_is "uid add $(awk 'BEGIN { for (i = 0; i < 400; i++) printf "%d ", 10100 + i }')" silent
ex_end "service.sh: a whole list is no error, whatever the names in it are$ex_in"
# a uid that is cut off can be that of another app: it is not sent
for xl in 'before the quote that ends the first uid|[{"uid":"10123|' 'after it|[{"uid":"10123"|10123 ' "in a name, inside a letter|${xl_a%\\221*}|10123 " "between two entries|$xl_a,|10123 " \
    "before the quote that ends the second uid|$xl_a,{\"uid\":\"10456|10123 " "after it|$xl_a,{\"uid\":\"10456\"|10123 10456 " "zero bytes from the second uid on|$xl_a,{\"uid\":\"10456$xl_zero|10123 " \
    "before the last brace|${xl_b%?}|10123 10456 " "before the last bracket|$xl_b|10123 10456 "; do
    at="cut off ${xl%%|*}"; xl=${xl#*|}; xl_list "${xl%|*}"; xl=${xl##*|}
    xl_boot; xl_is "${xl:+uid add $xl}"
done
at='cut off, new uid'; xl_list '[{"uid":"10234","label":"Bank","pkg":"p.bank"},{"uid":"104'; printf "$ex_pk" > "$W/packages.list"
xl_boot; xl_is 'uid del 10234 uid add 10301 '; at="$at, next boot"; xl_boot; xl_is 'uid add 10301 '
ex_end "service.sh: a list whose end is cut off keeps every entry it has$ex_in"
done

# file locks (nm --try-lock on fd 9): a free lock is taken, a held one is polled until the timeout
reset_state
MODDIR=$M sh -c '. "$MODDIR/common.sh"; _lock_acquire "$NOMOUNT_DATA/.boot.flock" 5' > "$W/script.out" 2>&1; rc=$?
if [ "$rc" -eq 0 ] && [ "$(grep -c -- '^--try-lock' "$L")" -eq 1 ] && [ -f "$D/.boot.flock" ]; then ok "_lock_acquire: free lock taken at once"
else bad "_lock_acquire free lock (rc=$rc)"; cat "$W/script.out" "$L"; fi
reset_state
NM_STUB_LOCK_BUSY=1 MODDIR=$M sh -c '. "$MODDIR/common.sh"; _lock_acquire "$NOMOUNT_DATA/.boot.flock" 2' > "$W/script.out" 2>&1; rc=$?
if [ "$rc" -eq 1 ] && [ "$(grep -c -- '^--try-lock' "$L")" -eq 2 ]; then ok "_lock_acquire: held lock polled until the timeout"
else bad "_lock_acquire held lock (rc=$rc, $(grep -c -- '^--try-lock' "$L") polls)"; cat "$W/script.out"; fi
# an nm older than --try-lock (customize.sh can install the previous module's nm) answers it with its usage, exit 1:
# boot must neither wait out the lock timeout nor fail
reset_state; cp "$M/bin/nm" "$W/nm.new"
printf '#!/bin/sh\necho "$*" >> "$NM_STUB_LOG"\ncase $1 in --try-lock) echo "NoMount CLI (nm) - Usage Guide:"; exit 1 ;; version) echo 23 ;; esac\nexit 0\n' > "$M/bin/nm"
run_script post-fs-data.sh; rc=$?
cp "$W/nm.new" "$M/bin/nm"
if [ "$rc" -eq 0 ] && [ ! -e "$D/disable" ] && [ "$(grep -c -- '^--try-lock' "$L")" -le 2 ]; then ok "post-fs-data.sh: an nm without --try-lock does not block boot"
else bad "post-fs-data.sh with an nm without --try-lock (rc=$rc, $(grep -c -- '^--try-lock' "$L") polls)"; cat "$W/script.out"; fi
# an install upgraded from the mkdir-lock version keeps its old lock dirs (other names): boot is not affected
reset_state; mkdir "$D/.boot.lock" "$D/.lkm.lock" "$D/.inject.lock"
run_script post-fs-data.sh; rc=$?
if [ "$rc" -eq 0 ] && [ ! -e "$D/disable" ]; then ok "post-fs-data.sh: leftover mkdir-lock dirs of the previous version do not block boot"
else bad "post-fs-data.sh with leftover lock dirs (rc=$rc)"; cat "$W/script.out"; fi

# --- KernelSU's soft restart (ksud soft-reboot) with the real scripts, the real nm and a fake driver that stays loaded: Android
# starts again on the same kernel. The order is ksud's: emulated-soft-reboot.d and emulated-soft-reboot.sh (NoMount's first, then
# those of the enabled modules, together up to 5 seconds), Android stops, post-fs-data.d, updated modules moved into place,
# modules marked for removal deleted, post-fs-data.sh, metamount.sh, Android starts, service.sh, boot-completed.sh. A stage
# whose script is not there is passed over. The modules inject into etc, a folder every host has.
SCC=$(command -v cc || command -v gcc || command -v clang || true)
KS="$W/ksu"; KM="$KS/modules"; KD="$W/ksu-driver"; KNM="$W/ksu-nm"
if [ -n "$SCC" ] && [ -d /etc ] && "$SCC" -std=gnu11 -w -Dsyscall=nm_test_syscall -Dmain=nm_main -DNM_DEFAULT_TARGETS='"etc"' -c "$R/userspace/src/nm.c" -o "$W/ksu-nm.o" 2> "$W/ksu-cc.out" &&
   "$SCC" -std=gnu11 -w "$R/tests/nm_fake_driver.c" "$W/ksu-nm.o" -o "$KNM" 2>> "$W/ksu-cc.out"; then
    kto=; have timeout && kto="timeout 30"
    ks_nm() { NM_FAKE_STATE="$KD" "$KNM" "$@"; }
    # a script as ksud runs it: from its own folder, with NoMount's nm on PATH (first here: a PC may have another nm)
    ks_run() { (cd "${1%/*}" && KSU=true KSU_MODULE=nomount NM_FAKE_STATE="$KD" NOMOUNT_MODULES_DIR="$KM" MODULE_DIR="$KM" PATH="$KS/bin:$PATH" $kto ${ks_sh:-sh} "$1") >> "$W/script.out" 2>&1; }
    ks_common() { for s in "$KS/$1.d"/*; do [ ! -f "$s" ] || ks_run "$s"; done; }
    # KRC is the exit status of NoMount's own script, 0 when there is none
    ks_scripts() {
        KRC=0; [ ! -f "$KM/nomount/$1" ] || { ks_run "$KM/nomount/$1"; KRC=$?; }
        for s in "$KM"/*; do
            case $s in */nomount) continue ;; esac
            [ ! -f "$s/$1" ] || [ -e "$s/disable" ] || [ -e "$s/remove" ] || ks_run "$s/$1"
        done
    }
    ks_soft_stage() { ks_common emulated-soft-reboot; ks_scripts emulated-soft-reboot.sh; }
    ks_modules() {
        for m in "$KS/modules_update"/*; do
            [ -d "$m" ] || continue
            t="$KM/${m##*/}"; off=; [ ! -e "$t/disable" ] || off=1
            rm -rf "$t"; mv "$m" "$t"; [ -z "$off" ] || : > "$t/disable"
        done
        for m in "$KM"/*; do [ ! -e "$m/remove" ] || rm -rf "$m"; done
    }
    ks_mount() { ks_common post-fs-data; ks_modules; ks_scripts post-fs-data.sh; ks_run "$KM/nomount/metamount.sh"; }
    ks_android() { ks_common service; ks_scripts service.sh; ks_scripts boot-completed.sh; }
    ks_boot() { ks_mount; ks_android; }
    ks_soft() { ks_soft_stage; ks_mount; ks_android; }
    ks_module() { mkdir -p "$1/etc"; echo "id=${1##*/}" > "$1/module.prop"; }
    # what a uid finds at a path: stock (no rule, or the uid is excluded), the text of the injected file, hidden
    # (whiteout), or missing (a rule whose file is gone hides the stock file)
    ks_sees() {
        r=$(ks_nm uid list | tr -d ' ,'); [ "$1" -lt 90000 ] || [ "$(ks_nm uid block_isolated)" != 1 ] || { echo stock; return; }
        printf '%s\n' "$r" | grep -qx "$1" && { echo stock; return; }
        ks_nm rule list | grep -qxF "$2 (whiteout)" && { echo hidden; return; }
        r=$(ks_nm rule list | sed -n "s|^$2 -> ||p"); [ -n "$r" ] || { echo stock; return; }
        cat "$r" 2>/dev/null || echo missing
    }
    ks_show() { cat "$W/script.out"; echo "rules:"; ks_nm rule list; echo "uids: $(ks_nm uid list | tr -d ' \n') isolated: $(ks_nm uid block_isolated) data: $(ls -A "$D" | tr '\n' ' ')"; }
    # a new phone: no rules, the modules keep, gone, off and upd, uid 10123 excluded, isolated apps blocked
    ks_new() {
        reset_state; rm -rf "$KS" "$KD"; mkdir -p "$KM" "$KS/modules_update" "$KS/post-fs-data.d" "$KS/bin" "$KD"; : > "$W/script.out"
        cp -R "$M" "$KM/nomount"; cp "$KNM" "$KM/nomount/bin/nm"; cp "$KNM" "$KS/bin/nm"
        for m in keep gone off upd; do ks_module "$KM/$m"; echo "$m" > "$KM/$m/etc/nm-soft-$m"; done
        echo upd > "$KM/upd/etc/nm-soft-dropped"
        printf '%s' '[{"uid":"10123","label":"A","pkg":"p.a"}]' > "$D/.exclusion_list.json"; : > "$D/.block_isolated_uids"
    }
    # row name, what came, what is wanted
    ks_is() { if [ "$2" = "$3" ]; then ok "$1"; else bad "$1: wanted '$3', came '$2'"; ks_show; fi; }
    E=/etc/nm-soft

    # one start, then a soft restart with every pending change
    ks_new; echo 'nm rule add /etc/nm-soft-early "$0"' > "$KS/post-fs-data.d/early.sh"; echo 'nm rule add /etc/nm-soft-late "$0"' > "$KM/keep/post-fs-data.sh"
    echo 'nm rule add /etc/nm-soft-own "${0%/*}/own"' > "$KM/keep/service.sh"; echo own > "$KM/keep/own"
    { echo 'nm rule add /etc/nm-soft-gone-own "${0%/*}/module.prop"'; echo 'nm rule add --whiteout /etc/nm-soft-gone-hides'; } > "$KM/gone/service.sh"
    echo 'nm rule add /etc/nm-soft-once "$0"' > "$KS/post-fs-data.d/once.sh"
    ks_boot
    own() { [ "$(ks_sees 0 $E-early)" = 'nm rule add /etc/nm-soft-early "$0"' ] && [ "$(ks_sees 0 $E-late)" = 'nm rule add /etc/nm-soft-late "$0"' ] && [ "$(ks_sees 0 $E-own)" = own ]; }
    got="$(ks_sees 0 $E-keep) $(ks_sees 0 $E-gone) $(ks_sees 0 $E-off) $(ks_sees 0 $E-upd) $(ks_sees 0 $E-dropped) $(ks_sees 0 $E-gone-own)"
    ks_is "ordinary boot: the files of every enabled module are injected" "$got" "keep gone off upd upd id=gone"
    if own; then ok "ordinary boot: rules set by post-fs-data.d and by a module's own scripts stay"; else bad "ordinary boot: rules set by post-fs-data.d and by a module's own scripts stay"; ks_show; fi
    if [ "$(ks_sees 10123 $E-keep) $(ks_sees 99001 $E-keep) $(ks_sees 10124 $E-keep)" = "stock stock keep" ] && [ ! -e "$D/.booting" ] && [ ! -e "$D/disable" ]; then
        ok "ordinary boot: exclusions and the isolated block are set, the boot marker is gone"
    else bad "ordinary boot: exclusions and the isolated block are set, the boot marker is gone"; ks_show; fi
    ks_is "ordinary boot: a file hidden by a module's own script is hidden, a rule of a second post-fs-data.d script is set" "$(ks_sees 0 $E-gone-hides) $(ks_sees 0 $E-once)" "hidden $(cat "$KS/post-fs-data.d/once.sh")"
    : > "$KM/gone/remove"; : > "$KM/off/disable"; rm -f "$KS/post-fs-data.d/once.sh"
    ks_module "$KS/modules_update/upd"; echo upd2 > "$KS/modules_update/upd/etc/nm-soft-upd"; echo added > "$KS/modules_update/upd/etc/nm-soft-added"
    ks_module "$KS/modules_update/fresh"; echo fresh > "$KS/modules_update/fresh/etc/nm-soft-fresh"
    ks_soft_stage; ks_mount
    hidden="$(ks_sees 10123 $E-keep) $(ks_sees 99001 $E-keep)"; marker=$(cat "$D/.booting" 2>/dev/null)
    ks_android
    ks_is "soft restart: the file of a removed module is stock again" "$(ks_sees 0 $E-gone)" "stock"
    ks_is "soft restart: a rule the service.sh of a removed module had added is gone" "$(ks_sees 0 $E-gone-own)" "stock"
    ks_is "soft restart: a file the service.sh of a removed module had hidden is stock again" "$(ks_sees 0 $E-gone-hides)" "stock"
    ks_is "soft restart: the rule of a post-fs-data.d script that was deleted is gone" "$(ks_sees 0 $E-once)" "stock"
    ks_is "soft restart: a module that was switched off is not active" "$(ks_sees 0 $E-off)" "stock"
    ks_is "soft restart: an updated module shows its new files, a file it no longer has is stock" "$(ks_sees 0 $E-upd) $(ks_sees 0 $E-added) $(ks_sees 0 $E-dropped)" "upd2 added stock"
    ks_is "soft restart: a module that stays and a newly installed one are injected" "$(ks_sees 0 $E-keep) $(ks_sees 0 $E-fresh)" "keep fresh"
    if own; then ok "soft restart: rules set by post-fs-data.d and by a module's own scripts are there again"; else bad "soft restart: rules set by post-fs-data.d and by a module's own scripts are there again"; ks_show; fi
    ks_is "soft restart: an excluded and an isolated app see no injected file before service.sh runs" "$hidden" "stock stock"
    ks_is "soft restart: exclusions and the isolated block are there afterwards" "$(ks_sees 10123 $E-keep) $(ks_sees 99001 $E-keep) $(ks_sees 10124 $E-keep)" "stock stock keep"
    if [ "$marker" = "$(cat /proc/sys/kernel/random/boot_id)" ] && [ ! -e "$D/.booting" ] && [ ! -e "$D/disable" ]; then ok "soft restart: the boot marker holds this boot until Android has started, no Safe Mode"
    else bad "soft restart: the boot marker holds this boot until Android has started, no Safe Mode: '$marker'"; ks_show; fi

    # a second one, with nothing left to change but what happened since the first
    : > "$KM/fresh/skip_mount"; rm -f "$KM/off/disable"; ks_soft
    ks_is "soft restart: a module set to skip mount after an earlier soft restart is not active" "$(ks_sees 0 $E-fresh)" "stock"
    ks_is "soft restart: a module switched on again is injected" "$(ks_sees 0 $E-off)" "off"

    # Safe Mode, switched on while the driver is loaded with rules, and off again
    ks_new; ks_boot; : > "$D/disable"; : > "$L"; ks_soft
    ks_is "soft restart with Safe Mode on: no module is injected" "$(ks_nm rule list)" ""
    if [ -e "$D/disable" ] && [ ! -e "$D/.booting" ]; then ok "soft restart with Safe Mode on: Safe Mode stays on, no boot marker"; else bad "soft restart with Safe Mode on: Safe Mode stays on, no boot marker"; ks_show; fi
    rm -f "$D/disable"; ks_soft
    ks_is "soft restart after Safe Mode is switched off: modules and exclusions are back" "$(ks_sees 0 $E-keep) $(ks_sees 0 $E-gone) $(ks_sees 10123 $E-keep)" "keep gone stock"

    # an ordinary boot in Safe Mode with a driver built into the kernel: NoMount injects nothing and leaves alone what others set
    ks_new; : > "$D/disable"; echo 'nm rule add /etc/nm-soft-early "$0"' > "$KS/post-fs-data.d/early.sh"; ks_boot
    ks_is "ordinary boot with Safe Mode on: a rule set by post-fs-data.d stays, no module is injected" "$(ks_nm rule list)" "$E-early -> $KS/post-fs-data.d/early.sh"

    # a driver that takes its time to clear: nothing may still be clearing when the modules are injected
    ks_new; ks_boot; export NM_FAKE_CLEAR_SLOW=1; ks_soft_stage; ks_mount; : > "$KD/go"
    n=0; while [ -e "$KD/clearing" ] && [ "$n" -lt 5 ]; do sleep 1; n=$((n + 1)); done
    unset NM_FAKE_CLEAR_SLOW; ks_android
    ks_is "soft restart with a driver that is slow to clear: the modules stay injected" "$(ks_sees 0 $E-keep) $(ks_sees 0 $E-off) $(ks_sees 0 $E-upd)" "keep off upd"

    # the first start has not ended yet: the marker is there and names this boot
    ks_new; ks_mount; m1=$(cat "$D/.booting"); ks_soft
    if [ -n "$m1" ] && [ ! -e "$D/disable" ] && [ ! -e "$D/.booting" ] && [ "$(ks_sees 0 $E-keep)" = keep ]; then ok "soft restart before Android had started: no bootloop, modules are injected"
    else bad "soft restart before Android had started: no bootloop, modules are injected"; ks_show; fi
    # the phone dies in the soft restart: the next boot finds a marker of another boot id and turns Safe Mode on
    ks_soft_stage; ks_mount; rm -rf "$KD"; mkdir "$KD"; [ ! -s "$D/.booting" ] || echo other-boot > "$D/.booting"
    ks_mount
    if [ -e "$D/disable" ] && [ -z "$(ks_nm rule list)" ]; then ok "a boot after a soft restart that never ended turns Safe Mode on"; else bad "a boot after a soft restart that never ended turns Safe Mode on"; ks_show; fi

    # two at once: whichever comes last starts from the pending changes and injects all
    ks_new; ks_boot; : > "$KM/gone/disable"
    (ks_soft_stage; ks_mount) & ks_soft_stage; ks_mount; wait; ks_android
    got="$(ks_sees 0 $E-keep) $(ks_sees 0 $E-off) $(ks_sees 0 $E-upd)"
    if [ "$got" = "keep off upd" ] && [ ! -e "$D/disable" ]; then ok "two soft restarts at once: every enabled module is injected"; else bad "two soft restarts at once: every enabled module is injected: $got"; ks_show; fi
    ks_is "two soft restarts at once: a module that was switched off is not active" "$(ks_sees 0 $E-gone)" "stock"

    # the stage before Android stops: it ends well and in its 5 seconds, also without a driver and while NoMount's locks are held
    ks_stage_time() { t0=$(date +%s); ks_soft_stage; t=$(($(date +%s) - t0)); }
    ks_new; : > "$L"; export NM_FAKE_ABSENT=1; ks_stage_time
    if [ "$KRC" -eq 0 ] && [ "$t" -le 5 ] && [ ! -e "$D/disable" ] && [ ! -e "$D/.booting" ]; then ok "soft restart without a driver: the stage before Android stops ends well within its 5 seconds"
    else bad "soft restart without a driver: the stage before Android stops ends well within its 5 seconds: status $KRC after $t s"; ks_show; fi
    ks_mount; ks_android
    if [ ! -e "$D/disable" ] && [ ! -e "$D/.booting" ] && grep -q '^lkmloader ' "$L"; then ok "soft restart without a driver: the driver is tried again, no Safe Mode"
    else bad "soft restart without a driver: the driver is tried again, no Safe Mode"; cat "$L"; ks_show; fi
    : > "$D/disable"; : > "$L"; ks_soft; unset NM_FAKE_ABSENT
    if [ "$KRC" -eq 0 ] && ! grep -qE '^(lkmloader|rmmod)' "$L" && [ -e "$D/disable" ]; then ok "soft restart with Safe Mode on and no driver: none is loaded"
    else bad "soft restart with Safe Mode on and no driver: none is loaded (status $KRC)"; cat "$L" "$W/script.out"; fi
    ks_new; ks_boot
    exec 6>> "$D/.boot.flock" 7>> "$D/.lkm.flock" 8>> "$D/.inject.flock"
    "$KNM" --try-lock <&6 && "$KNM" --try-lock <&7 && "$KNM" --try-lock <&8; rc=$?
    if [ "$rc" -eq 0 ]; then
        ks_stage_time 6>&- 7>&- 8>&-
        [ "$t" -le 5 ] && ok "soft restart while NoMount's locks are held: the stage before Android stops ends within its 5 seconds" || { bad "soft restart while NoMount's locks are held: the stage before Android stops ends within its 5 seconds: it took $t s"; cat "$W/script.out"; }
    else skp "soft restart while NoMount's locks are held (no file locks here)"; fi
    exec 6>&- 7>&- 8>&-

    # Safe Mode with a driver that is there all the same (built into the kernel, or loaded before Safe Mode came on): service.sh gives
    # it the saved exclusions and the isolated switch, for a module that is injected when Safe Mode is off again without a reboot
    sm_list() { printf "$1" > "$D/.exclusion_list.json"; } # the text is a format, as in xl_list
    sm_new() { # the phone of ks_new, with a file for the kernel log
        ks_new; for f in service common; do sed "s|>>* */dev/kmsg|>> \"$W/sm.kmsg\"|" "$M/$f.sh" > "$KM/nomount/$f.sh"; done; : > "$W/sm.kmsg"; : > "$L"
        rm -f "$W/packages.list"; export PACKAGES_LIST="$W/packages.list"
    }
    sm_has() { echo "$(ks_nm uid list | tr -dc '0-9,' | tr ',' '\n' | sort -n | tr '\n' ' ')/ $(ks_nm uid block_isolated)"; } # uids / isolated switch
    sm_want() { got=$(sm_has); [ "$got" = "$1" ] || sm_bad="$sm_bad [$at: the driver has '$got', wanted '$1']"; }
    sm_flag() { stat -c '%i %s %Y %Z' "$D/disable" 2>&1; }
    sm_end() { if [ -z "$sm_bad" ]; then ok "$1"; else bad "$1:$sm_bad"; ks_show; fi; sm_bad=; }
    sm_bad=
    for ks_sh in sh "env ASH_STANDALONE=1 busybox ash" mksh; do
        case $ks_sh in *busybox*) sm_t=busybox ks_in=' (BusyBox)' ;; mksh) sm_t=mksh ks_in=' (mksh)' ;; *) sm_t=sh ks_in= ;; esac
        have "$sm_t" || { skp "service.sh in Safe Mode with a driver, in $sm_t ($sm_t missing)"; continue; }
        sm_new; : > "$D/disable"; ks_boot; rm -f "$D/disable"; ks_nm module load "$KM/keep" 2>> "$W/script.out"
        ks_is "Safe Mode switched off without a reboot, a module loaded by the button of the page: the excluded and the isolated app see the stock file$ks_in" \
            "$(ks_sees 10123 $E-keep) $(ks_sees 99001 $E-keep) $(ks_sees 10124 $E-keep)" "stock stock keep"
        sm_new; : > "$D/disable"; ks_boot; rm -f "$D/disable"
        sed -e "s|/data/adb|$KS|g" -e "s|/system/bin/toybox|false|g" "$R/module/metainstall.sh" > "$KS/metainstall.sh"
        ks_module "$KS/modules_update/keep"; echo keep2 > "$KS/modules_update/keep/etc/nm-soft-keep"
        [ "$sm_t" = busybox ] || { printf '#!/bin/sh\nexec "$@"\n' > "$KS/bin/busybox"; chmod +x "$KS/bin/busybox"; }
        (unset KSU_HAS_HOT_INSTALL MODULE_HOT_RUN_SCRIPT; NM_FAKE_STATE="$KD" PATH="$KS/bin:$PATH" KSU=true MODID=keep MODULE_HOT_INSTALL_REQUEST=true \
            $kto $ks_sh -c 'install_module() { :; }; ui_print() { echo "$*"; }; sleep() { :; }; . "$1"; wait' sh "$KS/metainstall.sh") >> "$W/script.out" 2>&1
        ks_is "Safe Mode switched off without a reboot, then a hot install: the excluded and the isolated app see the stock file$ks_in" \
            "$(ks_sees 10123 $E-keep) $(ks_sees 99001 $E-keep) $(ks_sees 10124 $E-keep)" "stock stock keep2"

        # what the driver has after service.sh, without Safe Mode and with it
        sm_a='{"uid":"10123","label":"A ] \320\221","pkg":"p.a"}'; sm_pk='p.bank 10301 0 /data/user/0/p.bank default 3003 0 1 1 @null\n'
        for sm_m in off on; do
            sm_case() { sm_new; rm -f "$D/.exclusion_list.json" "$D/.block_isolated_uids"; [ "$sm_m" = off ] || : > "$D/disable"; at=$1; }
            sm_case 'two apps, isolated apps'; sm_list "[$sm_a,{\"uid\":\"1010456\",\"label\":\"B\",\"pkg\":\"p.b\"}]"; : > "$D/.block_isolated_uids"; ks_boot; sm_want '10123 1010456 / 1'
            sm_case 'one app only'; sm_list "[$sm_a]\n"; ks_boot; sm_want '10123 / 0'
            sm_case 'isolated apps only'; : > "$D/.block_isolated_uids"; ks_boot; sm_want '/ 1'
            sm_case 'an app that was installed again'; sm_list "[$sm_a,{\"uid\":\"10234\",\"label\":\"Bank\",\"pkg\":\"p.bank\"}]"; printf "$sm_pk" > "$W/packages.list"; ks_boot; sm_want '10123 10301 / 0'
            sm_case 'a uid nm cannot parse'; sm_list "[$sm_a,{\"uid\":\"4294967296\"},{\"uid\":\"4294967295\"}]"; ks_boot; sm_want '10123 4294967295 / 0'
            sm_case 'a list that is cut off'; sm_list "[$sm_a,{\"uid\":\"104"; : > "$D/.block_isolated_uids"; ks_boot; sm_want '10123 / 1'
            # the driver stays, with what it got at the start before
            sm_case 'a soft restart'; rm -f "$D/disable"; sm_list '[{"uid":"10234","label":"Bank","pkg":"p.bank"}]'; ks_boot; [ "$sm_m" = off ] || : > "$D/disable"
            printf "$sm_pk" > "$W/packages.list"; : > "$D/.block_isolated_uids"; ks_soft; sm_want '10301 / 1'
            case $sm_m in
                off) sm_end "service.sh without Safe Mode: the driver has the saved exclusions and the isolated switch$ks_in" ;;
                on) sm_end "service.sh in Safe Mode: a driver that answers has the saved exclusions and the isolated switch, as without Safe Mode$ks_in" ;;
            esac
        done
        # the flag goes or comes in the moment in which service.sh asks the driver the first time
        for sm_m in off on; do
            sm_new; mv "$KM/nomount/bin/nm" "$KM/nomount/bin/nm.real"
            printf '#!/bin/sh\n[ -e "$NM_STUB_LOG.asked" ] || { : > "$NM_STUB_LOG.asked"; %s; }\nexec "${0%%/*}/nm.real" "$@"\n' \
                "$([ "$sm_m" = off ] && echo 'rm -f "$NOMOUNT_DATA/disable"' || echo ': > "$NOMOUNT_DATA/disable"')" > "$KM/nomount/bin/nm"; chmod +x "$KM/nomount/bin/nm"
            rm -f "$L.asked"; [ "$sm_m" = on ] || : > "$D/disable"; ks_run "$KM/nomount/service.sh"; at="Safe Mode goes $sm_m"; sm_want '10123 / 1'; rm -f "$L.asked"
            sm_end "service.sh: Safe Mode is switched $sm_m while it runs, the driver has the exclusions$ks_in"
        done

        # and nothing but the exclusions: no rule, no driver, the flag as it was
        for xl in "[$sm_a]" '[]' '' '[{"uid":"101'; do
            for n in '' 1; do
                sm_new; sm_list "$xl"; : > "$D/disable"; a=$(sm_flag); t=$(cat "$KM/nomount/module.prop"); at="list '$xl'${n:+, no driver}"
                [ -z "$n" ] || export NM_FAKE_ABSENT=1
                ks_boot; unset NM_FAKE_ABSENT
                [ -z "$(ks_nm rule list)" ] || sm_bad="$sm_bad [$at: rules $(ks_nm rule list | tr '\n' ';')]"
                ! grep -qE '^(lkmloader|rmmod)' "$L" || sm_bad="$sm_bad [$at: $(tr '\n' ';' < "$L")]"
                [ "$(sm_flag)" = "$a" ] && [ ! -e "$D/.booting" ] || sm_bad="$sm_bad [$at: the flag was '$a', is '$(sm_flag)']"
                [ "$(cat "$KM/nomount/module.prop")" = "$t" ] || sm_bad="$sm_bad [$at: another description]"
            done
        done
        sm_end "a boot in Safe Mode: no module is injected, no driver is loaded, the flag and the description stay$ks_in"
        for xl in no '[]' '[]\n'; do
            sm_new; if [ "$xl" = no ]; then rm -f "$D/.exclusion_list.json"; else sm_list "$xl"; fi; rm -f "$D/.block_isolated_uids"; : > "$D/disable"
            ks_run "$KM/nomount/service.sh"; at="list $xl"; sm_want '/ 0'; [ ! -s "$W/sm.kmsg" ] || sm_bad="$sm_bad [$at: log '$(cat "$W/sm.kmsg")']"
        done
        sm_end "service.sh in Safe Mode without a saved exclusion: nothing is sent and nothing is logged$ks_in"
        # no driver answers: the files stay too, also the entry of an app that has another uid now
        for xl in "[$sm_a]" '[{"uid":"10234","label":"Bank","pkg":"p.bank"}]' '[]' '' '[{"uid":"101' "[{\"uid\":\"4294967296\"}]"; do
            sm_new; sm_list "$xl"; printf "$sm_pk" > "$W/packages.list"; : > "$D/disable"; : > "$W/script.out"; at="list '$xl'"
            a=$(cd "$D" && ls -A; cat .exclusion_list.json); export NM_FAKE_ABSENT=1; ks_run "$KM/nomount/service.sh"; rc=$?; unset NM_FAKE_ABSENT
            [ "$rc" -eq 0 ] && [ ! -s "$W/sm.kmsg" ] && [ ! -s "$W/script.out" ] && [ ! -s "$L" ] && [ "$(cd "$D" && ls -A; cat .exclusion_list.json)" = "$a" ] ||
                sm_bad="$sm_bad [$at: status $rc, log '$(cat "$W/sm.kmsg")', said '$(cat "$W/script.out" "$L")', files '$(cd "$D" && ls -A | tr '\n' ' ')']"
        done
        sm_end "service.sh in Safe Mode without a driver: it does nothing and logs nothing$ks_in"
        sm_new; export NM_FAKE_ABSENT=1; ks_run "$KM/nomount/service.sh"; unset NM_FAKE_ABSENT
        [ "$(grep -c '^<3>nomount: .*no NoMount driver answered' "$W/sm.kmsg")" -eq 2 ] || sm_bad=" log '$(cat "$W/sm.kmsg")'"
        sm_end "service.sh without Safe Mode and without a driver: the exclusions and the isolated switch that no driver took are errors in the kernel log$ks_in"
    done
    unset ks_sh PACKAGES_LIST
else
    if [ -n "$SCC" ] && [ -d /etc ]; then bad "nm.c with the soft restart's fake driver does not build"; cat "$W/ksu-cc.out"; else skp "soft restart (no C compiler or no /etc)"; fi
fi
# what the release build puts into the zip: its two lines that copy and pack module/, on a copy of the tree's module/
if have bash && have zip && have python3 && grep -q 'cp -a module "\$M"' "$C" && grep -q 'zip .*"\$OUT/module.zip" \.)' "$C"; then
    Z="$W/pack"; mkdir -p "$Z/tree" "$Z/out"; cp -Rp "$R/module" "$Z/tree/module"
    { printf 'set -euo pipefail\nM=$1/module-build W=$1/webui-build OUT=$1/out; cd "$1/tree"\n'; grep 'cp -a module "\$M"' "$C"; grep 'zip .*"\$OUT/module.zip" \.)' "$C"; } > "$Z/pack.sh"
    bash "$Z/pack.sh" "$Z" > "$Z/log" 2>&1
    python3 -I -c 'import sys, zipfile
for i in zipfile.ZipFile(sys.argv[1]).infolist(): print("%o" % (i.external_attr >> 16), i.filename)' "$Z/out/module.zip" 2>> "$Z/log" | grep '\.sh$' > "$Z/list"
    mode=$(sed -n 's/ metamount\.sh$//p' "$Z/list")
    if [ -n "$mode" ] && grep -qx "$mode post-fs-data.sh" "$Z/list" && grep -qx "$mode service.sh" "$Z/list" && [ -z "$(grep -v "^$mode " "$Z/list")" ] &&
       [ "$(wc -l < "$Z/list")" -eq "$(ls "$R"/module/*.sh | wc -l)" ]; then ok "release zip: every script of module/ is in it, all with one mode"
    else bad "release zip: every script of module/ is in it, all with one mode"; cat "$Z/list" "$Z/log"; fi
    [ -n "$mode" ] && grep -qx "$mode emulated-soft-reboot.sh" "$Z/list" && ok "release zip: KernelSU's soft restart script is in it with the mode of the other boot scripts" ||
        { bad "release zip: KernelSU's soft restart script is in it with the mode of the other boot scripts"; cat "$Z/list" "$Z/log"; }
else skp "release zip of the boot scripts (bash, zip, python3 or the pack lines missing)"
fi

# --- driver install (customize.sh) and the boot fallback; ksud stub: KSUD_OK=<path part that loads>, KSUD_EXISTS=1
K="$W/ksud-bin"; mkdir -p "$K"
cat > "$K/ksud" <<'EOF2'
#!/bin/sh
case $1 in
    -h) echo "  insmod    Load a kernel module"; exit 0 ;;
    insmod) echo "ksud insmod $2" >> "$NM_STUB_LOG"
        [ -n "${KSUD_RACE:-}" ] && { touch "$NM_STUB_LOG.loaded"; echo "insmod: File exists"; exit 1; }
        if [ -n "${KSUD_OK:-}" ]; then case $2 in *"$KSUD_OK"*) touch "$NM_STUB_LOG.loaded"; exit 0 ;; esac; fi
        [ -n "${KSUD_EXISTS:-}" ] && { echo "insmod: File exists"; exit 1; }
        echo "insmod: Invalid module format"; exit 1 ;;
    boot-info) [ -n "${KSUD_KMI:-}" ] && { echo "$KSUD_KMI"; exit 0; } ;;
esac
exit 1
EOF2
printf '#!/bin/sh\n[ "$1" = -r ] && echo "${UNAME_R:-6.6.50-android15-8-g0000000}"\n' > "$K/uname"
chmod +x "$K/ksud" "$K/uname"
inst() {
    I="$W/inst"; O="$W/old"; rm -rf "$I" "$W/root-bin"; mkdir -p "$I/bin" "$I/lkm"
    cp "$M/bin/nm" "$I/bin/nm-${INST_ARCH:-arm64}"; cp "$M/lkm/lkmloader" "$I/bin/lkmloader-${INST_ARCH:-arm64}"; cp "$R/module/common.sh" "$I/"
    for ko in ${INST_KO:-nomount-android15-6.6.ko}; do echo NEW > "$I/lkm/$ko"; done
    PATH="$K:$PATH" MODPATH="$I" ARCH=${INST_ARCH:-arm64} KSU=true NOMOUNT_OLD_MODPATH="$O" NOMOUNT_PROC_MODULES="$W/proc-modules" \
        NOMOUNT_ROOT_BIN_DIR="$W/root-bin" sh -c 'ui_print() { echo "$*"; }; set_perm() { :; }; abort() { echo "ABORT: $*"; exit 1; }; . "$1"' \
        sh "$R/module/customize.sh" > "$W/inst.out" 2>&1
}
old_module() { rm -rf "$W/old"; mkdir -p "$W/old/bin" "$W/old/lkm"; cp "$M/bin/nm" "$W/old/bin/nm"; echo "$1" > "$W/old/lkm/nomount.ko"; }

reset_state; old_module OLD; echo 'nomount 65536 0 - Live 0x0' > "$W/proc-modules"; export KSUD_EXISTS=1
inst; rc=$?; unset KSUD_EXISTS
if [ "$rc" -eq 0 ] && [ "$(cat "$I/lkm/nomount.ko")" = NEW ] && [ "$(cat "$D/nomount-fallback.ko" 2>/dev/null)" = OLD ] &&
   ! grep -q 'verified' "$W/inst.out"; then ok "customize.sh: running driver, File exists -> new ko staged unproven, running ko kept as fallback"
else bad "customize.sh running driver + File exists (rc=$rc)"; cat "$W/inst.out"; fi

reset_state; old_module OLD; echo 'nomount 65536 0 - Live 0x0' > "$W/proc-modules"
inst; rc=$?
if [ "$rc" -eq 0 ] && [ "$(cat "$I/lkm/nomount.ko")" = OLD ] && [ ! -e "$D/nomount-fallback.ko" ] && [ ! -e "$I/lkm/nomount-android15-6.6.ko" ]; then
    ok "customize.sh: running driver, new ko rejected -> previous ko kept"
else bad "customize.sh running driver + rejected ko (rc=$rc)"; cat "$W/inst.out"; fi

# the driver version check (v22 required) against a driver that answers v21: a built-in driver aborts the install,
# a running LKM with the new ko staged for the next boot only warns, a running LKM whose new ko is rejected aborts
reset_state; old_module OLD; : > "$W/proc-modules"; export NM_STUB_VER=21
inst; rc=$?; unset NM_STUB_VER
if [ "$rc" -ne 0 ] && grep -qxF 'ABORT: ! Built-in driver v21 incompatible (v22 required)' "$W/inst.out"; then ok "customize.sh: a built-in driver older than v22 aborts the install"
else bad "customize.sh built-in driver v21 (rc=$rc)"; cat "$W/inst.out"; fi
reset_state; old_module OLD; echo 'nomount 65536 0 - Live 0x0' > "$W/proc-modules"; export NM_STUB_VER=21 KSUD_EXISTS=1
inst; rc=$?; unset NM_STUB_VER KSUD_EXISTS
if [ "$rc" -eq 0 ] && grep -qF '[!] Current driver: v21; this module requires v22+' "$W/inst.out" && grep -qF 'A newer driver is staged for the next boot.' "$W/inst.out" &&
   grep -qF 'the new CLI cannot talk to the v21 driver.' "$W/inst.out" &&
   ! grep -q '^ABORT' "$W/inst.out" && [ "$(cat "$I/lkm/nomount.ko")" = NEW ]; then
    ok "customize.sh: a running driver older than v22 with the new ko staged: install goes on with a warning"
else bad "customize.sh running driver v21, new ko staged (rc=$rc)"; cat "$W/inst.out"; fi
reset_state; old_module OLD; echo 'nomount 65536 0 - Live 0x0' > "$W/proc-modules"; export NM_STUB_VER=21
inst; rc=$?; unset NM_STUB_VER
if [ "$rc" -ne 0 ] && grep -qxF 'ABORT: ! Kernel driver v21 incompatible (v22 required)' "$W/inst.out"; then
    ok "customize.sh: a running driver older than v22 and no new ko staged aborts the install"
else bad "customize.sh running driver v21, new ko rejected (rc=$rc)"; cat "$W/inst.out"; fi

# running driver, new ko rejected: the old ko is kept; the old nm only when the new nm cannot talk to the running driver
old_nm() { printf '#!/bin/sh\n# old nm\necho "old $*" >> "$NM_STUB_LOG"\n[ "$1" = version ] && echo 23\nexit 0\n' > "$W/old/bin/nm"; chmod +x "$W/old/bin/nm"; }
reset_state; old_module OLD; old_nm; echo 'nomount 65536 0 - Live 0x0' > "$W/proc-modules"
inst; rc=$?
if [ "$rc" -eq 0 ] && [ "$(cat "$I/lkm/nomount.ko")" = OLD ] && ! grep -q '# old nm' "$I/bin/nm"; then ok "customize.sh: running driver, new ko rejected, new nm answers -> new nm kept"
else bad "customize.sh rejected ko + new nm answers (rc=$rc)"; cat "$W/inst.out"; fi
reset_state; old_module OLD; old_nm; echo 'nomount 65536 0 - Live 0x0' > "$W/proc-modules"
NM_STUB_NO_DRIVER=1 inst; rc=$?
if [ "$rc" -eq 0 ] && [ "$(cat "$I/lkm/nomount.ko")" = OLD ] && grep -q '# old nm' "$I/bin/nm" && grep -q 'ready for injection' "$W/inst.out"; then
    ok "customize.sh: running driver, new ko rejected, only the old nm answers -> old nm kept"
else bad "customize.sh rejected ko + new nm silent (rc=$rc)"; cat "$W/inst.out"; fi

# when customize.sh puts the previous nm back, the zip's nm stays as bin/nmlock for the boot locks
reset_state; old_module OLD; old_nm; echo 'nomount 65536 0 - Live 0x0' > "$W/proc-modules"
NM_STUB_NO_DRIVER=1 inst; rc=$?
[ "$rc" -eq 0 ] && grep -q '# old nm' "$I/bin/nm" && cmp -s "$I/bin/nmlock" "$M/bin/nm" && ok "customize.sh: old nm put back -> new nm kept as bin/nmlock" ||
    { bad "customize.sh old nm put back, nmlock (rc=$rc)"; cat "$W/inst.out"; }
reset_state; old_module OLD; : > "$W/proc-modules"
printf '#!/bin/sh\n# old nm\ncase $1 in version) [ -e "$NM_STUB_LOG.loaded" ] || exit 1; echo 23 ;; esac\nexit 0\n' > "$W/old/bin/nm"
NM_STUB_NO_DRIVER=1 NM_STUB_OLD_PROTO=1 KSUD_OK=lkm/nomount.ko inst; rc=$?
[ "$rc" -eq 0 ] && grep -q '# old nm' "$I/bin/nm" && cmp -s "$I/bin/nmlock" "$M/bin/nm" && ok "customize.sh: previous driver restored, only the old nm answers -> new nm kept as bin/nmlock" ||
    { bad "customize.sh previous driver restored, nmlock (rc=$rc)"; cat "$W/inst.out"; }
# no driver running, new ko rejected, previous ko restored: the zip's nm stays when it talks to that driver (the old nm
# may lack commands the boot scripts use, e.g. `nm module load`), as for a running driver
reset_state; old_module OLD; : > "$W/proc-modules"
printf '#!/bin/sh\n# old nm\ncase $1 in version) [ -e "$NM_STUB_LOG.loaded" ] || exit 1; echo 23 ;; esac\nexit 0\n' > "$W/old/bin/nm"
NM_STUB_NO_DRIVER=1 KSUD_OK=lkm/nomount.ko inst; rc=$?
[ "$rc" -eq 0 ] && [ "$(cat "$I/lkm/nomount.ko")" = OLD ] && cmp -s "$I/bin/nm" "$M/bin/nm" && [ ! -e "$I/bin/nmlock" ] &&
    grep -q 'ready for injection' "$W/inst.out" && ok "customize.sh: previous driver restored, new nm answers -> new nm kept" ||
    { bad "customize.sh previous driver restored + new nm answers (rc=$rc)"; cat "$W/inst.out"; }
# bin/nmlock cannot be written: the previous nm must not be put back without it (boot would run unlocked)
mkdir -p "$W/lockfail"
printf '#!/bin/sh\ncase "$2" in */bin/nmlock) printf partial > "$2"; chmod 755 "$2"; echo "cp: write error: No space left on device" >&2; exit 1 ;; esac\nexec /bin/cp "$@"\n' > "$W/lockfail/cp"
chmod +x "$W/lockfail/cp"
for case in rejected restored; do
    reset_state; old_module OLD
    if [ "$case" = rejected ]; then
        old_nm; echo 'nomount 65536 0 - Live 0x0' > "$W/proc-modules"
        PATH="$W/lockfail:$PATH" NM_STUB_NO_DRIVER=1 inst; rc=$?
    else
        : > "$W/proc-modules"
        printf '#!/bin/sh\n# old nm\ncase $1 in version) [ -e "$NM_STUB_LOG.loaded" ] || exit 1; echo 23 ;; esac\nexit 0\n' > "$W/old/bin/nm"
        PATH="$W/lockfail:$PATH" NM_STUB_NO_DRIVER=1 KSUD_OK=lkm/nomount.ko inst; rc=$?
    fi
    [ "$case" = rejected ] && want=1 || want=0
    if [ "$rc" -eq "$want" ] && ! grep -q '# old nm' "$I/bin/nm" 2>/dev/null && [ ! -e "$I/bin/nmlock" ]; then ok "customize.sh: $case, bin/nmlock not written -> previous nm not put back, no partial nmlock (rc=$rc)"
    else bad "customize.sh: $case, previous nm put back without bin/nmlock (rc=$rc)"; cat "$W/inst.out"; fi
done
reset_state; old_module OLD; echo 'nomount 65536 0 - Live 0x0' > "$W/proc-modules"; export KSUD_EXISTS=1
inst; rc=$?; unset KSUD_EXISTS
[ "$rc" -eq 0 ] && [ ! -e "$I/bin/nmlock" ] && ok "customize.sh: zip's nm kept -> no bin/nmlock" || { bad "customize.sh nmlock without old nm (rc=$rc)"; cat "$W/inst.out"; }
# an installed update clears the safe-mode flag (upstream d86631a)
reset_state; old_module OLD; echo 'nomount 65536 0 - Live 0x0' > "$W/proc-modules"; touch "$D/disable"; export KSUD_EXISTS=1
inst; rc=$?; unset KSUD_EXISTS
[ "$rc" -eq 0 ] && [ ! -e "$D/disable" ] && ok "customize.sh: install clears the safe-mode flag" || { bad "customize.sh safe-mode flag (rc=$rc)"; cat "$W/inst.out"; }
# boot locks through bin/nmlock when it is there
reset_state; cp "$M/bin/nm" "$W/nm.new"; cp "$M/bin/nm" "$M/bin/nmlock"
printf '#!/bin/sh\necho "$*" >> "$NM_STUB_LOG"\ncase $1 in --try-lock) exit 1 ;; version) echo 23 ;; esac\nexit 0\n' > "$M/bin/nm"
sed -i 's|^echo "\$\*" >> "\$NM_STUB_LOG"$|echo "nmlock $*" >> "$NM_STUB_LOG"|' "$M/bin/nmlock"
run_script post-fs-data.sh; rc=$?
cp "$W/nm.new" "$M/bin/nm"; rm -f "$M/bin/nmlock"
if [ "$rc" -eq 0 ] && grep -q '^nmlock --try-lock' "$L" && ! grep -q '^--try-lock' "$L"; then ok "post-fs-data.sh: locks through bin/nmlock when present"
else bad "post-fs-data.sh nmlock (rc=$rc)"; cat "$W/script.out" "$L"; fi

# running driver and no .ko in the zip for this kernel: the running driver's ko must reach the new module
reset_state; old_module OLD; echo 'nomount 65536 0 - Live 0x0' > "$W/proc-modules"
INST_KO=nomount-android14-6.1.ko inst; rc=$?; unset INST_KO
if [ "$rc" -eq 0 ] && [ "$(cat "$I/lkm/nomount.ko" 2>/dev/null)" = OLD ] && grep -q 'No new KO shipped' "$W/inst.out" &&
   [ ! -e "$I/lkm/nomount-android14-6.1.ko" ]; then ok "customize.sh: running driver, no ko for this kernel -> running ko kept for boot"
else bad "customize.sh running driver + no ko shipped (rc=$rc)"; cat "$W/inst.out"; fi

# running driver, new ko not used: when the running driver's ko cannot be copied into the new module
# (full /data), the install must fail instead of leaving a module without a driver for the next boot
mkdir -p "$W/cpfail"
printf '#!/bin/sh\ncase "$1" in */old/lkm/nomount.ko) echo "cp: write error: No space left on device" >&2; exit 1 ;; esac\nexec /bin/cp "$@"\n' > "$W/cpfail/cp"
chmod +x "$W/cpfail/cp"
for ko in nomount-android14-6.1.ko nomount-android15-6.6.ko; do
    reset_state; old_module OLD; echo 'nomount 65536 0 - Live 0x0' > "$W/proc-modules"
    PATH="$W/cpfail:$PATH" INST_KO=$ko inst; rc=$?
    if [ "$rc" -ne 0 ] && grep -q 'ABORT' "$W/inst.out"; then ok "customize.sh: running driver, $ko, running ko not copied -> install fails"
    else bad "customize.sh running driver, $ko, failed copy of the running ko (rc=$rc)"; cat "$W/inst.out"; fi
done
# the zip's nm or the loaded ko cannot be moved into place: the install fails instead of completing without it
printf '#!/bin/sh\ncase "$1" in $MVFAIL) echo "mv: rename failed: I/O error" >&2; exit 1 ;; esac\nexec /bin/mv "$@"\n' > "$W/cpfail/mv"
chmod +x "$W/cpfail/mv"
reset_state; old_module OLD; echo 'nomount 65536 0 - Live 0x0' > "$W/proc-modules"
PATH="$W/cpfail:$PATH" MVFAIL='*/bin/nm-arm64' KSUD_EXISTS=1 inst; rc=$?
if [ "$rc" -ne 0 ] && grep -q 'ABORT' "$W/inst.out"; then ok "customize.sh: zip's nm not moved into place -> install fails"
else bad "customize.sh failed mv of the zip's nm (rc=$rc)"; cat "$W/inst.out"; fi
reset_state; old_module OLD; : > "$W/proc-modules"
PATH="$W/cpfail:$PATH" MVFAIL='*/lkm/nomount-android15-6.6.ko' NM_STUB_NO_DRIVER=1 KSUD_OK=nomount-android15-6.6.ko inst; rc=$?
if [ "$rc" -ne 0 ] && grep -q 'ABORT' "$W/inst.out"; then ok "customize.sh: loaded ko not moved into place -> install fails"
else bad "customize.sh failed mv of the loaded ko (rc=$rc)"; cat "$W/inst.out"; fi
reset_state; old_module OLD; echo 'nomount 65536 0 - Live 0x0' > "$W/proc-modules"
PATH="$W/cpfail:$PATH" MVFAIL='*/bin/lkmloader-arm64' KSUD_EXISTS=1 inst; rc=$?
if [ "$rc" -ne 0 ] && grep -q 'ABORT' "$W/inst.out"; then ok "customize.sh: zip's lkmloader not moved into place -> install fails"
else bad "customize.sh failed mv of the zip's lkmloader (rc=$rc)"; cat "$W/inst.out"; fi
# no exact ko for this kernel: the loop's match (another branch, same kernel version) is the one moved
reset_state; old_module OLD; : > "$W/proc-modules"
PATH="$W/cpfail:$PATH" INST_KO=nomount-android14-6.6.ko MVFAIL='*/lkm/nomount-android14-6.6.ko' NM_STUB_NO_DRIVER=1 KSUD_OK=nomount-android14-6.6.ko inst; rc=$?
if [ "$rc" -ne 0 ] && grep -q 'ABORT' "$W/inst.out" && grep -q 'Trying fallback: nomount-android14-6.6.ko' "$W/inst.out"; then
    ok "customize.sh: loop-matched ko not moved into place -> install fails"
else bad "customize.sh failed mv of the loop-matched ko (rc=$rc)"; cat "$W/inst.out"; fi

# android17-6.18 has two driver builds, kg5 and kg6: the installer takes the one of the running kernel and no other, and
# the release workflow builds every driver name the installer can ask for, for both arches
for k in 6.18.32-android17-5-g0:kg5 6.18.65-android17-6-g0:kg6; do
    kg=${k##*:}; reset_state; old_module OLD; : > "$W/proc-modules"
    UNAME_R=${k%:*} INST_KO=nomount-android17-6.18-$kg.ko NM_STUB_NO_DRIVER=1 KSUD_OK=nomount-android17-6.18-$kg.ko inst; rc=$?
    if [ "$rc" -eq 0 ] && [ "$(cat "$I/lkm/nomount.ko")" = NEW ] && grep -q "Trying: nomount-android17-6.18-$kg.ko" "$W/inst.out"; then ok "customize.sh: ${k%:*} takes the $kg driver"
    else bad "customize.sh on ${k%:*} (rc=$rc)"; cat "$W/inst.out"; fi
    grep -q "nomount-lkm.sh android17-6.18-$kg " "$R/.forgejo/workflows/module-release.yml" && ok "module-release.yml builds the android17-6.18 $kg driver" ||
        bad "module-release.yml builds no nomount-android17-6.18-$kg.ko, the installer asks for it"
done
kmis=$(grep -c 'nomount-lkm.sh android' "$R/.forgejo/workflows/module-release.yml")
grep -q "wc -l)\" -eq $((kmis * 2)) \]" "$C" && ok "module-ci.conf expects the $((kmis * 2)) drivers of the $kmis kernel module steps" ||
    bad "module-ci.conf does not expect $((kmis * 2)) drivers ($kmis kernel module steps, two arches)"
# an android17-6.18 kernel of an unknown generation: refused where a driver file is needed, not with NoMount built in
reset_state; old_module OLD; : > "$W/proc-modules"
UNAME_R=6.18.50-android17-g0 INST_KO=nomount-android17-6.18-kg5.ko inst; rc=$?
if [ "$rc" -eq 0 ] && grep -q 'built into the kernel' "$W/inst.out" && ! grep -q insmod "$L"; then ok "customize.sh: NoMount built in, unknown KMI generation -> installed"
else bad "customize.sh built-in, unknown KMI generation (rc=$rc)"; cat "$W/inst.out"; fi
for nodrv in "" 1; do
    reset_state; old_module OLD; : > "$W/proc-modules"
    [ -n "$nodrv" ] || echo 'nomount 65536 0 - Live 0x0' > "$W/proc-modules"
    UNAME_R=6.18.50-android17-g0 INST_KO=nomount-android17-6.18-kg5.ko NM_STUB_NO_DRIVER=$nodrv KSUD_OK=.ko inst; rc=$?
    if [ "$rc" -ne 0 ] && grep -qxF 'ABORT: ! Unknown android17-6.18 KMI generation' "$W/inst.out" && ! grep -q insmod "$L"; then
        ok "customize.sh: ${nodrv:+no }running driver, unknown KMI generation -> refused, nothing loaded"
    else bad "customize.sh ${nodrv:+no }running driver, unknown KMI generation (rc=$rc)"; cat "$W/inst.out"; fi
done
# which drivers are tried on 6.18, in this order, the last one loads: <uname -r>|<ksud's KMI>|<arch>|<drivers>. A name
# without android17 gets the generation the same way (unknown: both); a self-built driver without -kgN comes last
kg5=nomount-android17-6.18-kg5 kg6=nomount-android17-6.18-kg6
for c in "6.18.32-custom||arm64|$kg5.ko" "6.18.65-custom||arm64|$kg6.ko" "6.18.32-custom|android17-6.18-kg6|arm64|$kg6.ko" \
    "6.18.50-custom||arm64|$kg5.ko $kg6.ko" "6.18.50-custom||x86_64|$kg5-x86_64.ko $kg6-x86_64.ko" "6.18.50-custom||arm64|$kg5.ko $kg6.ko nomount-6.18.ko" \
    "6.18.32-android17-5-g0||arm64|$kg5.ko nomount-6.18.ko" "6.18.65-android17-6-g0||arm64|$kg6.ko nomount-android17-6.18.ko" \
    "6.18.32-android17-5-g0||x86_64|$kg5-x86_64.ko nomount-6.18-x86_64.ko"; do
    want=${c##*|}; c=${c%|*}; arch=${c##*|}; c=${c%|*}; own=${want##* }
    case $own in *-kg*) own= ;; esac
    reset_state; old_module OLD; : > "$W/proc-modules"
    UNAME_R=${c%|*} KSUD_KMI=${c#*|} INST_ARCH=$arch INST_KO="$kg5.ko $kg6.ko $kg5-x86_64.ko $kg6-x86_64.ko $own" NM_STUB_NO_DRIVER=1 KSUD_OK=${want##* } inst; rc=$?
    got=$(sed -n 's/^ *\[\*\] Trying[^:]*: //p' "$W/inst.out" | tr '\n' ' ')
    if [ "$rc" -eq 0 ] && [ "$got" = "$want " ] && [ "$(cat "$I/lkm/nomount.ko")" = NEW ]; then ok "customize.sh: $c $arch tries $want"
    else bad "customize.sh on $c $arch (rc=$rc) tried: $got, want: $want"; cat "$W/inst.out"; fi
done

reset_state; old_module OLD; : > "$W/proc-modules"; echo stale > "$D/nomount-fallback.ko"
NM_STUB_NO_DRIVER=1 KSUD_OK=nomount-android15-6.6.ko inst; rc=$?
if [ "$rc" -eq 0 ] && [ "$(cat "$I/lkm/nomount.ko")" = NEW ] && [ ! -e "$D/nomount-fallback.ko" ] && grep -q 'ready for injection' "$W/inst.out"; then
    ok "customize.sh: no driver, new ko loads -> installed, stale fallback dropped"
else bad "customize.sh fresh load (rc=$rc)"; cat "$W/inst.out"; fi

reset_state; old_module OLD; : > "$W/proc-modules"
NM_STUB_NO_DRIVER=1 KSUD_EXISTS=1 inst; rc=$?
if [ "$rc" -ne 0 ] && grep -q 'ABORT' "$W/inst.out"; then ok "customize.sh: no working driver, File exists is not taken as loaded"
else bad "customize.sh fresh + File exists (rc=$rc)"; cat "$W/inst.out"; fi

reset_state; old_module OLD; : > "$W/proc-modules"
inst; rc=$?
if [ "$rc" -eq 0 ] && [ ! -e "$I/lkm" ] && [ ! -e "$D/nomount-fallback.ko" ] && grep -q 'built into the kernel' "$W/inst.out" &&
   ! grep -q insmod "$L"; then ok "customize.sh: built-in driver path unchanged"
else bad "customize.sh built-in (rc=$rc)"; cat "$W/inst.out" "$L"; fi

# boot: new ko fails, fallback loads and becomes the module's ko; normal path never touches the fallback
reset_state; echo NEW > "$M/lkm/nomount.ko"; echo OLD > "$D/nomount-fallback.ko"
NM_STUB_NO_DRIVER=1 KSUD_OK=nomount-fallback.ko PATH="$K:$PATH" sh "$M/post-fs-data.sh" > "$W/script.out" 2>&1; rc=$?
if [ "$rc" -eq 0 ] && [ ! -e "$D/disable" ] && grep -q "ksud insmod $D/nomount-fallback.ko" "$L" && [ "$(cat "$M/lkm/nomount.ko")" = OLD ]; then
    ok "post-fs-data.sh: new ko fails -> fallback driver loaded and kept"
else bad "post-fs-data.sh fallback (rc=$rc)"; cat "$W/script.out" "$L"; fi
reset_state; old_module "$(cat "$M/lkm/nomount.ko")"; echo 'nomount 65536 0 - Live 0x0' > "$W/proc-modules"; export KSUD_EXISTS=1
inst; rc=$?; unset KSUD_EXISTS
[ "$rc" -eq 0 ] && [ "$(cat "$D/nomount-fallback.ko" 2>/dev/null)" = OLD ] && ok "customize.sh: install after a fallback boot keeps the working driver as fallback" ||
    { bad "customize.sh install after fallback boot (rc=$rc)"; cat "$W/inst.out"; }
# boot fallback with a full /data: the copy over the module's ko fails half-way; the module's ko must still end
# up as the driver that runs (the installer takes it for the running driver's ko)
mkdir -p "$W/fullstub"
printf '#!/bin/sh\ncase "$2" in $FULL_DEST) : > "$2"; echo "cp: write error: No space left on device" >&2; exit 1 ;; esac\nexec /bin/cp "$@"\n' > "$W/fullstub/cp"
chmod +x "$W/fullstub/cp"
reset_state; echo NEW > "$M/lkm/nomount.ko"; echo OLD > "$D/nomount-fallback.ko"
NM_STUB_NO_DRIVER=1 KSUD_OK=nomount-fallback.ko FULL_DEST='*/lkm/nomount.ko' PATH="$W/fullstub:$K:$PATH" sh "$M/post-fs-data.sh" > "$W/script.out" 2>&1; rc=$?
if [ "$rc" -eq 0 ] && [ ! -e "$D/disable" ] && [ "$(cat "$M/lkm/nomount.ko")" = OLD ]; then
    ok "post-fs-data.sh: fallback loaded, copy over the module's ko fails -> module's ko is still the running driver"
else bad "post-fs-data.sh fallback with a failed copy (rc=$rc, module ko: $(cat "$M/lkm/nomount.ko"))"; cat "$W/script.out"; fi
# install after a fallback boot with a full /data: a failed save of the boot fallback keeps the one there
reset_state; old_module OLD; echo OLD > "$D/nomount-fallback.ko"; echo 'nomount 65536 0 - Live 0x0' > "$W/proc-modules"
PATH="$W/fullstub:$PATH" FULL_DEST="$D/*" KSUD_EXISTS=1 inst; rc=$?
if [ "$rc" -eq 0 ] && [ "$(cat "$D/nomount-fallback.ko")" = OLD ] && [ -z "$(ls "$D" | grep -v '^nomount-fallback.ko$')" ]; then
    ok "customize.sh: failed save of the boot fallback keeps the previous fallback, no temp file"
else bad "customize.sh failed fallback save (rc=$rc, fallback: $(cat "$D/nomount-fallback.ko"), data: $(ls "$D" | tr '\n' ' '))"; cat "$W/inst.out"; fi
reset_state; echo NEW > "$M/lkm/nomount.ko"; echo OLD > "$D/nomount-fallback.ko"
NM_STUB_NO_DRIVER=1 KSUD_OK=nomount.ko PATH="$K:$PATH" sh "$M/post-fs-data.sh" > "$W/script.out" 2>&1; rc=$?
if [ "$rc" -eq 0 ] && ! grep -q 'nomount-fallback.ko' "$L" && [ "$(cat "$M/lkm/nomount.ko")" = NEW ]; then ok "post-fs-data.sh: new ko loads -> fallback untouched"
else bad "post-fs-data.sh normal path (rc=$rc)"; cat "$W/script.out" "$L"; fi
# which loader takes the driver, at install (customize.sh) and at boot (common.sh): the root manager's own insmod (ksud
# before apd) when its help lists insmod, else lkmloader. Stubs per case: <tool> -h lists insmod unless RM_NO_INSMOD=1,
# <tool> insmod logs "<tool> insmod <ko>" and loads it; lkmloader is the module's failing stub
for c in ksud apd both oldksud oldapd none; do
    rm -rf "$W/rm-$c"; mkdir -p "$W/rm-$c"; cp "$K/uname" "$W/rm-$c/"
    case $c in ksud|oldksud) tools=ksud ;; apd|oldapd) tools=apd ;; both) tools="ksud apd" ;; none) tools= ;; esac
    for t in $tools; do
        printf '#!/bin/sh\ncase $1 in\n  -h) [ -n "${RM_NO_INSMOD:-}" ] && echo "  module    Manage modules" || echo "  insmod    Load a kernel module"; exit 0 ;;\n  insmod) echo "%s insmod $2" >> "$NM_STUB_LOG"; touch "$NM_STUB_LOG.loaded"; exit 0 ;;\nesac\nexit 1\n' "$t" > "$W/rm-$c/$t"
        chmod +x "$W/rm-$c/$t"
    done
    case $c in ksud|both) want="ksud insmod" ;; apd) want="apd insmod" ;; oldksud|oldapd|none) want=lkmloader ;; esac
    case $c in old*) nox=1 ;; *) nox= ;; esac
    reset_state; old_module OLD; : > "$W/proc-modules"
    Kkeep=$K; K="$W/rm-$c"; RM_NO_INSMOD=$nox NM_STUB_NO_DRIVER=1 inst; rc=$?; K=$Kkeep
    got=$(grep -E '^(ksud insmod|apd insmod|lkmloader) ' "$L" | head -1 | sed -E 's/^(ksud insmod|apd insmod|lkmloader) .*/\1/')
    { [ "$want" = lkmloader ] || [ "$rc" -eq 0 ]; } && [ "$got" = "$want" ] && ! grep -v "^$want " "$L" | grep -q 'insmod ' &&
        ok "customize.sh: loader with $c on PATH is $want" || { bad "customize.sh loader with $c (rc=$rc, first: $got, want $want)"; cat "$L"; }
    reset_state; echo NEW > "$M/lkm/nomount.ko"
    RM_NO_INSMOD=$nox NM_STUB_NO_DRIVER=1 PATH="$W/rm-$c:$PATH" sh "$M/post-fs-data.sh" > "$W/script.out" 2>&1; rc=$?
    got=$(grep -E '^(ksud insmod|apd insmod|lkmloader) ' "$L" | head -1 | sed -E 's/^(ksud insmod|apd insmod|lkmloader) .*/\1/')
    { [ "$want" = lkmloader ] || [ "$rc" -eq 0 ]; } && [ "$got" = "$want" ] && ! grep -v "^$want " "$L" | grep -q 'insmod ' &&
        ok "post-fs-data.sh: loader with $c on PATH is $want" || { bad "post-fs-data.sh loader with $c (rc=$rc, first: $got, want $want)"; cat "$W/script.out" "$L"; }
done
grep -q '^rm -rf /data/adb/nomount/ ' "$R/module/uninstall.sh" && grep -q 'NOMOUNT_DATA/nomount-fallback.ko' "$R/module/common.sh" &&
    ok "uninstall.sh removes the data dir that holds the fallback ko" || bad "fallback ko not under the uninstalled data dir"
# both boot scripts load at once (no lock): the other one's driver arrives during this load, which then
# answers "File exists"; that driver is kept (no rmmod) and boot goes on
for race in KSUD_RACE LKM_RACE; do
    reset_state; echo NEW > "$M/lkm/nomount.ko"
    if [ "$race" = KSUD_RACE ]; then
        NM_STUB_NO_DRIVER=1 KSUD_RACE=1 PATH="$K:$PATH" sh "$M/post-fs-data.sh" > "$W/script.out" 2>&1; rc=$?
    else
        NM_STUB_NO_DRIVER=1 LKM_RACE=1 sh "$M/post-fs-data.sh" > "$W/script.out" 2>&1; rc=$?
    fi
    if [ "$rc" -eq 0 ] && [ ! -e "$D/disable" ] && ! grep -q '^rmmod' "$L" && [ -e "$L.loaded" ]; then ok "post-fs-data.sh: driver loaded meanwhile ($race) is kept"
    else bad "post-fs-data.sh driver loaded meanwhile, $race (rc=$rc)"; cat "$W/script.out" "$L"; fi
done
rm -f "$M/lkm/nomount.ko"

# a driver that names its build after the version ("22 (1165)"): only the leading number counts, just below and at the
# version the installer asks for
reset_state; old_module OLD; : > "$W/proc-modules"; export NM_STUB_VER='21 (1165)'
inst; rc=$?
if [ "$rc" -ne 0 ] && grep -qxF 'ABORT: ! Built-in driver v21 incompatible (v22 required)' "$W/inst.out"; then ok "customize.sh: a driver one version too old is refused, whatever its build number"
else bad "customize.sh driver version 21 with a build number (rc=$rc)"; cat "$W/inst.out"; fi
for v in '22 (1)' '24 (1165)'; do
    reset_state; old_module OLD; : > "$W/proc-modules"; export NM_STUB_VER="$v"
    inst; rc=$?
    if [ "$rc" -eq 0 ] && ! grep -q 'ABORT\|incompatible' "$W/inst.out"; then ok "customize.sh: a driver that answers '$v' is taken"
    else bad "customize.sh: driver version '$v' (rc=$rc)"; cat "$W/inst.out"; fi
done
unset NM_STUB_VER

# --- the installer's root manager and its last words (customize.sh)
unset KSUD_OK KSUD_EXISTS KSUD_RACE KSUD_KMI UNAME_R INST_ARCH INST_KO
# which manager runs the installer: APatch exports APATCH=true and no KSU, KernelSU and its forks export KSU=true, and each
# appends its own bin folder to PATH. nm belongs into the bin folder of the manager that runs. /data/adb of the installer
# points into the test folder. inst_as <places of ksud and apd> [VAR=value ...]; a place is ksu or ap (the manager's bin
# folder), ksud or apd (a folder on PATH); NoMount is built in, so no driver is loaded
A="$W/adb"
inst_as() {
    rm -rf "$A" "$W/as-path" "$W/as"; mkdir -p "$A/ksu" "$A/ap" "$W/as-path" "$W/as/bin" "$W/as/lkm"
    for place in $1; do
        case $place in ksu) f="$A/ksu/bin/ksud" ;; ap) f="$A/ap/bin/apd" ;; *) f="$W/as-path/$place" ;; esac
        mkdir -p "${f%/*}"; printf '#!/bin/sh\n[ "$1" = -h ] && { echo "  module    Manage modules"; exit 0; }\nexit 1\n' > "$f"; chmod +x "$f"
    done
    shift
    [ -z "${AS_OLD_LINK:-}" ] || { mkdir -p "$AS_OLD_LINK"; ln -s /nonexistent/nm "$AS_OLD_LINK/nm"; }
    cp "$K/uname" "$W/as-path/"; cp "$M/bin/nm" "$W/as/bin/nm-arm64"; cp "$M/lkm/lkmloader" "$W/as/bin/lkmloader-arm64"
    sed "s|/data/adb|$A|g" "$R/module/common.sh" > "$W/as/common.sh"
    sed "s|/data/adb|$A|g" "$R/module/customize.sh" > "$W/as-customize.sh"
    : > "$W/proc-modules"
    (unset KSU APATCH NOMOUNT_ROOT_BIN_DIR NOMOUNT_OLD_MODPATH
     env "$@" PATH="${AS_STUB:+$AS_STUB:}$W/as-path:$PATH" MODPATH="$W/as" ARCH=arm64 NOMOUNT_PROC_MODULES="$W/proc-modules" \
        sh -c 'ui_print() { echo "$*"; }; set_perm() { :; }; abort() { echo "ABORT: $*"; exit 1; }; . "$1"' sh "$W/as-customize.sh") > "$W/inst.out" 2>&1
}
nm_linked() { [ "$(readlink "$A/$1/bin/nm" 2>/dev/null)" = "$A/modules/nomount/bin/nm" ]; }
while IFS='|' read -r name places vars; do
    reset_state
    # shellcheck disable=SC2086
    inst_as "$places" $vars; rc=$?
    # the manager it names is the one it links for, and the leftover's folder gets no link
    if [ "$rc" -eq 0 ] && nm_linked ap && [ ! -L "$A/ksu/bin/nm" ] && grep -qxF -- '- Root implementation: APatch' "$W/inst.out" &&
       ! grep -q 'Root implementation: KernelSU' "$W/inst.out"; then ok "customize.sh: APatch with $name -> nm linked into APatch's bin folder"
    else bad "customize.sh: APatch with $name -> nm linked into APatch's bin folder (rc=$rc)"; cat "$W/inst.out"; fi
done <<'EOF2'
a leftover ksud in KernelSU's folder|ap apd ksu|APATCH=true
a leftover ksud on PATH|ap apd ksud|APATCH=true
a leftover ksud in both places and no apd to be found|ksu ksud|APATCH=true APATCH_VER_CODE=11142
EOF2
# the manager named by its variable, or by its tool when neither variable is set (ksud first)
while IFS='|' read -r name places vars want; do
    reset_state
    # shellcheck disable=SC2086
    inst_as "$places" $vars; rc=$?
    case $want in ksu) other=ap; says=KernelSU ;; ap) other=ksu; says=APatch ;; esac
    if [ "$rc" -eq 0 ] && nm_linked "$want" && [ ! -L "$A/$other/bin/nm" ] && grep -qxF -- "- Root implementation: $says" "$W/inst.out" &&
       grep -qxF -- '- Symlink created.' "$W/inst.out"; then ok "customize.sh: $name -> $says, nm linked there only"
    else bad "customize.sh: $name -> $says, nm linked there only (rc=$rc)"; cat "$W/inst.out"; fi
done <<'EOF2'
APatch alone|ap apd|APATCH=true|ap
APatch, no apd to be found||APATCH=true|ap
KernelSU alone|ksu ksud|KSU=true|ksu
KernelSU with a leftover apd in both places|ksu ksud ap apd|KSU=true|ksu
KernelSU with a leftover apd, no ksud to be found|ap apd|KSU=true|ksu
a KernelSU fork with a variable of its own and a leftover apd|ksu ksud ap apd|KSU=true KSU_SUKISU=true|ksu
no variable, ksud and apd on PATH|ksud apd|NONE=|ksu
no variable, ksud in its folder and apd on PATH|ksu apd|NONE=|ksu
no variable, only apd on PATH|apd|NONE=|ap
no variable, only apd in its folder|ap|NONE=|ap
EOF2
reset_state; inst_as "" NONE=; rc=$?
if [ "$rc" -ne 0 ] && grep -qxF 'ABORT: ! Unsupported root env' "$W/inst.out" && [ -f "$W/as/bin/nm-arm64" ] && ! nm_linked ksu && ! nm_linked ap; then
    ok "customize.sh: no variable and no tool of a manager -> refused, nothing changed"
else bad "customize.sh: no variable and no tool of a manager (rc=$rc)"; cat "$W/inst.out"; fi
# a link that an earlier install left is replaced; a link that cannot be made does not stop the install
for c in "ap APATCH" "ksu KSU"; do
    d=${c% *}; reset_state; AS_OLD_LINK="$A/$d/bin"; inst_as "$d" "${c#* }=true"; rc=$?; AS_OLD_LINK=
    if [ "$rc" -eq 0 ] && nm_linked "$d"; then ok "customize.sh: an older nm link in $d/bin is replaced"
    else bad "customize.sh: an older nm link in $d/bin (rc=$rc)"; cat "$W/inst.out"; fi
done
mkdir -p "$W/lnfail"; printf '#!/bin/sh\necho "ln: cannot create link: Read-only file system" >&2\nexit 1\n' > "$W/lnfail/ln"; chmod +x "$W/lnfail/ln"
reset_state; AS_STUB="$W/lnfail"; inst_as ap APATCH=true; rc=$?; AS_STUB=
if [ "$rc" -eq 0 ] && grep -qF "! Failed to create 'nm' symlink" "$W/inst.out" && grep -qxF -- '- Installation complete.' "$W/inst.out"; then
    ok "customize.sh: nm link not made -> said, install goes on"
else bad "customize.sh: nm link not made (rc=$rc)"; cat "$W/inst.out"; fi
# an install that took APatch for KernelSU left its link in the other folder: uninstall clears both
rm -rf "$A"; mkdir -p "$A/ksu/bin" "$A/ap/bin" "$A/nomount"; touch "$A/ksu/bin/ksud" "$A/ap/bin/apd"
ln -s "$A/modules/nomount/bin/nm" "$A/ksu/bin/nm"; ln -s "$A/modules/nomount/bin/nm" "$A/ap/bin/nm"
sed "s|/data/adb|$A|g" "$R/module/uninstall.sh" > "$W/as-uninstall.sh"; sh "$W/as-uninstall.sh" > "$W/script.out" 2>&1; rc=$?
if [ "$rc" -eq 0 ] && [ ! -L "$A/ksu/bin/nm" ] && [ ! -L "$A/ap/bin/nm" ] && [ -e "$A/ksu/bin/ksud" ] && [ -e "$A/ap/bin/apd" ]; then
    ok "uninstall.sh: nm links of both managers removed, their own tools kept"
else bad "uninstall.sh: nm links of both managers (rc=$rc)"; cat "$W/script.out"; fi

# what the installer says at its end. A driver runs that this module has no file of (self-built and flashed without a
# reboot since, or loaded by hand): the next boot has nothing to load, so "ready" is wrong; the install still completes.
# old_none: the installed module as the manager leaves it until the reboot; old_noko: an installed module without a driver;
# old_gone: no installed module; old_fallback: as old_none, with a boot fallback of an earlier install, which this one drops
old_none() { rm -rf "$W/old"; mkdir -p "$W/old"; cp "$R/module/module.prop" "$W/old/"; : > "$W/old/update"; }
old_noko() { old_module x; rm "$W/old/lkm/nomount.ko"; }
old_gone() { rm -rf "$W/old"; }
old_fallback() { old_none; echo OLD > "$D/nomount-fallback.ko"; }
driver_runs() { echo 'nomount 65536 0 - Live 0x0' > "$W/proc-modules"; }
# the output as one line, without the frame of a warning box
said() { tr '\n*' '  ' < "$W/inst.out" | tr -s ' '; }
# the warning, however it is worded: one sentence says the driver is not this module's, one what is missing after a reboot
warned() {
    no="(^|[^a-z])(not|no|without|cannot|unless|until|[a-z]+n't)[^a-z.!]" mod='(this|the) (module|zip)' boot='(reboot|next boot|restart)'
    said | grep -qiE "$no([^.!]*[^a-z.!])?$mod|$mod[^.!]*$no" && said | grep -qiE "$no([^.!]*[^a-z.!])?$boot|$boot[^.!]*$no"
}
I="$W/inst" other=nomount-android14-6.1.ko fits=nomount-android15-6.6.ko
for c in "old_none $other 23" "old_noko $other 23" "old_none $fits 22" "old_noko $fits 23" "old_gone $other 23" "old_fallback $other 23"; do
    set -- $c; reset_state; $1; driver_runs
    (export INST_KO=$2 NM_STUB_VER=$3; inst); rc=$?
    case $1 in
        old_none) n="installed module not yet in place" ;; old_gone) n="no installed module" ;;
        old_fallback) n="old boot fallback left" ;; *) n="installed module without a driver file" ;;
    esac
    case $2 in "$other") n="$n, no driver for this kernel in the zip" ;; *) n="$n, the zip's driver is refused" ;; esac
    if [ "$rc" -eq 0 ] && [ ! -e "$I/lkm/nomount.ko" ] && ! grep -q 'ready for injection' "$W/inst.out" && warned &&
       ! grep -q '^ABORT' "$W/inst.out"; then ok "customize.sh: foreign driver runs, $n -> warns of the next reboot, not ready"
    else bad "customize.sh: foreign driver runs, $n -> warns of the next reboot, not ready (rc=$rc)"; cat "$W/inst.out"; fi
    # everything after the message is still done
    if [ "$rc" -eq 0 ] && [ -L "$W/root-bin/nm" ] && [ -x "$I/bin/nm" ] && grep -qxF -- '- Installation complete.' "$W/inst.out"; then
        ok "customize.sh: foreign driver runs, $n -> install completes"
    else bad "customize.sh: foreign driver runs, $n -> install completes (rc=$rc)"; cat "$W/inst.out"; fi
done
set --
# such an install still leaves safe mode and clears the mark of an unfinished boot
reset_state; old_none; driver_runs; touch "$D/disable"; echo other-boot > "$D/.booting"
(export INST_KO=$other; inst); rc=$?
if [ "$rc" -eq 0 ] && [ ! -e "$D/disable" ] && [ ! -e "$D/.booting" ]; then ok "customize.sh: foreign driver runs, no driver file -> safe mode and boot mark cleared"
else bad "customize.sh: foreign driver runs, no driver file, safe mode (rc=$rc)"; cat "$W/inst.out"; fi
# the ends with a driver for the next boot keep their words and do not warn:
# <name>|<installed module>|<runs: lkm, builtin or none>|<driver in the zip>|<loader's answer>|<driver version>|<message>
while IFS='|' read -r name old runs ko loader ver want; do
    reset_state; case $old in with) old_module OLD ;; *) $old ;; esac
    if [ "$runs" = lkm ]; then driver_runs; else : > "$W/proc-modules"; fi
    (export INST_KO="$ko" NM_STUB_VER="$ver"; [ "$runs" != none ] || export NM_STUB_NO_DRIVER=1
     case $loader in exists) export KSUD_EXISTS=1 ;; ok:*) export KSUD_OK="${loader#ok:}" ;; esac; inst); rc=$?
    case $want in ABORT*) good=1 ;; *) good=0 ;; esac
    if [ "$rc" -eq "$good" ] && grep -qF "$want" "$W/inst.out" && ! warned && ! said | grep -qiE 'not (a )?part of this module|not start after' &&
       { case $want in *ready*) true ;; *) ! grep -q 'ready for injection' "$W/inst.out" ;; esac; }; then ok "customize.sh: $name -> its own message"
    else bad "customize.sh: $name -> its own message (rc=$rc, want: $want)"; cat "$W/inst.out"; fi
done <<EOF2
running driver, none in the zip, file in the installed module|with|lkm|$other|no|23|[OK] System is ready for injection.
running driver, the zip's refused, file in the installed module|with|lkm|$fits|no|22|[OK] System is ready for injection.
foreign driver runs, the zip's cannot be tried beside it|old_none|lkm|$fits|exists|23|[OK] Update staged. Reboot to activate the new driver.
foreign driver too old, the zip's staged|old_none|lkm|$fits|exists|21|[!] A newer driver is staged for the next boot.
foreign driver too old, none in the zip|old_none|lkm|$other|no|21|ABORT: ! Kernel driver v21 incompatible (v22 required)
NoMount built in, no installed module|old_none|builtin|$other|no|22|[OK] System is ready for injection.
NoMount built in and too old|old_none|builtin|$other|no|21|ABORT: ! Built-in driver v21 incompatible (v22 required)
no driver, the zip's loads|old_none|none|$fits|ok:$fits|23|[OK] System is ready for injection.
no driver, the zip's refused, the installed one restored|with|none|$fits|ok:lkm/nomount.ko|23|[OK] System is ready for injection.
no driver, none in the zip, no installed file|old_noko|none|$other|no|23|ABORT: ! Kernel module not detected
EOF2

# bootloop_check runs twice per boot (metamount.sh and post-fs-data.sh); here boot_id is unreadable
# and the wall clock ticks between the calls: the fallback is the boot time from /proc/stat
printf '#!/bin/sh\nn=$(cat "$NM_DATE_FILE" 2>/dev/null || echo 1000); echo $((n + 1)) > "$NM_DATE_FILE"; echo "$n"\n' > "$S/date"
chmod +x "$S/date"
mkdir -p "$W/catstub"; printf '#!/bin/sh\n[ "$1" = /proc/sys/kernel/random/boot_id ] && exit 1\nexec /bin/cat "$@"\n' > "$W/catstub/cat"; chmod +x "$W/catstub/cat"
no_boot_id_check() { PATH="$W/catstub:$PATH" NM_DATE_FILE="$W/date.n" sh -c 'MODDIR=$1; . "$MODDIR/common.sh"; bootloop_check && bootloop_check' sh "$M" > "$W/script.out" 2>&1; }
reset_state; no_boot_id_check; rc=$?
if [ "$rc" -eq 0 ] && [ ! -e "$D/disable" ] && grep -qx 'fallback-[0-9][0-9]*' "$D/.booting"; then ok "bootloop_check: two calls in one boot without boot_id"
else bad "bootloop_check without boot_id, same boot (rc=$rc)"; cat "$W/script.out"; fi
reset_state; echo other-boot > "$D/.booting"; no_boot_id_check; rc=$?
if [ "$rc" -eq 1 ] && [ -e "$D/disable" ]; then ok "bootloop_check: unfinished previous boot detected without boot_id"
else bad "bootloop_check without boot_id, previous boot (rc=$rc)"; cat "$W/script.out"; fi
rm -f "$S/date"
# a module disabled after the boot script checked the flag (the other script disabled it) is not a bootloop;
# no return path keeps the boot lock (fd 9) open
lock_check() { MODDIR=$M sh -c '. "$MODDIR/common.sh"; bootloop_check; rc=$?; ( : >&9 ) 2>/dev/null && echo fd9-open; exit $rc' > "$W/script.out" 2>&1; }
reset_state; echo other-boot > "$D/.booting"; touch "$D/disable"; lock_check; rc=$?
if [ "$rc" -eq 1 ] && ! grep -q 'Bootloop Prevented' "$M/module.prop" && [ "$(cat "$D/.booting")" = other-boot ] && ! grep -q fd9-open "$W/script.out"; then
    ok "bootloop_check: disabled module is not a bootloop, lock released"
else bad "bootloop_check disabled module (rc=$rc)"; cat "$W/script.out"; fi
reset_state; echo other-boot > "$D/.booting"; lock_check; rc=$?
if [ "$rc" -eq 1 ] && [ -e "$D/disable" ] && grep -q 'Bootloop Prevented' "$M/module.prop" && ! grep -q fd9-open "$W/script.out"; then
    ok "bootloop_check: bootloop disables the module, lock released"
else bad "bootloop_check bootloop lock (rc=$rc)"; cat "$W/script.out"; fi
reset_state; lock_check; rc=$?
if [ "$rc" -eq 0 ] && [ -s "$D/.booting" ] && ! grep -q fd9-open "$W/script.out"; then ok "bootloop_check: first call of a boot, lock released"
else bad "bootloop_check first call lock (rc=$rc)"; cat "$W/script.out"; fi
# /data so full that the marker stays empty: NoMount runs without the guard (Ivan's decision) and says so in the kernel log
reset_state; rc=0
MODDIR=$M sh -c '. "$MODDIR/common.sh"; klogerr() { echo "ERR $*"; }; BOOT_SEMAPHORE=/dev/full; bootloop_check' > "$W/script.out" 2>&1 || rc=$?
if [ "$rc" -eq 0 ] && [ "$(grep -c '^ERR .*boot loop' "$W/script.out")" -eq 1 ]; then ok "bootloop_check: the marker cannot be written: it goes on and logs that the guard is off"
else bad "bootloop_check without room for the marker (rc=$rc)"; cat "$W/script.out"; fi
reset_state; rc=0
MODDIR=$M sh -c '. "$MODDIR/common.sh"; klogerr() { echo "ERR $*"; }; bootloop_check' > "$W/script.out" 2>&1 || rc=$?
if [ "$rc" -eq 0 ] && ! grep -q '^ERR' "$W/script.out"; then ok "bootloop_check: with the marker written it logs no error"
else bad "bootloop_check with room logs an error (rc=$rc)"; cat "$W/script.out"; fi
# the rules dump with no driver answering logs that and sends no rule list; boot-completed.sh still ends 0
reset_state; echo some-boot > "$D/.booting"; touch "$D/dump_rules"
NM_STUB_NO_DRIVER=1 run_script boot-completed.sh; rc=$?
if [ "$rc" -eq 0 ] && [ ! -e "$D/.booting" ] && ! grep -q '^rule' "$L" && grep -q '^log .*rules dump aborted' "$L"; then ok "boot-completed.sh: rules dump without a driver is skipped"
else bad "boot-completed.sh dump without driver (rc=$rc)"; cat "$W/script.out" "$L"; fi

# --- an install that loads the driver (customize.sh) and the saved exclusions. A boot in Safe Mode, or one on which the driver did
# not load, leaves no driver, so service.sh has nobody to give them to; the zip installed again loads one and ends Safe Mode, and a
# module can be loaded from then on without a reboot. $LI/adb stands for /data/adb, with the installed module in modules/nomount and
# the files of the zip in modules_update/nomount; the real scripts, sourced as the installer does it, the real nm and the fake driver,
# which answers from the moment on in which ksud or lkmloader has loaded it, and is empty then.
SCC=$(command -v cc || command -v gcc || command -v clang || true)
LI="$W/li"; LA="$LI/adb"; LM="$LA/modules"; LN="$LA/modules_update/nomount"; LD="$LA/nomount"; mkdir -p "$LI/bin" "$LI/scripts"
if [ -n "$SCC" ] && [ -d /etc ] && "$SCC" -std=gnu11 -w -Dsyscall=nm_test_syscall -Dmain=nm_main "-DNM_MODULES_DIR=\"$LM\"" -DNM_DEFAULT_TARGETS='"etc"' -c "$R/userspace/src/nm.c" -o "$LI/nm.o" 2> "$LI/cc.out" &&
   "$SCC" -std=gnu11 -w "$R/tests/nm_fake_driver.c" "$LI/nm.o" -o "$LI/nm-real" 2>> "$LI/cc.out"; then
    lto=; have timeout && lto="timeout 30"
    # what the driver has: "<uids> / <isolated switch>"
    li_nm() { NM_FAKE_STATE="$LI/state" "$LI/nm-real" "$@"; }
    li_has() { echo "$(li_nm uid list | tr -dc '0-9,' | tr ',' '\n' | sort -n | tr '\n' ' ')/ $(li_nm uid block_isolated)"; }
    # nm: LI_REFUSE is a word of the command lines that fail, LI_SILENT=1 a new nm that the driver does not understand, LI_STOP the
    # number of the call at which the phone goes off. full: was Safe Mode on when the driver had all of $LI/want for the first time?
    cat > "$LI/nm-wrap" <<'EOF2'
#!/bin/sh
LI=@LI@; PATH=@PATH@
echo "$*" >> "$LI/calls"
[ "$(grep -c '' "$LI/calls")" != "${LI_STOP:-0}" ] || { kill -9 "$(cat "$LI/pid")"; exit 1; }
[ -e "$LI/loaded" ] || export NM_FAKE_ABSENT=1
[ -z "${LI_SILENT:-}" ] || ! grep -q '^# of the zip$' "$0" || export NM_FAKE_ABSENT=1
case " $* " in *" ${LI_REFUSE:-none} "*) echo 'nm: the driver refused the request: errno 12' >&2; exit 1 ;; esac
export NM_FAKE_STATE="$LI/state"
"$LI/nm-real" "$@"; rc=$?
if [ "$1" = uid ] && [ $# -gt 2 ] && [ ! -e "$LI/full" ]; then
    has="$("$LI/nm-real" uid list 2> /dev/null | tr -dc '0-9,' | tr ',' '\n' | sort -n | tr '\n' ' ')/ $("$LI/nm-real" uid block_isolated 2> /dev/null)"
    [ "$has" != "$(cat "$LI/want")" ] || { [ -e "$LI/adb/nomount/disable" ] && echo on || echo off; } > "$LI/full"
fi
exit "$rc"
EOF2
    # ksud insmod <ko> and lkmloader <ko>: a driver whose path has LI_KO in it loads, unless one runs
    cat > "$LI/loader" <<'EOF2'
#!/bin/sh
LI=@LI@; PATH=@PATH@
case ${0##*/}:$1 in
    ksud:-h) echo '  insmod  Load a kernel module'; exit 0 ;;
    ksud:insmod) ko=$2 ;;
    ksud:*) exit 1 ;;
    *) ko=$1 ;;
esac
case $ko in *"${LI_KO:-none}"*) ;; *) echo 'insmod: Invalid module format'; exit 1 ;; esac
[ ! -e "$LI/loaded" ] || { echo 'insmod: File exists'; exit 1; }
rm -f "$LI/state"/*; echo 'nomount 65536 0 - Live 0x0' > "$LI/proc"; : > "$LI/loaded"
EOF2
    for f in nm-wrap loader; do sed -e "s|@LI@|$LI|" -e "s|@PATH@|${PATH#"$S:"}|" "$LI/$f" > "$LI/$f.new"; mv "$LI/$f.new" "$LI/$f"; chmod +x "$LI/$f"; done
    printf '#!/bin/sh\n[ "$1" = -r ] && echo 6.6.50-android15-8-g0000000\n' > "$LI/bin/uname"; printf '#!/bin/sh\nexit 0\n' > "$LI/bin/sync"; chmod +x "$LI/bin/uname" "$LI/bin/sync"
    cp "$R/module/module.prop" "$LI/scripts/"
    for f in "$R"/module/*.sh; do
        sed -e "s|/data/adb|$LA|g" -e "s|/data/system/|$LI/system/|g" -e "s|/proc/modules|$LI/proc|g" -e "s|>>* */dev/kmsg|>> $LI/kmsg|g" -e 's|/system/bin/toybox|false|g' "$f" > "$LI/scripts/${f##*/}"
    done
    # a phone with the module installed, no driver, the module fonts, and the zip's files in place. In the standalone mode of BusyBox
    # uname is the one of this PC, so the zip has a driver for its kernel too
    li_new() {
        rm -rf "${LI:?}/adb" "${LI:?}/state" "${LI:?}/system"; rm -f "$LI/loaded" "$LI/full"
        mkdir -p "$LM/fonts/etc" "$LD" "$LI/state" "$LI/system" "$LA/modules_update"
        for f in calls proc kmsg out; do : > "$LI/$f"; done
        echo id=fonts > "$LM/fonts/module.prop"; echo x > "$LM/fonts/etc/nm-font"
        cp -R "$LI/scripts" "$LM/nomount"; mkdir "$LM/nomount/bin" "$LM/nomount/lkm"; cp "$LI/nm-wrap" "$LM/nomount/bin/nm"; cp "$LI/loader" "$LM/nomount/lkm/lkmloader"; echo OLD > "$LM/nomount/lkm/nomount.ko"
        cp -R "$LI/scripts" "$LN"; mkdir "$LN/bin" "$LN/lkm"; { cat "$LI/nm-wrap"; echo '# of the zip'; } > "$LN/bin/nm-arm64"; chmod +x "$LN/bin/nm-arm64"; cp "$LI/loader" "$LN/bin/lkmloader-arm64"
        for f in "nomount-android15-6.6" "nomount-$(uname -r | cut -d. -f1,2)"; do echo NEW > "$LN/lkm/$f.ko"; done
        printf '%s' "$li_apps" > "$LD/.exclusion_list.json"; : > "$LD/.block_isolated_uids"; cp "$LI/loader" "$LI/bin/ksud"
        unset LI_KO LI_REFUSE LI_SILENT LI_STOP
    }
    li_env() { (unset NOMOUNT_DATA NOMOUNT_MODULES_DIR NOMOUNT_PROC_MODULES NOMOUNT_OLD_MODPATH NOMOUNT_ROOT_BIN_DIR PACKAGES_LIST KSU APATCH; export PATH="$LI/bin:$PATH"; "$@"); }
    li_boot() { for f in post-fs-data metamount service boot-completed; do li_env $lto sh "$LM/nomount/$f.sh"; done >> "$LI/out" 2>&1; }
    # li_install [VAR=value]: the installer goes on behind customize.sh, which it has read with "." ($want: what the driver is to have)
    li_install() {
        : > "$LI/calls"; echo "$want" > "$LI/want"
        # shellcheck disable=SC2086
        li_env env "${1:-KSU=true}" MODPATH="$LN" ARCH=arm64 BOOTMODE=true $lto $li_sh -c 'ui_print() { echo "$*"; }; set_perm() { chmod "$4" "$1"; }; abort() { echo "ABORT: $*"; exit 1; }
            echo $$ > "$2"; . "$1"; echo "the installer goes on"' sh "$LN/customize.sh" "$LI/pid" >> "$LI/out" 2>&1
    }
    li_say() { li_bad="$li_bad [$at: $*]"; }
    li_want() { got=$(li_has); [ "$got" = "$want" ] || li_say "the driver has '$got', wanted '$want'"; }
    # li_done <driver file for the next boot> [manager]: what every install leaves that is not refused
    li_done() {
        grep -qxF -- '- Installation complete.' "$LI/out" && grep -qx 'the installer goes on' "$LI/out" && ! grep -q '^ABORT' "$LI/out" || li_say "the install does not end as ever: $(tail -n 3 "$LI/out" | tr '\n' ' ')"
        [ ! -e "$LD/disable" ] && [ ! -e "$LD/.booting" ] || li_say "Safe Mode or the boot mark is left: $(ls -A "$LD" | tr '\n' ' ')"
        [ "$(readlink "$LA/${2:-ksu}/bin/nm" 2> /dev/null)" = "$LM/nomount/bin/nm" ] && [ -x "$LN/bin/nm" ] || li_say "nm is not linked"
        [ "$(cat "$LN/lkm/nomount.ko" 2> /dev/null)" = "$1" ] || li_say "the driver file for the next boot is '$(cat "$LN/lkm/nomount.ko" 2>&1)', wanted '$1'"
    }
    li_before() { [ "$(cat "$LI/full" 2> /dev/null)" = on ] || li_say "the driver did not have all of it when Safe Mode ended"; }
    # the Load button of the page after the install, with the nm of the installed module
    li_button() { li_env "$LM/nomount/bin/nm" module load "$LM/fonts" > /dev/null 2>&1; grep -q nm-font "$LI/state/rules" || li_say "the module is not loaded"; li_want; }
    li_list() { printf "$1" > "$LD/.exclusion_list.json"; } # the text is a format, as in xl_list
    li_end() { if [ -z "$li_bad" ]; then ok "$1$li_in"; else bad "$1$li_in:$(printf %s "$li_bad" | cut -c 1-1800)"; fi; li_bad=; }
    li_bad=''; li_bank='{"uid":"10123","label":"Bank ] B","pkg":"p.bank"}'; li_apps="[$li_bank]"
    li_zip=modules_update/nomount/lkm/nomount- li_old=modules_update/nomount/lkm/nomount.ko li_moved='p.bank 10301 0 /data/user/0/p.bank default 3003 0 1 1 @null'
    for li_sh in sh "env ASH_STANDALONE=1 busybox ash" mksh; do
        case $li_sh in *busybox*) li_t=busybox li_in=' (BusyBox)' ;; mksh) li_t=mksh li_in=' (mksh)' ;; *) li_t=sh li_in= ;; esac
        have "$li_t" || { skp "an install that loads the driver, in $li_t ($li_t missing)"; continue; }

        # - a boot in Safe Mode, then the install
        li_safe() { at=$1; li_new; : > "$LD/disable"; }
        li_safe 'an app and the isolated apps'; li_boot; [ ! -e "$LI/loaded" ] && [ -e "$LD/disable" ] || li_say "no boot in Safe Mode"
        export LI_KO=$li_zip; want='10123 / 1'; li_install; li_done NEW; li_want; li_before; li_button
        li_safe 'an app alone'; rm "$LD/.block_isolated_uids"; li_boot; export LI_KO=$li_zip; want='10123 / 0'; li_install; li_done NEW; li_want; li_before; li_button
        li_safe 'the isolated apps alone'; rm "$LD/.exclusion_list.json"; li_boot; export LI_KO=$li_zip; want='/ 1'; li_install; li_done NEW; li_want; li_before; li_button
        li_safe 'apps of two users'; li_list "[$li_bank,{\"uid\":\"1010456\",\"label\":\"B\",\"pkg\":\"p.b\"}]"; li_boot
        export LI_KO=$li_zip; want='10123 1010456 / 1'; li_install; li_done NEW; li_want; li_before; li_button
        li_safe 'APatch, loaded by lkmloader'; rm "$LI/bin/ksud"; li_boot; export LI_KO=$li_zip; want='10123 / 1'; li_install APATCH=true; li_done NEW ap; li_want; li_before; li_button
        li_end "install after a boot in Safe Mode: the driver that it loads has the saved exclusions and the isolated switch before Safe Mode ends"

        # - a boot on which the driver did not load
        at='no driver at boot'; li_new; li_boot; [ ! -e "$LI/loaded" ] && [ ! -e "$LD/disable" ] && grep -q 'LKM load failed' "$LI/kmsg" || li_say "no boot without a driver"
        export LI_KO=$li_zip; want='10123 / 1'; li_install; li_done NEW; li_want; li_button
        li_end "install after a boot without a driver: the one that it loads has the saved exclusions and the isolated switch"

        # - the saved list as service.sh takes it at boot
        li_safe 'the app was installed again'; echo "$li_moved" > "$LI/system/packages.list"; li_boot; export LI_KO=$li_zip; want='10301 / 1'; li_install; li_done NEW; li_want
        li_end "install that loads the driver: an excluded app that was installed again is excluded under the uid it has now"
        li_safe 'an entry that is no uid'; li_list "[$li_bank,{\"uid\":\"4294967296\"},{\"uid\":\"10456\"}]"; li_boot; export LI_KO=$li_zip; want='10123 10456 / 1'; li_install; li_done NEW; li_want
        li_safe 'a list that is cut off'; li_list "[$li_bank,{\"uid\":\"104"; li_boot; export LI_KO=$li_zip; want='10123 / 1'; li_install; li_done NEW; li_want
        li_safe 'an empty list file, the isolated apps'; li_list ''; li_boot; export LI_KO=$li_zip; want='/ 1'; li_install; li_done NEW; li_want
        li_end "install that loads the driver: what is right in a damaged list, and the isolated switch beside it, reach the driver"

        # - the driver of the zip does not load, the one of the installed module does: this install has loaded it too
        li_safe 'the driver of the installed module'; li_boot; export LI_KO=$li_old; want='10123 / 1'; li_install; li_done OLD; li_want; li_before
        li_end "install that loads the driver of the installed module again: it has the saved exclusions and the isolated switch before Safe Mode ends"

        # - what stays as it is. A driver that runs keeps what it has, here another app than the saved one
        want='10999 / 0'
        li_runs() { at=$1; li_new; : > "$LI/loaded"; li_nm uid add 10999; : > "$LD/disable"; echo other-boot > "$LD/.booting"; }
        li_lkm() { li_runs "$1"; echo 'nomount 65536 0 - Live 0x0' > "$LI/proc"; }
        li_lkm 'the new one is staged'; export LI_KO=$li_zip; li_install; li_done NEW; li_want; grep -q 'Update staged' "$LI/out" || li_say "not staged"
        li_lkm 'the new one is refused'; li_install; li_done OLD; li_want
        li_lkm 'none in the zip'; rm -f "$LN"/lkm/nomount-*.ko; li_install; li_done OLD; li_want
        li_runs 'built in'; li_install; [ ! -e "$LN/lkm" ] && grep -q 'built into the kernel' "$LI/out" || li_say "not taken for built in"; mkdir -p "$LN/lkm"; echo none > "$LN/lkm/nomount.ko"; li_done none; li_want
        li_lkm 'only the old nm talks to it'; export LI_SILENT=1; li_install; li_done OLD; li_want; ! grep -q '^# of the zip$' "$LN/bin/nm" && [ -x "$LN/bin/nmlock" ] || li_say "the old nm is not back"
        li_lkm 'too old, the new one is staged'; export LI_KO=$li_zip NM_FAKE_VERSION=21; li_install; unset NM_FAKE_VERSION; li_done NEW; li_want; grep -q 'this module requires v22' "$LI/out" || li_say "no warning"
        li_end "install while a driver runs, loaded or built in: it ends as ever and the driver keeps what it has"

        li_safe 'no driver loads'; li_boot; cp "$LD/.exclusion_list.json" "$LI/list"; want='/ 0'; li_install
        grep -qxF 'ABORT: ! Kernel module not detected' "$LI/out" && ! grep -q 'the installer goes on' "$LI/out" || li_say "no refusal"
        [ -e "$LD/disable" ] && [ -e "$LD/.block_isolated_uids" ] && cmp -s "$LD/.exclusion_list.json" "$LI/list" || li_say "the files have changed: $(ls -A "$LD" | tr '\n' ' ')"
        li_end "install without a driver that loads: refused, Safe Mode and the saved exclusions stay"

        at='first install'; li_new; rm -rf "${LI:?}/adb/nomount" "${LI:?}/adb/modules/nomount"; export LI_KO=$li_zip; li_install; li_done NEW; li_want; [ -z "$(ls -A "$LD")" ] || li_say "new files: $(ls -A "$LD" | tr '\n' ' ')"
        for l in '[]' '[]\n'; do
            li_safe "list $l"; rm "$LD/.block_isolated_uids"; li_list "$l"; export LI_KO=$li_zip; li_install; li_done NEW; li_want; [ "$(ls -A "$LD")" = .exclusion_list.json ] || li_say "other files: $(ls -A "$LD" | tr '\n' ' ')"
        done
        li_end "first install, or one with nothing excluded: the driver is loaded, excludes nobody and no file is made"
        for l in '' '\0\0\0\0' '[{"uid":"101' 'nothing'; do
            li_safe "list '$l'"; rm "$LD/.block_isolated_uids"; li_list "$l"; cp "$LD/.exclusion_list.json" "$LI/list"; export LI_KO=$li_zip; li_install; li_done NEW; li_want
            cmp -s "$LD/.exclusion_list.json" "$LI/list" || li_say "the list has changed"
        done
        li_end "install that loads the driver with a damaged list: it ends as ever and the list stays as it is"

        # - what goes wrong with the exclusions does not end the install
        want='10123 / 1'
        for l in uid 10123 block_isolated; do li_safe "the driver refuses $l"; export LI_KO=$li_zip LI_REFUSE=$l; li_install; li_done NEW; done
        li_safe 'no service.sh in the zip'; rm "$LN/service.sh"; export LI_KO=$li_zip; li_install; li_done NEW
        li_safe 'a list that is a folder'; rm "$LD/.exclusion_list.json"; mkdir "$LD/.exclusion_list.json"; export LI_KO=$li_zip; li_install; li_done NEW
        li_safe 'a list of apps that cannot be read'; mkdir "$LI/system/packages.list"; export LI_KO=$li_zip; li_install; li_done NEW
        li_safe 'the old driver is back, only the old nm talks to it'; export LI_KO=$li_old LI_SILENT=1; li_install; li_done OLD; [ -x "$LN/bin/nmlock" ] || li_say "no bin/nmlock"
        li_end "install that loads the driver: an exclusion or a switch that cannot be given to it does not end the install"

        # - the phone goes off at one of the calls of nm: the next boot gives the driver all of it, whatever the install had done
        want='10301 / 1'; n=1; while [ "$n" -le 8 ]; do
            li_safe "off at call $n of nm"; echo "$li_moved" > "$LI/system/packages.list"; export LI_KO=$li_zip LI_STOP=$n; li_install 2> /dev/null
            [ "$n" -gt 1 ] || ! grep -q 'the installer goes on' "$LI/out" || li_say "nothing was cut off"
            unset LI_STOP; rm -f "$LD/disable" "$LI/state"/*; : > "$LI/loaded"; li_boot; li_want; n=$((n + 1))
        done
        li_end "install that loads the driver is cut off: the saved exclusions are whole, the next boot gives them to the driver"
    done
    unset li_sh LI_KO LI_REFUSE LI_SILENT LI_STOP
else
    if [ -n "$SCC" ] && [ -d /etc ]; then bad "nm.c with the fake driver of the install does not build"; cat "$LI/cc.out"; else skp "an install that loads the driver (no C compiler or no /etc)"; fi
fi

# --- the bootloop guard over several boots: what a panic or a power cut leaves on the disk, and a full disk. $G/ram is
# /data/adb as the scripts see it, $G/disk what a crash leaves of it: only a sync brings one to the other (f2fs and ext4 do
# it on their own only up to minutes later). The stand-in ksud, lkmloader and nm keep a copy of the disk of the moment the
# driver is loaded (crash-driver) and the first module is injected (crash-module); g_crash starts the next boot from it.
B="$W/guard"; G="$B/phone"; GB="$B/stubs"; G136="$B/oldbox"; mkdir -p "$GB" "$G136"
g_base='A kernel-level VFS path redirection metamodule for KernelSU and APatch.'
cat > "$GB/g_disk" <<'EOF'
#!/bin/sh
# g_disk: the whole ram; g_disk <file>: its content and name; g_disk <folder>: its names (a file that was synced
# earlier, also under another name, with its content, else empty); g_disk -crash <copy>: keeps the disk of this moment
PATH=$G_PATH
if [ "$1" = -crash ]; then
    [ -e "$G/$2" ] || { cat "$G/ram/nomount/.booting" > "$G/$2.marker" 2>/dev/null; cp -a "$G/disk" "$G/$2"; }
    exit 0
fi
[ $# -gt 0 ] || { rm -rf "$G/disk"; cp -a "$G/ram" "$G/disk"; exit 0; }
f=$1; case $f in /*) ;; *) f=$PWD/$f ;; esac; f=${f%/.}; f=${f%/}
case $f in "$G/ram"|"$G/ram"/*) d=$G/disk${f#"$G/ram"} ;; *) exit 0 ;; esac
if [ -d "$f" ]; then
    mkdir -p "$d"
    for x in "$d"/* "$d"/.[!.]*; do [ ! -e "$x" ] || [ -e "$f/${x##*/}" ] || rm -rf "$x"; done
    for x in "$f"/* "$f"/.[!.]*; do
        [ -e "$x" ] || continue
        set -- $(ls -di "$x"); s=$G/synced/$1; y=$d/${x##*/}
        if [ -d "$x" ]; then mkdir -p "$y"
        elif [ -e "$s" ] && cmp -s "$s" "$x"; then cp "$s" "$y"
        elif [ ! -e "$y" ]; then : > "$y"; fi
    done
else
    mkdir -p "$G/synced" "${d%/*}"; set -- $(ls -di "$f"); cp "$f" "$G/synced/$1"; cp "$f" "$d"
fi
EOF
cat > "$GB/sync" <<'EOF'
#!/bin/sh
# sync and fsync as coreutils and busybox have them: no file: everything, -f: the filesystem of the files, else each
# file or folder; a file that is not there is an error. G_SYNC: fail, missing, slow (until the driver is loaded, at most a second)
me=${0##*/}; echo "$me $*" >> "$G/syncs"
case $G_SYNC in
    missing) echo "sh: $me: not found" >&2; exit 127 ;;
    fail) echo "$me: I/O error" >&2; exit 1 ;;
    slow) : > "$G/syncing"; i=0; while [ ! -e "$G/crash-driver" ] && [ "$i" -lt 10 ]; do sleep 0.1; i=$((i + 1)); done ;;
esac
fs='' n=0 rc=0
for a; do case $a in --file-system|-*f*) [ "$me" = fsync ] || fs=1 ;; -*) ;; *) n=$((n + 1)) ;; esac; done
if [ "$n" -eq 0 ]; then
    [ "$me" = sync ] || { echo "Usage: fsync [-d] FILE..." >&2; exit 1; }
    g_disk; exit 0
fi
for a; do
    case $a in -*) continue ;; esac
    # the scripts' /data is $G/ram here
    [ -n "$fs" ] && case $a in /data|/data/*) g_disk; continue ;; esac
    [ -e "$a" ] || { echo "$me: can't open '$a': No such file or directory" >&2; rc=1; continue; }
    if [ -n "$fs" ]; then g_disk; else g_disk "$a"; fi
done
exit "$rc"
EOF
cp "$GB/sync" "$GB/fsync"
cat > "$GB/dd" <<'EOF'
#!/bin/sh
(PATH=$G_PATH; exec dd "$@"); rc=$?
s='' of=''; for a; do case $a in conv=*fsync*|conv=*fdatasync*|oflag=*sync*) s=1 ;; of=*) of=${a#of=} ;; esac; done
[ -n "$s" ] && [ -n "$of" ] && [ "$rc" -eq 0 ] || exit "$rc"
exec fsync "$of"
EOF
printf '#!/bin/sh\nexec "$@"\n' > "$GB/busybox"
# G_FULL=1: no new file in the data folder, as f2fs without a free block
printf '#!/bin/sh\nfor a; do case $a in */ram/nomount/*) [ -z "$G_FULL" ] || [ -e "$a" ] || { echo "touch: $a: No space left on device" >&2; exit 1; } ;; esac; done\nPATH=$G_PATH; exec touch "$@"\n' > "$GB/touch"
# G_GREEDY=1: other programs take at once what a removal gives back on a disk where no file can be created
printf '#!/bin/sh\nPATH=$G_PATH; rm "$@"; rc=$?; i=0\n[ -z "$G_GREEDY" ] || while [ "$i" -lt 200 ] && (: > "$G/ram/fill-$$-$i") 2>/dev/null; do i=$((i + 1)); done\nexit "$rc"\n' > "$GB/rm"
printf '#!/bin/sh\necho "log $*" >> "$G/log"\n' > "$GB/log"
# G_LOADER=lkmloader: this ksud has no insmod; G_LOADER=none: no loader takes a driver; fallback: only the kept one loads
cat > "$GB/ksud" <<'EOF'
#!/bin/sh
case $1 in
    -h) [ "$G_LOADER" = lkmloader ] || echo "  insmod    Load a kernel module" ;;
    insmod) [ "$G_LOADER" = fallback ] && case $2 in */nomount/nomount-fallback.ko) G_LOADER=ksud ;; esac
        [ "$G_LOADER" = ksud ] || { echo "insmod: Invalid module format"; exit 1; }
        g_disk -crash crash-driver; echo "driver $2" >> "$G/log"; : > "$G/loaded" ;;
    *) exit 1 ;;
esac
EOF
cat > "$B/lkmloader" <<'EOF'
#!/bin/sh
[ "$G_LOADER" = lkmloader ] || { echo "lkmloader: Invalid module format"; exit 1; }
g_disk -crash crash-driver; echo "driver $1" >> "$G/log"; : > "$G/loaded"
EOF
cat > "$B/nm" <<'EOF'
#!/bin/sh
case "$1 ${2:-}" in
    "--try-lock "*) [ -z "$G_LOCK" ] || exec flock -n 0; exit 0 ;;
    "version "*) [ -e "$G/loaded" ] || exit 1; echo 23 ;;
    "module load") g_disk -crash crash-module; echo "inject ${3##*/}" >> "$G/log"; case ${3##*/} in "$G_BADMOD") exit 1 ;; esac ;;
    "rule list") echo '/system/a -> /data/adb/modules/alpha/system/a' ;;
esac
exit 0
EOF
# the tools of the busybox the root managers ship, on a full disk: sed, awk and grep do not notice a failed write and
# end with their usual status, so sed -i renames an empty file over the original. G_DIE=1: the script is killed when the
# new module.prop is there and not yet renamed. G_MEET: "first" renames its new module.prop when "second" has opened the
# output of its own, "second" reads the text only after that (each waits a second or two at most)
cat > "$G136/g_meet" <<'EOF'
#!/bin/sh
wait_for() { i=0; while [ ! -e "$G/meet-$1" ] && [ ! -e "$G/meet-done" ] && [ "$i" -lt "$2" ]; do sleep 0.1; i=$((i + 1)); done; }
case $G_MEET:$1 in
    first:rename) : > "$G/meet-ready"; wait_for reads 10 ;;
    first:renamed) : > "$G/meet-renamed" ;;
    second:read) : > "$G/meet-reads"; wait_for renamed 20 ;;
esac
EOF
cat > "$G136/sed" <<'EOF'
#!/bin/sh
me=${0##*/}; meet=${0%/*}/g_meet; PATH=$G_PATH
case "$*" in *description=*) case "$*" in *module.prop*) "$meet" read ;; esac ;; esac
if [ "$me" = sed ] && [ "$1" = -i ]; then
    shift; for f; do :; done
    t=$(mktemp "${f}XXXXXX" 2>/dev/null) || { echo "sed: can't create temp file '${f}XXXXXX': No space left on device" >&2; exit 1; }
    chmod "$(stat -c %a "$f")" "$t"; out=$(sed "$@") || exit
    printf '%s\n' "$out" 2>/dev/null > "$t"
    [ -z "$G_DIE" ] || { kill -9 "$(cat "$G/pid")"; exit 1; }
    "$meet" rename; mv -f "$t" "$f"; "$meet" renamed; exit 0
fi
out=$("$me" "$@"); rc=$?
[ -z "$out" ] || printf '%s\n' "$out" 2>/dev/null
exit "$rc"
EOF
cp "$G136/sed" "$G136/awk"; cp "$G136/sed" "$G136/grep"
cat > "$G136/mv" <<'EOF'
#!/bin/sh
meet=${0%/*}/g_meet; PATH=$G_PATH; for f; do :; done
case $f in */module.prop) ;; *) exec mv "$@" ;; esac
[ -z "$G_DIE" ] || { kill -9 "$(cat "$G/pid")"; exit 1; }
"$meet" rename; mv "$@"; rc=$?; "$meet" renamed; exit "$rc"
EOF
chmod +x "$GB"/* "$G136"/* "$B/nm" "$B/lkmloader"
# the steps of the rows, also for the shell with a full disk of its own below
cat > "$B/lib.sh" <<'EOF'
export G GB G136 G_PATH="$PATH" NOMOUNT_DATA="$G/ram/nomount" NOMOUNT_MODULES_DIR="$G/ram/modules"
export G_SYNC='' G_LOADER=ksud G_LOCK='' G_BADMOD=none G_DIE='' G_FULL='' G_MEET='' G_GREEDY=''
gm="$G/ram/modules/nomount"
# into $G/ram, which may be a mount of its own; everything is on the disk
g_new() {
    rm -rf "$G"/crash* "$G/synced" "$G/disk" "$G/ram/modules" "$G/ram/nomount" "$G"/sync* "$G"/meet* "$G/log" "$G/out" "$G/loaded" "$G/slept"
    mkdir -p "$gm/bin" "$gm/lkm" "$G/ram/modules/alpha" "$G/ram/nomount"; : > "$G/syncs"; : > "$G/log"
    for f in common post-fs-data metamount service boot-completed; do
        # $G/boot_id is this boot's id (not through a stand-in for cat: some shells have their own)
        sed "s|/proc/sys/kernel/random/boot_id|$G/boot_id|g" "$R/module/$f.sh" > "$gm/$f.sh"
    done
    # a function, not a stand-in: some shells have their own sleep
    { echo 'sleep() { echo "$1" >> "$G/slept"; command sleep "$@"; }'; cat "$gm/common.sh"; } > "$G/common"; mv "$G/common" "$gm/common.sh"
    cp "$R/module/module.prop" "$gm/"; cp "$B/nm" "$gm/bin/"; cp "$B/lkmloader" "$gm/lkm/"; echo NEW > "$gm/lkm/nomount.ko"
    chmod 755 "$gm/bin/nm" "$gm/lkm/lkmloader"; chmod 644 "$gm/module.prop"; g_checkpoint
}
g_checkpoint() { "$GB/g_disk"; }
# a script as the root manager starts it: umask 0
g_run() { (umask 0; PATH="${G_OLDBOX:+$G136:}$GB:$PATH"; export PATH; exec sh -c 'echo $$ > "$G/pid"; exec sh "$1"' sh "$gm/$1") >> "$G/out" 2>&1; }
g_start() { rm -rf "$G"/crash* "$G/loaded"; echo "boot-$1" > "$G/boot_id"; : > "$G/log"; [ -z "${G_BUILTIN:-}" ] || : > "$G/loaded"; }
g_boot() { g_start "$1"; g_run post-fs-data.sh; g_run metamount.sh; }
g_complete() { g_run service.sh; g_run boot-completed.sh; }
g_crash() { [ -d "$G/$1" ] && rm -rf "$G/ram" && cp -a "$G/$1" "$G/ram"; }
g_injected() { [ "$(grep '^inject' "$G/log")" = 'inject alpha' ]; }
g_held() { ! grep -q '^inject\|^driver' "$G/log"; }
g_safe() { [ -e "$G/ram/nomount/disable" ]; }
# module.prop is the shipped one with this description
g_text() {
    while IFS= read -r l; do case $l in description=*) l="description=$1" ;; esac; printf '%s\n' "$l"; done < "$R/module/module.prop" > "$G/want"
    cmp -s "$G/want" "$gm/module.prop"
}
g_files() { (cd "$G/ram" && find . | sort); }
g_show() { echo "     data: $(ls -A "$G/ram/nomount" | tr '\n' ' ')module: $(ls -A "$gm" | tr '\n' ' ')log: $(tr '\n' ',' < "$G/log")"; grep '^desc' "$gm/module.prop" | sed 's/^/     /'; }
EOF
# a file system that is really full: a small tmpfs over $G/ram, in a user namespace of its own; its rows run beside the
# others, in a folder of their own
cat > "$B/full.sh" <<'EOF'
G_OLDBOX=1; . "$B/lib.sh"
g_row() { if [ "$2" -eq 0 ]; then echo "ok boot guard: $1"; else echo "bad boot guard: $1"; g_show; fi; }
# $1: "blocks <n>": n blocks stay free, files can be created (ext4); "files": no new file can be created (f2fs)
fill() {
    if [ "$1" = blocks ]; then
        for i in 1 2 3; do echo x > "$G/ram/room$i"; done
        dd if=/dev/zero of="$G/ram/fill" bs=1024 2>/dev/null
        i=0; while [ "$i" -lt "$2" ]; do i=$((i + 1)); rm "$G/ram/room$i"; done
    else i=0; while [ "$i" -lt 200 ] && (: > "$G/ram/fill$i") 2>/dev/null; do i=$((i + 1)); done; fi
}
unfill() { rm -f "$G"/ram/fill* "$G"/ram/room*; }
# a new small disk after one completed boot
fresh() {
    umount "$G/ram" 2>/dev/null; mount -t tmpfs -o size=512k,nr_inodes=80 none "$G/ram" || exit 2
    if [ -d "$G/first" ]; then cp -a "$G/first/." "$G/ram/"
    else g_new; g_boot first; g_complete; cp -a "$G/ram" "$G/first"; fi
}
is_full() { ! (echo x > "$G/ram/probe") 2>/dev/null; r=$?; rm -f "$G/ram/probe"; return $r; }
fresh; fill blocks 0; is_full || exit 2; fresh; fill files; is_full || exit 2
for room in "blocks 0" "blocks 1" "blocks 2" files; do
    case $room in "blocks 0") n="on a full disk" ;; "blocks 1") n="with one free block" ;; "blocks 2") n="with two free blocks" ;; *) n="where no file can be created" ;; esac
    for state in good bad none loop; do
        [ "$room:$state" != "blocks 2:bad" ] && [ "$room:$state" != "blocks 2:none" ] || continue
        fresh; old=$g_base; [ "$state" != good ] || old='[⚠️ Injection completed with errors (see dmesg)] \n'"$g_base"
        case $state in
            good) G_BADMOD=alpha; g_boot a; G_BADMOD=none; g_complete; new=$g_base; w="a boot without errors" ;;
            bad) new='[⚠️ Injection completed with errors (see dmesg)] \n'"$g_base"; w="a module that failed" ;;
            none) new='[❌ Kernel not patched or module failed to load] \n'"$g_base"; w="a boot without a driver" ;;
            loop) g_boot a; new='[🚨 Bootloop Prevented] \n'"$g_base"; w="Safe Mode after an unfinished boot" ;;
        esac
        g_text "$old" || exit 2
        fill $room
        case $state in bad) G_BADMOD=alpha ;; none) G_LOADER=none ;; esac
        g_boot b; G_BADMOD=none G_LOADER=ksud
        g_text "$old" || g_text "$new"; g_row "module.prop is whole after $w $n" $?
    done
done
# usual boots again: no temporary file of the full disk is left
fresh; g_boot a; g_complete; g_files > "$G/files"; rc=0
for room in "blocks 0" files; do
    fresh; fill $room; g_boot a; g_complete; unfill; g_boot b; g_complete; g_files > "$G/files-full"; cmp -s "$G/files" "$G/files-full" || rc=1
done
g_row "a full disk leaves no temporary file for good" $rc
for room in "blocks 0" files; do
    n="$([ "$room" = files ] && echo 'no marker can be created' || echo 'the marker stays empty')"
    fresh; fill $room; rc=0
    for b in a b; do g_boot $b; g_injected && ! g_safe || rc=1; done
    g_complete; g_boot c; g_injected && ! g_safe || rc=1
    g_row "a full disk alone does not stop NoMount ($n)" $rc
    n="$([ "$room" = files ] && echo 'where no file can be created' || echo 'without a free block')"
    fresh; g_boot a; fill $room; rc=0
    for b in b c; do g_boot $b; g_held || rc=1; g_complete; done
    unfill; g_boot d; g_held || rc=1
    g_row "Safe Mode holds on every boot on a disk $n" $rc
    rm -f "$G/ram/nomount/disable"; g_complete; g_boot e; g_injected && ! g_safe; g_row "removing the flag ends Safe Mode that began on a disk $n" $?
done
fresh; g_boot a; fill files; G_GREEDY=1; rc=0
for b in b c; do g_boot $b; g_held || rc=1; g_complete; done
G_GREEDY=''; unfill; g_boot d; g_held || rc=1
g_row "Safe Mode holds on every boot when others take the room of each removed file" $rc
echo done
EOF
g_full=''
if have unshare && unshare -Urm true 2>/dev/null; then
    export R B G GB G136 g_base; mkdir -p "$B/small/ram"
    G="$B/small" unshare -Urm sh "$B/full.sh" > "$B/full" 2> "$B/full.err" & g_full=$!
fi

(
. "$B/lib.sh"
g_row() { if [ "$2" -eq 0 ]; then echo "ok boot guard: $1"; else echo "bad boot guard: $1"; g_show; fi; }

# a panic at once: only what was synced by then is there on the next boot
for G_LOADER in ksud lkmloader fallback; do
    case $G_LOADER in ksud) n="the root manager's loader" ;; lkmloader) n="the bundled loader" ;; *) n="the kept fallback driver" ;; esac
    g_new; [ "$G_LOADER" != fallback ] || { echo OLD > "$G/ram/nomount/nomount-fallback.ko"; g_checkpoint; }
    g_boot a; g_crash crash-driver; rc=$?; g_boot b; [ "$rc" -eq 0 ] && g_held && g_safe
    g_row "a panic while the driver loads ($n) turns on Safe Mode on the next boot" $?
done
G_LOADER=ksud
g_new; g_start a; g_run metamount.sh; g_crash crash-driver; rc=$?; g_boot b; [ "$rc" -eq 0 ] && g_held && g_safe
g_row "a panic while metamount.sh loads the driver turns on Safe Mode on the next boot" $?
g_new; G_BUILTIN=1; g_boot a; g_crash crash-module; rc=$?; g_boot b; G_BUILTIN=; [ "$rc" -eq 0 ] && g_held && g_safe
g_row "a panic while a built-in driver gets the first module turns on Safe Mode on the next boot" $?
# the second script starts while the first one still waits for its sync
if command -v flock >/dev/null 2>&1; then
    g_new; g_start a; G_LOCK=1 G_SYNC=slow
    { g_run post-fs-data.sh; : > "$G/first-done"; } & i=0
    while [ ! -e "$G/syncing" ] && [ ! -e "$G/first-done" ] && [ "$i" -lt 100 ]; do sleep 0.1; i=$((i + 1)); done
    g_run metamount.sh; wait; rm -f "$G/first-done"; G_LOCK='' G_SYNC=''; g_injected; started=$?
    g_crash crash-driver; rc=$?; g_boot b; [ "$started:$rc" = 0:0 ] && g_held && g_safe
    g_row "both boot scripts at the same moment: a panic while the driver loads turns on Safe Mode on the next boot" $?
else echo "skp boot guard: both boot scripts at the same moment (flock missing)"
fi
# Android's start brought the marker to the disk, the boot completes, then the power is cut
g_new; g_boot a; g_checkpoint; g_complete; g_crash disk; g_boot b; g_injected && ! g_safe
g_row "a power cut after a completed boot is no bootloop" $?

# a boot without a driver that completed, then a power cut; the marker of that boot may be on the disk by now
g_new; G_LOADER=none; g_boot a; g_held; rc=$?; g_complete; g_crash disk; G_LOADER=ksud; g_boot b; [ "$rc" -eq 0 ] && g_injected && ! g_safe
g_row "a power cut after a completed boot without a driver is no bootloop" $?
g_new; g_boot a; cat "$G/crash-driver.marker" "$G/crash-module.marker" "$G/crash-driver/nomount/.booting" "$G/crash-module/nomount/.booting" > "$G/markers"
[ "$(cat "$G/markers")" = "$(printf 'boot-a\nboot-a\nboot-a\nboot-a')" ] && g_injected && [ "$(cat "$G/ram/nomount/.booting")" = boot-a ]
g_row "the marker holds this boot's id, on the disk too, before the driver is loaded and before the first module" $?
g_new; rc=0
for b in a b c; do g_boot $b; g_injected && ! g_safe || rc=1; g_complete; [ ! -e "$G/ram/nomount/.booting" ] || rc=1; done
g_start d; g_run metamount.sh; g_injected && g_run post-fs-data.sh && g_injected && ! g_safe || rc=1
g_row "completed boots follow each other, the second script of a boot goes on in either order" $rc
g_new; g_boot a; g_checkpoint; g_crash disk; g_boot b; g_held && g_safe; rc=$?; g_complete
g_boot c; [ "$rc" -eq 0 ] && g_held && g_safe && [ ! -e "$G/ram/nomount/.booting" ]
g_row "one unfinished boot is enough for Safe Mode, a completed boot in Safe Mode does not end it" $?
g_new; g_boot a; g_checkpoint; g_start b; g_run post-fs-data.sh; g_crash disk; g_boot c; g_held && g_safe
g_row "a power cut right after Safe Mode came on: the next boot is in Safe Mode" $?
# ext4 can leave the marker of an older version empty after a crash, a full disk as well
g_new; : > "$G/ram/nomount/.booting"; g_boot a; g_injected && ! g_safe && [ "$(cat "$G/ram/nomount/.booting")" = boot-a ]
g_row "an empty marker counts as none and gets this boot's id" $?

# a sync that fails or is not there stops nothing
for G_SYNC in fail missing; do
    g_new; : > "$G/ram/nomount/dump_rules"
    g_start a; g_run post-fs-data.sh; rc=$?; g_run metamount.sh; rc=$rc:$?; g_injected; rc=$rc:$?; g_run boot-completed.sh; rc=$rc:$?
    [ "$rc" = 0:0:0:0 ] && [ ! -e "$G/ram/nomount/.booting" ] && ! g_safe && grep -q 'rules dump end' "$G/log" && g_text "$g_base"
    g_row "the boot goes on and completes with a sync that $([ $G_SYNC = fail ] && echo fails || echo 'is missing')" $?
done
# the stage before the injection is blocking and has about 10 seconds: two seconds of waiting are allowed
for G_SYNC in fail missing; do
    g_new; g_boot a; : >> "$G/slept"; g_injected && awk '{ s += $1 } END { exit s > 2 }' "$G/slept"
    g_row "the boot does not wait for a sync that $([ $G_SYNC = fail ] && echo fails || echo 'is missing')" $?
done; G_SYNC=
g_new; g_boot a; g_complete; one=$(wc -l < "$G/syncs")
g_new; for m in b c d e f; do mkdir "$G/ram/modules/$m"; done; g_boot a; g_complete; many=$(wc -l < "$G/syncs")
[ "$(grep -c '^inject' "$G/log")" -eq 6 ] && [ "$one" -eq "$many" ]
g_row "more modules do not mean more syncs in a boot" $?
g_new; : > "$G/ram/nomount/dump_rules"; g_start a; : > "$G/loaded"; g_run boot-completed.sh && grep -q 'rules dump end' "$G/log" && [ ! -e "$G/ram/nomount/.booting" ]
g_row "boot-completed.sh without a marker ends without an error and still dumps the rules" $?

# the Safe Mode flag cannot be created
g_new; g_boot a; G_FULL=1; g_boot b; g_held; rc=$?; g_complete; g_boot c; g_held || rc=1; g_complete; G_FULL=; g_boot d; g_held || rc=1
g_row "Safe Mode holds on every boot when its flag cannot be created" $rc
for how in "the flag is removed" "the module is installed again"; do
    g_new; g_boot a; G_FULL=1; g_boot b; g_complete; G_FULL=
    case $how in *flag*) rm -f "$G/ram/nomount/disable" ;; *) (export NM_STUB_NO_DRIVER= ; inst) ;; esac
    g_boot c; g_injected && ! g_safe; rc=$?; g_complete; g_boot d; [ "$rc" -eq 0 ] && g_injected && ! g_safe
    g_row "Safe Mode of a full disk ends when $how" $?
done

# module.prop, byte for byte
g_new; g_boot a; g_text "$g_base"; g_row "description after a boot without errors: the shipped module.prop" $?
g_complete; G_BADMOD=alpha; g_boot b; g_text '[⚠️ Injection completed with errors (see dmesg)] \n'"$g_base"; g_row "description after a module that failed" $?
g_complete; G_BADMOD=none G_LOADER=none; g_boot c; g_text '[❌ Kernel not patched or module failed to load] \n'"$g_base"; g_row "description of a boot without a driver" $?
g_complete; G_LOADER=ksud; g_boot d; g_boot e; g_text '[🚨 Bootloop Prevented] \n'"$g_base"; g_row "description of Safe Mode after an unfinished boot" $?
rm -f "$G/ram/nomount/disable"; g_boot f; g_text "$g_base"; g_row "the shipped description is back after Safe Mode" $?
# a full disk where others take what an emptied file gives back: files can be created and emptied, not one byte written
for state in good bad none loop; do
    g_new; old=$g_base new=$g_base
    case $state in
        good) G_BADMOD=alpha; g_boot a; old='[⚠️ Injection completed with errors (see dmesg)] \n'"$g_base"; w="a boot without errors" ;;
        bad) g_boot a; new='[⚠️ Injection completed with errors (see dmesg)] \n'"$g_base"; w="a module that failed" ;;
        none) g_boot a; new='[❌ Kernel not patched or module failed to load] \n'"$g_base"; w="a boot without a driver" ;;
        loop) g_boot a; new='[🚨 Bootloop Prevented] \n'"$g_base"; w="Safe Mode after an unfinished boot" ;;
    esac
    G_BADMOD=none; [ "$state" = loop ] || g_complete; g_text "$old"; rc=$?
    case $state in bad) G_BADMOD=alpha ;; none) G_LOADER=none ;; esac
    g_start b; G_OLDBOX=1; (trap '' XFSZ; ulimit -f 0; g_run post-fs-data.sh; g_run metamount.sh) 2>/dev/null
    G_OLDBOX='' G_BADMOD=none G_LOADER=ksud; g_text "$old" || g_text "$new" || rc=1
    g_row "module.prop is whole after $w when nothing can be written" $rc
done
# the same with the umask of the root manager, by every place that writes it
g_new; rc=0; g_boot a; m=$(ls -l "$gm/module.prop" | cut -c1-10); g_boot b; m="$m $(ls -l "$gm/module.prop" | cut -c1-10)"
g_new; G_BADMOD=alpha; g_boot a; m="$m $(ls -l "$gm/module.prop" | cut -c1-10)"; G_BADMOD=none
[ "$m" = '-rw-r--r-- -rw-r--r-- -rw-r--r--' ]; rc=$?; g_row "a rewritten module.prop keeps its mode" $rc
g_new; g_start a; G_LOADER=none G_OLDBOX=1 G_MEET=first
{ g_run post-fs-data.sh; : > "$G/meet-done"; } & i=0
while [ ! -e "$G/meet-ready" ] && [ ! -e "$G/meet-done" ] && [ "$i" -lt 100 ]; do sleep 0.1; i=$((i + 1)); done
G_MEET=second; g_run metamount.sh; : > "$G/meet-done"; wait; G_LOADER=ksud G_OLDBOX='' G_MEET=''
g_text "$g_base" || g_text '[❌ Kernel not patched or module failed to load] \n'"$g_base"
g_row "both boot scripts rewrite module.prop at the same moment: it stays whole" $?
# killed while the new module.prop waits for its rename: whole, and no file more than after usual boots
g_new; g_boot a; g_complete; g_boot b; g_complete; g_files > "$B/files"
g_new; g_boot a; g_complete; G_OLDBOX=1 G_DIE=1; g_boot b; G_OLDBOX='' G_DIE=''; g_text "$g_base"; rc=$?; g_complete; g_boot c; g_complete
g_files > "$B/files-killed"; cmp -s "$B/files" "$B/files-killed" || rc=1; g_text "$g_base" || rc=1
g_row "a boot that ends while module.prop is rewritten leaves it whole and no temporary file for good" $rc
# customize.sh and the page source common.sh
g_new; g_files > "$B/files"; out=$(PATH="$GB:$PATH" MODDIR="$gm" sh -c '. "$MODDIR/common.sh"' 2>&1); rc=$?; g_files > "$B/files-sourced"
[ "$rc:$out" = 0: ] && cmp -s "$B/files" "$B/files-sourced" && [ ! -s "$G/syncs" ]
g_row "common.sh alone prints nothing, writes no file and does not sync" $?
) > "$B/rows" 2> "$B/err"
if [ -z "$g_full" ]; then echo "skp boot guard on a full disk (no user namespaces)" >> "$B/rows"
else
    wait "$g_full"
    if [ "$(tail -n 1 "$B/full")" = done ]; then grep -v '^done$' "$B/full" >> "$B/rows"
    elif grep -q '^mount: \|mounting' "$B/full.err"; then echo "skp boot guard on a full disk (no tmpfs in a user namespace)" >> "$B/rows"
    else echo "bad boot guard on a full disk: the rows did not run to their end" >> "$B/rows"; tail -n 5 "$B/full.err" >> "$B/rows"; fi
fi
while IFS= read -r l; do case $l in "ok "*|"bad "*|"skp "*) "${l%% *}" "${l#* }" ;; *) printf '%s\n' "$l" ;; esac; done < "$B/rows"

# --- metainstall.sh hot install of another module: when the update cannot be moved into place it must stay
# for the next boot (the old module is already deleted). The script's /data/adb paths are hardcoded, so
# this runs a copy with them pointed into $W; busybox is a stub whose mv fails. A script that gets the update into place
# without that mv may say that no reboot is needed.
MI="$W/mi"; mkdir -p "$MI/adb/modules/x" "$MI/adb/modules_update/x" "$MI/bin"
echo 'id=x old' > "$MI/adb/modules/x/module.prop"; echo 'id=x new' > "$MI/adb/modules_update/x/module.prop"
sed "s|/data/adb/|$MI/adb/|g" "$R/module/metainstall.sh" > "$MI/metainstall.sh"
printf '#!/bin/sh\ncase $1 in mv) echo "mv: rename failed: I/O error" >&2; exit 1 ;; esac\nexec "$@"\n' > "$MI/bin/busybox"; chmod +x "$MI/bin/busybox"
(unset KSU_HAS_HOT_INSTALL; PATH="$MI/bin:$PATH" KSU=true MODID=x MODULE_HOT_INSTALL_REQUEST=true \
    sh -c 'install_module() { :; }; ui_print() { echo "$*"; }; . "$1"' sh "$MI/metainstall.sh") > "$MI/out" 2>&1
if [ "$(cat "$MI/adb/modules_update/x/module.prop" 2>/dev/null)" = 'id=x new' ] &&
    { ! grep -q 'No need to reboot' "$MI/out" || [ "$(cat "$MI/adb/modules/x/module.prop" 2>/dev/null)" = 'id=x new' ]; }; then
    ok "metainstall.sh: failed hot install keeps the update for the next boot"
else bad "metainstall.sh failed hot install (update module.prop: $(cat "$MI/adb/modules_update/x/module.prop" 2>&1))"; cat "$MI/out"; fi

# --- metainstall.sh hot install of another module from the staged update to the next boot. The script runs as KernelSU
# before 3.3.2 runs it: its text behind the installer's in one "sh -c", then the manager copies module.prop from
# modules_update/<id> into modules/<id> and sets the update flag. HI is that phone: adb/ stands for /data/adb, nm is a
# stand-in that keeps the driver's rules. A rule holds its file, not the name: it follows a rename and is dead (the system
# file is missing) once the file is deleted; module load replaces the rule of a path, module unload deletes the rules of
# the paths that are in the folder at that time, but not one that leads into another module.
HI="$W/hi"; mkdir -p "$HI/shims" "$HI/zip" "$HI/tpl/modules/nomount/bin" "$HI/tpl/modules_update" "$HI/tpl/nomount" "$HI/tpl/ksu/bin"
hi_file() { mkdir -p "${1%/*}"; echo "$2" > "$1"; }
for t in "tpl/modules/snd old" "zip/snd new" "tpl/modules/ya other" "zip/ya other2"; do
    c=${t#* }; t="$HI/${t% *}"; hi_file "$t/module.prop" "id=${t##*/}"; echo "version=$c" >> "$t/module.prop"; hi_file "$t/service.sh" "# $c"
    case $t in */ya) hi_file "$t/system/etc/other.conf" "$c" ;; *) hi_file "$t/system/etc/both.conf" "$c"; hi_file "$t/system/lib/same.so" same ;; esac
done
hi_file "$HI/tpl/modules/snd/system/etc/dropped.conf" old; hi_file "$HI/zip/snd/system/etc/added.conf" new
cat > "$HI/zip/snd/hot.sh" <<'EOF'
echo "hot script starts in $0 with $(cat "${0%/*}/system/etc/both.conf")"
PATH=$HI_PATH; sleep 0.2
echo "hot script ends"
exit 3
EOF
hi_file "$HI/zip/only.scripts-1/module.prop" "id=only.scripts-1"; hi_file "$HI/zip/only.scripts-1/service.sh" "# new"
cp "$R"/module/*.sh "$R/module/module.prop" "$HI/tpl/modules/nomount/"
cat > "$HI/tpl/modules/nomount/bin/nm" <<'EOF'
#!/bin/sh
# rules: "<virtual path> <real path at the load> <pin>"; pins/<pin> is a hard link that keeps the inode of the rule's file
PATH=$HI_PATH; r="$HI/rules"
drop() { awk -v v="$1" '$1 != v' "$r" > "$r.new"; cat "$r.new" > "$r"; }
add() {
    [ -f "$2" ] || return 1
    drop "$1"; n=$(($(cat "$HI/pin.n") + 1)); echo "$n" > "$HI/pin.n"; ln "$2" "$HI/pins/$n" && echo "$1 $2 $n" >> "$r"
}
now() {
    [ "$1" != - ] || { echo -; return; }
    [ "$1" -ef "$HI/pins/$2" ] && { echo "$1"; return; }
    p=$(find "$HI/adb" -inum "$(ls -i "$HI/pins/$2" | awk '{ print $1 }')" | head -n 1); echo "${p:-$1 (deleted)}"
}
one() {
    d=$(cd "$2" 2>/dev/null && pwd -P) || return 1
    st=0
    [ "${HI_NM_FAIL:-}" != "$1" ] || return 1
    for f in $(cd "$d" && find system vendor product system_ext odm -type f 2>/dev/null); do
        # .remove, or .replace alone, hides its folder
        case $f in */.replace|*/.remove)
            if [ "$1" = unload ]; then [ "$(awk -v v="/${f%/*}" '$1 == v { print $2 }' "$r")" != - ] || drop "/${f%/*}"
            elif [ "${f##*/}" = .remove ] || [ "$(ls -A "$d/${f%/*}")" = .replace ]; then drop "/${f%/*}"; echo "/${f%/*} - 0" >> "$r"; fi
            continue ;;
        esac
        if [ "$1" = load ]; then add "/$f" "$d/$f" || st=1
        else case $(awk -v v="/$f" '$1 == v { print $2 }' "$r") in "$d"/*|"$HI/hand.conf"|-) drop "/$f" ;; esac; fi
    done
    return "$st"
}
case $1 in
    see) l=$(awk -v v="$2" '$1 == v { print $2, $3 }' "$r"); [ -n "$l" ] || { echo stock; exit 0; }
        f=$(now "${l% *}" "${l##* }"); if [ "$f" = - ]; then echo hidden; elif [ -f "$f" ]; then cat "$f"; else echo missing; fi; exit 0 ;;
    --try-lock) exit 0 ;;
esac
if [ -n "${HI_NO_DRIVER:-}" ]; then
    echo 'nm: no NoMount driver answered: errno 19' >&2
    [ "$1" = module ] && echo "nm_${2}_status=1" >&2
    exit 1
fi
rc=0
case "$1 ${2:-}" in
    version*|v*|-v*) echo 24 ;;
    "module load"|"module unload")
        if [ "${3:-}" = --all ]; then
            for m in "$HI"/adb/modules/*; do
                case " $* " in *" --only="*) case ",$(echo " $* " | sed 's/.* --only=\([^ ]*\) .*/\1/')," in *,"${m##*/}",*) ;; *) continue ;; esac ;; esac
                [ "${m##*/}" = nomount ] || [ -e "$m/disable" ] || [ -e "$m/remove" ] || [ -e "$m/skip_mount" ] || one "$2" "$m" || rc=1
            done
        else one "$2" "${3:-}" || rc=1; echo "nm_${2}_status=$rc" >&2; fi ;;
    "rule add") shift 2; [ "${1:-}" != --whiteout ] || { drop "$2"; echo "$2 - 0" >> "$r"; exit 0; }; while [ $# -ge 2 ]; do add "$1" "$2" || rc=1; shift 2; done ;;
    "rule del") shift 2; for v in "$@"; do drop "$v"; done ;;
    "rule clear"|clear*) : > "$r" ;;
    "rule list")
        json= mod= sep=; shift 2
        while [ $# -gt 0 ]; do case $1 in --json|json) json=1 ;; --mod=*) mod=${1#--mod=} ;; --mod) shift; mod=${1:-} ;; esac; shift; done
        case $mod in ""|/*) ;; *) mod="$HI/adb/modules/$mod" ;; esac
        [ -z "$json" ] || echo "["
        while read -r v f p; do
            f=$(now "$f" "$p")
            if [ "$f" = - ]; then
                # as nm: a whiteout is in the JSON too, but not with --mod
                if [ -n "$mod" ]; then :
                elif [ -n "$json" ]; then printf '%s  {\n    "virtual": "%s",\n    "whiteout": true\n  }' "$sep" "$v"; sep=",
"; else echo "$v (whiteout)"; fi
                continue
            fi
            case $f in "${mod:+$mod/}"*) ;; *) continue ;; esac
            if [ -n "$json" ]; then printf '%s  {\n    "virtual": "%s",\n    "real": "%s"\n  }' "$sep" "$v" "$f"; sep=",
"; else echo "$v -> $f"; fi
        done < "$r"
        [ -z "$json" ] || printf '\n]\n' ;;
    *) echo "NoMount CLI (nm) - Usage Guide:"; exit 1 ;;
esac
exit "$rc"
EOF
# the commands of the script. HI_MV_FAIL=all|live: a move fails (every one, or the one onto modules/<id>). HI_NO_ROOM=1: the
# disk has no room for a second copy of a module: cp stops half-way. HI_CRASH=1: a copy of adb/ is kept from before each
# command and from the middle of the ones that go file by file (a rename is one step).
cat > "$HI/shims/rm" <<'EOF'
#!/bin/sh
me=${0##*/}; PATH=$HI_PATH; say="$me $*"
files() { (cd "$1" && find . -type f | sort); }
keep() { cp -a "$1" "$HI/crash/$phase.$$.$2"; echo "$3 $say" | sed "s|$HI/adb/||g" > "$HI/crash/$phase.$$.$2.txt"; }
for last in "$@"; do :; done
if [ "$me" = mv ]; then
    case ${HI_MV_FAIL:-}:${last%/} in all:*|live:"$HI/adb/modules"|live:"$HI/adb/modules/$HI_ID") echo "mv: cannot rename: I/O error" >&2; exit 1 ;; esac
fi
[ -n "${HI_CRASH:-}${HI_NO_ROOM:-}" ] || exec "$me" "$@"
phase=run; [ -e "$HI/manager.$HI_ID" ] && phase=clean
t="$HI/crash.tmp.$$"; mkdir "$t"; cp -a "$HI/adb" "$t/was"
[ -z "${HI_CRASH:-}" ] || keep "$t/was" 0 "before"
"$me" "$@"; rc=$?
files "$HI/adb" > "$t/now.l"; files "$t/was" > "$t/was.l"
if [ "$me" = cp ] && [ -n "${HI_NO_ROOM:-}" ]; then
    comm -13 "$t/was.l" "$t/now.l" > "$t/new"; n=$(wc -l < "$t/new")
    if [ "$n" -gt 1 ]; then
        tail -n +2 "$t/new" | while IFS= read -r f; do rm -f "$HI/adb/$f"; done
        : > "$HI/adb/$(sed -n 2p "$t/new")"; files "$HI/adb" > "$t/now.l"
        echo "cp: write error: No space left on device" >&2; rc=1
    fi
fi
case $me:${HI_CRASH:-} in mv:*|*:) ;; *)
    sort -u "$t/was.l" "$t/now.l" | while IFS= read -r f; do cmp -s "$t/was/$f" "$HI/adb/$f" || echo "$f"; done > "$t/changed"
    n=$(wc -l < "$t/changed")
    for cut in 1 $((n - 1)); do
        [ "$n" -ge 2 ] && [ ! -d "$t/cut$cut" ] || continue
        cp -a "$t/was" "$t/cut$cut"
        head -n "$cut" "$t/changed" | while IFS= read -r f; do
            if [ -e "$HI/adb/$f" ]; then mkdir -p "$t/cut$cut/${f%/*}"; cp -a "$HI/adb/$f" "$t/cut$cut/$f"; else rm -f "$t/cut$cut/$f"; fi
        done
        keep "$t/cut$cut" "$cut" "in the middle ($cut of $n files) of"
    done ;;
esac
rm -rf "$t"
exit "$rc"
EOF
for t in mv cp ln mkdir rmdir touch cat find tar sync; do cp "$HI/shims/rm" "$HI/shims/$t"; done
# a pause ends early once the manager is done with the module: on the phone it has long finished by then
cat > "$HI/shims/sleep" <<'EOF'
#!/bin/sh
PATH=$HI_PATH; n=${1%%[!0-9]*}; n=$((${n:-0} * 10))
while [ "$n" -gt 0 ] && [ ! -e "$HI/manager.$HI_ID" ]; do sleep 0.1; n=$((n - 1)); done
EOF
# shellcheck disable=SC2016
printf '#!/bin/sh\nexec "$@"\n' > "$HI/shims/busybox"
chmod +x "$HI"/shims/* "$HI/tpl/modules/nomount/bin/nm"
# the installer's part: stages the update, sets the live folder's flags; HI_CUSTOMIZE is what the module's customize.sh does
cat > "$HI/installer" <<'EOF'
ui_print() { echo "$*"; }
sleep() { "$HI/shims/sleep" "$@"; }
install_module() {
    NVBASE=$HI/adb BOOTMODE=true MODID=$HI_ID MODPATH=$HI/adb/modules_update/$HI_ID MODULE_HOT_INSTALL_REQUEST=true
    ( PATH=$HI_PATH; live="$NVBASE/modules/$MODID"; cp -a "$HI/zip/$MODID" "$MODPATH"; mkdir -p "$live"; touch "$live/update"
      rm -rf "$live/remove" "$live/disable"; cp "$MODPATH/module.prop" "$live/module.prop" )
    eval "${HI_CUSTOMIZE:-:}"
    cd /
}
EOF
sed "s|/data/adb|$HI/adb|g" "$R/module/metainstall.sh" >> "$HI/installer"
printf '\nfalse\necho "installer goes on"\nexit 0\n' >> "$HI/installer"
export HI HI_PATH="$PATH"
hi_wait="cat"; have timeout && hi_wait="timeout 60 cat"
hi_nm() { "$HI/tpl/modules/nomount/bin/nm" "$@"; }
# hi_run [NAME=value ...]: a phone with the old versions injected, then the update of each module in HI_IDS; returns when
# the installer and all it left in the background have ended: each of them holds the pipe, on fd 8
hi_run() {
    rm -rf "$HI/adb" "$HI/pins" "$HI/crash" "$HI"/manager.*; mkdir "$HI/pins" "$HI/crash"; cp -a "$HI/tpl" "$HI/adb"
    ln -s "$HI/adb/modules/nomount" "$HI/adb/metamodule"; ln -s "$HI/adb/modules/nomount/bin/nm" "$HI/adb/ksu/bin/nm"
    : > "$HI/rules"; echo 0 > "$HI/pin.n"; : > "$HI/out"; : > "$HI/manager"
    hi_nm module load "$HI/adb/modules/snd" 2>/dev/null; hi_nm module load "$HI/adb/modules/ya" 2>/dev/null
    (
        unset KSU_HAS_HOT_INSTALL MODULE_HOT_INSTALL_REQUEST MODULE_HOT_RUN_SCRIPT MODID MODPATH MODDIR
        export KSU=true NOMOUNT_DATA="$HI/adb/nomount" NOMOUNT_MODULES_DIR="$HI/adb/modules" HI_IDS=snd
        for a in "$@"; do export "${a?}"; done
        eval "${HI_BEFORE:-:}"
        for HI_ID in $HI_IDS; do
            export HI_ID
            PATH="$HI/shims:$HI/adb/ksu/bin:$HI_PATH" sh -c "$(cat "$HI/installer")" 8>&1 >> "$HI/out" 2>&1 < /dev/null
            echo "exit $?" >> "$HI/manager"
            [ -z "${HI_CRASH:-}" ] || { cp -a "$HI/adb" "$HI/crash/run.end"; echo "after the script" > "$HI/crash/run.end.txt"; }
            live="$HI/adb/modules/$HI_ID"; mkdir -p "$live"
            cp "$HI/adb/modules_update/$HI_ID/module.prop" "$live/module.prop" 2>> "$HI/manager" || echo "no module.prop in modules_update" >> "$HI/manager"
            [ -f "$live/update" ] || : > "$live/update"
            [ -z "${HI_CRASH:-}" ] || { cp -a "$HI/adb" "$HI/crash/after.end"; echo "right after the installer" > "$HI/crash/after.end.txt"; }
            eval "${HI_AFTER:-:}"
            : > "$HI/manager.$HI_ID"
        done
    ) | $hi_wait > /dev/null
    case " $* " in *" HI_CRASH="*) cp -a "$HI/adb" "$HI/crash/clean.end"; echo "at the end" > "$HI/crash/clean.end.txt" ;; esac
}
# the next boot of the phone whose /data/adb is $1: the manager replaces each modules/<id> by modules_update/<id>
hi_boot() {
    for u in "$1"/modules_update/* "$1"/modules_update/.[!.]*; do
        [ -d "$u" ] || continue
        m="$1/modules/${u##*/}"; dis=; [ -e "$m/disable" ] && dis=1
        rm -rf "$m"; mv "$u" "$m"; [ -z "$dis" ] || touch "$m/disable"
    done
}
hi_files() { (cd "$1" && find . -type f ! -name module.prop ! -name update ! -name disable -exec grep -H '' {} + | sort); }
hi_old=$(hi_files "$HI/tpl/modules/snd"); hi_new=$(hi_files "$HI/zip/snd")
# which version of the module <$2, default snd> is in <$1>/modules: old, new, or what is there of it
hi_version() {
    d="$1/modules/${2:-snd}"; [ -s "$d/module.prop" ] || { echo "no module.prop"; return; }
    case $(hi_files "$d") in "$hi_new") echo new ;; "$hi_old") echo old ;; *) echo "only $(cd "$d" && find . -type f | sort | tr '\n' ' ')" ;; esac
}
hi_dirs() { (cd "$1/modules" && find . ! -name . -prune | sort | tr '\n' ' '); }
hi_see() { hi_seen=; for f in both added dropped other; do hi_seen="$hi_seen$f=$(hi_nm see "/system/etc/$f.conf") "; done; hi_seen="${hi_seen}same=$(hi_nm see /system/lib/same.so)"; }
hi_is() { # <row> <want> <got>
    if [ "$2" = "$3" ]; then ok "$1"; else bad "$1: want '$2', got '$3'"; sed 's/^/     /' "$HI/out" "$HI/manager"; fi
}
# v=true when what the script said about the reboot is so: none is needed and the new version is in place, or one is needed
hi_told() {
    if grep -q '^- No need to reboot!$' "$HI/out"; then v=$(hi_version "$HI/adb"); [ "$v" != new ] || v=true; grep -q '^! .*reboot' "$HI/out" && v="both messages"
    elif grep -q '^! .*reboot' "$HI/out"; then v=true; else v="no message"; fi
}
# what is in <$1>, a copy of adb/, beside the modules and the root manager's links
hi_beside() { (cd "$1" && find . \( -path ./modules -o -path ./metamodule -o -path ./ksu \) -prune -o -print | sort | tr '\n' ' '); }
# <phase>: the moments of that phase after which the next boot has neither the whole old nor the whole new version
hi_lost() {
    seen=0
    for t in "$HI/crash/$1".*.txt; do
        [ -f "$t" ] || continue
        seen=$((seen + 1)); c=${t%.txt}; hi_boot "$c"; v=$(hi_version "$c")
        case $v in old|new) [ "$(hi_dirs "$c")" = "./nomount ./snd ./ya " ] || echo "$(cat "$t"): a stray folder in modules: $(hi_dirs "$c");" ;; *) echo "$(cat "$t"): $v;" ;; esac
    done
    [ "$seen" -gt 0 ] || echo "no moment was looked at"
}

hi_run
hi_see
hi_is "hot install: a file the update changes shows its new content" "new same" "$(hi_nm see /system/etc/both.conf) $(hi_nm see /system/lib/same.so)"
hi_is "hot install: a file the update drops is stock again" stock "$(hi_nm see /system/etc/dropped.conf)"
hi_is "hot install: a file the update adds is injected" new "$(hi_nm see /system/etc/added.conf)"
hi_is "hot install: the rule of another module stays" other "$(hi_nm see /system/etc/other.conf)"
hi_is "hot install: the next boot is not taken for a boot loop, Safe Mode stays off" "" "$(cd "$HI/adb/nomount" && find . -name .booting -o -name disable)"
hi_is "hot install: the manager finds module.prop in modules_update, the installer goes on and ends with 0" "exit 0 1 version=new" \
    "$(tr '\n' ' ' < "$HI/manager")$(grep -c '^installer goes on$' "$HI/out") $(sed -n 2p "$HI/adb/modules/snd/module.prop")"
hi_is "hot install: it says that no reboot is needed" "1 1 0" \
    "$(grep -c '^- Module hot install requested!$' "$HI/out") $(grep -c '^- No need to reboot!$' "$HI/out") $(grep -c 'reboot to finish' "$HI/out")"
hi_is "hot install: some seconds later the update flag and modules_update/<id> are gone, the new version is there" "gone new ./nomount ./snd ./ya " \
    "$([ -e "$HI/adb/modules/snd/update" ] || [ -e "$HI/adb/modules_update/snd" ] || echo gone) $(hi_version "$HI/adb") $(hi_dirs "$HI/adb")"
hi_boot "$HI/adb"; hi_is "hot install: a restart after that keeps the new version" "new ./nomount ./snd ./ya " "$(hi_version "$HI/adb") $(hi_dirs "$HI/adb")"

# the moments a crash, a power loss or a restart can hit
hi_run HI_CRASH=1
hi_is "hot install: a crash at any moment of the script leaves the module whole" "" "$(hi_lost run)"
hi_is "hot install: a restart right after the installer leaves the module whole" "" "$(hi_lost after)"
hi_is "hot install: a crash while it tidies up leaves the module whole" "" "$(hi_lost clean)"
# what such a crash leaves beside the modules is still there at the next hot install: each such state once
rm -rf "$HI"/left*; hi_beside "$HI/tpl" > "$HI/left"; n=0
for t in "$HI/crash"/*.txt; do
    c=${t%.txt}; l=$(hi_beside "$c"); grep -qxF "$l" "$HI/left" && continue
    echo "$l" >> "$HI/left"; n=$((n + 1)); mv "$c" "$HI/left.$n"; rm -rf "$HI/left.$n/modules" "$HI/left.$n/metamodule" "$HI/left.$n/ksu"
done
lost=
for t in "$HI"/left.*; do
    [ -d "$t" ] || continue
    # shellcheck disable=SC2016
    hi_run "HI_LEFT=$t" HI_BEFORE='cp -a "$HI_LEFT/." "$HI/adb/"'; hi_told; hi_boot "$HI/adb"; b="$(hi_version "$HI/adb") $(hi_dirs "$HI/adb")"
    [ "$v $b" = "true new ./nomount ./snd ./ya " ] || lost="$lost with $(hi_beside "$t"): $v, then $b;"
done
hi_is "hot install after one that a crash cut off: the message is true, the next boot has the new version" "" "$lost"
hi_run HI_CRASH=1 HI_NO_ROOM=1
hi_is "hot install without room for a second copy: a crash at any moment leaves the module whole" "" "$(hi_lost run)$(hi_lost after)$(hi_lost clean)"
hi_run HI_NO_ROOM=1
hi_told; hi_boot "$HI/adb"; b=$(hi_version "$HI/adb")
hi_is "hot install without room for a second copy: the message is true, the next boot has the new version" "true new 1" "$v $b $(grep -c '^installer goes on$' "$HI/out")"

# first install: the installer has made modules/<id> with module.prop and the update flag only
hi_run HI_BEFORE='rm -r "$HI/adb/modules/snd"; : > "$HI/rules"; hi_nm module load "$HI/adb/modules/ya" 2>/dev/null'
hi_see; hi_is "hot install of a new module: its files are injected" "both=new added=new dropped=stock other=other same=same" "$hi_seen"

# the update brings a flag that keeps the module out, or Safe Mode is on: nothing of it is injected. The old version's folder is
# gone, so its rules have to go too: a system file must not be missing
for c in skip_mount disable remove "Safe Mode"; do
    # shellcheck disable=SC2016
    case $c in
        "Safe Mode") hi_run HI_BEFORE=': > "$HI/adb/nomount/disable"' ;;
        *) hi_run HI_CUSTOMIZE=": > \"\$MODPATH/$c\"" ;;
    esac
    hi_see
    case $hi_seen in *=new*) v=injected ;; *) v=out ;; esac
    hi_is "hot install with $c: nothing of the new version is injected, its folder is in place" "out new" "$v $(cat "$HI/adb/modules/snd/system/etc/both.conf")"
    hi_is "hot install with $c: the old version's files are stock again, none is missing" "both=stock added=stock dropped=stock other=other same=stock" "$hi_seen"
done

# when it does not run: the update waits for the next boot, the old version stays injected. HI_CUSTOMIZE runs after the request
hi_before="both=old added=stock dropped=old other=other same=same"
for c in "KSU=" "KSU=false" "KSU_HAS_HOT_INSTALL=true" "HI_CUSTOMIZE=unset MODULE_HOT_INSTALL_REQUEST" "HI_CUSTOMIZE=MODULE_HOT_INSTALL_REQUEST=false" \
    "HI_CUSTOMIZE=MODULE_HOT_INSTALL_REQUEST=1" "HI_CUSTOMIZE=MODID="; do
    hi_run "$c"; hi_see; v=$(hi_version "$HI/adb"); n=$(grep -ci 'reboot' "$HI/out"); d=$(hi_dirs "$HI/adb"); hi_boot "$HI/adb"
    hi_is "no hot install with ${c#HI_CUSTOMIZE=}: the old version stays injected, the next boot has the new one" "old ./nomount ./snd ./ya  $hi_before 0 new exit 0 " \
        "$v $d $hi_seen $n $(hi_version "$HI/adb") $(tr '\n' ' ' < "$HI/manager")"
done
for c in "" false; do
    hi_run "KSU_HAS_HOT_INSTALL=$c"
    hi_is "hot install with KSU_HAS_HOT_INSTALL='$c': it runs" "new 1" "$(hi_version "$HI/adb") $(grep -c '^- No need to reboot!$' "$HI/out")"
done
# shellcheck disable=SC2016
hi_run HI_CUSTOMIZE='rm -rf "$NVBASE/modules/$MODID"'
v=$(hi_version "$HI/adb"); hi_boot "$HI/adb"; hi_is "no hot install without a live folder: the update waits for the next boot" "only ./module.prop ./update  new 0" \
    "$v $(hi_version "$HI/adb") $(grep -ci reboot "$HI/out")"
# shellcheck disable=SC2016
hi_run HI_CUSTOMIZE='rm -rf "$MODPATH"'; hi_see
hi_is "no hot install without a staged update: the old version stays, installed and injected" "old 0 1 $hi_before" \
    "$(hi_version "$HI/adb") $(grep -ci reboot "$HI/out") $(grep -c '^installer goes on$' "$HI/out") $hi_seen"

# only the module's own rules change: not the ones of a module that is disabled from the next boot on, not one added by hand
echo hand > "$HI/hand.conf"
# shellcheck disable=SC2016
hi_run HI_BEFORE='touch "$HI/adb/modules/ya/disable"; hi_nm rule add /system/etc/hand.conf "$HI/hand.conf"'
hi_is "hot install: the rules of a module just disabled and a rule added by hand stay" "other hand" "$(hi_nm see /system/etc/other.conf) $(hi_nm see /system/etc/hand.conf)"

# a path that two modules have: the later one by name wins, as at boot, whatever the update does with it
hi_both='mkdir -p "$HI/adb/modules/$o/system/etc"; echo other > "$HI/adb/modules/$o/system/etc/both.conf"; echo "id=$o" > "$HI/adb/modules/$o/module.prop"; hi_nm module load "$HI/adb/modules/$o" 2>/dev/null'
hi_run o=ya HI_BEFORE="$hi_both"; hi_see
hi_is "hot install: a later module keeps the path both have" "both=other added=new dropped=stock other=other same=same" "$hi_seen"
# shellcheck disable=SC2016
hi_run o=ya HI_BEFORE="$hi_both" HI_CUSTOMIZE='rm "$MODPATH/system/etc/both.conf"'; hi_see
hi_is "hot install: a later module keeps the path that the update drops" "both=other added=new dropped=stock other=other same=same" "$hi_seen"
hi_run o=aa HI_BEFORE="$hi_both"; hi_see
hi_is "hot install: an earlier module does not get the path both have" "both=new added=new dropped=stock other=other same=same" "$hi_seen"
# shellcheck disable=SC2016
hi_run HI_BEFORE='for m in modules/snd modules_update/snd; do mkdir -p "$HI/adb/$m"; : > "$HI/adb/$m/skip_mount"; done
    hi_nm module unload "$HI/adb/modules/snd" 2>/dev/null; hi_nm rule add /system/etc/both.conf "$HI/hand.conf"' HI_CUSTOMIZE=': > "$MODPATH/skip_mount"'
hi_is "hot install of a module with skip_mount: a rule set by hand for one of its paths stays" hand "$(hi_nm see /system/etc/both.conf)"
# what the load and the unload of this module take from others comes back, and nothing else
# shellcheck disable=SC2016
hi_run HI_BEFORE='hi_nm rule add --whiteout /system/etc/both.conf; hi_nm rule add --whiteout /system/etc/added.conf; hi_nm rule add --whiteout /system/etc/dropped.conf'; hi_see
hi_is "hot install: a file that a later module or the user hides stays hidden" "both=hidden added=hidden dropped=hidden other=other same=same 1" "$hi_seen $(grep -c '^- No need to reboot!$' "$HI/out")"
# shellcheck disable=SC2016
hi_run HI_BEFORE='for v in both added dropped; do hi_nm rule add /system/etc/$v.conf "$HI/hand.conf"; done'; hi_see
hi_is "hot install: a rule set by hand for a path of the module stays" "both=hand added=hand dropped=hand other=other same=same" "$hi_seen"
# shellcheck disable=SC2016
hi_run HI_CUSTOMIZE='echo "d=\${0%/*}; mkdir \"\$d/gen\"; echo own > \"\$d/gen/both\"; $HI/adb/modules/nomount/bin/nm rule add /system/etc/both.conf \"\$d/gen/both\"" > "$MODPATH/set.sh"; MODULE_HOT_RUN_SCRIPT=set.sh'; hi_see
hi_is "hot install: a rule that the module's script sets for a path of the module stays" "both=own added=new dropped=stock other=other same=same" "$hi_seen"
# zb and zc come later: zb wins both.conf, zc wins the path that zb and zc have; zb has a file that is not injected
# shellcheck disable=SC2016
hi_run HI_BEFORE='for m in zb zc; do mkdir -p "$HI/adb/modules/$m/system/etc"; echo $m > "$HI/adb/modules/$m/system/etc/chain.conf"; done
    echo zb > "$HI/adb/modules/zb/system/etc/both.conf"; hi_nm module load "$HI/adb/modules/zb" 2>/dev/null; hi_nm module load "$HI/adb/modules/zc" 2>/dev/null
    : > "$HI/adb/modules/zb/skip_mount"; echo late > "$HI/adb/modules/zb/system/etc/late.conf"'; hi_see
hi_is "hot install: later modules get back the one path they lost, nothing else of them is loaded" "both=zb added=new dropped=stock other=other same=same zc stock" \
    "$hi_seen $(hi_nm see /system/etc/chain.conf) $(hi_nm see /system/etc/late.conf)"
# shellcheck disable=SC2016
hi_run HI_BEFORE='m="$HI/adb/modules/aa"; mkdir -p "$m/system/etc" "$m/gen"; echo aa > "$m/system/etc/added.conf"; hi_nm module load "$m" 2>/dev/null
    echo gen > "$m/gen/x"; hi_nm rule add /system/etc/both.conf "$m/gen/x"'; hi_see
hi_is "hot install: an earlier module gives a path to the new version, a rule of its script stays" "both=gen added=new dropped=stock other=other same=same" "$hi_seen"
# what only the old version hid is not hidden any more: a 0/0 device (a stand-in for it: making one needs root), a folder with .remove
# or with .replace alone. What another module hides that is injected at boot, or that comes later, is as at boot
hi_hide='hide() { mkdir -p "$1"; : > "$1/$2"; }; hi_nm module unload "$HI/adb/modules/snd" 2>/dev/null; rm "$HI/adb/modules/snd/system/etc/dropped.conf"'
# shellcheck disable=SC2016
hi_run HI_BEFORE="$hi_hide"'; hide "$HI/adb/modules/snd/system/etc/dropped.conf" .replace; hide "$HI/adb/modules/snd/system/etc/added.conf" .remove
    hi_nm module load "$HI/adb/modules/snd" 2>/dev/null; echo "$(hi_nm see /system/etc/dropped.conf) $(hi_nm see /system/etc/added.conf)" > "$HI/hid"'; hi_see
hi_is "hot install: what only the old version hid is stock again, or the new version's file" "hidden hidden both=new added=new dropped=stock other=other same=same" "$(cat "$HI/hid") $hi_seen"
# shellcheck disable=SC2016
hi_run HI_BEFORE="$hi_hide"'; for m in snd zb; do hide "$HI/adb/modules/$m/system/etc/dropped.conf" .replace; hi_nm module load "$HI/adb/modules/$m" 2>/dev/null; done'; hi_see
hi_is "hot install: what the old version and a later module hid stays hidden" "both=new added=new dropped=hidden other=other same=same" "$hi_seen"
# shellcheck disable=SC2016
hi_run HI_BEFORE='hide() { mkdir -p "$1"; : > "$1/$2"; }; hide "$HI/adb/modules/aa/system/etc/added.conf" .replace; hi_nm module load "$HI/adb/modules/aa" 2>/dev/null'; hi_see
hi_is "hot install: an earlier module that hides a path gives it to the new version" "both=new added=new dropped=stock other=other same=same" "$hi_seen"
for c in skip_mount disable remove; do
    # shellcheck disable=SC2016
    hi_run "HI_FLAG=$c" HI_BEFORE='m="$HI/adb/modules/aa"; mkdir -p "$m/system/etc"; echo aa > "$m/system/etc/both.conf"; touch -d "2001-01-01 00:00:00" "$m/$HI_FLAG"
        hi_nm rule add /system/etc/both.conf "$m/system/etc/both.conf"'; hi_see
    hi_is "hot install: the rule that an earlier module with $c set itself stays" "both=aa added=new dropped=stock other=other same=same" "$hi_seen"
done
# shellcheck disable=SC2016
hi_run HI_BEFORE='printf "aa\nsnd\nsnd2\n" > "$HI/adb/nomount/.skipped_modules"' HI_AFTER='tr "\n" " " < "$HI/adb/nomount/.skipped_modules" > "$HI/list"'
if [ "$(cat "$HI/list" 2> /dev/null)" = "aa snd2 " ]; then ok "hot install: the module is taken off the list of those that the boot left out"
else bad "hot install, the list of those that the boot left out: $(cat "$HI/list" 2>&1)"; fi
# KernelSU makes the flag of a module anew at the boot that installs its update, just before the injection
for c in disable remove; do
    # shellcheck disable=SC2016
    hi_run "HI_FLAG=$c" HI_BEFORE='m="$HI/adb/modules/aa"; mkdir -p "$m/system/etc"; echo aa > "$m/system/etc/both.conf"; : > "$m/$HI_FLAG"
        printf "a\naa\n" > "$HI/adb/nomount/.skipped_modules"; hi_nm rule add /system/etc/both.conf "$m/system/etc/both.conf"'; hi_see
    hi_is "hot install: the same when the boot itself made its $c anew" "both=aa added=new dropped=stock other=other same=same" "$hi_seen"
done
for c in disable remove; do
    # shellcheck disable=SC2016
    hi_run "HI_FLAG=$c" HI_BEFORE='printf "a\naaa\n" > "$HI/adb/nomount/.skipped_modules"; m="$HI/adb/modules/aa"; mkdir -p "$m/system/etc"; echo aa > "$m/system/etc/added.conf"; hi_nm module load "$m" 2>/dev/null; : > "$m/$HI_FLAG"'; hi_see
    hi_is "hot install: an earlier module that got $c after the boot gives a path to the new version" "both=new added=new dropped=stock other=other same=same" "$hi_seen"
done
# shellcheck disable=SC2016
hi_run HI_BEFORE="$hi_hide"'; for m in aa snd; do hide "$HI/adb/modules/$m/system/etc/dropped.conf" .replace; hide "$HI/adb/modules/$m/system/etc/added.conf" .replace; hi_nm module load "$HI/adb/modules/$m" 2>/dev/null; done'; hi_see
hi_is "hot install: what the old version and an earlier module hid stays hidden, unless the new version has a file there" "both=new added=new dropped=hidden other=other same=same" "$hi_seen"
# shellcheck disable=SC2016
hi_run HI_BEFORE="$hi_hide"'; for m in aa snd; do hide "$HI/adb/modules/$m/system/etc/dropped.conf" .replace; hi_nm module load "$HI/adb/modules/$m" 2>/dev/null; done; : > "$HI/zip/snd/skip_mount"'; rm -f "$HI/zip/snd/skip_mount"; hi_see
hi_is "hot install: the same when the new version is not injected" "both=stock added=stock dropped=hidden other=other same=stock" "$hi_seen"
for c in load unload; do
    hi_run "HI_AFTER=:" HI_BEFORE="export HI_NM_FAIL=$c"
    hi_is "hot install, the $c fails: it asks for a reboot, the new version is in place" "0 1 new" \
        "$(grep -c '^- No need to reboot!$' "$HI/out") $(grep -c '^! .*reboot' "$HI/out") $(hi_version "$HI/adb")"
done
# a restart can leave the second copy behind: the boot clears it, and nothing else
mkdir -p "$HI/adb/nomount/.hot_install_snd/system"; : > "$HI/adb/nomount/keep"
NOMOUNT_DATA="$HI/adb/nomount" sh "$HI/adb/modules/nomount/boot-completed.sh" 2>/dev/null
hi_is "boot-completed.sh: clears what a cut off hot install left" "keep " "$(find "$HI/adb/nomount" ! -name nomount | sed 's|.*/||' | sort | tr '\n' ' ')"

# the module's own script: in the new folder, blocking (it pauses before its last line), its exit status 3 stops nothing
hi_run HI_CUSTOMIZE='MODULE_HOT_RUN_SCRIPT=hot.sh'
hi_is "hot install: the module's script runs in the new folder and is over before the installer goes on" \
    "hot script starts in $HI/adb/modules/snd/hot.sh with new|hot script ends|- No need to reboot!|installer goes on|" \
    "$(grep -E '^hot script|^- No need|^installer' "$HI/out" | tr '\n' '|')"
# shellcheck disable=SC2016
hi_run HI_CUSTOMIZE='echo "echo made > \"\${0%/*}/system/etc/made.conf\"" > "$MODPATH/make.sh"; MODULE_HOT_RUN_SCRIPT=make.sh'
hi_is "hot install: a system file that the module's script makes is injected" "made new" "$(hi_nm see /system/etc/made.conf) $(hi_nm see /system/etc/both.conf)"
hi_run HI_CUSTOMIZE='MODULE_HOT_RUN_SCRIPT=none.sh'
hi_is "hot install: a script the module does not have is left out" "new 1 1" \
    "$(hi_version "$HI/adb") $(grep -c '^- No need to reboot!$' "$HI/out") $(grep -c '^installer goes on$' "$HI/out")"

# a move that fails: every one, or only the one that puts the update in place
for c in all live; do
    hi_run "HI_MV_FAIL=$c"; hi_told; hi_boot "$HI/adb"
    hi_is "hot install, a move fails ($c): the message is true, the next boot has the whole new version" "true 1 new ./nomount ./snd ./ya " \
        "$v $(grep -c '^installer goes on$' "$HI/out") $(hi_version "$HI/adb") $(hi_dirs "$HI/adb")"
done

# no driver answers: the folders are changed as ever, nothing is injected
hi_run HI_NO_DRIVER=1 HI_BEFORE=': > "$HI/rules"'; hi_see
hi_is "hot install without a driver: the new version is in place, nothing is injected" "new exit 0  1 both=stock added=stock dropped=stock other=stock same=stock" \
    "$(hi_version "$HI/adb") $(tr '\n' ' ' < "$HI/manager") $(grep -c '^installer goes on$' "$HI/out") $hi_seen"
# NoMount itself is never injected; a module without system files, dots in its id, no data folder of NoMount yet
hi_run HI_IDS=nomount HI_BEFORE='cp -a "$HI/adb/modules/nomount" "$HI/zip/nomount"; mkdir -p "$HI/zip/nomount/system/etc"; echo own > "$HI/zip/nomount/system/etc/added.conf"'
rm -rf "$HI/zip/nomount"; hi_see
hi_is "hot install of NoMount itself: nothing of it is injected, other modules stay" "$hi_before" "$hi_seen"
hi_run HI_IDS=only.scripts-1 HI_BEFORE='rm -r "$HI/adb/nomount"'; hi_see
hi_is "hot install of a module with scripts only: in place, the rules stay" "./module.prop ./service.sh  1 $hi_before" \
    "$(cd "$HI/adb/modules/only.scripts-1" && find . -type f | sort | tr '\n' ' ') $(grep -c '^- No need to reboot!$' "$HI/out") $hi_seen"

# two events at once: the module is disabled right after the installer; a second module is installed while the first one is
# tidied up; the update of another module waits for the reboot
hi_run HI_AFTER='touch "$live/disable"'; v=$(hi_version "$HI/adb"); n=$(ls "$HI/adb/modules/snd/disable"); hi_boot "$HI/adb"
hi_is "hot install: a module disabled right after it stays disabled, at the next boot too" "new $HI/adb/modules/snd/disable $n" "$v $n $(ls "$HI/adb/modules/snd/disable")"
hi_run HI_IDS="snd ya"
hi_is "hot install of two modules in a row: both are in place, no flag and no folder is left" "new other2 exit 0 exit 0  " \
    "$(hi_version "$HI/adb") $(cat "$HI/adb/modules/ya/system/etc/other.conf") $(tr '\n' ' ' < "$HI/manager") $(ls -d "$HI"/adb/modules/*/update "$HI"/adb/modules_update/* 2>/dev/null)"
hi_run HI_BEFORE='cp -a "$HI/zip/ya" "$HI/adb/modules_update/ya"; touch "$HI/adb/modules/ya/update"'
hi_is "hot install: the update of another module still waits for the next boot" "other2 other flag other" \
    "$(cat "$HI/adb/modules_update/ya/system/etc/other.conf") $(cat "$HI/adb/modules/ya/system/etc/other.conf") $([ -f "$HI/adb/modules/ya/update" ] && echo flag) $(hi_nm see /system/etc/other.conf)"
unset HI HI_PATH

# --- names of files in the text of nm rule list, and what a hot install makes of it. A module can link to a folder that an app
# writes in, so a name there can hold a line break, or the words that nm writes between and behind two paths. The real nm and the
# real metainstall.sh with a driver that keeps its rules as records and lists the real path as d_path() gives it (NM_FAKE_DPATH):
# the driver takes every byte but 0 and "/" in a name and escapes none of them. The modules inject into etc, as above.
RT="$W/rt"; mkdir -p "$RT/bin"; RT=$(cd "$RT" && pwd -P); RA="$RT/adb"; RM="$RA/modules"; RP="$RT/app"; RTL='
'
SCC=$(command -v cc || command -v gcc || command -v clang || true)
if [ -n "$SCC" ] && [ -d /etc ] && "$SCC" -std=gnu11 -w -Dsyscall=nm_test_syscall -Dmain=nm_main "-DNM_MODULES_DIR=\"$RM\"" -DNM_DEFAULT_TARGETS='"etc"' -c "$R/userspace/src/nm.c" -o "$RT/nm.o" 2> "$RT/cc.out" &&
   "$SCC" -std=gnu11 -w "$R/tests/nm_fake_driver.c" "$RT/nm.o" -o "$RT/nm" 2>> "$RT/cc.out"; then
    rto=; have timeout && rto="timeout 30"
    rt_bad=
    rt_end() { if [ -z "$rt_bad" ]; then ok "$1"; else bad "$1:$(printf %s "$rt_bad" | cut -c 1-1800)"; fi; rt_bad=; }
    # - the text of the list. rt_list <arguments>: of the rules in $RT/list, lines as in NM_FAKE_RULE_FILE
    rt_list() { NM_FAKE_RULE_FILE="$RT/list" NM_FAKE_PAGE=1000 $rto "$RT/nm" "$@" > "$RT/text" 2> "$RT/err"; rc=$?; }
    # rt_rules: standard input between two usual rules, with ~ for a line break (the fake driver has it as the byte 1)
    rt_rules() { { echo '0 0 0 0 0 /etc/plain /data/plain'; cat; echo '0 0 0 0 0 /etc/plain /data/plain'; } | tr '~' '\001' > "$RT/list"; }
    # as many lines as rules, and the usual ones as they always were
    rt_lines() {
        n=$(wc -l < "$RT/list")
        [ "$rc" -eq 0 ] && [ "$(wc -l < "$RT/text")" -eq "$n" ] && [ "$(grep -cxF '/etc/plain -> /data/plain' "$RT/text")" -eq 2 ] ||
            rt_bad="$rt_bad [$at: $n rules, status $rc, $(wc -l < "$RT/text") lines: $(head -c 300 "$RT/text" | tr '\n' '|')]"
    }
    for t in 'in the middle|a~b' 'two in a row|a~~b' 'in front|~a' 'at the end|a~' 'nothing else|~' 'many|~~~~a~~~~b~~~~' 'the look of a rule|a~/system/bin/x (whiteout)~b'; do
        at="line break ${t%%|*}"; t=${t#*|}
        rt_rules <<EOF
0 0 0 0 0 /etc/$t /data/$t
0 0 0 0 0 /etc/$t /data/usual
0 0 0 0 0 /etc/usual /data/$t
4 0 0 0 0 /etc/$t -
2 0 0 0 0 /etc/$t -
8 0 0 0 0 /etc/$t /data/$t
0 10123 10123 0 0 /etc/$t /data/$t
0 0 4294967295 10100 10199 /etc/$t /data/$t
EOF
        # the blank before a path in a name is the byte 3 there
        case $t in *' '*) continue ;; esac
        for a in "rule list" list l; do
            # shellcheck disable=SC2086
            rt_list $a; rt_lines
        done
    done
    rt_end "nm rule list: a rule with a line break in a name is one line, whatever kind of rule it is"
    printf '%s\n' '0 0 0 0 0 /etc/a~b~ /data/~~c' '4 0 0 0 0 /etc/~ -' | rt_rules; rt_list rule list
    [ "$(sed '1d;$d' "$RT/text")" = '/etc/a\u000ab\u000a -> /data/\u000a\u000ac
/etc/\u000a (whiteout)' ] || rt_bad=" $(cat "$RT/text")"
    rt_end "nm rule list: a line break in a name is written as \\u000a, as README.md says"
    # a name across the end of nm's output buffer of 4096 bytes: the line break is the last byte in it, the first one behind it ...
    for t in 4094 4095 4096 4097 4098; do
        # in front of it stand "/etc/plain -> /data/plain" (26 bytes with its end), whole lines "/v<n> -> /r" (n + 9) and "/etc/a"
        at="line break is byte $t"; a=$((t - 1 - 26 - 6))
        { while [ "$a" -gt 400 ]; do echo "0 0 0 0 0 /v$(printf '%0191d' 0) /r"; a=$((a - 200)); done
          echo "0 0 0 0 0 /v$(printf "%0$((a - 9))d" 0) /r"; echo '0 0 0 0 0 /etc/a~b /data/c~d'; } > "$RT/part"
        rt_rules < "$RT/part"; rt_list rule list; rt_lines
    done
    rt_end "nm rule list: a rule with a line break at the end of the output buffer is one line"
    echo "0 0 0 0 0 /etc/a~b $RM/m/c~d" | rt_rules; rt_list rule list "--mod=$RM/m"
    [ "$rc" -eq 0 ] && [ "$(wc -l < "$RT/text")" -eq 1 ] || rt_bad=" status $rc, $(tr '\n' '|' < "$RT/text")"
    rt_end "nm rule list --mod: a rule with a line break in its names is one line"
    printf '%s\n' '0 0 0 0 0 /etc/a~~b"\ /data/~c' '4 0 0 0 0 /etc/~ -' | rt_rules; rt_list rule list --json
    printf '[\n  {\n    "virtual": "/etc/plain",\n    "real": "/data/plain"\n  },\n  {\n    "virtual": "/etc/a\\u000a\\u000ab\\"\\\\",\n    "real": "/data/\\u000ac"\n  },\n  {\n    "virtual": "/etc/\\u000a",\n    "whiteout": true\n  },\n  {\n    "virtual": "/etc/plain",\n    "real": "/data/plain"\n  }\n]\n' > "$RT/want"
    [ "$rc" -eq 0 ] && cmp -s "$RT/text" "$RT/want" || rt_bad=" status $rc: $(diff "$RT/want" "$RT/text")"
    rt_end "nm rule list --json: a line break in a name is the escape u000a, as ever"

    # the names that a module or a user gives its files, one in each line; the last two are as long as a name can be
    { cat <<'EOF'
two  blanks
 blank in front
it's "quoted"
back\slash
back\\slash\
a\nb
a\012b\x0a\u000ac
$(id) `id` $HOME ${x}
* ? [a-z] {b}
%s%n &;|<>#!
~home
-n
--opaque
a->b
(whiteout)
[UID: 5]
Привет, мир
中文 名称
العربية
नमस्ते
é ß İ ı
🏦👨‍👩‍👧
EOF
      echo 'blank behind '; printf '%0255d\n' 0; awk 'BEGIN { for (i = 0; i < 127; i++) printf "\320\226"; print "x" }'; } > "$RT/names"
    : > "$RT/list"; : > "$RT/want"
    while IFS= read -r t; do
        while IFS='|' read -r a b; do
            case $a in 4*|2*) echo "$a /etc/$t -"; printf '%s\n' "/etc/$t$b" >> "$RT/want" ;; *) echo "$a /etc/$t /data/$t"; printf '%s\n' "/etc/$t -> /data/$t$b" >> "$RT/want" ;; esac
        done <<'EOF'
0 0 0 0 0|
4 0 0 0 0| (whiteout)
2 0 0 0 0| (virtual dir)
8 0 0 0 0| (opaque)
0 10123 10123 0 0| [UID: 10123]
4 10000 19999 0 0| (whiteout) [UID: 10000-19999]
8 0 4294967295 10100 10199| (opaque) [UID: 0-4294967295 excl 10100-10199]
EOF
    done < "$RT/names" > "$RT/list"
    rt_list rule list; [ "$rc" -eq 0 ] && cmp -s "$RT/text" "$RT/want" || rt_bad=" status $rc: $(diff "$RT/want" "$RT/text" | head -n 6)"
    rt_end "nm rule list: blanks, quotes, backslashes, shell signs and other alphabets in names stand there byte for byte"

    # the rules in Android's log (dump_rules, and the button of the page): the text is read line by line there as well
    mkdir -p "$RT/log/bin"; cp "$R/module/common.sh" "$RT/log/"; cp "$RT/nm" "$RT/log/bin/nm"
    printf '#!/bin/sh\nfor a; do :; done; printf "%%s\\n" "$a" >> "%s"\n' "$RT/logged" > "$RT/bin/log"; chmod +x "$RT/bin/log"
    # shellcheck disable=SC2016
    rt_dump() { : > "$RT/logged"; NM_FAKE_RULE_FILE="$RT/list" MODDIR="$RT/log" PATH="$RT/bin:$PATH" $rto $rt_sh -c '. "$MODDIR/common.sh"; dump_all_rules_logcat now' > "$RT/err" 2>&1; }

    # - the hot install
    sed -e "s|/data/adb|$RA|g" -e "s|/system/bin/toybox|$RT/bin/toybox|g" "$R/module/metainstall.sh" > "$RT/metainstall.sh"
    printf '#!/bin/sh\nexit 1\n' > "$RT/bin/toybox"; chmod +x "$RT/bin/toybox"
    export NM_FAKE_DPATH=1 NM_FAKE_PAGE=20
    rt_state=
    rt_nm() { NM_FAKE_STATE="${rt_state:-$RT/state}" $rto "$RT/nm" "$@" >> "$RT/out" 2>&1; }
    rt_file() { mkdir -p "${1%/*}" && printf '%s\n' "$2" > "$1"; }
    # a phone with the module link, which has a link to the folder of the app, and two others
    rt_new() {
        rm -rf "$RA" "$RP" "$RT/state" "$RT/hand" "$RT/hand.d" "$RT/update"
        mkdir -p "$RT/state" "$RP" "$RA/nomount" "$RM/nomount/bin" "$RM/link/etc" "$RT/update"; : > "$RT/state/rules"
        cp "$RT/nm" "$RM/nomount/bin/nm"; echo id=link > "$RM/link/module.prop"; ln -s "$RP" "$RM/link/etc/nmrt-app"; rt_file "$RP/a.png" picture; rt_file "$RP/payload" "of the app"
        for m in one two; do rt_file "$RM/$m/module.prop" "id=$m"; rt_file "$RM/$m/etc/nmrt-$m" "$m"; done
    }
    rt_load() { for m in "$@"; do rt_nm module load "$RM/$m"; done; }
    # rt_install <id> [script of the module]: an update with the same files, or with those that rt_update has prepared
    rt_update() { cp -a "$RM/$1" "$RT/update/$1"; }
    rt_install() {
        [ -d "$RT/update/$1" ] || rt_update "$1"; mkdir -p "$RA/modules_update"; mv "$RT/update/$1" "$RA/modules_update/$1"; : > "$RT/out"
        # shellcheck disable=SC2016
        (unset KSU_HAS_HOT_INSTALL; export KSU=true MODID="$1" MODULE_HOT_INSTALL_REQUEST=true MODULE_HOT_RUN_SCRIPT="${2:-}" NOMOUNT_DATA="$RA/nomount" NM_FAKE_STATE="$RT/state"
            PATH="$RT/sh:$RT/bin:$PATH" $rto $rt_sh -c 'install_module() { :; }; ui_print() { echo "$*"; }; sleep() { :; }; cd /; . "$1"; wait' sh "$RT/metainstall.sh") >> "$RT/out" 2>&1
        grep -q '^- Module hot install requested!' "$RT/out" && [ ! -e "$RA/modules_update/$1" ] || rt_bad="$rt_bad [$at: the hot install did not run: $(tail -n 3 "$RT/out" | tr '\n' ';')]"
    }
    rt_sorted() { LC_ALL=C sort "$1/rules"; }
    rt_before() { rt_sorted "$RT/state" > "$RT/before"; }
    # the rules that are there now and were not before, without those that a load of the module gives on a phone without any
    rt_more() {
        rm -rf "$RT/fresh"; mkdir "$RT/fresh"; : > "$RT/fresh/rules"; rt_state="$RT/fresh"; rt_load "$1"; rt_state=
        { cat "$RT/before"; rt_sorted "$RT/fresh"; } | LC_ALL=C sort -u > "$RT/may"; rt_sorted "$RT/state" | LC_ALL=C comm -13 "$RT/may" -
    }
    rt_short() { printf '%s' "$1" | sed "s|$RT|.|g" | tr '\n\001\003' ';~ ' | cut -c 1-400; }
    rt_none() { more=$(rt_more "$1"); [ -z "$more" ] || rt_bad="$rt_bad [$at: new rules $(rt_short "$more")]"; }
    # no rule of these modules is lost
    rt_kept() { for m in "$@"; do grep -qxF "0 0 0 0 0 /etc/nmrt-$m $RM/$m/etc/nmrt-$m" "$RT/state/rules" || rt_bad="$rt_bad [$at: the rule of $m is gone]"; done; }
    # what the app makes. $1 stands in its names between the first letter and the text that is to become a rule
    rt_evil() {
        rt_file "$RP/dir/x" x
        for t in "r$1/system/bin/nmrt -> $RP/payload" "w$1/system/etc/nmrt-hidden (whiteout)" "o$1/system/app/nmrt -> $RP/dir (opaque)" "t$1/system/bin/nmrt-tail -> $RP/payload$1x"; do rt_file "$RP/$t" "of the app"; done
    }
    for rt_sh in sh "env ASH_STANDALONE=1 busybox ash" mksh; do
        case $rt_sh in *busybox*) rt_t=busybox rt_in=' (BusyBox)' ;; mksh) rt_t=mksh rt_in=' (mksh)' ;; *) rt_t=sh rt_in= ;; esac
        have "$rt_t" || { skp "names of files in a hot install, in $rt_t ($rt_t missing)"; continue; }
        rm -rf "$RT/sh"; mkdir "$RT/sh"; [ "$rt_t" = busybox ] || { printf '#!/bin/sh\nexec "$@"\n' > "$RT/sh/busybox"; chmod +x "$RT/sh/busybox"; }
        for t in 'a~b' 'a~~b' '~'; do
            at="name $t"; echo "0 0 0 0 0 /etc/$t /data/$t" | rt_rules; rt_dump
            [ "$(tail -n 1 "$RT/logged")" = 'rules dump end (total 3 rules)' ] || rt_bad="$rt_bad [$at: $(tail -n 1 "$RT/logged") $(cat "$RT/err")]"
        done
        rt_end "the rules in Android's log: a rule with a line break in its names is one rule$rt_in"

        at='usual names'; rt_new; rt_file "$RP/a file/b c.png" x; rt_load link one two; rt_before; rt_install one; rt_none one
        at='usual names, the module with the link'; rt_install link
        rt_sorted "$RT/state" | cmp -s "$RT/before" - || rt_bad="$rt_bad [$at: before $(rt_short "$(cat "$RT/before")") now $(rt_short "$(rt_sorted "$RT/state")")]"
        rt_end "hot install with a module that links to the folder of an app, usual names: the rules are those of before$rt_in"
        # an empty line ends the list of the rules that are there now
        at='another module'; rt_new; rt_evil "$RTL$RTL"; rt_load link one two; rt_before; rt_install one; rt_none one; rt_kept one two
        at='one more after it'; rt_before; rt_install two; rt_none two; rt_kept one two
        rt_end "hot install of another module: a name with an empty line in it, made by an app, sets no rule$rt_in"
        at='the module with the link'; rt_new; rt_evil "$RTL"; rt_load one link two; rt_before; rt_install link; rt_none link; rt_kept one two
        rt_end "hot install of the module that links to the folder of an app: a name with a line break in it sets no rule$rt_in"
        # a rule made by hand has nothing to do with the names of the app
        at='rules made by hand'; rt_new; for t in "a${RTL}b" "a$RTL${RTL}b" "a$RTL"; do rt_file "$RP/$t" x; done
        for t in hand gone dir/f; do rt_file "$RM/one/etc/nmrt-$t" one; done; : > "$RM/one/etc/nmrt-dir/.replace"; rt_file "$RT/hand.d/g" hand; rt_load link one two
        rt_nm rule add /etc/nmrt-hand "$RT/hand.d/g"; rt_nm rule add --whiteout /etc/nmrt-gone; rt_nm rule add --opaque /etc/nmrt-dir "$RT/hand.d"; rt_before
        [ "$(grep -cxF -e "0 0 0 0 0 /etc/nmrt-hand $RT/hand.d/g" -e '4 0 0 0 0 /etc/nmrt-gone -' -e "8 0 0 0 0 /etc/nmrt-dir $RT/hand.d" "$RT/before")" -eq 3 ] || rt_bad=" [$at: they are not there]"
        rt_install one; rt_sorted "$RT/state" > "$RT/after"; cmp -s "$RT/before" "$RT/after" || rt_bad="$rt_bad [$at: $(rt_short "$(diff "$RT/before" "$RT/after")")]"
        rt_end "hot install of another module while an app has names with a line break: the rules made by hand are as before$rt_in"
        # a rule made by hand for the folder of the module itself is none of its files
        for at in 'injected' 'skip_mount'; do
            rt_new; [ "$at" = injected ] || : > "$RM/one/skip_mount"; [ "$at" = skip_mount ] || rt_load one
            rt_nm rule add /etc/nmrt-whole "$RM/one"; rt_before; rt_install one
            rt_sorted "$RT/state" | cmp -s "$RT/before" - || rt_bad="$rt_bad [$at: before $(rt_short "$(cat "$RT/before")") now $(rt_short "$(rt_sorted "$RT/state")")]"
            grep -qxF "0 0 0 0 0 /etc/nmrt-whole $RM/one" "$RT/before" || rt_bad="$rt_bad [$at: the rule is not there]"
        done
        rt_end "hot install: a rule made by hand for the folder of the module itself is as before$rt_in"
        # the module's file is in a folder that the system does not have
        export NM_FAKE_FOLDERS=1
        for at in 'folder stays' 'folder goes'; do
            rt_new; rt_file "$RM/one/etc/nmrt-new/sub/f" one; rt_load link one two; rt_before
            : > "$RT/out"; rt_nm rule list
            [ "$(grep -cxF -e '/etc/nmrt-new (virtual dir)' -e '/etc/nmrt-new/sub (virtual dir)' "$RT/out")" -eq 2 ] || rt_bad="$rt_bad [$at: the driver lists no virtual folder]"
            rt_update one; [ "$at" = 'folder stays' ] || rm -r "$RT/update/one/etc/nmrt-new"; rt_install one; rt_none one; rt_kept one two
        done
        unset NM_FAKE_FOLDERS
        rt_end "hot install: a folder that the driver made for the files of the module gets no rule$rt_in"
        # files that come and go while the install runs, between the old rules and the new ones; the module's own script does it here
        at='names that come'; rt_new; rt_load link one two; rt_before; rt_update link
        printf 'cd "%s" || exit\nn="\n\n"\nmkdir -p "r$n/system/bin/nmrt -> $PWD" "w$n/system/etc"; : > "r$n/system/bin/nmrt -> $PWD/payload"; : > "w$n/system/etc/nmrt-hidden (whiteout)"\n' "$RP" > "$RT/update/link/hot.sh"
        rt_install link hot.sh; [ -e "$RP/w$RTL$RTL/system/etc/nmrt-hidden (whiteout)" ] || rt_bad="$rt_bad [$at: the script did not run]"
        # what the name says was a rule once: its file is there, a rule is not
        rt_none link; rt_kept one two
        at='names that go'; rt_new; rt_evil "$RTL$RTL"; rt_load link one two; rt_before; rt_update link; printf 'rm -rf "%s"/[rwt]*\n' "$RP" > "$RT/update/link/hot.sh"
        rt_install link hot.sh; rt_none link; rt_kept one two
        rt_end "hot install: names with line breaks that come or go while it runs set no rule$rt_in"

        # the words of nm in a name: whatever the script takes for a path or a file there, no rule comes of it that nobody made
        rt_there=
        for t in ' -> ' ' (whiteout)' ' (opaque)' ' (virtual dir)' ' [UID: 5]' ' [UID: ' ' (whiteout) -> '; do
            at="'$t'"; rt_new
            for n in "p$t" p "q$t/r" q/r "s$t$RP/payload" "u$t$RP/payload (opaque)" "v$t$RP/payload (whiteout)" "w$t$RP/payload -> $RP/payload"; do rt_file "$RP/$n" "of the app"; done
            rt_load link one two; rt_before; rt_install one; rt_none one; rt_kept one two
            rt_before; rt_install link; rt_kept one two; more=$(rt_more link)
            [ -z "$more" ] || rt_there="$rt_there [$at: new rules $(rt_short "$more")]"
            [ -z "$(printf '%s\n' "$more" | grep . | grep -v '^[0-9]* 0 0 0 0 /etc/nmrt-app/')" ] || rt_bad="$rt_bad [$at: new rules $(rt_short "$more")]"
        done
        rt_end "hot install: the words that nm writes between and behind paths, in a name made by an app, set no rule outside of the linked folder$rt_in"
        rt_bad=$rt_there; rt_end "hot install: the words that nm writes between and behind paths, in a name made by an app, set no rule in the linked folder$rt_in"
        # a list that writes a line break as other signs: there can be a file that is called like that. The update has no link any more
        at='the text of a name'; rt_new; rt_file "$RP/n${RTL}x" x; rt_file "$RP/k$RTL${RTL}y" y; rt_load link one two; rt_before
        NM_FAKE_STATE="$RT/state" $rto "$RT/nm" rule list > "$RT/text"
        while IFS= read -r t; do t=${t##*" -> "}; case $t in "$RP"/*) [ -e "$t" ] || rt_file "$t" twin ;; esac; done < "$RT/text"
        rt_update link; rm "$RT/update/link/etc/nmrt-app"; : > "$RT/update/link/etc/nmrt-new"; rt_install link; rt_none link; rt_kept one two
        rt_end "hot install: a file that is called as the list writes a name with a line break gets no rule$rt_in"

        # and the rules that have to come back do so, with every usual name: those of a module that comes later, those made by hand, a
        # hidden file, a replaced folder; the rules for some uids are never taken
        for d in current older; do
            [ "$d" = current ] || export NM_FAKE_ONE_PAGE=1 NM_FAKE_NO_END=1
            at="$d driver"; rt_new; rt_load link; rt_file "$RM/zz/module.prop" id=zz
            while IFS= read -r t; do
                for m in later hand gone uid; do rt_file "$RM/one/etc/nmrt/$m/$t" one; done; rt_file "$RM/one/etc/nmrt/dir/$t/f" one; : > "$RM/one/etc/nmrt/dir/$t/.replace"
                rt_file "$RM/zz/etc/nmrt/later/$t" zz; rt_file "$RT/hand/$t" hand; rt_file "$RT/hand.d/$t/g" hand
            done < "$RT/names"
            rt_load one two zz
            while IFS= read -r t; do
                rt_nm rule add "/etc/nmrt/hand/$t" "$RT/hand/$t"; rt_nm rule add --whiteout "/etc/nmrt/gone/$t"; rt_nm rule add --opaque "/etc/nmrt/dir/$t" "$RT/hand.d/$t"
                rt_nm rule add --uid 10123 "/etc/nmrt/uid/$t" "$RT/hand/$t"; rt_nm rule add --whiteout --uid-range 1-4294967295 --uid-excluded 10100-10199 "/etc/nmrt/uid/$t"
            done < "$RT/names"
            rt_before; n=$(wc -l < "$RT/names")
            a=$(grep -c "^0 0 0 0 0 /etc/nmrt/later/.*$RM/zz/\|^0 0 0 0 0 /etc/nmrt/hand/.*$RT/hand/\|^4 0 0 0 0 /etc/nmrt/gone/\|^8 0 0 0 0 /etc/nmrt/dir/.*$RT/hand.d/\|^[04] 1[0-9]* [1-9].* /etc/nmrt/uid/" "$RT/before")
            [ "$a" -eq $((n * 6)) ] || rt_bad="$rt_bad [$at: $a rules before the install, wanted $((n * 6))]"
            rt_install one; rt_sorted "$RT/state" > "$RT/after"; cmp -s "$RT/before" "$RT/after" || rt_bad="$rt_bad [$at: $(rt_short "$(diff "$RT/before" "$RT/after")")]"
            grep -q '^- No need to reboot!' "$RT/out" || rt_bad="$rt_bad [$at: it asks for a reboot]"
            unset NM_FAKE_ONE_PAGE NM_FAKE_NO_END
        done
        rt_end "hot install: rules of a later module and rules made by hand, that hide, replace or are for some uids, are as before with every usual name$rt_in"
    done
    unset NM_FAKE_DPATH NM_FAKE_PAGE
else
    if [ -n "$SCC" ] && [ -d /etc ]; then bad "nm.c for the names in nm rule list does not build"; cat "$RT/cc.out"; else skp "names of files in nm rule list and in a hot install (no C compiler or no /etc)"; fi
fi

# --- kernel/setup.sh on an existing clone (local bare repo as the remote, no network)
if have git && realpath --relative-to=/ / >/dev/null 2>&1; then
    G="$W/setup"; mkdir -p "$G/up/kernel/src" "$G/k/fs"
    gitc() { GIT_CONFIG_GLOBAL=/dev/null GIT_CONFIG_SYSTEM=/dev/null GIT_AUTHOR_NAME=t GIT_AUTHOR_EMAIL=t@example.invalid \
        GIT_COMMITTER_NAME=t GIT_COMMITTER_EMAIL=t@example.invalid git "$@"; }
    up() { echo "$1" > "$G/up/kernel/src/f"; gitc -C "$G/up" add -A && gitc -C "$G/up" commit -qm "$1" && gitc -C "$G/up" push -q "$G/up.git" dev; }
    gitc init -q --bare "$G/up.git"; gitc init -q "$G/up"; gitc -C "$G/up" checkout -q -b dev
    up A; gitc -C "$G/up" tag v1; gitc -C "$G/up" push -q "$G/up.git" v1; a=$(gitc -C "$G/up" rev-parse HEAD)
    gitc clone -q -b dev "$G/up.git" "$G/k/NoMount"
    printf 'obj-y += x/\n' > "$G/k/fs/Makefile"; printf 'menu "x"\nendmenu\n' > "$G/k/fs/Kconfig"
    up B; b=$(gitc -C "$G/up" rev-parse HEAD)
    setup() { (cd "$G/k" && GIT_CONFIG_GLOBAL=/dev/null GIT_CONFIG_SYSTEM=/dev/null sh "$R/kernel/setup.sh" "$@") > "$W/setup.out" 2>&1; }
    head_of() { gitc -C "$G/k/NoMount" rev-parse HEAD; }
    setup dev; rc=$?
    [ "$rc" -eq 0 ] && [ "$(head_of)" = "$b" ] && [ -L "$G/k/fs/nomount" ] && ok "setup.sh <branch>: an existing clone moves to the branch head" ||
        { bad "setup.sh <branch> on an existing clone (rc=$rc)"; cat "$W/setup.out"; }
    setup v1; rc=$?
    [ "$rc" -eq 0 ] && [ "$(head_of)" = "$a" ] && ok "setup.sh <tag>: checks out the tag" || { bad "setup.sh <tag> (rc=$rc)"; cat "$W/setup.out"; }
    setup dev >/dev/null; echo local > "$G/k/NoMount/kernel/src/g"; gitc -C "$G/k/NoMount" add -A; gitc -C "$G/k/NoMount" commit -qm local
    c=$(head_of); up D
    setup dev; rc=$?
    [ "$rc" -ne 0 ] && [ "$(head_of)" = "$c" ] && ok "setup.sh <branch>: diverged clone fails, local commit kept" || { bad "setup.sh diverged (rc=$rc)"; cat "$W/setup.out"; }
    # fs/Kconfig cannot be rewritten (awk fails, e.g. a full disk): setup fails and leaves no Kconfig.tmp
    sed -i '/fs\/nomount\/Kconfig/d' "$G/k/fs/Kconfig"; mkdir -p "$G/awkfail"
    printf '#!/bin/sh\necho "awk: write error" >&2\nexit 2\n' > "$G/awkfail/awk"; chmod +x "$G/awkfail/awk"
    PATH="$G/awkfail:$PATH" setup v1; rc=$?
    [ "$rc" -ne 0 ] && [ ! -e "$G/k/fs/Kconfig.tmp" ] && ! grep -q 'Modified fs/Kconfig' "$W/setup.out" && ok "setup.sh: failed fs/Kconfig rewrite fails, no temp file" ||
        { bad "setup.sh failed Kconfig rewrite (rc=$rc, tmp: $([ -e "$G/k/fs/Kconfig.tmp" ] && echo left))"; cat "$W/setup.out"; }
else
    skp "kernel/setup.sh on an existing clone (git or GNU realpath missing)"
fi

# --- kernel/setup.sh in a kernel tree that holds something at fs/nomount already: a folder with a copy of the driver
# (kernel/README.md, method 3), an empty one, a link. The real script; git takes a local bare repo for its address
if have git && have cksum && realpath --relative-to=/ / >/dev/null 2>&1; then
    X="$W/setup-dir"; mkdir -p "$X/up/kernel/src"
    xgit() { GIT_AUTHOR_NAME=t GIT_AUTHOR_EMAIL=t@example.invalid GIT_COMMITTER_NAME=t GIT_COMMITTER_EMAIL=t@example.invalid \
        GIT_CONFIG_NOSYSTEM=1 GIT_CONFIG_GLOBAL="$X/gitconfig" GIT_ALLOW_PROTOCOL=file git "$@"; }
    xcommit() { echo "/* $1 */" > "$X/up/kernel/src/nomount.c"; xgit -C "$X/up" add -A && xgit -C "$X/up" commit -qm "$1"; }
    printf '[url "file://%s/up.git"]\n\tinsteadOf = %s\n[advice]\n\tdetachedHead = false\n' "$X" "$(sed -n 's/^REPO_URL="\(.*\)"$/\1/p' "$R/kernel/setup.sh")" > "$X/gitconfig"
    { xgit init -q "$X/up"; xgit -C "$X/up" checkout -q -b dev; } 2>/dev/null
    echo 'config NOMOUNT' > "$X/up/kernel/src/Kconfig"
    xcommit first; xgit -C "$X/up" tag v1.9; xcommit tagged; xgit -C "$X/up" tag v1.10; xcommit head
    xgit clone -q --bare "$X/up" "$X/up.git" 2>/dev/null
    x_first=$(xgit -C "$X/up" rev-parse v1.9)
    # x_tree <folder of fs>: a new kernel tree; x_clone: with the clone of an earlier run, which stands at the first commit;
    # x_copy: with a copied driver and the two lines a user adds by hand
    x_tree() {
        rm -rf "$X/k"; mkdir -p "$X/k/$1"; F="$X/k/$1"
        printf 'obj-y += x/\n' > "$F/Makefile"; printf 'menu "a"\nendmenu\nmenu "b"\nconfig B\nendmenu\n' > "$F/Kconfig"
    }
    x_clone() { xgit clone -q "$X/up.git" "$X/k/NoMount" 2>/dev/null; xgit -C "$X/k/NoMount" checkout -q -B dev "$x_first" 2>/dev/null; xgit -C "$X/k/NoMount" branch -q -u origin/dev; }
    x_lines() { printf '\nobj-$(CONFIG_NOMOUNT) += nomount/\n' >> "$F/Makefile"; printf 'menu "a"\nendmenu\nmenu "b"\nconfig B\nsource "fs/nomount/Kconfig"\nendmenu\n' > "$F/Kconfig"; }
    x_copy() { mkdir "$F/nomount"; echo '/* copied */' > "$F/nomount/nomount.c"; echo 'config NOMOUNT' > "$F/nomount/Kconfig"; x_lines; }
    # everything in the kernel tree: folders, files with their content, links with their target, where the clone stands
    x_state() {
        (cd "$X/k" && find . -path ./NoMount/.git -prune -o -print | sort | while IFS= read -r p; do
            if [ -L "$p" ]; then echo "$p -> $(readlink "$p")"; elif [ -d "$p" ]; then echo "$p/"; else echo "$p $(cksum < "$p")"; fi
        done
        [ ! -d NoMount ] || { xgit -C NoMount rev-parse HEAD; xgit -C NoMount symbolic-ref -q HEAD || echo detached; })
    }
    # x_run <shell> [argument ...]; the shell "sh-pipe" or "bash-pipe" reads the script from a pipe, as kernel/README.md says
    x_run() {
        x_sh=$1; shift
        (cd "$X/k" && export GIT_CONFIG_NOSYSTEM=1 GIT_CONFIG_GLOBAL="$X/gitconfig" GIT_ALLOW_PROTOCOL=file &&
            case $x_sh in *-pipe) cat "$R/kernel/setup.sh" | "${x_sh%-pipe}" -s "$@" ;; *) "$x_sh" "$R/kernel/setup.sh" "$@" ;; esac) > "$X/out" 2>&1
    }
    x_show() { sed 's/^/     /' "$X/out"; [ ! -f "$X/before" ] || { x_state | diff "$X/before" - | sed 's/^/     /'; }; }
    # a folder in the way. x_stops <name> <shell> [argument ...]: two rows, what the script says and what it leaves. The path
    # it names leads there from the root of the kernel tree: common/fs/nomount where fs lies below common
    x_stops() {
        n=$1; shift; x_state > "$X/before"
        x_run "$@"; rc=$?
        [ "$rc" -ne 0 ] && ! grep -q 'Setup Done' "$X/out" && grep -qF "${F#"$X/k/"}/nomount" "$X/out" && grep -qiE 'remov|delet|(^|[^a-z])rm ' "$X/out" &&
            ok "setup.sh, $n: ends with an error that names the folder and says to remove it" ||
            { bad "setup.sh, $n: ends with an error that names the folder and says to remove it (rc=$rc)"; x_show; }
        [ "$(x_state)" = "$(cat "$X/before")" ] && ok "setup.sh, $n: the kernel tree stays as it was" || { bad "setup.sh, $n: the kernel tree stays as it was"; x_show; }
    }
    x_tree fs; x_clone; x_copy; x_stops "copied driver in fs/nomount, clone of an earlier run" sh dev
    x_tree fs; x_copy
    if have bash; then x_stops "copied driver in fs/nomount, first run from a pipe" bash-pipe
    else skp "setup.sh, copied driver in fs/nomount, first run from a pipe (bash missing)"; fi
    x_tree common/fs; x_clone; x_copy; x_stops "copied driver in common/fs/nomount" sh v1.10
    x_tree fs; mkdir "$F/nomount"; x_stops "empty folder fs/nomount" sh
    # what an earlier setup run left there: its link inside the copied folder
    x_tree fs; x_clone; x_copy; ln -s ../NoMount/kernel/src "$F/nomount/src"; x_stops "copied driver with the link of an earlier run inside" sh dev
    rm -f "$X/before"

    # x_done <folder of fs> <text of the driver>: the link, its relative target, each line once and in its place
    x_done() {
        case $1 in fs) t=../NoMount/kernel/src ;; *) t=../../NoMount/kernel/src ;; esac
        [ "$rc" -eq 0 ] && grep -q 'NoMount Setup Done!' "$X/out" && [ "$(readlink "$F/nomount")" = "$t" ] && [ "$(cat "$F/nomount/nomount.c")" = "/* $2 */" ] &&
            [ "$(cat "$F/Makefile")" = "$(printf 'obj-y += x/\n\nobj-$(CONFIG_NOMOUNT) += nomount/')" ] && [ ! -e "$F/Kconfig.tmp" ] &&
            [ "$(cat "$F/Kconfig")" = "$(printf 'menu "a"\nendmenu\nmenu "b"\nconfig B\nsource "fs/nomount/Kconfig"\nendmenu')" ]
    }
    x_row() { if x_done "$2" "$3"; then ok "setup.sh: $1"; else bad "setup.sh: $1 (rc=$rc)"; x_show; fi; }
    for s in sh sh-pipe bash bash-pipe; do
        if have "${s%-pipe}"; then
            x_tree fs; x_run "$s"; rc=$?; x_row "first run without an argument takes the newest tag ($s)" fs tagged
            x_run "$s" dev; rc=$?; x_row "second run, with a branch: the link leads to its head, no line twice ($s)" fs head
        else skp "setup.sh: first and second run ($s missing)"; fi
    done
    x_state > "$X/before"; x_run sh dev; rc=$?
    x_done fs head && [ "$(x_state)" = "$(cat "$X/before")" ] && ok "setup.sh: a run on a tree that is set up changes nothing" || { bad "setup.sh: a run on a tree that is set up changes nothing (rc=$rc)"; x_show; }
    rm -f "$X/before"
    x_run sh "$x_first"; rc=$?; x_row "a chosen commit" fs first
    x_tree common/fs; x_run sh v1.9; rc=$?; x_row "fs below common, a chosen tag" common/fs first
    # an earlier run that was ended: after the clone; after the link; before fs/Kconfig
    x_tree fs; x_clone; x_run sh; rc=$?; x_row "an earlier run ended after its clone" fs tagged
    x_tree fs; x_clone; ln -s ../NoMount/kernel/src "$F/nomount"; x_run sh; rc=$?; x_row "an earlier run ended after its link" fs tagged
    x_tree fs; x_clone; ln -s ../NoMount/kernel/src "$F/nomount"; printf '\nobj-$(CONFIG_NOMOUNT) += nomount/\n' >> "$F/Makefile"
    x_run sh; rc=$?; x_row "an earlier run ended before fs/Kconfig" fs tagged
    # a link to another place is replaced, what it led to stays
    x_tree fs; mkdir "$X/k/other"; echo '/* other */' > "$X/k/other/nomount.c"; ln -s ../other "$F/nomount"; x_run sh dev; rc=$?
    x_done fs head && [ "$(ls "$X/k/other")" = nomount.c ] && [ "$(cat "$X/k/other/nomount.c")" = '/* other */' ] &&
        ok "setup.sh: a link to another folder is replaced, that folder stays as it was" || { bad "setup.sh: a link to another folder is replaced, that folder stays as it was (rc=$rc)"; x_show; }
    x_tree fs; ln -s ../gone "$F/nomount"; x_run sh dev; rc=$?; x_row "a link that leads nowhere is replaced" fs head
    # the way out of the error: the folder is removed by hand, the lines are there
    x_tree fs; x_copy; x_run sh dev; rm -rf "$F/nomount"; x_run sh dev; rc=$?; x_row "after the copied folder was removed the next run sets up" fs head
    # the clean-up run
    x_clean() { [ "$rc" -eq 0 ] && grep -q 'Cleanup complete' "$X/out" && ! grep -q nomount "$F/Makefile" "$F/Kconfig" && [ ! -e "$X/k/NoMount" ]; }
    x_run sh --cleanup; rc=$?
    x_clean && [ ! -L "$F/nomount" ] && [ ! -e "$F/nomount" ] && ok "setup.sh --cleanup: link, lines and clone are gone" || { bad "setup.sh --cleanup: link, lines and clone are gone (rc=$rc)"; x_show; }
    x_run sh --cleanup; rc=$?
    x_clean && ok "setup.sh --cleanup: a second one ends well" || { bad "setup.sh --cleanup: a second one ends well (rc=$rc)"; x_show; }
    x_tree fs; x_clone; x_copy; x_run sh --cleanup; rc=$?
    x_clean && [ "$(cat "$F/nomount/nomount.c")" = '/* copied */' ] && [ -f "$F/nomount/Kconfig" ] &&
        ok "setup.sh --cleanup: works beside a copied driver and leaves that folder" || { bad "setup.sh --cleanup: works beside a copied driver and leaves that folder (rc=$rc)"; x_show; }
    x_tree fs; x_copy; x_state > "$X/before"; x_run sh --help; rc=$?
    [ "$rc" -eq 0 ] && grep -q '^Usage: ' "$X/out" && [ "$(x_state)" = "$(cat "$X/before")" ] && ok "setup.sh --help: the usage, nothing else" || { bad "setup.sh --help: the usage, nothing else (rc=$rc)"; x_show; }
    rm -rf "$X/k"; mkdir "$X/k"; x_state > "$X/before"; x_run sh dev; rc=$?
    [ "$rc" -eq 127 ] && grep -q '"fs/" directory not found' "$X/out" && [ "$(x_state)" = "$(cat "$X/before")" ] &&
        ok "setup.sh: outside a kernel tree it ends with an error and fetches nothing" || { bad "setup.sh: outside a kernel tree it ends with an error and fetches nothing (rc=$rc)"; x_show; }
else
    skp "kernel/setup.sh with something at fs/nomount (git, cksum or GNU realpath missing)"
fi

# --- nm CLI against a fake driver (tests/nm_fake_driver.c logs every request)
CC=$(command -v cc || command -v gcc || command -v clang || true)
if [ -n "$CC" ] && "$CC" -std=gnu11 -w -Dsyscall=nm_test_syscall -Dmain=nm_main -c "$R/userspace/src/nm.c" -o "$W/nm.o" 2>"$W/cc.out" &&
   "$CC" -std=gnu11 -w "$R/tests/nm_fake_driver.c" "$W/nm.o" -o "$W/nm-fake" 2>>"$W/cc.out"; then
    ok "nm.c builds against the fake driver"
    # nm runs under a time bound: an nm that never ends its request loop fails its check instead of holding the run
    to=; have timeout && to="timeout 10"
    # shellcheck disable=SC2086
    nm_fake() { : > "$W/drv.log"; NM_FAKE_LOG="$W/drv.log" $to "$W/nm-fake" "$@" > "$W/nm.out" 2>&1; }
    nm_fake clear; rc=$?
    [ "$rc" -eq 0 ] && [ "$(cat "$W/drv.log")" = "cmd=6 uid=0 arg1=0 size=0" ] && ok "nm clear: clears all" || bad "nm clear (rc=$rc): $(cat "$W/drv.log")"
    nm_fake clear all; rc=$?
    [ "$rc" -eq 0 ] && grep -q '^cmd=6 ' "$W/drv.log" && ok "nm clear all: clears all" || bad "nm clear all (rc=$rc): $(cat "$W/drv.log")"
    nm_fake clear rules; rc=$?
    [ "$rc" -eq 0 ] && grep -q '^cmd=7 ' "$W/drv.log" && ok "nm clear rules: clears rules" || bad "nm clear rules (rc=$rc): $(cat "$W/drv.log")"
    nm_fake clear uid; rc=$?
    [ "$rc" -eq 0 ] && grep -q '^cmd=8 ' "$W/drv.log" && ok "nm clear uid: clears uids" || bad "nm clear uid (rc=$rc): $(cat "$W/drv.log")"
    for word in uids rule everything; do
        nm_fake clear "$word"; rc=$?
        [ "$rc" -eq 1 ] && [ ! -s "$W/drv.log" ] && grep -q 'Usage' "$W/nm.out" && ok "nm clear $word: rejected, nothing sent" ||
            bad "nm clear $word (rc=$rc) sent: $(cat "$W/drv.log")"
    done
    # shellcheck disable=SC2086
    nm_split() { : > "$W/drv.log"; NM_FAKE_LOG="$W/drv.log" $to "$W/nm-fake" "$@" > "$W/nm.stdout" 2> "$W/nm.stderr"; }
    nm_split rule add --uid abc /a /b; rc=$?
    [ "$rc" -eq 1 ] && [ ! -s "$W/nm.stdout" ] && grep -q 'invalid --uid' "$W/nm.stderr" && ok "nm: argument errors go to stderr" ||
        bad "nm argument error (rc=$rc) stdout: $(cat "$W/nm.stdout") stderr: $(cat "$W/nm.stderr")"
    # uid range 0-0 is the driver's global rule: uid 0 alone is refused instead of silently becoming global,
    # and an excluded range starting at 0 is refused instead of silently excluding nothing
    for a in "--uid 0" "--uid-range 0" "--uid-range 0-0" "--uid-excluded 0"; do
        # shellcheck disable=SC2086
        nm_split rule add --uid-range all $a /a /b; rc=$?
        [ "$rc" -eq 1 ] && [ ! -s "$W/drv.log" ] && grep -q 'uid 0' "$W/nm.stderr" && ok "nm rule add $a: refused, nothing sent" ||
            bad "nm rule add $a (rc=$rc) sent: $(cat "$W/drv.log") stderr: $(cat "$W/nm.stderr")"
    done
    nm_split rule add --uid 1000 /a /b; rc=$?
    [ "$rc" -eq 0 ] && grep -q '^cmd=2 ' "$W/drv.log" && ok "nm rule add --uid 1000: sent" || bad "nm rule add --uid 1000 (rc=$rc)"
    # a misspelled option of rule add/del was taken as a relative path (<cwd>/--whiteot -> /a); it is refused now
    for a in add del; do
        nm_split rule $a --whiteot /a; rc=$?
        [ "$rc" -eq 1 ] && [ ! -s "$W/drv.log" ] && grep -q 'unknown option' "$W/nm.stderr" && ok "nm rule $a --whiteot: unknown option refused, nothing sent" ||
            bad "nm rule $a --whiteot (rc=$rc) sent: $(cat "$W/drv.log") stderr: $(cat "$W/nm.stderr")"
    done
    # --mod belongs to rule list alone: add and del refuse it as any other unknown option
    for a in "add --mod=x /a /b" "add --mod x /a /b" "del --mod=x /a" "del --mod x /a"; do
        # shellcheck disable=SC2086
        nm_split rule $a; rc=$?
        [ "$rc" -eq 1 ] && [ ! -s "$W/drv.log" ] && grep -q 'unknown option' "$W/nm.stderr" && ok "nm rule $a: unknown option refused, nothing sent" ||
            bad "nm rule $a (rc=$rc) sent: $(cat "$W/drv.log") stderr: $(cat "$W/nm.stderr")"
    done
    export NM_FAKE_RULES=3; nm_split rule list --mod=/r1; r1=$?; o1=$(cat "$W/nm.stdout"); nm_split rule list --mod /r1; r2=$?; unset NM_FAKE_RULES
    [ "$r1$r2" = 00 ] && [ "$o1" = '/v1 -> /r1' ] && [ "$(cat "$W/nm.stdout")" = "$o1" ] && ok "nm rule list --mod: the rules of one module" ||
        bad "nm rule list --mod (rc $r1 $r2): $o1 / $(cat "$W/nm.stdout")"
    nm_split rule list --mod="$(printf '%05000d' 0)"; rc=$?
    [ "$rc" -eq 1 ] && [ ! -s "$W/nm.stdout" ] && [ "$(cat "$W/nm.stderr")" = 'nm: invalid module name' ] && ok "nm rule list --mod: an invalid module name is reported on stderr" ||
        bad "nm rule list --mod, invalid name (rc=$rc) stdout: $(cat "$W/nm.stdout") stderr: $(cat "$W/nm.stderr")"
    nm_split rule add --whiteout /a; rc=$?; r1=$rc; nm_split rule add --opaque /a /b; rc=$?; r2=$rc
    nm_split rule list --json; rc=$?; r3=$rc; nm_split rule list json; r4=$?
    [ "$r1$r2$r3$r4" = 0000 ] && ok "nm: --whiteout, --opaque, --json, json accepted" || bad "nm known options (rc $r1 $r2 $r3 $r4)"
    # --help and -h ask for the usage: exit 0; no command or an unknown one prints it too, as an error (exit 1)
    for a in --help -h; do
        nm_split "$a"; rc=$?
        [ "$rc" -eq 0 ] && grep -q '^NoMount CLI' "$W/nm.stdout" && grep -q 'nm --help, -h' "$W/nm.stdout" && [ ! -s "$W/nm.stderr" ] && [ ! -s "$W/drv.log" ] &&
            ok "nm $a: the usage on stdout, exit 0, nothing sent" || bad "nm $a (rc=$rc) stdout: $(head -2 "$W/nm.stdout") stderr: $(cat "$W/nm.stderr")"
    done
    for a in "" bogus "rule bogus"; do
        # shellcheck disable=SC2086
        nm_split $a; rc=$?
        [ "$rc" -eq 1 ] && grep -q '^NoMount CLI' "$W/nm.stdout" && [ ! -s "$W/drv.log" ] && ok "nm ${a:-without a command}: the usage, exit 1" ||
            bad "nm ${a:-without a command} (rc=$rc): $(head -2 "$W/nm.stdout")"
    done
    # the driver refuses a rule whose backing is on the target's filesystem with EXDEV: nm says why
    mkdir -p "$W/fmod/etc/nm-fake-dir" && : > "$W/fmod/etc/nm-fake-dir/f"
    export NM_FAKE_ADD_ERRNO=18
    nm_split rule add /a /b; r1=$?; cp "$W/nm.stderr" "$W/exdev.add"
    nm_split module load "$W/fmod" --targets=etc; r2=$?; cp "$W/nm.stderr" "$W/exdev.mod"
    unset NM_FAKE_ADD_ERRNO
    export NM_FAKE_DEL_ERRNO=18; nm_split rule del /a; r3=$?; unset NM_FAKE_DEL_ERRNO
    [ "$r1" -eq 1 ] && grep -q 'same filesystem' "$W/exdev.add" && [ "$r2" -eq 1 ] && grep -q 'same filesystem' "$W/exdev.mod" &&
        grep -q 'errno 18' "$W/exdev.mod" && grep -q '^nm_load_status=1$' "$W/exdev.mod" && [ "$r3" -eq 1 ] && ! grep -q 'same filesystem' "$W/nm.stderr" &&
        ok "nm: a rule refused with EXDEV is explained (rule add, module load keeps errno and nm_load_status=1)" ||
        bad "nm EXDEV (rc $r1 $r2 $r3): $(cat "$W/exdev.add" "$W/exdev.mod")"
    # more rules than one request holds: every rule reaches the driver once, over several requests
    set --; i=0; while [ "$i" -lt 40 ]; do set -- "$@" "/v$i/$(printf '%0100d' "$i")" "/r$i/$(printf '%0100d' "$i")"; i=$((i + 1)); done
    nm_split rule add "$@"; rc=$?
    reqs=$(grep -c '^cmd=2 ' "$W/drv.log"); paths=$(grep '^path=' "$W/drv.log" | sort -u | wc -l); all=$(grep -c '^path=' "$W/drv.log")
    [ "$rc" -eq 0 ] && [ "$reqs" -gt 1 ] && [ "$paths" -eq 40 ] && [ "$all" -eq 40 ] && ok "nm rule add: 40 rules over $reqs requests, each sent once" ||
        bad "nm rule add of 40 rules (rc=$rc requests=$reqs distinct=$paths sent=$all)"
    big=$(awk '$1 == "cmd=2" { sub("size=", "", $4); if ($4 + 0 > 4068) n++ } END { print n + 0 }' "$W/drv.log")
    [ "$big" -ge 1 ] && [ ! -s "$W/nm.stderr" ] && ok "nm rule add: after the first page the rest goes in one multipage request" ||
        bad "nm rule add multipage (requests over one page: $big) stderr: $(cat "$W/nm.stderr")"
    # an older driver (a kernel that pins an older NoMount) refuses the 16-byte multipage form: nm stays on one page, silently
    export NM_FAKE_ONE_PAGE=1; nm_split rule add "$@"; rc=$?; unset NM_FAKE_ONE_PAGE
    big=$(awk '$1 == "cmd=2" { sub("size=", "", $4); if ($4 + 0 > 4068) n++ } END { print n + 0 }' "$W/drv.log")
    all=$(grep -c '^path=' "$W/drv.log"); paths=$(grep '^path=' "$W/drv.log" | sort -u | wc -l)
    [ "$rc" -eq 0 ] && [ "$big" -eq 0 ] && [ "$paths" -eq 40 ] && [ "$all" -eq 40 ] && [ ! -s "$W/nm.stderr" ] &&
        ok "nm rule add with an older one-page driver: 40 rules in one-page requests, each once, nothing on stderr" ||
        bad "nm rule add with an older driver (rc=$rc over-one-page=$big distinct=$paths sent=$all) stderr: $(cat "$W/nm.stderr")"
    # the driver goes away after the first page and the multipage probe: the multipage request that gets no answer
    # is reported as a one-page one is (it was silent)
    export NM_FAKE_GONE_AFTER=2; nm_split rule add "$@"; rc=$?; unset NM_FAKE_GONE_AFTER
    [ "$rc" -eq 1 ] && [ "$(grep -c '^cmd=' "$W/drv.log")" -eq 3 ] && [ "$(cat "$W/nm.stderr")" = 'nm: no NoMount driver answered: errno 19' ] &&
        ok "nm rule add: a multipage request no driver answers is reported on stderr, exit 1" ||
        bad "nm rule add, driver gone before the multipage request (rc=$rc requests=$(grep -c '^cmd=' "$W/drv.log")) stderr: $(cat "$W/nm.stderr")"
    set --
    # the lists come in pages: nm asks for the next page until the driver says there is none
    export NM_FAKE_UIDS="10001 10002 10003"; nm_split uid list; rc=$?; unset NM_FAKE_UIDS
    [ "$rc" -eq 0 ] && [ "$(tr -d ' \n' < "$W/nm.stdout")" = '[10001,10002,10003]' ] && ok "nm uid list: every page" ||
        bad "nm uid list over two pages (rc=$rc): $(cat "$W/nm.stdout")"
    export NM_FAKE_RULES=3; nm_split rule list; rc=$?; unset NM_FAKE_RULES
    [ "$rc" -eq 0 ] && [ "$(cat "$W/nm.stdout")" = "$(printf '/v0 -> /r0\n/v1 -> /r1\n/v2 -> /r2')" ] && ok "nm rule list: every page" ||
        bad "nm rule list over two pages (rc=$rc): $(cat "$W/nm.stdout")"
    # every kind of rule the driver lists, as text and as JSON: plain, whiteout, virtual dir, opaque, one uid, a uid range,
    # excluded uids (one and a range), the global rule with an excluded range, and a name JSON has to escape
    printf '%s\n' '0 0 0 0 0 /system/etc/plain /data/r/plain' '4 0 0 0 0 /system/etc/gone -' '2 0 0 0 0 /system/vdir -' \
        '8 0 0 0 0 /system/etc/opq /data/r/opq' '0 10123 10123 0 0 /system/etc/one /data/r/one' '0 10000 19999 0 0 /system/etc/range /data/r/range' \
        '0 0 4294967295 10100 10100 /system/etc/excl1 /data/r/excl1' '0 0 4294967295 10100 10199 /system/etc/excl /data/r/excl' \
        '0 0 0 10100 10199 /system/etc/defx /data/r/defx' '0 0 0 0 0 /system/etc/q"b\c /data/r/q' > "$W/kinds"
    export NM_FAKE_RULE_FILE="$W/kinds"
    nm_split rule list; rc=$?
    printf '%s\n' '/system/etc/plain -> /data/r/plain' '/system/etc/gone (whiteout)' '/system/vdir (virtual dir)' \
        '/system/etc/opq -> /data/r/opq (opaque)' '/system/etc/one -> /data/r/one [UID: 10123]' '/system/etc/range -> /data/r/range [UID: 10000-19999]' \
        '/system/etc/excl1 -> /data/r/excl1 [UID: 0-4294967295 excl 10100]' '/system/etc/excl -> /data/r/excl [UID: 0-4294967295 excl 10100-10199]' \
        '/system/etc/defx -> /data/r/defx' '/system/etc/q"b\c -> /data/r/q' > "$W/kinds.want"
    [ "$rc" -eq 0 ] && cmp -s "$W/nm.stdout" "$W/kinds.want" && [ ! -s "$W/nm.stderr" ] && ok "nm rule list: every rule kind as text" ||
        bad "nm rule list of every kind (rc=$rc): $(diff "$W/kinds.want" "$W/nm.stdout")"
    nm_split rule list --json; rc=$?
    cp "$W/nm.stdout" "$W/kinds.json"
    {
        printf '[\n  {\n    "virtual": "/system/etc/plain",\n    "real": "/data/r/plain"\n  },\n'
        printf '  {\n    "virtual": "/system/etc/gone",\n    "whiteout": true\n  },\n'
        printf '  {\n    "virtual": "/system/vdir",\n    "virtual_dir": true\n  },\n'
        printf '  {\n    "virtual": "/system/etc/opq",\n    "real": "/data/r/opq",\n    "opaque": true\n  },\n'
        printf '  {\n    "virtual": "/system/etc/one",\n    "real": "/data/r/one",\n    "uid": 10123,\n    "uid_end": 10123\n  },\n'
        printf '  {\n    "virtual": "/system/etc/range",\n    "real": "/data/r/range",\n    "uid": 10000,\n    "uid_end": 19999\n  },\n'
        printf '  {\n    "virtual": "/system/etc/excl1",\n    "real": "/data/r/excl1",\n    "uid": 0,\n    "uid_end": 4294967295,\n    "deny_start": 10100,\n    "deny_end": 10100\n  },\n'
        printf '  {\n    "virtual": "/system/etc/excl",\n    "real": "/data/r/excl",\n    "uid": 0,\n    "uid_end": 4294967295,\n    "deny_start": 10100,\n    "deny_end": 10199\n  },\n'
        printf '  {\n    "virtual": "/system/etc/defx",\n    "real": "/data/r/defx",\n    "default": true,\n    "deny_start": 10100,\n    "deny_end": 10199\n  },\n'
        printf '  {\n    "virtual": "/system/etc/q\\"b\\\\c",\n    "real": "/data/r/q"\n  }\n]\n'
    } > "$W/kinds.json.want"
    [ "$rc" -eq 0 ] && cmp -s "$W/kinds.json" "$W/kinds.json.want" && [ ! -s "$W/nm.stderr" ] && ok "nm rule list --json: every rule kind" ||
        bad "nm rule list --json of every kind (rc=$rc): $(diff "$W/kinds.json.want" "$W/kinds.json")"
    if have python3; then
        python3 -I -c 'import json,sys
r=json.load(open(sys.argv[1]))
assert [x["virtual"] for x in r][-1] == "/system/etc/q\"b\\c"
assert r[1].get("whiteout") is True and "real" not in r[1] and r[2].get("virtual_dir") is True and r[3].get("opaque") is True
assert r[8].get("default") is True and "uid" not in r[8] and (r[7]["deny_start"], r[7]["deny_end"]) == (10100, 10199)' "$W/kinds.json" &&
            ok "nm rule list --json: valid JSON with the escaped name" || bad "nm rule list --json is not valid JSON: $(cat "$W/kinds.json")"
    else skp "nm rule list --json parse (python3 missing)"
    fi
    unset NM_FAKE_RULE_FILE
    nm_split rule add "/$(printf '%0300d' 0)" /b; rc=$?
    [ "$rc" -ne 0 ] && [ ! -s "$W/nm.stdout" ] && grep -q 'invalid path' "$W/nm.stderr" && ok "nm: invalid path goes to stderr" ||
        bad "nm invalid path (rc=$rc) stdout: $(cat "$W/nm.stdout")"
    for a in add del; do
        nm_split rule $a; rc=$?
        [ "$rc" -eq 1 ] && [ ! -s "$W/drv.log" ] && [ -s "$W/nm.stderr" ] && ok "nm rule $a without paths: message, exit 1" ||
            bad "nm rule $a without paths (rc=$rc) stderr: $(cat "$W/nm.stderr")"
    done
    nm_split uid block_isolated maybe; rc=$?
    [ "$rc" -eq 1 ] && [ ! -s "$W/drv.log" ] && grep -q 'block_isolated' "$W/nm.stderr" && ok "nm uid block_isolated <bad>: message, exit 1" ||
        bad "nm uid block_isolated bad (rc=$rc) stderr: $(cat "$W/nm.stderr")"
    nm_split uid block_isolated on; rc=$?
    [ "$rc" -eq 0 ] && grep -q '^cmd=11 uid=0 arg1=1 ' "$W/drv.log" && ok "nm uid block_isolated on: sent" || bad "nm uid block_isolated on (rc=$rc)"
    # the other commands the WebUI runs: block_isolated off and its state read, uid del, uid clear, rule clear
    nm_split uid block_isolated off; rc=$?
    [ "$rc" -eq 0 ] && [ "$(cat "$W/drv.log")" = "cmd=11 uid=0 arg1=0 size=0" ] && ok "nm uid block_isolated off: sent" ||
        bad "nm uid block_isolated off (rc=$rc): $(cat "$W/drv.log")"
    for st in 0 1; do
        if [ "$st" = 1 ]; then export NM_FAKE_ISOLATED=1; fi
        nm_split uid block_isolated; rc=$?; unset NM_FAKE_ISOLATED
        [ "$rc" -eq 0 ] && [ "$(cat "$W/nm.stdout")" = "$st" ] && [ ! -s "$W/nm.stderr" ] && [ "$(cat "$W/drv.log")" = "cmd=12 uid=0 arg1=0 size=0" ] &&
            ok "nm uid block_isolated without an argument: prints the driver's state ($st)" ||
            bad "nm uid block_isolated state $st (rc=$rc) stdout: $(cat "$W/nm.stdout") log: $(cat "$W/drv.log")"
    done
    nm_split uid del 10001 10002; rc=$?
    [ "$rc" -eq 0 ] && [ "$(tr '\n' ' ' < "$W/drv.log")" = "cmd=5 uid=10001 arg1=0 size=0 cmd=5 uid=10002 arg1=0 size=0 " ] && [ ! -s "$W/nm.stdout" ] &&
        ok "nm uid del of 2 uids: one request per uid" || bad "nm uid del (rc=$rc): $(cat "$W/drv.log")"
    nm_split uid clear; rc=$?
    [ "$rc" -eq 0 ] && [ "$(cat "$W/drv.log")" = "cmd=8 uid=0 arg1=0 size=0" ] && ok "nm uid clear: clears uids" || bad "nm uid clear (rc=$rc): $(cat "$W/drv.log")"
    nm_split rule clear; rc=$?
    [ "$rc" -eq 0 ] && [ "$(cat "$W/drv.log")" = "cmd=7 uid=0 arg1=0 size=0" ] && ok "nm rule clear: clears rules" || bad "nm rule clear (rc=$rc): $(cat "$W/drv.log")"
    nm_split version; rc=$?
    [ "$rc" -eq 0 ] && [ "$(cat "$W/nm.stdout")" = 23 ] && [ ! -s "$W/nm.stderr" ] && ok "nm version: driver version on stdout" || bad "nm version (rc=$rc)"
    # no driver (the request fails and no status is written): one line on stderr per run, stdout and exit codes as before
    absent='nm: no NoMount driver answered: errno 19'
    export NM_FAKE_ABSENT=1
    nm_split version; rc=$?
    [ "$rc" -eq 1 ] && [ ! -s "$W/nm.stdout" ] && [ "$(cat "$W/nm.stderr")" = "$absent" ] && ok "nm version without a driver: says so on stderr, exit 1" ||
        bad "nm version without a driver (rc=$rc) stdout: $(cat "$W/nm.stdout") stderr: $(cat "$W/nm.stderr")"
    nm_split uid add 10001 10002 10003; rc=$?
    [ "$rc" -eq 1 ] && [ "$(grep -c '^cmd=' "$W/drv.log")" -eq 3 ] && [ "$(cat "$W/nm.stderr")" = "$absent" ] && ok "nm uid add of 3 uids without a driver: one line for 3 requests" ||
        bad "nm uid add without a driver (rc=$rc) stderr: $(cat "$W/nm.stderr")"
    nm_split rule list --json; rc=$?
    [ "$rc" -eq 1 ] && [ "$(cat "$W/nm.stdout")" = "$(printf '[\n\n]')" ] && [ "$(cat "$W/nm.stderr")" = "$absent" ] && ok "nm rule list --json without a driver: same stdout, the line on stderr" ||
        bad "nm rule list --json without a driver (rc=$rc) stdout: $(cat "$W/nm.stdout") stderr: $(cat "$W/nm.stderr")"
    nm_split module load "$W/fmod" --targets=etc; rc=$?
    [ "$rc" -eq 1 ] && [ "$(grep -c "^$absent\$" "$W/nm.stderr")" -eq 1 ] && grep -q '^nm_load_status=1$' "$W/nm.stderr" && ok "nm module load without a driver: the line once, nm_load_status=1 kept" ||
        bad "nm module load without a driver (rc=$rc) stderr: $(cat "$W/nm.stderr")"
    unset NM_FAKE_ABSENT
    # an error the driver answers is named for the commands that print nothing of their own
    export NM_FAKE_ADD_ERRNO=22; nm_split rule add /a /b; rc=$?; unset NM_FAKE_ADD_ERRNO
    [ "$rc" -eq 1 ] && [ "$(cat "$W/nm.stderr")" = 'nm: the driver refused the request: errno 22' ] && ok "nm rule add refused by the driver: errno on stderr" ||
        bad "nm rule add refused by the driver (rc=$rc) stderr: $(cat "$W/nm.stderr")"
    # the module walk: a plain file, .remove and .replace (with and without content), a file and a directory symlink, a
    # .replace directory reached through a directory symlink (sent with the link's path: the driver follows it),
    # a dangling symlink and a symlink loop. Character devices and trusted.overlay.opaque have their own case below.
    wm="$W/wmod"; mkdir -p "$wm/etc/plain" "$wm/etc/rm_dir" "$wm/etc/rep_dir" "$wm/etc/empty_rep" "$wm/ext/dir"
    : > "$wm/etc/plain/file.conf"; : > "$wm/etc/rm_dir/.remove"; : > "$wm/etc/rm_dir/hidden"; : > "$wm/etc/rep_dir/.replace"; : > "$wm/etc/rep_dir/a"
    : > "$wm/etc/empty_rep/.replace"; : > "$wm/ext/target.txt"; : > "$wm/ext/dir/f"
    ln -s ../ext/target.txt "$wm/etc/link_file"; ln -s ../ext/dir "$wm/etc/link_dir"; ln -s .. "$wm/etc/plain/loop"; ln -s missing "$wm/etc/dangling"
    mkdir -p "$wm/ext/rdir"; : > "$wm/ext/rdir/.replace"; : > "$wm/ext/rdir/g"; ln -s ../ext/rdir "$wm/etc/link_rdir"
    # the dangling link makes nm walk the module a second time after the first batch (its target may be a rule of
    # that batch): every rule is sent once per pass
    nm_split module load "$wm" --targets=etc; rc=$?
    grep '^rule ' "$W/drv.log" | sed "s|$wm|M|g" | LC_ALL=C sort > "$W/walk.all"
    LC_ALL=C sort -u "$W/walk.all" > "$W/walk.got"
    printf '%s\n' 'rule flags=0 /etc/link_dir/f -> M/etc/link_dir/f' 'rule flags=0 /etc/link_file -> M/etc/link_file' \
        'rule flags=0 /etc/link_rdir/g -> M/etc/link_rdir/g' \
        'rule flags=0 /etc/plain/file.conf -> M/etc/plain/file.conf' 'rule flags=0 /etc/rep_dir/a -> M/etc/rep_dir/a' \
        'rule flags=4 /etc/empty_rep -> ' 'rule flags=4 /etc/rm_dir -> ' 'rule flags=8 /etc/link_rdir -> M/etc/link_rdir' \
        'rule flags=8 /etc/rep_dir -> M/etc/rep_dir' > "$W/walk.want"
    [ "$rc" -eq 0 ] && cmp -s "$W/walk.got" "$W/walk.want" && [ "$(wc -l < "$W/walk.all")" -eq $((2 * $(wc -l < "$W/walk.want"))) ] &&
        grep -q "^nm: skipping symlink loop: $wm/etc/plain/loop\$" "$W/nm.stderr" && grep -q '^nm_load_status=0$' "$W/nm.stderr" &&
        ok "nm module load: walk rules for files, .remove, .replace, symlinks; dangling link skipped after a second pass, loop warned" ||
        bad "nm module load walk (rc=$rc): $(diff "$W/walk.want" "$W/walk.got") $(cat "$W/nm.stderr")"
    # a character device is a whiteout, a directory with trusted.overlay.opaque=y an opaque dir (a whiteout when empty).
    # Creating them needs root, and CAP_SYS_ADMIN for the trusted.* xattr: skipped elsewhere
    om="$W/opqmod"; rm -rf "$om"; mkdir -p "$om/etc/odir" "$om/etc/oempty"; : > "$om/etc/odir/f"
    if [ "$(id -u)" = 0 ] && have python3 && mknod "$om/etc/cdev" c 0 0 2>/dev/null &&
       python3 -I -c 'import os,sys
for d in sys.argv[1:]: os.setxattr(d, "trusted.overlay.opaque", b"y")' "$om/etc/odir" "$om/etc/oempty" 2>/dev/null; then
        nm_split module load "$om" --targets=etc; rc=$?
        grep '^rule ' "$W/drv.log" | sed "s|$om|M|g" | LC_ALL=C sort -u > "$W/opq.got"
        printf '%s\n' 'rule flags=0 /etc/odir/f -> M/etc/odir/f' 'rule flags=4 /etc/cdev -> ' 'rule flags=4 /etc/oempty -> ' \
            'rule flags=8 /etc/odir -> M/etc/odir' > "$W/opq.want"
        [ "$rc" -eq 0 ] && cmp -s "$W/opq.got" "$W/opq.want" &&
            ok "nm module load: a character device is a whiteout, a trusted.overlay.opaque dir is opaque (empty: a whiteout)" ||
            bad "nm module load of a char device and opaque dirs (rc=$rc): $(diff "$W/opq.want" "$W/opq.got") $(cat "$W/nm.stderr")"
    else skp "nm module load of a character device and trusted.overlay.opaque dirs (needs root with CAP_SYS_ADMIN and python3)"
    fi
    # the second pass sends the first pass's rules again (each answers -EEXIST) and the rules whose target appeared
    # meanwhile: a rule the driver refuses there fails the load with the current driver and with an older one-page
    # driver, which answers a request with the status of its first failed rule (that pass goes one rule a request).
    # The .replace dir is queued before the dangling link inside it, so the refused rule never comes first.
    lm="$W/latemod"; mkdir -p "$lm/etc/d"; : > "$lm/etc/d/.replace"; ln -s ../../tgt "$lm/etc/d/late"
    for drv in current older; do
        rm -f "$lm/tgt"; [ "$drv" = older ] && export NM_FAKE_ONE_PAGE=1
        export NM_FAKE_DUP=1 NM_FAKE_TOUCH="$lm/tgt" NM_FAKE_ADD_FAIL=/etc/d/late:22
        nm_split module load "$lm" --targets=etc; rc=$?
        unset NM_FAKE_DUP NM_FAKE_TOUCH NM_FAKE_ADD_FAIL NM_FAKE_ONE_PAGE
        [ "$rc" -eq 1 ] && grep -q '^path=/etc/d/late$' "$W/drv.log" && grep -q 'errno 22' "$W/nm.stderr" && grep -q '^nm_load_status=1$' "$W/nm.stderr" &&
            ok "nm module load ($drv driver): a rule refused on the second pass fails the load, nm_load_status=1" ||
            bad "nm module load second-pass refusal, $drv driver (rc=$rc): $(grep '^cmd=\|^path=' "$W/drv.log" | tr '\n' ' ') $(cat "$W/nm.stderr")"
    done
    # the dead link has no rule, a delete for it changes nothing
    nm_split module unload "$wm" --targets=etc; rc=$?
    [ "$rc" -eq 0 ] && [ "$(grep '^path=' "$W/drv.log" | grep -v '^path=/etc/dangling$' | LC_ALL=C sort | tr '\n' ' ')" = 'path=/etc/empty_rep path=/etc/link_dir/f path=/etc/link_file path=/etc/link_rdir path=/etc/link_rdir/g path=/etc/plain/file.conf path=/etc/rep_dir path=/etc/rep_dir/a path=/etc/rm_dir path=/etc/rm_dir/hidden ' ] &&
        ok "nm module unload: also walks under a .remove dir, deletes every rule" || bad "nm module unload walk (rc=$rc): $(grep '^path=' "$W/drv.log" | tr '\n' ' ')"
    # nm module list --json, the listing the WebUI reads, over a modules dir of fixtures (nm built with NM_MODULES_DIR):
    # name from module.prop (JSON-escaped), disable and skip_mount, file counts from the driver's rules by real path and
    # whiteouts by virtual path; a dir without module.prop, NoMount itself, dot dirs and plain files are not modules.
    # The fixtures use the partition etc (--targets=etc): a partition counts only where the host has that directory
    md="$W/mods"; mkdir -p "$md/alpha/etc/rmdir" "$md/alpha/etc/bin" "$md/beta/etc" "$md/gamma" "$md/delta/etc" \
        "$md/nomount" "$md/.hidden"; md=$(cd -P "$md" && pwd)
    printf 'id=alpha\nname=Alpha "One"\n' > "$md/alpha/module.prop"; : > "$md/alpha/etc/a.conf"; : > "$md/alpha/etc/bin/tool"
    : > "$md/alpha/etc/rmdir/.remove"; printf 'name=Beta\n' > "$md/beta/module.prop"; : > "$md/beta/disable"; : > "$md/beta/etc/b.conf"
    printf 'name=Gamma\n' > "$md/gamma/module.prop"; : > "$md/gamma/skip_mount"; : > "$md/delta/etc/d.conf"; printf 'name=NoMount\n' > "$md/nomount/module.prop"
    printf 'name=Hidden\n' > "$md/.hidden/module.prop"; : > "$md/zfile"
    printf '%s\n' "0 0 0 0 0 /etc/a.conf $md/alpha/etc/a.conf" "0 0 0 0 0 /etc/bin/tool $md/alpha/etc/bin/tool" \
        '4 0 0 0 0 /etc/rmdir -' "0 0 0 0 0 /etc/b.conf $md/beta/etc/b.conf" '0 0 0 0 0 /etc/other /data/elsewhere' \
        '2 0 0 0 0 /etc/vdir -' > "$W/modrules"
    if "$CC" -std=gnu11 -w -Dsyscall=nm_test_syscall -Dmain=nm_main "-DNM_MODULES_DIR=\"$md\"" -c "$R/userspace/src/nm.c" -o "$W/nm-mods.o" 2>"$W/cc.out" &&
       "$CC" -std=gnu11 -w "$R/tests/nm_fake_driver.c" "$W/nm-mods.o" -o "$W/nm-mods" 2>>"$W/cc.out"; then
        nm_mods() { : > "$W/drv.log"; NM_FAKE_RULE_FILE="$W/modrules" NM_FAKE_LOG="$W/drv.log" $to "$W/nm-mods" "$@" > "$W/nm.stdout" 2> "$W/nm.stderr"; }
        nm_mods module list --json --targets=etc; rc=$?
        grep '"modId"' "$W/nm.stdout" | sed 's/,$//; s/^ *//' | LC_ALL=C sort > "$W/mods.got"
        printf '%s\n' '{"modId": "alpha", "realName": "Alpha \"One\"", "disable": false, "skipMount": false, "hasInjectable": true, "fileCount": 3}' \
            '{"modId": "beta", "realName": "Beta", "disable": true, "skipMount": false, "hasInjectable": true, "fileCount": 1}' \
            '{"modId": "gamma", "realName": "Gamma", "disable": false, "skipMount": true, "hasInjectable": false, "fileCount": 0}' > "$W/mods.want"
        [ "$rc" -eq 0 ] && cmp -s "$W/mods.got" "$W/mods.want" && [ ! -s "$W/nm.stderr" ] && head -2 "$W/nm.stdout" | tr -d '\n' | grep -q '^{  "mods": \[' &&
            ok "nm module list --json: names, disable, skip_mount and file counts of the modules dir" ||
            bad "nm module list --json (rc=$rc): $(diff "$W/mods.want" "$W/mods.got") $(cat "$W/nm.stderr")"
        if have python3; then
            python3 -I -c 'import json,sys
d=json.load(open(sys.argv[1]))
assert sorted(m["modId"] for m in d["mods"]) == ["alpha", "beta", "gamma"]' "$W/nm.stdout" && ok "nm module list --json: valid JSON" ||
                bad "nm module list --json is not valid JSON: $(cat "$W/nm.stdout")"
        else skp "nm module list --json parse (python3 missing)"
        fi
        # without --json: one line per module, its name, file count and state
        nm_mods module list --targets=etc; rc=$?
        LC_ALL=C sort "$W/nm.stdout" > "$W/mods.txt"
        printf '%s\n' 'alpha: Alpha "One", files: 3' 'beta: Beta, files: 1 (disabled)' 'gamma: Gamma, files: 0 (skip_mount) (nothing to inject)' > "$W/mods.txt.want"
        [ "$rc" -eq 0 ] && cmp -s "$W/mods.txt" "$W/mods.txt.want" && [ ! -s "$W/nm.stderr" ] && ok "nm module list: plain text without --json" ||
            bad "nm module list as text (rc=$rc): $(diff "$W/mods.txt.want" "$W/mods.txt") $(cat "$W/nm.stderr")"
        nm_mods module list --json --only=gamma,alpha --targets=etc; rc=$?
        [ "$rc" -eq 0 ] && [ "$(grep -o '"modId": "[a-z]*"' "$W/nm.stdout" | LC_ALL=C sort | tr '\n' ' ')" = '"modId": "alpha" "modId": "gamma" ' ] &&
            ok "nm module list --only: only the named modules" || bad "nm module list --only (rc=$rc): $(cat "$W/nm.stdout")"
        # nm module load/unload --all over the same dir (a module with a remove marker added): every module dir in name
        # order except NoMount itself, dot dirs, plain files and the disabled, removed and skip_mount ones; --only narrows
        # it; a module that fails is named on stderr and fails the run, the others still load. NoMount, the dot dir and
        # the skip_mount module get a file of their own here, so that loading one of them sends a rule
        mkdir -p "$md/eps/etc"; : > "$md/eps/remove"; : > "$md/eps/etc/e.conf"
        for s in nomount .hidden gamma; do mkdir -p "$md/$s/etc"; : > "$md/$s/etc/$s.conf"; done
        mods_paths() { grep '^path=' "$W/drv.log" | tr '\n' ' '; }
        # alpha's three rules (in the walk's order), then delta's one
        mods_all() { [ "$(grep -c '^path=' "$W/drv.log")" = 4 ] && [ "$(grep '^path=' "$W/drv.log" | sed -n 4p)" = path=/etc/d.conf ] &&
            [ "$(grep '^path=' "$W/drv.log" | sed -n 1,3p | LC_ALL=C sort | tr '\n' ' ')" = 'path=/etc/a.conf path=/etc/bin/tool path=/etc/rmdir ' ]; }
        nm_mods module load --all --targets=etc; rc=$?
        [ "$rc" -eq 0 ] && mods_all &&
            ! grep -q '^cmd=3 ' "$W/drv.log" && [ ! -s "$W/nm.stderr" ] &&
            ok "nm module load --all: the enabled modules in name order, the skipped ones not" ||
            bad "nm module load --all (rc=$rc): $(mods_paths) $(cat "$W/nm.stderr")"
        nm_mods module unload --all --targets=etc; rc=$?
        [ "$rc" -eq 0 ] && mods_all &&
            ! grep -q '^cmd=2 ' "$W/drv.log" && [ ! -s "$W/nm.stderr" ] &&
            ok "nm module unload --all: deletes the rules of the same modules" ||
            bad "nm module unload --all (rc=$rc): $(mods_paths) $(cat "$W/nm.stderr")"
        nm_mods module load --all --only=delta,beta,eps --targets=etc; rc=$?
        [ "$rc" -eq 0 ] && [ "$(mods_paths)" = 'path=/etc/d.conf ' ] && ok "nm module load --all --only: only the named modules that are enabled" ||
            bad "nm module load --all --only (rc=$rc): $(mods_paths) $(cat "$W/nm.stderr")"
        export NM_FAKE_ADD_FAIL=/etc/a.conf:22; nm_mods module load --all --targets=etc; rc=$?; unset NM_FAKE_ADD_FAIL
        [ "$rc" -eq 1 ] && grep -q "^path=/etc/d.conf\$" "$W/drv.log" && grep -qF "$md/alpha" "$W/nm.stderr" && ! grep -qF "$md/delta" "$W/nm.stderr" &&
            ok "nm module load --all: a refused rule names its module and fails the run, the next module still loads" ||
            bad "nm module load --all with a refused rule (rc=$rc): $(mods_paths) $(cat "$W/nm.stderr")"
        rm -rf "$md/eps" "$md/nomount/etc" "$md/.hidden/etc" "$md/gamma/etc"
    else bad "nm.c build with NM_MODULES_DIR"; cat "$W/cc.out"
    fi
    # a boot end to end: metamount.sh of the module with the real nm (against the fake driver) as its bin/nm, over a
    # modules dir with an enabled, a disabled and a skip_mount module (nm built with NM_DEFAULT_TARGETS=etc, the partition
    # the host has): the enabled module's rules reach the driver, the boot lock is nm's own --try-lock
    em="$W/e2e-mod"; ed="$W/e2e-mods"; rm -rf "$em" "$ed" "$W/e2e-data"; mkdir -p "$em/bin" "$ed/alpha/etc/rm" "$ed/beta/etc" "$ed/gamma/etc"
    cp "$R"/module/*.sh "$R/module/module.prop" "$em/"; ed=$(cd -P "$ed" && pwd)
    # the kernel log of this copy is a file
    sed -i "s|> /dev/kmsg|>> \"$W/e2e.kmsg\"|" "$em/common.sh"
    : > "$ed/alpha/etc/x.conf"; : > "$ed/alpha/etc/rm/.remove"; : > "$ed/beta/etc/b.conf"; : > "$ed/beta/disable"; : > "$ed/gamma/etc/g.conf"; : > "$ed/gamma/skip_mount"
    if "$CC" -std=gnu11 -w -Dsyscall=nm_test_syscall -Dmain=nm_main '-DNM_DEFAULT_TARGETS="etc"' -c "$R/userspace/src/nm.c" -o "$W/nm-e2e.o" 2>"$W/cc.out" &&
       "$CC" -std=gnu11 -w "$R/tests/nm_fake_driver.c" "$W/nm-e2e.o" -o "$em/bin/nm" 2>>"$W/cc.out"; then
        e2e_boot() {
            sed -i 's/^description=.*/description=[old status] x/' "$em/module.prop"; rm -rf "$W/e2e-data"; : > "$W/drv.log"; : > "$W/e2e.kmsg"
            NOMOUNT_DATA="$W/e2e-data" NOMOUNT_MODULES_DIR="$ed" NM_FAKE_LOG="$W/drv.log" $to sh "$em/metamount.sh" > "$W/e2e.out" 2>&1
        }
        e2e_boot; rc=$?
        grep '^rule ' "$W/drv.log" | sed "s|$ed|E|g" | LC_ALL=C sort > "$W/e2e.got"
        printf '%s\n' 'rule flags=0 /etc/x.conf -> E/alpha/etc/x.conf' 'rule flags=4 /etc/rm -> ' > "$W/e2e.want"
        [ "$rc" -eq 0 ] && cmp -s "$W/e2e.got" "$W/e2e.want" && grep -q '^nm_load_status=0$' "$W/e2e.out" && grep -q '^description=A kernel-level VFS' "$em/module.prop" &&
            ok "metamount.sh + nm: a boot injects the enabled module's rules, skips the disabled and skip_mount ones" ||
            bad "metamount.sh + nm boot (rc=$rc): $(diff "$W/e2e.want" "$W/e2e.got") $(cat "$W/e2e.out")"
        NM_FAKE_ADD_ERRNO=22 e2e_boot; rc=$?
        [ "$rc" -eq 1 ] && grep -q '^nm_load_status=1$' "$W/e2e.out" && grep -q '^<3>nomount: failed loading module alpha$' "$W/e2e.kmsg" &&
            grep -qxF 'description=[⚠️ Injection completed with errors (see dmesg)] \nA kernel-level VFS path redirection metamodule for KernelSU and APatch.' "$em/module.prop" &&
            ok "metamount.sh + nm: a rule the driver refuses fails the boot's injection: the kernel log names the module, the description says so" ||
            bad "metamount.sh + nm refused rule (rc=$rc): $(grep '^description=' "$em/module.prop") $(cat "$W/e2e.kmsg" "$W/e2e.out")"
        # the injection waits for the lock another boot script (or the WebUI) holds: an nm --try-lock holder keeps
        # .inject.flock for 2 s and notes what reached the driver by then (no rule), the boot injects after it lets go
        sed -i 's/^description=.*/description=[old status] x/' "$em/module.prop"; rm -rf "$W/e2e-data" "$W/e2e.held"
        mkdir -p "$W/e2e-data"; : > "$W/drv.log"; : > "$W/e2e.kmsg"
        ( exec 9>>"$W/e2e-data/.inject.flock"; "$em/bin/nm" --try-lock <&9 || exit 1; : > "$W/e2e.locked"; sleep 2
          cp "$W/drv.log" "$W/e2e.held" ) &
        i=0; while [ ! -e "$W/e2e.locked" ] && [ "$i" -lt 100 ]; do sleep 0.1 2>/dev/null || sleep 1; i=$((i + 1)); done
        NOMOUNT_DATA="$W/e2e-data" NOMOUNT_MODULES_DIR="$ed" NM_FAKE_LOG="$W/drv.log" $to sh "$em/metamount.sh" > "$W/e2e.out" 2>&1; rc=$?
        wait; rm -f "$W/e2e.locked"
        [ "$rc" -eq 0 ] && [ -e "$W/e2e.held" ] && ! grep -q "^cmd=2 " "$W/e2e.held" && grep -q '^path=/etc/x.conf$' "$W/drv.log" &&
            ok "metamount.sh + nm: the injection waits for the injection lock, then injects" ||
            bad "metamount.sh + nm injection lock (rc=$rc, sent while held: $(cat "$W/e2e.held" 2>/dev/null | tr '\n' ' ')): $(cat "$W/e2e.out")"
        # with an older one-page driver: a rule refused on a module's second pass (after the already added rules,
        # which answer -EEXIST) fails the boot's injection too; the other modules still load
        # (module aa is loaded first: the target its second pass needs appears only with its own first batch)
        mkdir -p "$ed/aa/etc/d"; : > "$ed/aa/etc/d/.replace"; ln -s ../../tgt "$ed/aa/etc/d/late"
        export NM_FAKE_ONE_PAGE=1 NM_FAKE_DUP=1 NM_FAKE_TOUCH="$ed/aa/tgt" NM_FAKE_ADD_FAIL=/etc/d/late:22
        e2e_boot; rc=$?
        unset NM_FAKE_ONE_PAGE NM_FAKE_DUP NM_FAKE_TOUCH NM_FAKE_ADD_FAIL
        [ "$rc" -eq 1 ] && grep -q '^path=/etc/x.conf$' "$W/drv.log" && grep -q '^path=/etc/d/late$' "$W/drv.log" &&
            grep -q '^<3>nomount: Injection completed with errors.$' "$W/e2e.kmsg" && grep -q '^<3>nomount: failed loading module aa$' "$W/e2e.kmsg" &&
            ! grep -q 'failed loading module alpha' "$W/e2e.kmsg" && grep -q '^description=\[⚠️ Injection completed with errors' "$em/module.prop" &&
            ok "metamount.sh + nm, older driver: a rule refused on the second pass fails the boot's injection, the other modules load" ||
            bad "metamount.sh + nm second-pass refusal (rc=$rc): $(grep '^path=' "$W/drv.log" | tr '\n' ' ') $(cat "$W/e2e.kmsg" "$W/e2e.out")"
        rm -rf "$ed/aa"
    else bad "nm.c build with NM_DEFAULT_TARGETS"; cat "$W/cc.out"
    fi
    # a target the driver cannot take (EOPNOTSUPP): nm shows the number, a module's other rules still reach the driver
    mkdir -p "$W/nomod/etc/nm-fake-dir"; : > "$W/nomod/etc/nm-fake-dir/a"; : > "$W/nomod/etc/nm-fake-dir/b"; refused='nm: the driver refused the request: errno 95'
    export NM_FAKE_ADD_ERRNO=95; nm_split rule add /a /b; rc=$?; unset NM_FAKE_ADD_ERRNO
    [ "$rc" -eq 1 ] && grep -qxF "$refused" "$W/nm.stderr" && ! grep -q 'same filesystem' "$W/nm.stderr" && ok "nm rule add of a target that is not supported: exit 1, errno 95 on stderr" ||
        bad "nm rule add of a target that is not supported (rc=$rc): $(cat "$W/nm.stderr")"
    export NM_FAKE_ADD_FAIL=/etc/nm-fake-dir/a:95; nm_split module load "$W/nomod" --targets=etc; rc=$?; unset NM_FAKE_ADD_FAIL
    [ "$rc" -eq 1 ] && grep -q 'errno 95$' "$W/nm.stderr" && grep -qx 'nm_load_status=1' "$W/nm.stderr" && grep -qx 'path=/etc/nm-fake-dir/a' "$W/drv.log" && grep -qx 'path=/etc/nm-fake-dir/b' "$W/drv.log" &&
        ok "nm module load with a target that is not supported: nm_load_status=1, errno 95, the other rule is sent" ||
        bad "nm module load with a target that is not supported (rc=$rc): $(grep '^path=' "$W/drv.log" | tr '\n' ' ') $(cat "$W/nm.stderr")"
    # --- nm: rules for ranges of uids. The driver refuses a rule whose uids another rule of the path has (EEXIST): nm rule add
    # names the errno and ends with 1, and the other rules of the call are sent. The driver gets the range and the exclusion
    # as they were given (fields of the request: flags, first and last uid, first and last excluded uid)
    export NM_FAKE_ADD_ERRNO=17; nm_split rule add --uid-range 10000-19999 /v /r; rc=$?; unset NM_FAKE_ADD_ERRNO
    [ "$rc" -eq 1 ] && [ ! -s "$W/nm.stdout" ] && [ "$(cat "$W/nm.stderr")" = 'nm: the driver refused the request: errno 17' ] && [ "$(grep -c '^path=/v$' "$W/drv.log")" -eq 1 ] &&
        ok "nm rule add of a range that overlaps another rule: exit 1, errno 17 on stderr, asked once" ||
        bad "nm rule add of a range that overlaps another rule (rc=$rc): $(cat "$W/nm.stdout" "$W/nm.stderr" "$W/drv.log")"
    rs="$W/range-state"; mkdir "$rs"; export NM_FAKE_STATE="$rs"
    export NM_FAKE_ADD_FAIL=/v1:17; nm_split rule add --uid-range 10000-19999 /v0 /r0 /v1 /r1 /v2 /r2; rc=$?; unset NM_FAKE_ADD_FAIL
    [ "$rc" -eq 1 ] && grep -q 'errno 17$' "$W/nm.stderr" && [ "$(sort "$rs/rules")" = "$(printf '0 10000 19999 0 0 /v%s /r%s\n' 0 0 2 2)" ] &&
        ok "nm rule add of several paths, one overlaps another rule: exit 1, the others are added" ||
        bad "nm rule add of several paths, one overlaps another rule (rc=$rc): $(cat "$W/nm.stderr" "$rs/rules")"
    range_adds() { want=$1; shift; rm -f "$rs/rules"; nm_split rule add "$@"; rc=$?; [ "$rc" -eq 0 ] && [ ! -s "$W/nm.stderr" ] && [ "$(cat "$rs/rules")" = "$want" ] || range_bad="$range_bad ($*) rc=$rc $(cat "$W/nm.stderr" "$rs/rules")"; }
    range_bad=
    range_adds '0 10000 19999 10123 10123 /v /r' --uid-range 10000-19999 --uid-excluded 10123 /v /r
    range_adds '0 10000 19999 10100 10199 /v /r' --uid-excluded 10100-10199 --uid-range 10000-19999 /v /r
    range_adds '0 10000 19999 10000 19999 /v /r' --uid-range 10000-19999 --uid-excluded 10000-19999 /v /r
    range_adds '0 0 4294967295 10050 10060 /v /r' --uid-range all --uid-excluded 10050-10060 /v /r
    range_adds '0 0 4294967295 0 0 /v /r' --uid-range all /v /r
    range_adds '0 10123 10123 0 0 /v /r' --uid 10123 /v /r
    range_adds '0 0 0 0 0 /v /r' /v /r
    unset NM_FAKE_STATE
    [ -z "$range_bad" ] && ok "nm rule add: the range and the exclusion reach the driver as they were given" || bad "nm rule add of ranges:$range_bad"
    # --- nm: words a command does not take, lists that cannot be written, kernel log lines
    # nm built with stand-ins for the driver, for /dev/kmsg and for a standard output that fails (tests/nm_fake_files.c), over
    # a modules dir of its own: alpha and delta are enabled, beta is disabled; the only partition is etc
    cm="$W/cmd-mods"; mkdir -p "$cm/alpha/etc" "$cm/beta/etc" "$cm/delta/etc"; cm=$(cd -P "$cm" && pwd)
    for s in alpha beta delta; do printf 'id=%s\nname=%s\n' "$s" "$s" > "$cm/$s/module.prop"; : > "$cm/$s/etc/$s.conf"; done; : > "$cm/beta/disable"
    if "$CC" -std=gnu11 -w -Dsyscall=nm_test_syscall -Dmain=nm_main -Dopen=nm_test_open -Dwrite=nm_test_write -Dwritev=nm_test_writev \
           '-DNM_DEFAULT_TARGETS="etc"' "-DNM_MODULES_DIR=\"$cm\"" -c "$R/userspace/src/nm.c" -o "$W/nm-cmd.o" 2>"$W/cc.out" &&
       "$CC" -std=gnu11 -w "$R/tests/nm_fake_driver.c" "$R/tests/nm_fake_files.c" "$W/nm-cmd.o" -o "$W/nm-cmd" 2>>"$W/cc.out"; then
        cmd_pwd=$(pwd); export NM_FAKE_KMSG="$W/cmd.kmsg"
        # shellcheck disable=SC2086
        nm_raw() { : > "$W/drv.log"; : > "$W/cmd.kmsg"; NM_FAKE_LOG="$W/drv.log" $to "$W/nm-cmd" "$@"; }
        nm_cmd() { nm_raw "$@" > "$W/nm.stdout" 2> "$W/nm.stderr"; }
        # what the call changed in the driver: the kind of each request and its paths
        cmd_sent() {
            sed -n -e 's/^cmd=2 .*/add/p' -e 's/^cmd=3 .*/del/p' -e 's/^cmd=\([4-8]\) .*/request \1/p' -e 's/^cmd=\(11\) .*/request \1/p' \
                -e 's/^path=//p' "$W/drv.log" | tr '\n' ' '
        }
        cmd_state() { echo "rc=$rc sent: $(cmd_sent) stderr: $(tr '\n' ' ' < "$W/nm.stderr")"; }
        # a refusal: exit 1, nothing changed, and a line on stderr that is more than a status or an errno
        cmd_refused() {
            nm_cmd "$@"; rc=$?
            [ "$rc" -eq 1 ] && [ -z "$(cmd_sent)" ] && grep -v '^nm_[a-z]*_status=' "$W/nm.stderr" | grep -v ': errno [0-9]*$' | grep -q .
        }

        # nm module load/unload: a word it does not know is refused, not dropped (which loads or unloads more, or less,
        # than the command names)
        mod_refused() {
            why=$1; shift; cmd_bad=
            for a in load unload; do cmd_refused module "$a" "$@" || cmd_bad="$cmd_bad $a: $(cmd_state)"; done
            [ -z "$cmd_bad" ] && ok "nm module load/unload: $why is refused, nothing sent" || bad "nm module load/unload: $why is not refused:$cmd_bad"
        }
        mod_refused "a second path" "$cm/alpha" "$cm/delta"
        mod_refused "a path after --all" --all "$cm/alpha"
        mod_refused "a path before --all" "$cm/alpha" --all
        mod_refused "--only with a blank for the = sign" --all --only delta
        mod_refused "--only without a value" --all --only
        mod_refused "--targets with a blank for the = sign" "$cm/alpha" --targets etc
        mod_refused "--targets without a value" "$cm/alpha" --targets
        mod_refused "a misspelled --only" --all --onyl=delta
        mod_refused "an unknown option after the path" "$cm/alpha" --dry-run
        mod_refused "an unknown option before the path" --dry-run "$cm/alpha"

        # the right forms: options before or after the path, --only with and without --all, a path that begins with a dash
        mod_sends() {
            why=$1 want=$2; shift 2; cmd_bad=
            for a in load unload; do
                nm_cmd module "$a" "$@"; rc=$?
                [ "$a" = load ] && v=add || v=del
                case " $* " in *" --all "*) s= ;; *) s="nm_${a}_status=0" ;; esac
                [ "$rc" -eq 0 ] && [ "$(cmd_sent)" = "$(for p in $want; do printf '%s %s ' "$v" "$p"; done)" ] && [ "$(cat "$W/nm.stderr")" = "$s" ] ||
                    cmd_bad="$cmd_bad $a: $(cmd_state)"
            done
            [ -z "$cmd_bad" ] && ok "nm module load/unload: $why" || bad "nm module load/unload: $why:$cmd_bad"
        }
        mod_sends "a path alone, as the page and the boot script call it" /etc/alpha.conf "$cm/alpha"
        mod_sends "--targets= after the path" /etc/alpha.conf "$cm/alpha" --targets=etc
        mod_sends "--targets= before the path" /etc/alpha.conf --targets=etc "$cm/alpha"
        mod_sends "--only= next to a path changes nothing" /etc/alpha.conf "$cm/alpha" --only=delta
        mod_sends "--all" "/etc/alpha.conf /etc/delta.conf" --all
        mod_sends "--only= after --all" /etc/delta.conf --all --only=delta
        mod_sends "--only= and --targets= before --all" /etc/delta.conf --only=delta,beta --targets=etc --all
        mkdir -p "$W/dash/--name/etc" "$W/dash/-name/etc"; : > "$W/dash/--name/etc/two.conf"; : > "$W/dash/-name/etc/one.conf"
        cd "$W/dash" || exit 1
        mod_sends "a relative path that begins with -- is given as ./--name" /etc/two.conf ./--name
        mod_sends "a relative path that begins with one dash" /etc/one.conf -name
        cd "$cmd_pwd" || exit 1
        cmd_bad=
        for a in load unload; do nm_cmd module "$a" --all --only=; rc=$?; [ -z "$(cmd_sent)" ] || cmd_bad="$cmd_bad $a: $(cmd_state)"; done
        [ -z "$cmd_bad" ] && ok "nm module load/unload --all: an empty --only= never means every module" || bad "nm module load/unload --all --only=:$cmd_bad"
        cmd_bad=
        for a in load unload; do
            nm_cmd module "$a" "$cm/missing"; rc=$?
            [ "$rc" -eq 1 ] && [ -z "$(cmd_sent)" ] && [ "$(tail -n 1 "$W/nm.stderr")" = "nm_${a}_status=1" ] || cmd_bad="$cmd_bad $a: $(cmd_state)"
            for s in "" --targets=etc --only=alpha; do
                # shellcheck disable=SC2086
                nm_cmd module "$a" $s; rc=$?
                [ "$rc" -eq 1 ] && [ -z "$(cmd_sent)" ] && [ -s "$W/nm.stderr" ] || cmd_bad="$cmd_bad $a without a path ($s): $(cmd_state)"
            done
        done
        [ -z "$cmd_bad" ] && ok "nm module load/unload: a path that is not there keeps its status line, no path at all is an error" ||
            bad "nm module load/unload of a missing path:$cmd_bad"

        # nm rule clear and nm uid clear take no further word: --mod, a uid or an empty variable never clears everything
        clear_refused() {
            why=$1; shift
            for a in rule uid; do
                cmd_refused "$a" clear "$@" && ok "nm $a clear $why: refused, nothing cleared" || bad "nm $a clear $why: $(cmd_state)"
            done
        }
        clear_refused "--mod=alpha" --mod=alpha
        clear_refused "--mod alpha" --mod alpha
        clear_refused "--uid 10123" --uid 10123
        clear_refused "10123" 10123
        clear_refused "/etc/alpha.conf" /etc/alpha.conf
        clear_refused "--json" --json
        clear_refused "with an empty word" ""
        # nm clear rules and nm clear uid are the same two commands under another name
        for s in "rules --mod=alpha" "rules --uid 10123" "uid 10123" "uid --json"; do
            # shellcheck disable=SC2086
            cmd_refused clear $s && ok "nm clear $s: refused, nothing cleared" || bad "nm clear $s: $(cmd_state)"
        done

        # the short old commands, the aliases and a list option in each of its forms ask the driver for the same as ever
        short_sends() {
            want=$1; shift; nm_cmd "$@"; rc=$?
            [ "$rc" -eq 0 ] && [ ! -s "$W/nm.stderr" ] && [ "$(cmd_sent)" = "$want" ] || cmd_bad="$cmd_bad nm $*: $(cmd_state);"
        }
        cmd_bad=
        for s in add a "rule add"; do
            # shellcheck disable=SC2086
            short_sends 'add /v ' $s /v /r
        done
        for s in w whiteout "add --whiteout" "rule add --whiteout"; do
            # shellcheck disable=SC2086
            short_sends 'add /v ' $s /v; grep -q '^rule flags=4 /v -> $' "$W/drv.log" || cmd_bad="$cmd_bad nm $s: no whiteout;"
        done
        for s in del d "rule del"; do
            # shellcheck disable=SC2086
            short_sends 'del /v ' $s /v
        done
        for s in block b "uid add"; do
            # shellcheck disable=SC2086
            short_sends 'request 4 request 4 ' $s 10001 10002
        done
        for s in unblock u "uid del"; do
            # shellcheck disable=SC2086
            short_sends 'request 5 ' $s 10001
        done
        short_sends 'request 6 ' clear; short_sends 'request 6 ' clear all; short_sends 'request 7 ' clear rules; short_sends 'request 7 ' rule clear
        short_sends 'request 8 ' clear uid; short_sends 'request 8 ' uid clear
        [ -z "$cmd_bad" ] && ok "nm: the short old commands and the clear commands send what the long ones do" || bad "nm short commands:$cmd_bad"
        same_out() {
            nm_cmd "$@"; rc=$?
            [ "$rc" -eq 0 ] && [ ! -s "$W/nm.stderr" ] && [ "$(cat "$W/nm.stdout")" = "$want" ] || cmd_bad="$cmd_bad nm $*: rc=$rc $(cat "$W/nm.stdout" "$W/nm.stderr" | tr '\n' ' ');"
        }
        cmd_bad=; export NM_FAKE_RULES=3 NM_FAKE_UIDS="10001 10002 10003"
        want=$(printf '/v0 -> /r0\n/v1 -> /r1\n/v2 -> /r2'); same_out rule list; same_out list; same_out l
        want='/v1 -> /r1'; same_out rule list --mod /r1; same_out rule list --mod=/r1; same_out l --mod /r1
        want=$(printf '[\n  {\n    "virtual": "/v1",\n    "real": "/r1"\n  }\n]')
        for s in "rule list --json --mod=/r1" "rule list --mod /r1 --json" "rule list json --mod /r1" "rule list --mod=/r1 json" "l json --mod /r1"; do
            # shellcheck disable=SC2086
            same_out $s
        done
        want=$(printf '[\n  10001,\n  10002,\n  10003\n]')
        for s in "uid list" "uid list --json" "uid list json" "list uid" "l uid"; do
            # shellcheck disable=SC2086
            same_out $s
        done
        want=23; same_out version; same_out v; same_out -v
        unset NM_FAKE_RULES NM_FAKE_UIDS
        [ -z "$cmd_bad" ] && ok "nm: every form of the list and version commands prints the same as ever" || bad "nm list forms:$cmd_bad"

        # nm rule del asks for the rule with exactly the scope of the call (0-0: the rule for all UIDs); the driver answers
        # a rule that does not exist with 0, and so does nm
        del_scope() {
            want=$1; shift; nm_cmd rule del "$@"; rc=$?
            [ "$rc" -eq 0 ] && [ ! -s "$W/nm.stdout" ] && [ ! -s "$W/nm.stderr" ] && [ "$(grep '^del ' "$W/drv.log")" = "del $want" ] || cmd_bad="$cmd_bad ($*) $(cmd_state)"
        }
        cmd_bad=
        del_scope 'uids=0-0 except=0-0 /v' /v
        del_scope 'uids=10123-10123 except=0-0 /v' --uid 10123 /v
        del_scope 'uids=10000-19999 except=10100-10199 /v' --uid-range 10000-19999 --uid-excluded 10100-10199 /v
        del_scope 'uids=0-4294967295 except=0-0 /v' /v --uid-range all
        [ -z "$cmd_bad" ] && ok "nm rule del: one request with the scope of the call, exit 0 also when no rule fits" || bad "nm rule del scope:$cmd_bad"
        long=; i=0; while [ "$i" -lt 17 ]; do long="$long/$(printf '%0250d' "$i")"; i=$((i + 1)); done
        nm_cmd rule add "$long" /r0 /v /r; rc=$?
        [ "$rc" -eq 3 ] && [ "$(cmd_sent)" = 'add /v ' ] && ok "nm rule add: a path too long for one request is exit 3, the other rule is sent" ||
            bad "nm rule add of a path too long for one request (rc=$rc) sent: $(cmd_sent | cut -c 1-200)"

        # a list or the version that did not arrive in full is no success: exit 1
        printf '%s\n' "rule list" "rule list --json" list "uid list" "uid list --json" "module list" "module list --json" version > "$W/lists"
        export NM_FAKE_UIDS="10001 10002" NM_FAKE_RULES=3
        cd "$cm" || exit 1
        if [ -c /dev/full ]; then
            while IFS= read -r s; do
                # shellcheck disable=SC2086
                nm_cmd $s; r1=$?; n=$(wc -c < "$W/nm.stdout")
                # shellcheck disable=SC2086
                nm_raw $s > /dev/full 2> "$W/nm.stderr"; r2=$?
                [ "$r1" -eq 0 ] && [ "$n" -gt 0 ] && [ "$r2" -eq 1 ] && ok "nm $s onto a full disk: exit 1" || bad "nm $s: rc=$r1 with $n bytes to a file, rc=$r2 onto a full disk"
            done < "$W/lists"
            # nothing to write is nothing lost, and a command without a list does not care about its standard output
            unset NM_FAKE_RULES; cmd_bad=
            for s in "rule list" "rule add /v /r" "rule del /v" "uid add 10001" "clear all" "module load alpha" "module unload --all"; do
                # shellcheck disable=SC2086
                nm_raw $s > /dev/full 2> "$W/nm.stderr"; rc=$?; [ "$rc" -eq 0 ] || cmd_bad="$cmd_bad nm $s: $(cmd_state)"
            done
            [ -z "$cmd_bad" ] && ok "nm on a full disk: an empty list and the commands that print nothing still end with 0" || bad "nm with nothing to print on a full disk:$cmd_bad"
            # the boot script needs the exit code of the load also when nobody can take the messages
            cmd_bad=
            for s in "module load alpha" "module unload alpha" "module load --all"; do
                : > "$W/nm.stderr"
                # shellcheck disable=SC2086
                nm_raw $s > "$W/nm.stdout" 2> /dev/full; rc=$?
                [ "$rc" -eq 0 ] && cmd_sent | grep -q '/etc/alpha.conf' || cmd_bad="$cmd_bad nm $s: $(cmd_state)"
            done
            [ -z "$cmd_bad" ] && ok "nm module load/unload: messages that cannot be written do not fail the load" || bad "nm module load/unload with stderr on a full disk:$cmd_bad"
        else skp "nm lists onto a full disk (no /dev/full)"
        fi
        cd "$cmd_pwd" || exit 1
        cmd_bad=; export NM_FAKE_RULES=3
        while IFS= read -r s; do
            # shellcheck disable=SC2086
            nm_raw $s > /dev/null 2> "$W/nm.stderr"; rc=$?; [ "$rc" -eq 0 ] && [ ! -s "$W/nm.stderr" ] || cmd_bad="$cmd_bad nm $s: $(cmd_state)"
        done < "$W/lists"
        [ -z "$cmd_bad" ] && ok "nm lists and version to /dev/null: exit 0, no message" || bad "nm lists to /dev/null:$cmd_bad"
        nm_raw rule list >&- 2> "$W/nm.stderr"; rc=$?
        [ "$rc" -eq 1 ] && ok "nm rule list with a closed standard output: exit 1" || bad "nm rule list with a closed standard output (rc=$rc)"
        # a list of several writes: the disk is full after the first ones, or one write is lost and the later ones are not
        export NM_FAKE_RULES=2000 NM_FAKE_PAGE=100
        nm_cmd rule list; rc=$?; cp "$W/nm.stdout" "$W/list.full"
        [ "$rc" -eq 0 ] && [ "$(wc -l < "$W/list.full")" -eq 2000 ] && ok "nm rule list: 2000 rules" || bad "nm rule list of 2000 rules (rc=$rc): $(wc -l < "$W/list.full") lines"
        ( trap '' XFSZ; ulimit -f 16; nm_raw rule list > "$W/list.part" 2> "$W/nm.stderr" ); rc=$?
        n=$(wc -c < "$W/list.part")
        [ "$rc" -eq 1 ] && [ "$n" -gt 0 ] && [ "$n" -lt "$(wc -c < "$W/list.full")" ] && ok "nm rule list: a list cut off after its first part is exit 1" ||
            bad "nm rule list cut off (rc=$rc): $n of $(wc -c < "$W/list.full") bytes written"
        cmd_bad=
        for i in 1 2 3; do
            export NM_FAKE_OUT_FAIL="$i:28"; nm_cmd rule list; rc=$?; unset NM_FAKE_OUT_FAIL
            [ "$rc" -eq 1 ] || { [ "$rc" -eq 0 ] && cmp -s "$W/nm.stdout" "$W/list.full"; } || cmd_bad="$cmd_bad write $i lost: rc=$rc, $(wc -c < "$W/nm.stdout") bytes;"
        done
        [ -z "$cmd_bad" ] && ok "nm rule list: a part lost in the middle is exit 1, although the rest was written" || bad "nm rule list with a lost part:$cmd_bad"
        # the module list is written in several parts too, once there are enough modules
        long=$(printf '%0250d' 7); set --; i=10; while [ "$i" -lt 30 ]; do set -- "$@" "$cm/m$i"; i=$((i + 1)); done
        mkdir -p "$@"; for s in "$@"; do printf 'name=%s\n' "$long" > "$s/module.prop"; done
        for s in "module list" "module list --json"; do
            # shellcheck disable=SC2086
            nm_cmd $s; r1=$?; cp "$W/nm.stdout" "$W/mods.full"; n=$(wc -c < "$W/mods.full")
            # shellcheck disable=SC2086
            export NM_FAKE_OUT_FAIL=1:28; nm_cmd $s; r2=$?; unset NM_FAKE_OUT_FAIL
            [ "$r1" -eq 0 ] && [ "$n" -gt 5000 ] && { [ "$r2" -eq 1 ] || { [ "$r2" -eq 0 ] && cmp -s "$W/nm.stdout" "$W/mods.full"; }; } &&
                ok "nm $s: a first part that is lost is exit 1, although the rest was written" ||
                bad "nm $s with a lost first part: rc=$r1 with $n bytes, then rc=$r2 with $(wc -c < "$W/nm.stdout") bytes"
        done
        rm -rf "$@"; set --
        # what is no loss: a write that a signal interrupts, one that takes a part only, a pipe that is full for a while
        export NM_FAKE_OUT_FAIL=1:4; nm_cmd rule list; r1=$?; unset NM_FAKE_OUT_FAIL; cmp -s "$W/nm.stdout" "$W/list.full" || r1="$r1 differs"
        export NM_FAKE_OUT_MAX=1000; nm_cmd rule list; r2=$?; unset NM_FAKE_OUT_MAX; cmp -s "$W/nm.stdout" "$W/list.full" || r2="$r2 differs"
        [ "$r1$r2" = 00 ] && ok "nm rule list: an interrupted and a partial write are carried on, exit 0" || bad "nm rule list, interrupted write: $r1, partial writes: $r2"
        for s in current older; do
            if [ "$s" = older ]; then export NM_FAKE_ONE_PAGE=1; fi
            { nm_raw rule list 2> "$W/nm.stderr"; echo $? > "$W/list.rc"; } | cat > "$W/list.part"; unset NM_FAKE_ONE_PAGE
            [ "$(cat "$W/list.rc")" = 0 ] && cmp -s "$W/list.part" "$W/list.full" && [ ! -s "$W/nm.stderr" ] && ok "nm rule list through a pipe, $s driver: complete, exit 0" ||
                bad "nm rule list through a pipe, $s driver (rc=$(cat "$W/list.rc")): $(wc -l < "$W/list.part") lines, $(cat "$W/nm.stderr")"
        done
        # a reader that ends early (the list is longer than any pipe buffer): no message, no hang; with SIGPIPE nm is killed
        # by it (141), where the caller ignores it the write fails
        export NM_FAKE_RULES=20000
        { nm_raw rule list 2> "$W/nm.stderr"; echo $? > "$W/list.rc"; } | head -n 1 > "$W/list.part"; rc=$(cat "$W/list.rc")
        case $rc in 141|1|0) [ ! -s "$W/nm.stderr" ] && [ "$(cat "$W/list.part")" = '/v0 -> /r0' ] ;; *) false ;; esac &&
            ok "nm rule list | head -n 1: the first line, no message" || bad "nm rule list | head -n 1 (rc=$rc): $(cat "$W/list.part" "$W/nm.stderr")"
        ( trap '' PIPE; { nm_raw rule list 2> "$W/nm.stderr"; echo $? > "$W/list.rc"; } | head -n 1 > "$W/list.part" ); rc=$(cat "$W/list.rc")
        case $rc in 0|1) [ ! -s "$W/nm.stderr" ] && [ "$(cat "$W/list.part")" = '/v0 -> /r0' ] ;; *) false ;; esac &&
            ok "nm rule list | head -n 1 with SIGPIPE ignored: the first line, no message" || bad "nm rule list | head -n 1, SIGPIPE ignored (rc=$rc): $(cat "$W/list.part" "$W/nm.stderr")"
        # the same for every list and the version, short as they are: a reader that has gone (EPIPE) is no reason for a message
        cmd_bad=; export NM_FAKE_RULES=3 NM_FAKE_OUT_FAIL=1:32
        while IFS= read -r s; do
            # shellcheck disable=SC2086
            nm_cmd $s; rc=$?
            case $rc in 0|1) [ ! -s "$W/nm.stderr" ] ;; *) false ;; esac || cmd_bad="$cmd_bad nm $s: $(cmd_state)"
        done < "$W/lists"
        unset NM_FAKE_OUT_FAIL
        [ -z "$cmd_bad" ] && ok "nm lists and version for a reader that has gone: no message" || bad "nm lists for a reader that has gone:$cmd_bad"
        unset NM_FAKE_RULES NM_FAKE_UIDS
        # lists of one byte less than nm's output buffer, exactly as long, and one byte more
        cmd_bad=; export NM_FAKE_RULE_FILE="$W/list.rules" NM_FAKE_PAGE=20
        for n in 4095 4096 4097; do
            i=0; while [ "$i" -lt 40 ]; do echo "0 0 0 0 0 /v$(printf '%091d' "$i") /r"; i=$((i + 1)); done > "$W/list.rules"
            echo "0 0 0 0 0 /v$(printf "%0$((n - 4009))d" 0) /r" >> "$W/list.rules"
            sed 's/^0 0 0 0 0 //; s/ / -> /' "$W/list.rules" > "$W/list.want"
            nm_cmd rule list; rc=$?
            [ "$rc" -eq 0 ] && [ "$(wc -c < "$W/list.want")" -eq "$n" ] && cmp -s "$W/nm.stdout" "$W/list.want" || cmd_bad="$cmd_bad $n: rc=$rc $(wc -c < "$W/nm.stdout") bytes;"
        done
        unset NM_FAKE_RULE_FILE NM_FAKE_PAGE
        [ -z "$cmd_bad" ] && ok "nm rule list: complete just below, at and just above the size of the output buffer" || bad "nm rule list around the output buffer:$cmd_bad"

        # nm module load/unload --all: every line in the kernel log is one record with its level
        export NM_FAKE_ADD_FAIL=/etc/alpha.conf:22; nm_cmd module load --all; rc=$?; unset NM_FAKE_ADD_FAIL
        printf '%s\n' '6|nomount: Injection started' '6|nomount: loading module alpha' '3|nomount: failed loading module alpha' '6|nomount: SKIPPED module beta' \
            '6|nomount: loading module delta' '3|nomount: Injection completed with errors.' > "$W/kmsg.want"
        [ "$rc" -eq 1 ] && cmp -s "$W/cmd.kmsg" "$W/kmsg.want" && ok "nm module load --all: each kernel log line is one record, a failed module is one with the error level" ||
            bad "nm module load --all kernel log (rc=$rc): $(diff "$W/kmsg.want" "$W/cmd.kmsg")"
        nm_cmd module unload --all; rc=$?
        printf '%s\n' '6|nomount: Module unload started' '6|nomount: unloading module alpha' '6|nomount: SKIPPED module beta' \
            '6|nomount: unloading module delta' '6|nomount: Module unload completed' > "$W/kmsg.want"
        [ "$rc" -eq 0 ] && cmp -s "$W/cmd.kmsg" "$W/kmsg.want" && ok "nm module unload --all: each kernel log line is one record with its level" ||
            bad "nm module unload --all kernel log (rc=$rc): $(diff "$W/kmsg.want" "$W/cmd.kmsg")"
        # the longest name a folder can have still fits into one record, whole
        long=$(printf '%0255d' 7)
        if mkdir -p "$cm/$long/etc" 2>/dev/null; then
            : > "$cm/$long/etc/long.conf"
            export NM_FAKE_DEL_ERRNO=22; nm_cmd module unload --all --only="$long"; rc=$?; unset NM_FAKE_DEL_ERRNO
            [ "$rc" -eq 1 ] && grep -qxF "6|nomount: unloading module $long" "$W/cmd.kmsg" && grep -qxF "3|nomount: failed unloading module $long" "$W/cmd.kmsg" &&
                ok "nm module unload --all: the longest module name is whole in its kernel log record" ||
                bad "nm module unload --all, longest module name (rc=$rc): $(cut -c 1-80 "$W/cmd.kmsg")"
            rm -rf "${cm:?}/${long:?}"
        else skp "nm module unload --all with the longest module name (the filesystem takes no name of 255 bytes)"
        fi
        # a kernel log that cannot be opened or written holds nothing up; one module alone writes no line of its own there
        cmd_bad=
        for s in closed 22 12; do
            if [ "$s" = closed ]; then unset NM_FAKE_KMSG; else export NM_FAKE_KMSG="$W/cmd.kmsg" NM_FAKE_KMSG_ERRNO="$s"; fi
            for a in load unload; do
                [ "$a" = load ] && v=add || v=del
                nm_cmd module "$a" --all; rc=$?
                [ "$rc" -eq 0 ] && [ "$(cmd_sent)" = "$v /etc/alpha.conf $v /etc/delta.conf " ] && [ ! -s "$W/nm.stderr" ] || cmd_bad="$cmd_bad $a, log $s: $(cmd_state)"
            done
        done
        export NM_FAKE_KMSG="$W/cmd.kmsg"; unset NM_FAKE_KMSG_ERRNO
        [ -z "$cmd_bad" ] && ok "nm module load/unload --all: a kernel log that takes nothing does not stop or fail it" || bad "nm module load/unload --all without a kernel log:$cmd_bad"
        nm_cmd module load "$cm/alpha"; rc=$?
        [ "$rc" -eq 0 ] && [ ! -s "$W/cmd.kmsg" ] && ok "nm module load of one path: leaves the kernel log to its caller" || bad "nm module load of one path (rc=$rc) logs: $(cat "$W/cmd.kmsg")"
        unset NM_FAKE_KMSG
    else bad "nm.c build with stand-ins for its files"; cat "$W/cc.out"
    fi

    # --- nm: links, devices and vanished entries in a module. The stand-in driver shows what a taken rule injects under
    # $lk/root (NM_FAKE_ROOT): an absolute link of a module to a file of the device points there. nm is built with the
    # stand-ins for readdir and stat, so that an entry can vanish once its folder was read. Walks are counted by a plain
    # file, which every walk sends once. Where the compiler can, a variable that nobody set holds a pattern, not what the
    # stack held before: a decision over a stat that was never made is then wrong in every run and not only in some
    echo 'int main(void) { return 0; }' > "$W/init.c"; init=-ftrivial-auto-var-init=pattern
    "$CC" -Werror "$init" "$W/init.c" -o "$W/init" 2>/dev/null || init=
    lk="$W/links"; mkdir -p "$lk/mods" "$lk/ext"; lk=$(cd -P "$lk" && pwd); lr="$lk/root"; ls -d /usr > /dev/null 2>&1 && usr=1 || usr=
    # shellcheck disable=SC2086
    if "$CC" -std=gnu11 -w $init -Dsyscall=nm_test_syscall -Dmain=nm_main "-DNM_MODULES_DIR=\"$lk/mods\"" -Dreaddir=nm_test_readdir \
            '-Dstat(p,s)=nm_test_stat(p,s)' -c "$R/userspace/src/nm.c" -o "$lk/nm.o" 2>"$W/cc.out" &&
       "$CC" -std=gnu11 -w "$R/tests/nm_fake_driver.c" "$lk/nm.o" -o "$lk/nm" 2>>"$W/cc.out"; then
        # lk_nm [NM_FAKE_X=<value> ...] <nm arguments>
        lk_nm() {
            : > "$W/drv.log"; rm -rf "$W/drv.log.gone"
            ( export "NM_FAKE_LOG=$W/drv.log"
              while case $1 in NM_FAKE_*=*) : ;; *) false ;; esac; do export "$1"; shift; done
              # shellcheck disable=SC2086
              exec $to "$lk/nm" "$@" ) > "$W/nm.stdout" 2> "$W/nm.stderr"
        }
        # lk_mod <name>: a new module and a device without rules
        lk_mod() { m="$lk/mods/$1"; rm -rf "$m" "$lr" "$lk/got" "$lk/want"; mkdir -p "$m/etc" "$lr/etc"; printf 'name=%s\n' "$1" > "$m/module.prop"; }
        lk_times() { grep -c "^path=$1\$" "$W/drv.log"; }
        lk_paths() { grep '^path=' "$W/drv.log" | LC_ALL=C sort | tr '\n' ' '; }
        # lk_sent <rule> ...: exactly these rules were sent, each at least once ("M" is the module)
        lk_sent() {
            grep '^rule ' "$W/drv.log" | sed "s|$m/|M/|g; s/^rule flags=//; s/ *\$//" | LC_ALL=C sort -u > "$lk/got"
            printf '%s\n' "$@" | LC_ALL=C sort > "$lk/want"; cmp -s "$lk/got" "$lk/want"
        }
        lk_says() { [ "$(cat "$W/nm.stderr")" = "$1" ]; }
        lk_bad() { bad "$1 (rc=$rc): $(diff "$lk/want" "$lk/got" 2>/dev/null) requests: $(grep -c '^cmd=[23] ' "$W/drv.log") $(cat "$W/nm.stderr")"; }

        # a link to a character device that is no whiteout is a file like every other link: the link itself is the rule
        for how in "current driver" "older driver" "filesystem without entry types"; do
            t="nm module load ($how): a link to an empty device injects the link, the file is empty and not hidden"
            if [ ! -c /dev/null ] || [ ! -c /dev/zero ]; then skp "$t (no /dev/null, /dev/zero)"; continue; fi
            case $how in older*) o=NM_FAKE_ONE_PAGE=1 ;; file*) o=NM_FAKE_NO_TYPES=1 ;; *) o= ;; esac
            lk_mod blank; : > "$m/etc/plain.conf"; ln -s /dev/null "$m/etc/blank.conf"; ln -s blank.conf "$m/etc/second.conf"; ln -s /dev/zero "$m/etc/zero.conf"
            # shellcheck disable=SC2086
            lk_nm $o "NM_FAKE_ROOT=$lr" module load "$m" --targets=etc; rc=$?
            lk_sent '0 /etc/blank.conf -> M/etc/blank.conf' '0 /etc/plain.conf -> M/etc/plain.conf' '0 /etc/second.conf -> M/etc/second.conf' \
                '0 /etc/zero.conf -> M/etc/zero.conf' && [ "$rc" -eq 0 ] && lk_says nm_load_status=0 && [ "$(lk_times /etc/plain.conf)" -eq 1 ] &&
                [ -c "$lr/etc/blank.conf" ] && [ ! -s "$lr/etc/blank.conf" ] && ok "$t" || lk_bad "$t"
        done
        t="nm module unload: a link to an empty device is deleted once, like the files beside it"
        if [ -c /dev/null ]; then
            lk_mod blank; : > "$m/etc/plain.conf"; ln -s /dev/null "$m/etc/blank.conf"
            lk_nm module unload "$m" --targets=etc; rc=$?
            [ "$rc" -eq 0 ] && [ "$(lk_paths)" = 'path=/etc/blank.conf path=/etc/plain.conf ' ] && lk_says nm_unload_status=0 && ok "$t" || lk_bad "$t: $(lk_paths)"
        else skp "$t (no /dev/null)"; fi
        # a character device 0/0 is a whiteout, and so is a link to one (Linux 5.8 and newer let every user make one)
        t="nm module load, unload and list: a whiteout device and a link to one hide the file"
        lk_mod white; : > "$m/etc/plain.conf"
        if mknod "$m/etc/hide.conf" c 0 0 2>/dev/null; then
            ln -s hide.conf "$m/etc/hide_link.conf"; r=0
            for o in NM_FAKE_NO_TYPES=1 NM_FAKE_ONE_PAGE=1 NM_FAKE_PAGE=2; do
                lk_nm "$o" "NM_FAKE_ROOT=$lr" module load "$m" --targets=etc; rc=$?
                lk_sent '0 /etc/plain.conf -> M/etc/plain.conf' '4 /etc/hide.conf ->' '4 /etc/hide_link.conf ->' && [ "$rc" -eq 0 ] &&
                    lk_says nm_load_status=0 && [ "$(lk_times /etc/hide_link.conf)" -eq 1 ] || { r=1; break; }
            done
            [ "$r" -eq 0 ] && { lk_nm module unload "$m" --targets=etc; rc=$?
                [ "$rc" -eq 0 ] && [ "$(lk_paths)" = 'path=/etc/hide.conf path=/etc/hide_link.conf path=/etc/plain.conf ' ] || r=1; }
            printf '%s\n' "0 0 0 0 0 /etc/plain.conf $m/etc/plain.conf" '4 0 0 0 0 /etc/hide.conf -' '4 0 0 0 0 /etc/hide_link.conf -' > "$lk/rules"
            [ "$r" -eq 0 ] && { lk_nm "NM_FAKE_RULE_FILE=$lk/rules" module list --only=white --targets=etc; rc=$?
                [ "$rc" -eq 0 ] && [ "$(cat "$W/nm.stdout")" = 'white: white, files: 3' ] || r=1; }
            [ "$r" -eq 0 ] && ok "$t" || lk_bad "$t: $(lk_paths) $(cat "$W/nm.stdout")"
        else skp "$t (mknod of a 0/0 device refused)"; fi

        # links that lead over other links of the module to a file it adds. A target is there once the driver took its
        # rule, so each walk finds one more link of the chain; the load may walk once more to see that nothing is new
        lk_chain() { lk_mod chain; echo x > "$m/etc/lib.so.1.2"; ln -s "$lr/etc/lib.so.1.2" "$m/etc/lib.so.1"; ln -s "$lr/etc/lib.so.1" "$m/etc/lib.so"; }
        lk_chain_sent() { lk_sent '0 /etc/lib.so -> M/etc/lib.so' '0 /etc/lib.so.1 -> M/etc/lib.so.1' '0 /etc/lib.so.1.2 -> M/etc/lib.so.1.2'; }
        t="nm module load: a link to a link to a file of the module is injected with both"
        lk_chain; lk_nm "NM_FAKE_ROOT=$lr" module load "$m" --targets=etc; rc=$?
        lk_chain_sent && [ "$rc" -eq 0 ] && lk_says nm_load_status=0 && [ "$(cat "$lr/etc/lib.so" 2>/dev/null)" = x ] &&
            [ "$(lk_times /etc/lib.so.1.2)" -le 4 ] && ok "$t" || lk_bad "$t"
        # the chain runs along the order in which the folder is read, then against it: the links of the module point into
        # $lk/next, which is filled once that order is known. The rule of the .replace folder goes before all of them
        lk_order() {
            lk_mod order; mkdir "$m/etc/d"; : > "$m/etc/d/.replace"; echo x > "$m/etc/d/base"; rm -rf "$lk/next"; mkdir "$lk/next"
            for l in one two three four; do ln -s "$lk/next/$l" "$m/etc/d/$l"; done
            before=; first=
            for l in $(find "$m/etc/d" -type l); do
                l=${l##*/}; : "${first:=$l}"
                if [ "$1" = along ]; then [ -n "$before" ] && ln -s "$lr/etc/d/$l" "$lk/next/$before"
                else ln -s "$lr/etc/d/${before:-base}" "$lk/next/$l"; fi
                before=$l
            done
            [ "$1" != along ] || ln -s "$lr/etc/d/base" "$lk/next/$before"
        }
        for drv in current older; do
            o=; [ "$drv" = older ] && o=NM_FAKE_ONE_PAGE=1
            t="nm module load ($drv driver): a chain of links is injected along and against the order in the folder"; r=0
            for way in along against; do
                lk_order "$way"
                # shellcheck disable=SC2086
                lk_nm $o NM_FAKE_DUP=1 "NM_FAKE_ROOT=$lr" module load "$m" --targets=etc; rc=$?
                lk_sent '8 /etc/d -> M/etc/d' '0 /etc/d/base -> M/etc/d/base' '0 /etc/d/four -> M/etc/d/four' '0 /etc/d/one -> M/etc/d/one' \
                    '0 /etc/d/three -> M/etc/d/three' '0 /etc/d/two -> M/etc/d/two' && [ "$rc" -eq 0 ] && lk_says nm_load_status=0 && [ "$(lk_times /etc/d/base)" -le 6 ] || { r=1; break; }
            done
            [ "$r" -eq 0 ] && ok "$t" || lk_bad "$t, $way"
            # the first link of the chain is found last, and its walk sends the rules before it again (-EEXIST)
            t="nm module load ($drv driver): the last found link of a chain is refused, the load fails"
            lk_order along
            # shellcheck disable=SC2086
            lk_nm $o NM_FAKE_DUP=1 "NM_FAKE_ADD_FAIL=/etc/d/$first:22" "NM_FAKE_ROOT=$lr" module load "$m" --targets=etc; rc=$?
            [ "$rc" -eq 1 ] && [ "$(lk_times "/etc/d/$first")" -ge 1 ] && grep -q 'errno 22$' "$W/nm.stderr" && grep -q '^nm_load_status=1$' "$W/nm.stderr" &&
                ok "$t" || lk_bad "$t: $(lk_paths)"
        done
        t="nm module load: a chain over two partitions beside a dead link is injected, the dead link ends no walk early and adds one at most"
        if [ -n "$usr" ]; then
            lk_mod wide; mkdir -p "$m/usr"; echo x > "$m/etc/x.conf"; ln -s "$lr/etc/none" "$m/etc/gone"
            ln -s "$lr/etc/x.conf" "$m/usr/x4"; ln -s "$lr/usr/x4" "$m/etc/x3"; ln -s "$lr/etc/x3" "$m/usr/x2"; ln -s "$lr/usr/x2" "$m/etc/x1"
            lk_nm "NM_FAKE_ROOT=$lr" module load "$m" "--targets=etc usr"; rc=$?
            lk_sent '0 /etc/x.conf -> M/etc/x.conf' '0 /etc/x1 -> M/etc/x1' '0 /etc/x3 -> M/etc/x3' '0 /usr/x2 -> M/usr/x2' '0 /usr/x4 -> M/usr/x4' &&
                [ "$rc" -eq 0 ] && lk_says nm_load_status=0 && [ "$(lk_times /etc/x.conf)" -le 6 ] && ok "$t" || lk_bad "$t"
        else skp "$t (no /usr)"; fi
        # the link to the folder leads to the device: its links to files the module keeps beside its partitions are dead there.
        # So the walk that brings two links to life finds two dead ones more, and the last link of the chain is still to come
        t="nm module load: a chain is injected although a link to a folder of the module shows new dead links on the way"
        lk_chain; mkdir "$m/etc/dir" "$m/common"; : > "$m/etc/dir/b.conf"; ln -s "$lr/etc/dir" "$m/etc/linkdir"
        for l in o1 o2; do : > "$m/common/$l"; ln -s "../../common/$l" "$m/etc/dir/$l"; done
        lk_nm "NM_FAKE_ROOT=$lr" module load "$m" --targets=etc; rc=$?
        lk_sent '0 /etc/lib.so -> M/etc/lib.so' '0 /etc/lib.so.1 -> M/etc/lib.so.1' '0 /etc/lib.so.1.2 -> M/etc/lib.so.1.2' '0 /etc/dir/b.conf -> M/etc/dir/b.conf' \
            '0 /etc/dir/o1 -> M/etc/dir/o1' '0 /etc/dir/o2 -> M/etc/dir/o2' '0 /etc/linkdir/b.conf -> M/etc/linkdir/b.conf' && [ "$rc" -eq 0 ] &&
            lk_says nm_load_status=0 && [ "$(lk_times /etc/lib.so.1.2)" -le 4 ] && ok "$t" || lk_bad "$t"
        # the walk that brings both links to life read the folder of the device before the file link was in it
        for l in "" beside; do
            t="nm module load: a file link in a folder that another link leads to is injected in both places${l:+, a dead link beside them}"
            lk_mod tool; mkdir "$m/etc/tool-2.1"; echo x > "$m/etc/tool-2.1/lib.so.2"
            ln -s "$lr/etc/tool-2.1/lib.so.2" "$m/etc/tool-2.1/lib.so"; ln -s "$lr/etc/tool-2.1" "$m/etc/tool"; [ -z "$l" ] || ln -s missing "$m/etc/dead"
            lk_nm "NM_FAKE_ROOT=$lr" module load "$m" --targets=etc; rc=$?
            lk_sent '0 /etc/tool-2.1/lib.so -> M/etc/tool-2.1/lib.so' '0 /etc/tool-2.1/lib.so.2 -> M/etc/tool-2.1/lib.so.2' \
                '0 /etc/tool/lib.so -> M/etc/tool/lib.so' '0 /etc/tool/lib.so.2 -> M/etc/tool/lib.so.2' && [ "$rc" -eq 0 ] &&
                lk_says nm_load_status=0 && [ "$(lk_times /etc/tool-2.1/lib.so.2)" -le 4 ] && ok "$t" || lk_bad "$t"
        done
        # the second walk finds one rule more (lib.so.1) and one less (the link to the hidden file): as many as the first
        t="nm module load: a chain is injected although the module hides a file that another link of it leads to"
        lk_chain; echo stock > "$lr/etc/legacy"; ln -s "$lr/etc/legacy" "$m/etc/oldlink"
        if mknod "$m/etc/legacy" c 0 0 2>/dev/null; then
            lk_nm "NM_FAKE_ROOT=$lr" module load "$m" --targets=etc; rc=$?
            lk_sent '0 /etc/lib.so -> M/etc/lib.so' '0 /etc/lib.so.1 -> M/etc/lib.so.1' '0 /etc/lib.so.1.2 -> M/etc/lib.so.1.2' \
                '0 /etc/oldlink -> M/etc/oldlink' '4 /etc/legacy ->' && [ "$rc" -eq 0 ] && lk_says nm_load_status=0 && ok "$t" || lk_bad "$t"
        else skp "$t (mknod of a 0/0 device refused)"; fi
        # the number of walks: one without a dead link, two with links that stay dead, at most three with links the first
        # walk brings to life
        for drv in current older; do
            o=; [ "$drv" = older ] && o=NM_FAKE_ONE_PAGE=1
            t="nm module load ($drv driver): one walk for a module whose links all lead somewhere"
            lk_mod live; mkdir "$m/etc/dir"; : > "$m/etc/a.conf"; : > "$m/etc/dir/b.conf"; ln -s a.conf "$m/etc/link.conf"; ln -s link.conf "$m/etc/link2.conf"; ln -s dir "$m/etc/linkdir"
            # shellcheck disable=SC2086
            lk_nm $o "NM_FAKE_ROOT=$lr" module load "$m" --targets=etc; rc=$?
            [ "$rc" -eq 0 ] && [ "$(lk_paths)" = 'path=/etc/a.conf path=/etc/dir/b.conf path=/etc/link.conf path=/etc/link2.conf path=/etc/linkdir/b.conf ' ] &&
                lk_says nm_load_status=0 && ok "$t" || lk_bad "$t: $(lk_paths)"
            t="nm module load ($drv driver): three walks at most for links to a file and a folder that the module adds"
            lk_mod late; mkdir "$m/etc/dir"; : > "$m/etc/a.conf"; : > "$m/etc/dir/b.conf"; ln -s "$lr/etc/a.conf" "$m/etc/link.conf"; ln -s "$lr/etc/dir" "$m/etc/linkdir"
            # shellcheck disable=SC2086
            lk_nm $o "NM_FAKE_ROOT=$lr" module load "$m" --targets=etc; rc=$?
            lk_sent '0 /etc/a.conf -> M/etc/a.conf' '0 /etc/dir/b.conf -> M/etc/dir/b.conf' '0 /etc/link.conf -> M/etc/link.conf' \
                '0 /etc/linkdir/b.conf -> M/etc/linkdir/b.conf' && [ "$rc" -eq 0 ] && lk_says nm_load_status=0 && [ "$(lk_times /etc/a.conf)" -le 3 ] && ok "$t" || lk_bad "$t"
            # missing beside it, missing on the device, below a file, and two that wait for each other
            t="nm module load ($drv driver): links that stay dead are left out without a message after exactly two walks"
            lk_mod dead; : > "$m/etc/a.conf"; ln -s missing "$m/etc/d1"; ln -s "$lr/etc/none" "$m/etc/d2"; ln -s a.conf/x "$m/etc/d3"
            ln -s "$lr/etc/d5" "$m/etc/d4"; ln -s "$lr/etc/d4" "$m/etc/d5"
            # shellcheck disable=SC2086
            lk_nm $o "NM_FAKE_ROOT=$lr" module load "$m" --targets=etc; rc=$?
            lk_sent '0 /etc/a.conf -> M/etc/a.conf' && [ "$rc" -eq 0 ] && lk_says nm_load_status=0 && [ "$(lk_times /etc/a.conf)" -eq 2 ] && ok "$t" || lk_bad "$t"
        done
        t="nm module load: links in a circle are reported and left out, one walk"
        lk_mod circle; mkdir "$m/etc/dir"; : > "$m/etc/a.conf"; ln -s c2 "$m/etc/c1"; ln -s c1 "$m/etc/c2"; ln -s ../../etc "$m/etc/dir/up"
        lk_nm "NM_FAKE_ROOT=$lr" module load "$m" --targets=etc; rc=$?
        [ "$rc" -eq 0 ] && [ "$(lk_paths)" = 'path=/etc/a.conf ' ] && [ "$(LC_ALL=C sort "$W/nm.stderr")" = "nm: skipping symlink loop: $m/etc/c1
nm: skipping symlink loop: $m/etc/c2
nm: skipping symlink loop: $m/etc/dir/up
nm_load_status=0" ] && ok "$t" || lk_bad "$t: $(lk_paths)"
        # every walk finds the folder that the walk before made in it: such a load has to end all the same
        t="nm module load: a link to the folder of the device that the rules land in, beside a dead link, does not keep the load going"
        lk_mod inside; : > "$m/etc/a.conf"; ln -s missing "$m/etc/dead"; ln -s "$lr/etc" "$m/etc/self"
        lk_nm "NM_FAKE_ROOT=$lr" module load "$m" --targets=etc; rc=$?
        [ "$rc" -eq 0 ] && grep -q '^nm_load_status=0$' "$W/nm.stderr" && [ -e "$lr/etc/a.conf" ] && ok "$t" || bad "$t (rc=$rc): $(lk_times /etc/a.conf) walks"
        t="nm module load: a chain that is already loaded needs one walk and says once that its rules exist"
        lk_chain; for l in lib.so lib.so.1 lib.so.1.2; do ln -s "$m/etc/$l" "$lr/etc/$l"; done
        lk_nm NM_FAKE_ADD_ERRNO=17 "NM_FAKE_ROOT=$lr" module load "$m" --targets=etc; rc=$?
        lk_chain_sent && [ "$rc" -eq 0 ] && lk_says 'nm: module load: duplicate entry exists, continuing
nm_load_status=0' && [ "$(lk_times /etc/lib.so.1.2)" -eq 1 ] && ok "$t" || lk_bad "$t"
        t="nm module unload: a loaded chain of links is deleted in one walk"
        lk_nm "NM_FAKE_ROOT=$lr" module unload "$m" --targets=etc; rc=$?
        [ "$rc" -eq 0 ] && [ "$(lk_paths)" = 'path=/etc/lib.so path=/etc/lib.so.1 path=/etc/lib.so.1.2 ' ] && lk_says nm_unload_status=0 && ok "$t" || lk_bad "$t: $(lk_paths)"
        # the driver is lost after the first batch and the request that asks for its page size
        t="nm module load: a load cut off after its first walk fails, the next one completes the chain"
        lk_chain; lk_nm NM_FAKE_GONE_AFTER=2 "NM_FAKE_ROOT=$lr" module load "$m" --targets=etc; r1=$?; n=$(ls "$lr/etc"); cp "$W/nm.stderr" "$lk/cut"
        lk_nm "NM_FAKE_ROOT=$lr" module load "$m" --targets=etc; rc=$?
        [ "$r1" -eq 1 ] && [ "$n" = lib.so.1.2 ] && grep -q '^nm_load_status=1$' "$lk/cut" && lk_chain_sent && [ "$rc" -eq 0 ] && lk_says nm_load_status=0 &&
            [ "$(cat "$lr/etc/lib.so" 2>/dev/null)" = x ] && ok "$t" || lk_bad "$t: first $r1, $n"

        # the alias of a partition is skipped where the partition itself is walked, and followed where it is not
        t="nm module load and unload: the link system/vendor to ../vendor is skipped beside the partition vendor, followed without it"
        lk_mod part; mkdir -p "$m/system/etc" "$m/vendor/lib"; : > "$m/system/etc/s.conf"; : > "$m/vendor/lib/v.conf"; ln -s ../vendor "$m/system/vendor"; r=0
        lk_nm "NM_FAKE_DIRS=/system /vendor" module load "$m" "--targets=system vendor"; rc=$?
        lk_sent '0 /system/etc/s.conf -> M/system/etc/s.conf' '0 /vendor/lib/v.conf -> M/vendor/lib/v.conf' && [ "$rc" -eq 0 ] && lk_says nm_load_status=0 &&
            [ "$(lk_paths)" = 'path=/system/etc/s.conf path=/vendor/lib/v.conf ' ] || r=1
        [ "$r" -eq 0 ] && { lk_nm "NM_FAKE_DIRS=/system /vendor" module unload "$m" "--targets=system vendor"; rc=$?
            [ "$rc" -eq 0 ] && [ "$(lk_paths)" = 'path=/system/etc/s.conf path=/vendor/lib/v.conf ' ] || r=1; }
        [ "$r" -eq 0 ] && { lk_nm "NM_FAKE_DIRS=/system /vendor" module load "$m" --targets=system; rc=$?
            lk_sent '0 /system/etc/s.conf -> M/system/etc/s.conf' '0 /vendor/lib/v.conf -> M/system/vendor/lib/v.conf' && [ "$rc" -eq 0 ] || r=1; }
        [ "$r" -eq 0 ] && ok "$t" || lk_bad "$t: $(lk_paths)"

        # nm module list over the rules a load of the same module sent; the driver names a backing by its folder without links
        t="nm module list: counts every rule that the load of links, folders, hidden files and an empty device sent"
        if [ -c /dev/null ]; then
            lk_mod kinds; mkdir -p "$m/etc/dir" "$m/etc/hide" "$m/etc/rep"; : > "$m/etc/a.conf"; : > "$m/etc/dir/b.conf"; : > "$m/etc/hide/.remove"; : > "$m/etc/rep/.replace"
            : > "$m/etc/rep/r.conf"; : > "$lk/ext/o.conf"; ln -s a.conf "$m/etc/link.conf"; ln -s dir "$m/etc/linkdir"; ln -s ../../../ext "$m/etc/outside"
            ln -s /dev/null "$m/etc/blank.conf"; ln -s missing "$m/etc/dead"; ln -s c1 "$m/etc/c1"
            lk_nm "NM_FAKE_ROOT=$lr" module load "$m" --targets=etc; r1=$?
            grep '^rule ' "$W/drv.log" | LC_ALL=C sort -u | sed 's/^rule flags=//' | while read -r fl v _ b; do
                [ -n "$b" ] && b="$(cd -P "${b%/*}" && pwd)/${b##*/}"; echo "$fl 0 0 0 0 $v ${b:--}"; done > "$lk/rules"
            lk_nm "NM_FAKE_RULE_FILE=$lk/rules" module list --only=kinds --targets=etc; rc=$?
            [ "$r1$rc" = 00 ] && [ "$(wc -l < "$lk/rules")" -eq 9 ] && [ "$(cat "$W/nm.stdout")" = 'kinds: kinds, files: 9' ] && ok "$t" ||
                lk_bad "$t: load $r1, $(cat "$W/nm.stdout" "$lk/rules")"
        else skp "$t (no /dev/null)"; fi

        # an entry that vanishes after its folder was read and before it is opened costs only itself. [ -e drv.log.gone ]:
        # it did vanish
        lk_going() {
            lk_mod "$1"; mkdir -p "$m/etc/sub/leaving" "$m/etc/top"; : > "$m/etc/a.conf"; : > "$m/etc/z.conf"; : > "$m/etc/sub/b.conf"; : > "$m/etc/sub/y.conf"
            : > "$m/etc/top/c.conf"; : > "$m/etc/sub/leaving/inner.conf"; : > "$m/etc/sub/leaving.conf"; ln -s b.conf "$m/etc/sub/leaving.link"
        }
        lk_stayed='path=/etc/a.conf path=/etc/sub/b.conf path=/etc/sub/leaving.conf path=/etc/sub/leaving.link path=/etc/sub/y.conf path=/etc/top/c.conf path=/etc/z.conf '
        for how in "" "older driver" "filesystem without entry types"; do
            case $how in older*) o=NM_FAKE_ONE_PAGE=1 ;; file*) o=NM_FAKE_NO_TYPES=1 ;; *) o= ;; esac
            t="nm module load${how:+ ($how)}: a folder that vanishes during the walk is left out, the rest is injected"
            lk_going going
            # shellcheck disable=SC2086
            lk_nm $o "NM_FAKE_VANISH=$m/etc/sub/leaving" "NM_FAKE_ROOT=$lr" module load "$m" --targets=etc; rc=$?
            [ "$rc" -eq 0 ] && [ -e "$W/drv.log.gone" ] && [ "$(lk_paths)" = "$lk_stayed" ] && lk_says nm_load_status=0 && ok "$t" || lk_bad "$t: $(lk_paths)"
        done
        # the driver answers a rule whose backing is gone with ENOENT: a file that is gone fails no load, sent or not
        for how in "" "filesystem without entry types"; do
            o=; [ -n "$how" ] && o=NM_FAKE_NO_TYPES=1
            t="nm module load${how:+ ($how)}: a file that vanishes during the walk is left out, the rest is injected"
            lk_going going
            # shellcheck disable=SC2086
            lk_nm $o "NM_FAKE_VANISH=$m/etc/sub/leaving.conf" "NM_FAKE_ROOT=$lr" module load "$m" --targets=etc; rc=$?
            [ "$rc" -eq 0 ] && [ -e "$W/drv.log.gone" ] && grep -q '^nm_load_status=0$' "$W/nm.stderr" &&
                [ "$(cd "$lr/etc" && find . -type l | LC_ALL=C sort | tr '\n' ' ')" = './a.conf ./sub/b.conf ./sub/leaving.link ./sub/leaving/inner.conf ./sub/y.conf ./top/c.conf ./z.conf ' ] &&
                ok "$t" || lk_bad "$t: $(lk_paths)"
        done
        t="nm module load: a link that vanishes during the walk is left out, the rest is injected"
        lk_going going; lk_nm "NM_FAKE_VANISH=$m/etc/sub/leaving.link" "NM_FAKE_ROOT=$lr" module load "$m" --targets=etc; rc=$?
        [ "$rc" -eq 0 ] && [ -L "$W/drv.log.gone" ] && lk_says nm_load_status=0 && [ ! -L "$lr/etc/sub/leaving.link" ] &&
            [ "$(lk_paths | tr ' ' '\n' | LC_ALL=C sort -u | tr '\n' ' ')" = 'path=/etc/a.conf path=/etc/sub/b.conf path=/etc/sub/leaving.conf path=/etc/sub/leaving/inner.conf path=/etc/sub/y.conf path=/etc/top/c.conf path=/etc/z.conf ' ] &&
            ok "$t" || lk_bad "$t: $(lk_paths)"
        t="nm module load: a folder vanishes and the driver refuses another rule: the load fails with that rule's error"
        lk_going going; lk_nm "NM_FAKE_VANISH=$m/etc/sub/leaving" NM_FAKE_ADD_FAIL=/etc/z.conf:22 "NM_FAKE_ROOT=$lr" module load "$m" --targets=etc; rc=$?
        [ "$rc" -eq 1 ] && [ -e "$W/drv.log.gone" ] && [ "$(lk_paths)" = "$lk_stayed" ] && lk_says 'nm: module load: errno 22
nm_load_status=1' && ok "$t" || lk_bad "$t: $(lk_paths)"
        # the vanished file is alone in the partition walked first: its rule is never behind the refused one
        t="nm module load: a file vanishes and the driver refuses a later rule: the load fails with that rule's error"
        if [ -n "$usr" ]; then
            lk_mod mixed; mkdir "$m/usr"; : > "$m/etc/leaving.conf"; : > "$m/usr/z.conf"
            lk_nm "NM_FAKE_VANISH=$m/etc/leaving.conf" NM_FAKE_ADD_FAIL=/usr/z.conf:22 "NM_FAKE_ROOT=$lr" module load "$m" "--targets=etc usr"; rc=$?
            [ "$rc" -eq 1 ] && [ -e "$W/drv.log.gone" ] && [ "$(lk_times /usr/z.conf)" -ge 1 ] && grep -q '^nm: module load: errno 22$' "$W/nm.stderr" &&
                grep -q '^nm_load_status=1$' "$W/nm.stderr" && ok "$t" || lk_bad "$t: $(lk_paths)"
        else skp "$t (no /usr)"; fi
        # the driver also answers ENOENT when it has no place for a rule: nothing vanished from the module then
        for drv in current older; do
            o=; [ "$drv" = older ] && o=NM_FAKE_ONE_PAGE=1
            t="nm module load ($drv driver): a rule refused with ENOENT although its file is there fails the load"
            lk_going there
            # shellcheck disable=SC2086
            lk_nm $o NM_FAKE_ADD_FAIL=/etc/sub/b.conf:2 "NM_FAKE_ROOT=$lr" module load "$m" --targets=etc; rc=$?
            [ "$rc" -eq 1 ] && [ "$(lk_times /etc/sub/b.conf)" -ge 1 ] && grep -q '^nm: module load: errno 2$' "$W/nm.stderr" &&
                grep -q '^nm_load_status=1$' "$W/nm.stderr" && ok "$t" || lk_bad "$t: $(lk_paths)"
        done
        t="nm module unload: a folder that vanishes during the walk is left out, the rest is deleted"
        lk_going going; lk_nm "NM_FAKE_VANISH=$m/etc/sub/leaving" module unload "$m" --targets=etc; rc=$?
        [ "$rc" -eq 0 ] && [ -e "$W/drv.log.gone" ] && [ "$(lk_paths)" = "$lk_stayed" ] && lk_says nm_unload_status=0 && ok "$t" || lk_bad "$t: $(lk_paths)"
        rm -rf "$lk/mods"; lk_mod next; : > "$m/etc/n.conf"; lk_going going
        t="nm module load --all: a folder that vanishes in one module fails neither the run nor the module"
        lk_nm "NM_FAKE_VANISH=$m/etc/sub/leaving" "NM_FAKE_ROOT=$lr" module load --all --targets=etc; rc=$?
        [ "$rc" -eq 0 ] && [ -e "$W/drv.log.gone" ] && [ ! -s "$W/nm.stderr" ] &&
            [ "$(lk_paths)" = "$(printf '%s\npath=/etc/n.conf\n' "$(echo "$lk_stayed" | tr ' ' '\n')" | sed '/^$/d' | LC_ALL=C sort | tr '\n' ' ')" ] &&
            ok "$t" || lk_bad "$t: $(lk_paths)"
        # the list walks a module only for a rule whose backing lies outside every module
        t="nm module list: a folder that vanishes during the walk costs no module of the list"
        lk_going going; printf '%s\n' "0 0 0 0 0 /etc/a.conf $m/etc/a.conf" "0 0 0 0 0 /etc/n.conf $lk/mods/next/etc/n.conf" '0 0 0 0 0 /etc/other /elsewhere/other' > "$lk/rules"
        lk_nm "NM_FAKE_VANISH=$m/etc/sub/leaving" "NM_FAKE_RULE_FILE=$lk/rules" module list --targets=etc; rc=$?
        [ "$rc" -eq 0 ] && [ -e "$W/drv.log.gone" ] && [ ! -s "$W/nm.stderr" ] &&
            [ "$(LC_ALL=C sort "$W/nm.stdout" | tr '\n' ';')" = 'going: going, files: 1;next: next, files: 1;' ] && ok "$t" || lk_bad "$t: $(cat "$W/nm.stdout")"
        t="nm module load: a partition that vanishes while the one before it is walked is left out"
        if [ -n "$usr" ]; then
            lk_mod parts; mkdir "$m/usr"; : > "$m/etc/first.conf"; : > "$m/usr/u.conf"
            lk_nm "NM_FAKE_VANISH=$m/usr" NM_FAKE_VANISH_AT=first.conf module load "$m" "--targets=etc usr"; rc=$?
            [ "$rc" -eq 0 ] && [ -e "$W/drv.log.gone" ] && [ "$(lk_paths)" = 'path=/etc/first.conf ' ] && lk_says nm_load_status=0 && ok "$t" || lk_bad "$t: $(lk_paths)"
        else skp "$t (no /usr)"; fi
        # an error that does not mean "gone" fails the module
        t="nm module load and unload: a folder without the right to read it, or a link into one, fails the module"
        if [ "$(id -u)" != 0 ]; then
            r=0
            for kind in folder link; do
                lk_mod closed; : > "$m/etc/a.conf"; mkdir "$m/shut"; : > "$m/shut/f"
                if [ "$kind" = folder ]; then mv "$m/shut" "$m/etc/shut"; chmod 0 "$m/etc/shut"; else ln -s ../shut/f "$m/etc/l"; chmod 0 "$m/shut"; fi
                for a in load unload; do
                    lk_nm module "$a" "$m" --targets=etc; rc=$?
                    [ "$rc" -eq 1 ] && lk_says "nm: module $a: errno 13
nm_${a}_status=1" || { r=1; break 2; }
                done
                chmod 700 "$m/shut" "$m/etc/shut" 2>/dev/null
            done
            chmod 700 "$m/shut" "$m/etc/shut" 2>/dev/null
            [ "$r" -eq 0 ] && ok "$t" || lk_bad "$t, $kind, $a"
        else skp "$t (root reads every folder)"; fi
        t="nm module load and unload: a module folder that does not exist and a file in its place are errors"; r=0
        : > "$lk/mods/plain"
        for a in load unload; do
            for e in "absent 2" "plain 20"; do
                lk_nm module "$a" "$lk/mods/${e% *}" --targets=etc; rc=$?
                [ "$rc" -eq 1 ] && [ ! -s "$W/drv.log" ] && lk_says "nm: module $a: errno ${e#* }
nm_${a}_status=1" || { r=1; break 2; }
            done
        done
        [ "$r" -eq 0 ] && ok "$t" || lk_bad "$t, $a $e"
    else bad "nm.c build with stand-ins for readdir and stat"; cat "$W/cc.out"
    fi

    # --- nm module unload: which rules are left. The driver keeps its rules from one nm to the next (NM_FAKE_STATE); it lists
    # the real path a rule has now, so what happens to a module's files after its load is written into its rules here as the
    # driver would list it (tests/driver/rule_list.c): " (deleted)" behind a file that was deleted, the new place of a folder
    # that was moved. $ul/root shows what the rules inject (NM_FAKE_ROOT), for the links of a module that lead there
    ul="$W/unload"; mkdir -p "$ul/modules"; ul=$(cd -P "$ul" && pwd); um="$ul/modules"; ur="$ul/root"; trash=/data/adb/ksu/hot_install_trash
    if "$CC" -std=gnu11 -w -Dsyscall=nm_test_syscall -Dmain=nm_main "-DNM_MODULES_DIR=\"$um\"" -Dreaddir=nm_test_readdir \
            '-Dstat(p,s)=nm_test_stat(p,s)' -c "$R/userspace/src/nm.c" -o "$ul/nm.o" 2>"$W/cc.out" &&
       "$CC" -std=gnu11 -w "$R/tests/nm_fake_driver.c" "$ul/nm.o" -o "$ul/nm" 2>>"$W/cc.out"; then
        # ul_nm [NM_FAKE_X=<value> ...] <nm arguments>: the device has the partitions system and vendor
        ul_nm() {
            : > "$W/drv.log"; rm -rf "$W/drv.log.gone"
            ( export "NM_FAKE_LOG=$W/drv.log" "NM_FAKE_STATE=$ul/state" "NM_FAKE_DIRS=/system /vendor" NM_FAKE_PAGE=1000
              while case $1 in NM_FAKE_*=*) : ;; *) false ;; esac; do export "$1"; shift; done
              # shellcheck disable=SC2086
              exec $to "$ul/nm" "$@" ) > "$W/nm.stdout" 2> "$W/nm.stderr"
            rc=$?
        }
        # a preparation that fails makes the row wrong
        ul_must() { ul_nm "$@"; [ "$rc" -eq 0 ] || ul_wrong="$ul_wrong [$*: rc=$rc $(tr '\n' ' ' < "$W/nm.stderr")]"; }
        ul_new() { rm -rf "$um" "$ur" "$ul/state" "$ul/store"; mkdir -p "$um" "$ur" "$ul/state" "$ul/store"; : > "$ul/state/rules"; }
        # ul_files <module>/<path> ...: files of modules; ul_load <module> ...
        ul_files() { for f in "$@"; do mkdir -p "$um/${f%/*}"; echo "$f" > "$um/$f"; done; }
        ul_load() { for f in "$@"; do ul_must module load "$um/$f"; done; }
        # files of modules were deleted since their load
        ul_gone() {
            while IFS= read -r f; do
                r="/${f##* /}"
                case $r in "$ul"/*) [ -e "$r" ] || [ -L "$r" ] || f="$f (deleted)" ;; esac
                printf '%s\n' "$f"
            done < "$ul/state/rules" > "$ul/rules.new"
            mv "$ul/rules.new" "$ul/state/rules"
        }
        # the hot install of metainstall.sh deletes the module's folder, the one of KernelSU moves it to <id>.<nanoseconds>
        # below its trash folder; both then put the new version in its place, the rules stay
        ul_replaced() { rm -rf "${um:?}/$1"; ul_gone; }
        ul_stashed() { rm -rf "${um:?}/$1"; sed "s| $um/$1/| $trash/$1.$2/|" "$ul/state/rules" > "$ul/rules.new"; mv "$ul/rules.new" "$ul/state/rules"; }
        # the rules that are left, "<path> <module>/<file>;", with "<flags> <uid> <uid_end> <deny_start> <deny_end> " in front of
        # one that is no plain rule for everybody
        ul_left() { sed -e "s| $um/| |" -e "s| $ul/store/| store/|" -e "s| $trash/| trash/|" -e 's/^0 0 0 0 0 //' "$ul/state/rules" | LC_ALL=C sort | tr '\n' ';'; }
        # ul_want <rules left> [status, 0 without one, "any"]: after the last nm; ul_end <row> ends a row with all its checks
        ul_wrong=
        ul_want() {
            got=$(ul_left); s=${2:-0}
            [ "$got" = "$1" ] || ul_wrong="$ul_wrong [${at:+$at: }left '$got', want '$1']"
            [ "$s" = any ] || [ "$rc" = "$s" ] && { ! grep -q '^nm_unload_status=' "$W/nm.stderr" || grep -qx "nm_unload_status=$rc" "$W/nm.stderr"; } ||
                ul_wrong="$ul_wrong [${at:+$at: }rc=$rc $(tr '\n' ' ' < "$W/nm.stderr")]"
        }
        ul_end() { [ -z "$ul_wrong" ] && ok "$1" || bad "$1:$(printf '%s' "$ul_wrong" | cut -c 1-1500)"; ul_wrong=; at=; }
        ul_drivers='current older oldest pages'
        # the options that stand for a driver: one-page requests, no end mark, a list with few rules in each page
        ul_driver() { at="$1 driver"; case $1 in older) o=NM_FAKE_ONE_PAGE=1 ;; oldest) o='NM_FAKE_ONE_PAGE=1 NM_FAKE_NO_END=1' ;; pages) o=NM_FAKE_PAGE=1 ;; *) o=NM_FAKE_PAGE=1000 ;; esac; }

        # - two modules with the same path: the one loaded last has the rule
        for drv in $ul_drivers; do
            ul_driver "$drv"; ul_new; ul_files A/system/etc/a A/system/etc/x A/system/vendor/lib/y B/system/etc/x B/system/vendor/lib/y B/system/etc/b; ul_load A B
            # shellcheck disable=SC2086
            ul_nm $o module unload "$um/A"; ul_want '/system/etc/b B/system/etc/b;/system/etc/x B/system/etc/x;/vendor/lib/y B/system/vendor/lib/y;'
        done
        ul_end "nm module unload: a file that another module, loaded later, has at the same path stays"
        for p in "$um/A/" "$um/./A" "$um/B/../A" A ./A; do
            at=$p; ul_new; ul_files A/system/etc/x B/system/etc/x; ul_load A B
            f=$(pwd); cd "$um" && ul_nm module unload "$p"; cd "$f" || exit 1; ul_want '/system/etc/x B/system/etc/x;'
        done
        ul_end "nm module unload: the file of the other module stays however the module's folder is written"
        for drv in $ul_drivers; do
            ul_driver "$drv"; ul_new; ul_files A/system/etc/x B/system/etc/x A/system/etc/a; ul_load A B
            # shellcheck disable=SC2086
            ul_nm $o module unload "$um/B"; ul_want '/system/etc/a A/system/etc/a;'
            ul_load A; ul_want '/system/etc/a A/system/etc/a;/system/etc/x A/system/etc/x;'
        done
        ul_end "nm module unload: the module loaded last goes, the file of the other one at its path is back with that one's next load"
        ul_new; ul_files A/system/etc/x B/system/etc/x; ul_load B; ul_nm module unload "$um/A"; ul_want '/system/etc/x B/system/etc/x;'
        ul_end "nm module unload: a module that is not loaded takes no file from a loaded one with the same path"
        ul_new; ul_files A/system/etc/a A/vendor/y B/system/etc/b; ul_load B; ul_nm module unload "$um/A"; ul_want '/system/etc/b B/system/etc/b;'
        ul_nm module unload "$um/B"; ul_want ''; ul_nm module unload "$um/B"; ul_want ''
        ul_end "nm module unload: a module that is not loaded, or no longer, is no error"
        ul_new; ul_files A/system/etc/x/.remove A/system/etc/d/.remove A/system/etc/d/in A/system/app/Y/.replace A/system/app/Y/a B/system/etc/x B/system/etc/d/in B/system/app/Y/.replace B/system/app/Y/b
        ul_load A B; ul_nm module unload "$um/A"
        ul_want '/system/app/Y/b B/system/app/Y/b;/system/etc/d/in B/system/etc/d/in;/system/etc/x B/system/etc/x;8 0 0 0 0 /system/app/Y B/system/app/Y;'
        ul_end "nm module unload: a file or folder that another module, loaded later, has at a path that this one hides or replaces stays"
        ul_new; ul_files A/system/app/Y/.replace A/system/app/Y/a B/system/app/Y/b B/system/app/Y/sub/c; ul_load A B; ul_nm module unload "$um/A"
        ul_want '/system/app/Y/b B/system/app/Y/b;/system/app/Y/sub/c B/system/app/Y/sub/c;'
        ul_end "nm module unload: the files that another module has in a folder that this one replaces stay"

        # - what a module no longer has
        for drv in $ul_drivers; do
            ul_driver "$drv"; ul_new; ul_files A/system/etc/keep A/system/etc/old A/system/etc/sub/deep/old A/system/vendor/old B/system/etc/b; ul_load A B
            rm -rf "$um/A/system/etc/old" "$um/A/system/etc/sub" "$um/A/system/vendor"; ul_gone
            # shellcheck disable=SC2086
            ul_nm $o module unload "$um/A"; ul_want '/system/etc/b B/system/etc/b;'
        done
        ul_end "nm module unload: the rules of files, folders and partitions that the module lost after its load go"
        ul_new; ul_files A/system/etc/only; ul_load A; rm -rf "$um/A/system"; ul_gone; ul_nm module unload "$um/A"; ul_want ''
        ul_end "nm module unload: a module that has no partition folder any more loses its rules"
        ul_new; ul_files A/system/etc/old A/system/etc/out; ul_load A; mv "$um/A/system/etc/old" "$um/A/system/etc/new"; mv "$um/A/system/etc/out" "$um/A/kept"
        sed -e "s|$um/A/system/etc/old|$um/A/system/etc/new|" -e "s|$um/A/system/etc/out|$um/A/kept|" "$ul/state/rules" > "$ul/rules.new"; mv "$ul/rules.new" "$ul/state/rules"
        ul_nm module unload "$um/A"; ul_want ''
        ul_end "nm module unload: the rule of a file that was renamed after the load goes"
        for l in "" loaded; do
            at=$l; ul_new; ul_files A/system/etc/x A/system/etc/old B/system/etc/b; ul_load A B; ul_replaced A; ul_files A/system/etc/x A/system/etc/new; [ -z "$l" ] || ul_load A
            ul_nm module unload "$um/A"; ul_want '/system/etc/b B/system/etc/b;'
            at="$l, KernelSU"; ul_new; ul_files A/system/etc/x A/system/etc/old B/system/etc/b; ul_load A B; ul_stashed A 1700000000000000001; ul_files A/system/etc/x A/system/etc/new; [ -z "$l" ] || ul_load A
            ul_nm module unload "$um/A"; ul_want '/system/etc/b B/system/etc/b;'
        done
        ul_end "nm module unload: a file that a hot install dropped goes with the module, whether the new version was loaded or not"
        ul_new; ul_files A/system/etc/one; ul_load A; ul_stashed A 1700000000000000001; ul_files A/system/etc/two; ul_load A; ul_stashed A 1700000000000000002; ul_files A/system/etc/three; ul_load A
        ul_nm module unload "$um/A"; ul_want ''
        ul_end "nm module unload: the files of every version go after two hot installs"
        ul_new; ul_files A/system/etc/x B/system/etc/x; ul_load A B; ul_stashed B 1700000000000000001; ul_files B/system/etc/x; ul_nm module unload "$um/A"; ul_want '/system/etc/x trash/B.1700000000000000001/system/etc/x;'
        at=deleted; ul_new; ul_files A/system/etc/x B/system/etc/x; ul_load A B; ul_replaced B; ul_files B/system/etc/x; ul_nm module unload "$um/A"; ul_want '/system/etc/x B/system/etc/x (deleted);'
        ul_end "nm module unload: the file of another module at the same path stays after a hot install of that one"
        ul_new; ul_files A/system/etc/x A/system/etc/old; ul_load A; ul_replaced A; ul_files A/system/etc/x; ul_nm module unload "$um/A"; ul_nm module load "$um/A"; ul_want '/system/etc/x A/system/etc/x;'
        ul_end "nm module unload and load: after a hot install the new version alone is injected"
        # the file goes while nm walks: the folder was read, its rule is in the list
        ul_new; ul_files A/system/etc/a A/system/etc/sub/x A/vendor/y; ul_load A; ul_nm "NM_FAKE_VANISH=$um/A/system/etc/sub" module unload "$um/A"; ul_want ''; [ -e "$W/drv.log.gone" ] || ul_wrong="$ul_wrong [nothing vanished]"
        ul_end "nm module unload: the rules of a folder that vanishes during the walk go"
        ul_new; ul_files A/system/etc/x A/vendor/y; ul_load A; ul_nm "NM_FAKE_VANISH=$um/A" NM_FAKE_VANISH_AT=x module unload "$um/A"; ul_want '' any; [ -e "$W/drv.log.gone" ] || ul_wrong="$ul_wrong [nothing vanished]"
        ul_end "nm module unload: the module's folder is replaced during the walk: its rules in the partitions behind go"
        # an entry that was a folder when it was read and is none when it is opened ends the walk with an error
        ul_new; ul_files A/system/etc/a A/system/etc/sub/x A/vendor/y B/system/etc/b; ul_load A B
        ul_nm "NM_FAKE_VANISH=$um/A/system/etc/sub" NM_FAKE_VANISH_FILE=1 module unload "$um/A"; ul_want '/system/etc/b B/system/etc/b;' 1
        ul_end "nm module unload: a file takes the place of a folder during the walk: status 1, the module's rules go all the same"
        t="nm module unload: a folder that cannot be opened: status 1 and its error, the module's rules go all the same"
        if [ "$(id -u)" != 0 ]; then
            for drv in $ul_drivers; do
                ul_driver "$drv"; ul_new; ul_files A/system/etc/a A/system/etc/shut/x A/vendor/y B/system/etc/b; ul_load A B; chmod 0 "$um/A/system/etc/shut"
                # shellcheck disable=SC2086
                ul_nm $o module unload "$um/A"; chmod 700 "$um/A/system/etc/shut"; ul_want '/system/etc/b B/system/etc/b;' 1
                grep -qx 'nm: module unload: errno 13' "$W/nm.stderr" || ul_wrong="$ul_wrong [$at: $(tr '\n' ' ' < "$W/nm.stderr")]"
            done
            ul_end "$t"
        else skp "$t (root reads every folder)"; fi

        # - links. The files fill more than one request, the links to them lie in the partition walked after it: a link
        # whose file has lost its rule leads nowhere. The driver lists a file below a linked folder by its real folder
        ul_links() {
            ul_new; long=$(printf '%070d' 0); mkdir -p "$um/A/system/etc/dir" "$um/A/vendor/etc"; i=0
            while [ "$i" -lt 60 ]; do
                echo "$i" > "$um/A/system/etc/dir/$long$i"; ln -s "$ur/system/etc/dir/$long$i" "$um/A/vendor/etc/abs$i"
                ln -s "../../system/etc/dir/$long$i" "$um/A/vendor/etc/rel$i"; i=$((i + 1))
            done
            ln -s "$ur/system/etc/dir" "$um/A/vendor/etc/linked"
            ul_must "NM_FAKE_ROOT=$ur" module load "$um/A"
            [ "$(grep -c . "$ul/state/rules")" -eq 240 ] || ul_wrong="$ul_wrong [$(grep -c . "$ul/state/rules") rules loaded, not 240]"
            sed "s|$um/A/vendor/etc/linked/|$um/A/system/etc/dir/|" "$ul/state/rules" > "$ul/rules.new"; mv "$ul/rules.new" "$ul/state/rules"
        }
        # how many are left, not 240 lines of them
        ul_count() { got=$(grep -c . "$ul/state/rules"); [ "$got" -eq 0 ] && [ "$rc" -eq 0 ] || ul_wrong="$ul_wrong [$at: rc=$rc, $got rules left, the first: $(ul_left | cut -d';' -f1)]"; }
        for drv in current older oldest; do
            ul_driver "$drv"; ul_links
            # shellcheck disable=SC2086
            ul_nm $o "NM_FAKE_ROOT=$ur" module unload "$um/A"; ul_count
        done
        ul_end "nm module unload: links to files that the module itself adds go, more rules than one request takes"
        for n in 1 2 3; do
            at="cut off after request $n"; ul_links; ul_nm "NM_FAKE_GONE_AFTER=$n" "NM_FAKE_ROOT=$ur" module unload "$um/A"
            [ "$rc" -eq 1 ] || [ ! -s "$ul/state/rules" ] || ul_wrong="$ul_wrong [$at: rc=0 with rules left]"
            ul_nm "NM_FAKE_ROOT=$ur" module unload "$um/A"; ul_count
        done
        ul_end "nm module unload: an unload that lost the driver half way is completed by the next one"
        ul_new; ul_files A/system/etc/a A/files/f B/files/f B/system/etc/b; echo store > "$ul/store/f"; mkdir "$ul/store/dir"; echo d > "$ul/store/dir/d"
        ln -s a "$um/A/system/etc/near"; ln -s near "$um/A/system/etc/chain"; ln -s ../../files/f "$um/A/system/etc/own"; ln -s ../../../B/files/f "$um/A/system/etc/other"
        ln -s "$ul/store/f" "$um/A/system/etc/out"; ln -s "$ul/store/dir" "$um/A/system/etc/outdir"; ln -s missing "$um/A/system/etc/dead"; ul_load A B
        sed "s|$um/A/system/etc/outdir/|$ul/store/dir/|" "$ul/state/rules" > "$ul/rules.new"; mv "$ul/rules.new" "$ul/state/rules"
        got=$(grep -c . "$ul/state/rules"); [ "$got" -eq 8 ] || ul_wrong="$ul_wrong [$got rules loaded, not 8]"
        ul_nm module unload "$um/A"; ul_want '/system/etc/b B/system/etc/b;'
        ul_end "nm module unload: links to files beside the partitions, of another module and outside of all modules go"
        # a link that leads nowhere has no rule: the one at its path is of another module
        ul_new; ul_files A/system/etc/a B/system/etc/x B/system/etc/y; ln -s missing "$um/A/system/etc/x"; ln -s "$ul/store/missing" "$um/A/system/etc/y"; ul_load A B
        ul_nm module unload "$um/A"; ul_want '/system/etc/x B/system/etc/x;/system/etc/y B/system/etc/y;'
        ul_end "nm module unload: a file that another module has at the path of a dead link stays"

        # the folder at a path of this module is the other one's: the driver lists the files below it by their real folder
        ul_new; ul_files B/files/dir/f B/files/dir/sub/g B/files/rep/.replace B/files/rep/h B/files/x B/system/etc/b B/system/app/Own/f A/system/etc/a
        ln -s ../x "$um/B/files/dir/link"; mkdir -p "$um/A/system/app"; ln -s "$um/B/files/dir" "$um/A/system/app/L"; ln -s ../../../B/files/rep "$um/A/system/app/R"; ln -s ../../../B/files/dir "$um/A/system/app/Own"; ul_load A B
        sed -e "s|$um/A/system/app/[LO][wn]*/|$um/B/files/dir/|" -e "s|$um/A/system/app/R|$um/B/files/rep|" "$ul/state/rules" > "$ul/rules.new"; mv "$ul/rules.new" "$ul/state/rules"
        got=$(grep -c . "$ul/state/rules"); [ "$got" -eq 10 ] || ul_wrong="$ul_wrong [$got rules loaded, not 10]"
        ul_nm module unload "$um/A"; ul_want '/system/app/Own/f B/system/app/Own/f;/system/etc/b B/system/etc/b;'
        ul_end "nm module unload: the files below a link to a folder of another module go, that one's own file at such a path stays"

        # both have the path, one of them through a folder link into the other: the rule belongs to the one whose file it names
        ul_linked() {
            ul_new; ul_files A/system/etc/a B/files/dir/f B/files/rep/.replace B/files/rep/h B/system/app/Own/f B/system/app/R/.replace B/system/app/R/h
            mkdir -p "$um/A/system/app"; ln -s ../../../B/files/dir "$um/A/system/app/Own"; ln -s ../../../B/files/rep "$um/A/system/app/R"
        }
        ul_resolved() { sed -e "s|$um/A/system/app/Own/|$um/B/files/dir/|" -e "s|$um/A/system/app/R|$um/B/files/rep|" "$ul/state/rules" > "$ul/rules.new"; mv "$ul/rules.new" "$ul/state/rules"; }
        for drv in $ul_drivers; do
            ul_driver "$drv"; ul_linked; ul_load B A; ul_resolved
            # shellcheck disable=SC2086
            ul_nm $o module unload "$um/A"; ul_want ''
        done
        ul_end "nm module unload: files through a link to a folder of another module go, also where that one has files of its own"
        ul_new; ul_files A/system/etc/a B/files/rep/.replace B/files/rep/h B/system/app/R/own; mkdir -p "$um/A/system/app"; ln -s ../../../B/files/rep "$um/A/system/app/R"; ul_load B A; ul_resolved
        ul_nm module unload "$um/B"; ul_want '/system/app/R/h B/files/rep/h;/system/etc/a A/system/etc/a;8 0 0 0 0 /system/app/R B/files/rep;'
        ul_end "nm module unload: a folder that another module replaces through a link into this one stays replaced, also where this one has files in it"
        ul_own_files='/system/app/Own/f B/system/app/Own/f;/system/app/R/h B/system/app/R/h;8 0 0 0 0 /system/app/R B/system/app/R;'
        ul_linked; ul_load A; ul_resolved; ul_load B; ul_nm module unload "$um/A"; ul_want "$ul_own_files"
        at='a link to the very folder'; ul_linked; ln -sfn ../../../B/system/app/Own "$um/A/system/app/Own"; ln -sfn ../../../B/system/app/R "$um/A/system/app/R"; ul_load B; ul_nm module unload "$um/A"; ul_want "$ul_own_files"
        at='the file is a link'; ul_new; ul_files A/system/etc/a B/files/x B/files/dir/f; mkdir -p "$um/A/system/app" "$um/B/system/app/Own"; ln -s ../../../B/files/dir "$um/A/system/app/Own"; ln -s ../../../files/x "$um/B/system/app/Own/f"
        ul_load A B; ul_nm module unload "$um/A"; ul_want '/system/app/Own/f B/system/app/Own/f;'
        ul_end "nm module unload: the file that another module has at a path stays, also where this one links to a folder of that module"
        # the other one reaches the folder at this path as well, through a link of its own
        ul_new; ul_files A/system/etc/a B/files/dir/f; mkdir -p "$um/A/system/app" "$um/B/system/app"; ln -s ../../../B/files/dir "$um/A/system/app/Own"; ln -s ../../files/dir "$um/B/system/app/Own"; ul_load A B
        sed "s|$um/B/system/app/Own/|$um/B/files/dir/|" "$ul/state/rules" > "$ul/rules.new"; mv "$ul/rules.new" "$ul/state/rules"; ul_nm module unload "$um/A"; ul_want '/system/app/Own/f B/files/dir/f;'
        ul_end "nm module unload: a file that another module reaches through a link of its own stays"
        # after an update the rule names the old file: the new one in its place counts
        for how in deleted KernelSU; do
            at=$how; ul_linked; ul_load A; ul_resolved; ul_load B; mkdir -p "$ul/copy"; cp -R "$um/B" "$ul/copy/B"
            if [ "$how" = deleted ]; then ul_replaced B; else ul_stashed B 1700000000000000001; fi
            rm -rf "$um/B"; mv "$ul/copy/B" "$um/B"; ul_nm module unload "$um/A"
            [ "$how" = deleted ] && ul_want '/system/app/Own/f B/system/app/Own/f (deleted);/system/app/R/h B/system/app/R/h (deleted);8 0 0 0 0 /system/app/R B/system/app/R (deleted);' ||
                ul_want '/system/app/Own/f trash/B.1700000000000000001/system/app/Own/f;/system/app/R/h trash/B.1700000000000000001/system/app/R/h;8 0 0 0 0 /system/app/R trash/B.1700000000000000001/system/app/R;'
        done
        ul_end "nm module unload: the file of an updated module stays where this one links to a folder of it"

        # - a replaced folder in another one: the driver refuses to give the inner one back before the outer one (NM_FAKE_NESTED)
        ul_nested() {
            for drv in $ul_drivers; do for order in "" -r; do
                ul_driver "$drv"; at="$1, $at, list sorted $order"; LC_ALL=C sort -k 6 $order "$ul/all" > "$ul/state/rules"
                # shellcheck disable=SC2086
                ul_nm $o NM_FAKE_NESTED=1 module unload "$um/A"; ul_want '/system/app/D/E/b B/system/app/D/E/b;'
            done; done
        }
        ul_new; ul_files B/system/app/D/E/b A/system/app/D/.replace A/system/app/D/a A/system/app/D/E/.replace A/system/app/D/E/a A/system/app/D/E/F/.replace A/system/app/D/E/F/a; ul_load B A; cp "$ul/state/rules" "$ul/all"
        ul_nested "three deep"; i=0; while [ "$i" -lt 60 ]; do : > "$um/A/system/app/D/$long$i"; i=$((i + 1)); done; ul_load A; cp "$ul/state/rules" "$ul/all"; ul_nested "in two requests"
        ul_new; ul_files B/system/app/D/E/b A/system/app/D/E/.replace A/system/app/D/E/a; ul_load B A; : > "$um/A/system/app/D/.remove"; ul_load A; cp "$ul/state/rules" "$ul/all"; ul_nested "the outer one hidden"
        ul_end "nm module unload: replaced folders in one another go from the outer one to the inner one, whatever the order of the list"

        # - rules that the module's own scripts or the user added
        ul_own() {
            ul_new; ul_files A/system/etc/s A/files/own A/files/dir/f B/files/b B/system/etc/b; echo user > "$ul/store/u"; ul_load A B
            ul_must rule add --uid 10001 /system/etc/s "$um/A/files/own"; ul_must rule add --uid-range 10010-19999 /system/etc/s "$um/A/files/own"
            ul_must rule add --uid-range 20000-29999 --uid-excluded 20005-20006 /system/etc/t "$um/A/files/own"
            ul_must rule add --uid-range all --uid-excluded 10100 /system/etc/u "$um/A/files/own"; ul_must rule add /data/local/own "$um/A/files/own"
            ul_must rule add --opaque /system/app/O "$um/A/files/dir"; ul_must rule add /system/app/O/f "$um/A/files/dir/f"
            ul_must rule add --uid 10002 /system/etc/s "$um/B/files/b"; ul_must rule add --uid 10003 /system/etc/s "$ul/store/u"
            ul_must rule add --uid-range 20000-29999 /system/etc/v "$um/B/files/b"; ul_must rule add /system/etc/u "$ul/store/u"
        }
        ul_others='/system/etc/b B/system/etc/b;/system/etc/u store/u;0 10002 10002 0 0 /system/etc/s B/files/b;0 10003 10003 0 0 /system/etc/s store/u;0 20000 29999 0 0 /system/etc/v B/files/b;'
        for drv in $ul_drivers; do
            ul_driver "$drv"; ul_own
            # shellcheck disable=SC2086
            ul_nm $o module unload "$um/A"; ul_want "$ul_others"
        done
        ul_end "nm module unload: the rules that a script of the module added for its files go with their uids, those of others at the same paths stay"
        ul_own; ul_replaced A; ul_files A/system/etc/s A/files/own; ul_nm module unload "$um/A"; ul_want "$ul_others"
        at=KernelSU; ul_own; ul_stashed A 1700000000000000001; ul_files A/system/etc/s A/files/own; ul_nm module unload "$um/A"; ul_want "$ul_others"
        ul_end "nm module unload: the rules of a module's script go after a hot install too"
        ul_new; ul_files A/system/etc/x A/system/etc/a; echo user > "$ul/store/u"; ul_load A
        ul_must rule add /system/etc/x "$ul/store/u"; ul_must rule add /system/etc/mine "$ul/store/u"; ul_must rule add --uid 10001 /system/etc/a "$ul/store/u"; ul_must rule add --whiteout /system/etc/hidden
        ul_nm module unload "$um/A"; ul_want '/system/etc/mine store/u;0 10001 10001 0 0 /system/etc/a store/u;4 0 0 0 0 /system/etc/hidden -;'
        ul_end "nm module unload: a rule of the user stays, but not one for all uids at a path that the module has"
        # a path can have a rule for all uids and others for some: each is looked at by itself
        ul_new; ul_files A/system/etc/x/.remove A/system/app/Z/.replace B/files/b; ul_load A
        ul_must rule add --uid 10001 /system/etc/x "$um/B/files/b"; ul_must rule add --uid-range 10010-19999 /system/app/Z "$um/B/files/b"
        ul_nm module unload "$um/A"; ul_want '0 10001 10001 0 0 /system/etc/x B/files/b;0 10010 19999 0 0 /system/app/Z B/files/b;'
        ul_end "nm module unload: what the module hides is back, also where another module has a rule for some uids"
        ul_new; ul_files A/system/etc/x A/files/f; echo user > "$ul/store/u"; ul_load A
        ul_must rule add --uid 10001 /system/etc/x "$um/A/files/f"; ul_must rule add /system/etc/x "$ul/store/u"
        ul_nm module unload "$um/A"; ul_want ''
        ul_end "nm module unload: at a path that the module has, the rule of its script for one uid and the user's for all uids go"

        # - which folder is meant: "$MODULES/$ID" with an empty ID, the folder of an app's data, the root
        for p in "$um/" "$um" "$um//" "$ul" "$ul/"; do
            at=$p; ul_new; ul_files A/system/etc/x B/system/etc/y; ul_load A B; ul_must rule add --uid 10001 /system/etc/z "$um/A/system/etc/x"
            ul_nm module unload "$p"; ul_want '/system/etc/x A/system/etc/x;/system/etc/y B/system/etc/y;0 10001 10001 0 0 /system/etc/z A/system/etc/x;' any
        done
        ul_end "nm module unload: the folder of all modules or one above it takes nothing from any module"
        # below the root the walk finds the files that the rules inject at their own paths. $ul/root stands for such a partition
        ul_new; ul_files A/files/x B/files/y; : > "$ur/x"; : > "$ur/y"; ul_must rule add "$ur/x" "$um/A/files/x" "$ur/y" "$um/B/files/y" "$ur/z" "$um/B/files/y"; ul_left > "$ul/before"
        ul_nm module unload / "--targets=${ur#/}"; ul_want "$(cat "$ul/before")" any
        ul_end "nm module unload: the root as the module's folder takes nothing from any module"
        ul_new; ul_files A/system/etc/x A/files/f B/system/etc/x; ul_load A; ul_must rule add --uid 10001 /system/etc/z "$um/A/files/f"; ul_load B; ul_replaced A; ul_left > "$ul/before"
        ul_nm module unload "$um/A"; ul_want "$(cat "$ul/before")" 1; grep -qx 'nm: module unload: errno 2' "$W/nm.stderr" || ul_wrong="$ul_wrong [$(cat "$W/nm.stderr")]"
        ul_end "nm module unload: a module folder that is gone is an error, no rule changes"

        # - names: AA beside A, A.1 beside A, blanks, a name that ends as the driver ends a deleted one
        ul_new; ul_files A/system/etc/a A/system/etc/x AA/system/etc/aa AA/system/etc/old A.1/system/etc/a1 A.1/system/etc/x; ul_load A AA A.1
        rm "$um/A/system/etc/a" "$um/AA/system/etc/old"; ul_gone; ul_nm module unload "$um/A"
        ul_want '/system/etc/a1 A.1/system/etc/a1;/system/etc/aa AA/system/etc/aa;/system/etc/old AA/system/etc/old (deleted);/system/etc/x A.1/system/etc/x;'
        ul_end "nm module unload: a module whose name begins with this one's keeps its rules"
        ul_new; ul_files A/system/etc/old AA/system/etc/aa A.1/system/etc/a1; ul_load A AA A.1
        for f in A AA A.1; do ul_stashed "$f" 1700000000000000001; ul_files "$f/system/etc/new"; done; ul_nm module unload "$um/A"
        ul_want '/system/etc/a1 trash/A.1.1700000000000000001/system/etc/a1;/system/etc/aa trash/AA.1700000000000000001/system/etc/aa;'
        ul_nm module unload "$um/A.1"; ul_want '/system/etc/aa trash/AA.1700000000000000001/system/etc/aa;'
        ul_end "nm module unload: after hot installs of modules with similar names only this one's old files go"
        ul_new; ul_files 'A/system/etc/a b' 'A/system/etc/a' 'A/system/etc/c d (deleted)' 'A/system/e f/g' 'A/system/etc/k (deleted)' 'B/system/etc/b c'; ul_load A B
        rm "$um/A/system/etc/a b" "$um/A/system/etc/c d (deleted)"; ul_gone; ul_nm module unload "$um/A"; ul_want '/system/etc/b c B/system/etc/b c;'
        ul_end 'nm module unload: files with blanks and with " (deleted)" in their names go, deleted or not'
        ul_new; mkdir -p "$ul/store/L/system/etc" "$ul/store/L/files"; for f in system/etc/x system/etc/old files/f; do echo "$f" > "$ul/store/L/$f"; done; ln -s ../store/L "$um/L"; ul_files B/system/etc/b B/system/etc/x
        ul_load L; ul_must rule add --uid 10001 /system/etc/y "$ul/store/L/files/f"; ul_load B; rm "$ul/store/L/system/etc/old"; ul_gone
        ul_nm module unload "$um/L"; ul_want '/system/etc/b B/system/etc/b;/system/etc/x B/system/etc/x;'
        ul_end "nm module unload: a module whose folder is a link loses its rules, and no other one"

        # - --targets and --all
        ul_new; ul_files A/system/etc/x A/system/etc/old A/vendor/etc/y A/vendor/etc/old A/files/f; ul_load A
        ul_must rule add --uid 10001 /vendor/etc/s "$um/A/files/f"; ul_must rule add --uid 10001 /system/etc/s "$um/A/files/f"; ul_must rule add /vendor2/s "$um/A/files/f"; ul_must rule add /data/vendor/s "$um/A/files/f"
        rm "$um/A/system/etc/old" "$um/A/vendor/etc/old"; ul_gone; ul_nm module unload "$um/A" --targets=vendor
        ul_want '/data/vendor/s A/files/f;/system/etc/old A/system/etc/old (deleted);/system/etc/x A/system/etc/x;/vendor2/s A/files/f;0 10001 10001 0 0 /system/etc/s A/files/f;'
        ul_nm module unload "$um/A" "--targets= vendor  system "; ul_want '/data/vendor/s A/files/f;/vendor2/s A/files/f;'
        ul_nm module unload "$um/A"; ul_want ''
        ul_end "nm module unload --targets: the rules in these partitions go, all of them, those elsewhere stay until an unload without it"
        ul_new; ul_files A/system/etc/x A/system/vendor/etc/y A/vendor/etc/z; ul_load A; ul_nm module unload "$um/A" --targets=system; ul_want '/vendor/etc/z A/vendor/etc/z;'
        ul_nm module unload "$um/A" --targets=vendor; ul_want ''
        ul_end "nm module unload --targets: a partition takes the files with it that the module keeps for another one in its folder"
        ul_new; ul_files A/system/etc/x A/system/etc/old B/system/etc/b C/system/etc/x C/system/etc/old; ul_load A B C; ul_must rule add --uid 10001 /system/etc/s "$um/B/system/etc/b"; : > "$um/C/disable"
        rm "$um/A/system/etc/old" "$um/C/system/etc/old"; ul_gone; ul_nm module unload --all; ul_want '/system/etc/old C/system/etc/old (deleted);/system/etc/x C/system/etc/x;'
        ul_end "nm module unload --all: every rule of the enabled modules goes, a disabled one keeps its files at the same paths"
        ul_new; ul_files A/system/etc/x A/system/etc/a B/system/etc/x B/system/etc/b C/system/etc/c; ul_load A B C; ul_nm module unload --all --only=A,C; ul_want '/system/etc/b B/system/etc/b;/system/etc/x B/system/etc/x;'
        ul_end "nm module unload --all --only: a module that is not named keeps its file at the same path"
        ul_new; ul_files A/system/etc/x A/system/etc/a B/system/etc/x B/vendor/b; ul_load B A; ul_nm module unload --all; ul_want ''; [ ! -s "$W/nm.stderr" ] || ul_wrong="$ul_wrong [$(cat "$W/nm.stderr")]"
        [ "$(grep '^path=' "$W/drv.log" | LC_ALL=C sort -u | wc -l)" -eq 3 ] && [ "$(grep -c '^path=' "$W/drv.log")" -le 4 ] || ul_wrong="$ul_wrong [$(grep '^path=' "$W/drv.log" | tr '\n' ' ')]"
        ul_end "nm module unload --all: modules with the same path are unloaded, each once and without a message"

        # - what goes as ever: every kind of rule a load sends, the requests of a load, a lost driver, one that refuses
        ul_new; ul_files A/system/etc/f A/system/etc/gone/.remove A/system/etc/under/.remove A/system/etc/under/f A/system/app/Y/.replace A/system/app/Y/a A/system/app/Z/.replace B/system/etc/b; ul_load B; ul_left > "$ul/before"
        ul_load A; got=$(grep -c . "$ul/state/rules"); [ "$got" -eq 7 ] || ul_wrong="$ul_wrong [$got rules loaded, not 7]"
        ul_nm module unload "$um/A"; ul_want "$(cat "$ul/before")"; [ "$(cat "$W/nm.stderr")" = nm_unload_status=0 ] || ul_wrong="$ul_wrong [$(cat "$W/nm.stderr")]"
        ul_end "nm module unload: files, .remove and .replace go, the status line is all it says"
        t="nm module unload: a whiteout device goes"; ul_new; ul_files A/system/etc/f
        if mknod "$um/A/system/etc/dev" c 0 0 2>/dev/null; then
            ul_load A; grep -q '^4 .*/dev -$' "$ul/state/rules" || ul_wrong="$ul_wrong [not loaded]"; ul_nm module unload "$um/A"; ul_want ''; ul_end "$t"
        else skp "$t (mknod of a 0/0 device refused)"; fi
        t="nm module unload: a folder with trusted.overlay.opaque goes"; ul_new; ul_files A/system/app/Q/f; mkdir -p "$um/A/system/app/E"
        if have python3 && python3 -I -c 'import os,sys
for d in sys.argv[1:]: os.setxattr(d, "trusted.overlay.opaque", b"y")' "$um/A/system/app/Q" "$um/A/system/app/E" 2>/dev/null; then
            ul_load A; got=$(grep -c . "$ul/state/rules"); [ "$got" -eq 3 ] || ul_wrong="$ul_wrong [$got rules loaded, not 3]"; ul_nm module unload "$um/A"; ul_want ''; ul_end "$t"
        else skp "$t (needs CAP_SYS_ADMIN and python3)"; fi
        ul_new; ul_files A/system/etc/a; ul_nm module load "$um/A"; got=$(sed -n 's/^cmd=\([0-9]*\) .*/\1/p' "$W/drv.log" | tr '\n' ' ')
        [ "$got" = '2 1 ' ] && [ "$(cat "$W/nm.stderr")" = nm_load_status=0 ] || ul_wrong="$ul_wrong [requests $got, $(cat "$W/nm.stderr")]"
        ul_end "nm module load: sends its rules and the question for multipage requests, nothing else"
        ul_new; mkdir -p "$um/A/system/etc" "$um/A/vendor"; long=$(printf '%060d' 0); i=0; while [ "$i" -lt 150 ]; do : > "$um/A/system/etc/$long$i"; : > "$um/A/vendor/$long$i"; i=$((i + 1)); done
        ul_load A; ul_nm module unload "$um/A"; at='300 files'; ul_count; got=$(grep -c '^cmd=3 ' "$W/drv.log"); [ "$got" -le 6 ] && [ "$(grep -c '^path=' "$W/drv.log")" -eq 300 ] || ul_wrong="$ul_wrong [$got delete requests, $(grep -c '^path=' "$W/drv.log") paths]"
        ul_end "nm module unload: 300 files go in a few requests, each path once"
        # a delete of these paths takes 18 + 95 bytes: 36 of them fill the 4068 bytes of a one-page request to the last one
        for n in 35 36 37; do
            for drv in current older; do
                ul_driver "$drv"; at="$n files, $at"; ul_new; ul_files B/system/etc/b; mkdir -p "$um/A/system/etc"; i=0; while [ "$i" -lt "$n" ]; do : > "$um/A/system/etc/$(printf '%083d' "$i")"; i=$((i + 1)); done; ul_load B A
                got=$(grep -c . "$ul/state/rules"); [ "$got" -eq $((n + 1)) ] || ul_wrong="$ul_wrong [$at: $got rules loaded]"
                ul_nm $o NM_FAKE_PAGE=37 module unload "$um/A"; ul_want '/system/etc/b B/system/etc/b;'
            done
        done
        ul_end "nm module unload: paths that just fit into one request, fill it, or need one more go"
        ul_new; mkdir -p "$um/A/system/etc" "$um/A/vendor"; i=0; while [ "$i" -lt 150 ]; do : > "$um/A/system/etc/$long$i"; : > "$um/A/vendor/$long$i"; i=$((i + 1)); done
        # the driver goes away after request n. Whatever nm had sent by then: status 0 means that no rule is left
        ul_load A; cp "$ul/state/rules" "$ul/all"
        for drv in current older; do
            for n in 1 2 3 4 5 6 8 12; do
                ul_driver "$drv"; at="$at, lost after $n"; cp "$ul/all" "$ul/state/rules"; ul_nm $o "NM_FAKE_GONE_AFTER=$n" module unload "$um/A"; got=$(grep -c . "$ul/state/rules")
                if [ "$rc" -eq 0 ]; then [ "$got" -eq 0 ] && grep -qx nm_unload_status=0 "$W/nm.stderr" && [ "$n" -gt 1 ]
                else [ "$rc" -eq 1 ] && grep -qx nm_unload_status=1 "$W/nm.stderr" && [ "$(grep -c '^nm: no NoMount driver answered: errno 19$' "$W/nm.stderr")" -eq 1 ]; fi || ul_wrong="$ul_wrong [$at: rc=$rc, $got left, $(tr '\n' ' ' < "$W/nm.stderr")]"
                ul_nm $o module unload "$um/A"; ul_count
            done
        done
        ul_end "nm module unload: a driver that stops answering half way is an error, the next unload removes the rest"
        # one rule in the first of several one-page requests is refused, the driver takes the rest and every later request
        ul_new; ul_files A/system/etc/refused; mkdir -p "$um/A/vendor"; i=0; while [ "$i" -lt 80 ]; do : > "$um/A/vendor/$long$i"; i=$((i + 1)); done; ul_load A
        ul_nm NM_FAKE_ONE_PAGE=1 NM_FAKE_DEL_FAIL=/system/etc/refused:12 module unload "$um/A"; ul_want '/system/etc/refused A/system/etc/refused;' 1
        grep -qx 'nm: module unload: errno 12' "$W/nm.stderr" || ul_wrong="$ul_wrong [$(tr '\n' ' ' < "$W/nm.stderr")]"
        ul_nm module unload "$um/A"; ul_want ''
        ul_end "nm module unload: a rule that the driver refuses to delete is an error, also when the requests behind it succeed"
        ul_new; ul_files A/system/etc/a; ul_load A; ul_nm NM_FAKE_ABSENT=1 module unload "$um/A"; ul_want '/system/etc/a A/system/etc/a;' 1
        [ "$(cat "$W/nm.stderr")" = 'nm: no NoMount driver answered: errno 19
nm: module unload: errno 19
nm_unload_status=1' ] || ul_wrong="$ul_wrong [$(cat "$W/nm.stderr")]"
        ul_nm NM_FAKE_DEL_ERRNO=12 module unload "$um/A"; ul_want '/system/etc/a A/system/etc/a;' 1; grep -qx 'nm: module unload: errno 12' "$W/nm.stderr" || ul_wrong="$ul_wrong [$(cat "$W/nm.stderr")]"
        ul_nm NM_FAKE_ABSENT=1 module unload --all; [ "$rc" -eq 1 ] && grep -qxF "nm: $um/A: errno 19" "$W/nm.stderr" || ul_wrong="$ul_wrong [--all: rc=$rc $(cat "$W/nm.stderr")]"
        ul_nm module unload "$um/A"; ul_want ''
        ul_end "nm module unload: no driver and a driver that refuses the delete are errors with their number, the rules can go later"
    else bad "nm.c build for the unload rows"; cat "$W/cc.out"
    fi

    # --- nm: a module that links to a folder outside of it. An app that can write there makes what it wants in it: folders with
    # links to each other (every level doubles the walk), paths longer than nm can hold, folders it cannot read. The walks of load,
    # unload and list end in seconds, everything that lies in the module itself is handled, and what a load left out is named on
    # stderr, with nm_load_status=1. How much of such a folder is injected is left open. An ordinary folder is loaded whole.
    # Links are followed by the kernel of this host as on a device: at most 40 in one path (fs/namei.c, MAXSYMLINKS), so a path
    # here has less, and the driver would take every rule. The device has the partitions system and vendor (NM_FAKE_DIRS)
    fl="$W/foreign"; mkdir -p "$fl/modules" "$fl/app" "$fl/run"; fl=$(cd -P "$fl" && pwd); fm="$fl/modules"
    # shellcheck disable=SC2086
    if "$CC" -std=gnu11 -w $init -Dsyscall=nm_test_syscall -Dmain=nm_main "-DNM_MODULES_DIR=\"$fm\"" -Dreaddir=nm_test_readdir \
            '-Dstat(p,s)=nm_test_stat(p,s)' -c "$R/userspace/src/nm.c" -o "$fl/nm.o" 2>"$W/cc.out" &&
       "$CC" -std=gnu11 -w "$R/tests/nm_fake_driver.c" "$fl/nm.o" -o "$fl/nm" 2>>"$W/cc.out"; then
        fl_to=; have timeout && fl_to="timeout 8"
        # fl_case <name>: a row with its own folder for what nm says; several rows run at the same time
        fl_case() { fx="$fl/run/$1"; rm -rf "${fx:?}"; mkdir -p "$fx"; fl_wrong=; at=; fl_keep=2000; fl_by=; }
        # fl_nm [NM_FAKE_X=<value> ...] <nm arguments>: $fx/log, out, err. A walk without an end does not fill the disk: of the
        # rules below the linked folder $ft the first $fl_keep lines are kept, of the messages on loops the first 200. $fl_by: another command in its place
        fl_nm() {
            { { ( export NM_FAKE_LOG=/proc/self/fd/3 "NM_FAKE_DIRS=/system /vendor"
                  while case ${1:-} in NM_FAKE_*=*) : ;; *) false ;; esac; do export "$1"; shift; done
                  # shellcheck disable=SC2086
                  $fl_to ${fl_by:-"$fl/nm"} "$@" 3>&1 > "$fx/out" 2>&4; echo $? > "$fx/rc" ) |
                LC_ALL=C awk -v "t= $ft/" -v "p=path=$ft/" -v "max=$fl_keep" '(index($0, t) || index($0, p) == 1) && n++ >= max { next } 1' > "$fx/log"; } 4>&1 |
                LC_ALL=C awk '/^nm: skipping symlink loop: / && n++ >= 200 { next } 1' > "$fx/err"; }
            rc=$(cat "$fx/rc")
        }
        fl_not() { fl_wrong="$fl_wrong [${at:+$at: }$*]"; }
        fl_says() { tail -n 3 "$fx/err" | cut -c 1-160 | tr '\n' ' '; }
        fl_end() { if [ -z "$fl_wrong" ]; then ok "$1"; else bad "$1:$(printf '%s' "$fl_wrong" | cut -c 1-900)"; fi; fl_wrong=; at=; }
        # fl_mod <name>: a module $m with one of each kind of its own, and the link $ft to the folder $app of an app
        fl_mod() {
            m="$fm/$1"; app="$fl/app/$1"; ft=/system/etc/theme; rm -rf "${m:?}" "${app:?}"
            mkdir -p "$m/system/etc/sub/deep" "$m/system/etc/rm" "$m/system/etc/rep" "$m/vendor/lib" "$app"
            printf 'name=%s\n' "$1" > "$m/module.prop"; : > "$app/top.conf"; ln -s "$app" "$m$ft"; ln -s a.conf "$m/system/etc/link.conf"
            for f in system/etc/a.conf system/etc/sub/deep/b.conf system/etc/z.conf system/etc/rm/.remove system/etc/rep/.replace system/etc/rep/r.conf vendor/lib/v.conf; do : > "$m/$f"; done
        }
        # fl_plain <name>: a module that has only what follows
        fl_plain() { fl_mod "$1"; rm -rf "${m:?}/system" "${m:?}/vendor" "${app:?}/top.conf"; mkdir -p "$m/system/etc" "$m/vendor"; fl_keep=1000000; }
        # fl_small <name>: a module with one file and no link
        fl_small() { mkdir -p "$fm/$1/vendor/lib"; printf 'name=%s\n' "$1" > "$fm/$1/module.prop"; : > "$fm/$1/vendor/lib/$1.conf"; }
        # fl_own: the rules of the module $m without those below $ft, "<flags> <path> <real path>"
        fl_own() {
            for f in system/etc/a.conf system/etc/link.conf system/etc/rep/r.conf system/etc/sub/deep/b.conf system/etc/z.conf vendor/lib/v.conf; do
                case /$f in "$ft"/*) ;; *) echo "0 /$f $m/$f" ;; esac; done
            echo "4 /system/etc/rm -"; echo "8 /system/etc/rep $m/system/etc/rep"
        }
        fl_rules() { sed -n -e 's/^rule flags=\([0-9]*\) \(.*\) -> *$/\1 \2 -/p' -e 's/^rule flags=\([0-9]*\) \(.*\) -> \(\/.*\)$/\1 \2 \3/p' "$fx/log"; }
        # fl_sent <file with rules>: these and nothing else beside the linked folder, each at least once
        fl_sent() {
            LC_ALL=C sort -u "$1" > "$fx/want"; fl_rules | LC_ALL=C awk -v "t=$ft/" 'index($2, t) != 1' | LC_ALL=C sort -u > "$fx/got"
            cmp -s "$fx/want" "$fx/got" || fl_not "$(grep -cxF -f "$fx/want" "$fx/got") of $(grep -c . "$fx/want") rules of the module itself are sent, $(grep -vcxF -f "$fx/want" "$fx/got") others"
        }
        # something was left out: it is named, by its path in the module or by its real one. A loop is no such thing
        fl_named() { grep -v '^nm: skipping symlink loop: ' "$fx/err" | grep -qF -e "$ft" -e "$app" || fl_not "nothing says what was left out: $(fl_says)"; }
        fl_ended() { [ "$rc" != 124 ] || { fl_not "nm $1 still runs after 8 s"; false; }; }
        # fl_partly <rules of the module>: how a load ends that left something out
        fl_partly() {
            fl_ended "module load" || return 0
            [ "$rc" = 1 ] && [ "$(tail -n 1 "$fx/err")" = nm_load_status=1 ] || fl_not "rc=$rc $(fl_says)"
            fl_sent "$1"; fl_named
        }
        fl_whole() { [ "$rc" = 0 ] && [ "$(cat "$fx/err")" = nm_load_status=0 ] || fl_not "rc=$rc $(fl_says)"; }
        # 31 folders, 30 of them with two links to the next one, a file in the last: 2^30 ways lead to it
        fl_farm() {
            k=0; while [ "$k" -lt 30 ]; do mkdir "$app/$k"; ln -s "../$((k + 1))" "$app/$k/a"; ln -s "../$((k + 1))" "$app/$k/b"; k=$((k + 1)); done
            mkdir "$app/30"; : > "$app/30/last.conf"
        }
        # 12 folders, each with a link to every other one: no way through them is long
        fl_net() { for k in a b c d e f g h i j k l; do mkdir "$app/$k"; : > "$app/$k/file"; for f in a b c d e f g h i j k l; do [ "$k" = "$f" ] || ln -s "../$f" "$app/$k/$f"; done; done; }
        # folders in folders, longer than a path can be, and a file at the end
        fl_tall() { n=$(printf '%0200d' 0); n="$n/$n/$n/$n/$n/$n/$n/$n/$n"; ( cd -P "$app" && mkdir -p "$n" && cd -P "./$n" && mkdir -p "$n" && cd -P "./$n" && mkdir -p "$n" && : > "$n/last.conf" ) 2> /dev/null || fl_not "the deep folder could not be made"; }

        # - the walks that did not end, all at the same time: a row writes what is wrong into its folder
        fl_rows=
        # fl_row <name> <row>: its body is the function fl_do_<name>
        fl_row() {
            fl_rows="$fl_rows $1"; mkdir -p "$fl/rows"; echo "$2" > "$fl/rows/$1"
            ( fl_case "$1"; "fl_do_$1"; printf '%s' "$fl_wrong" > "$fl/rows/$1.wrong" ) &
        }
        fl_do_farm() { fl_mod farm; fl_farm; fl_nm module load "$m"; fl_own > "$fx/own"; fl_partly "$fx/own"; }
        fl_do_older() { # the link late leads to a file that is there once the driver took a request: a later walk finds it
            fl_mod older; fl_farm; ln -s missing "$app/0/dead"; ln -s "$fx/tgt" "$m/vendor/lib/late.conf"
            fl_nm NM_FAKE_ONE_PAGE=1 "NM_FAKE_TOUCH=$fx/tgt" module load "$m"; { fl_own; echo "0 /vendor/lib/late.conf $m/vendor/lib/late.conf"; } > "$fx/own"; fl_partly "$fx/own"
        }
        fl_do_types() { fl_mod types; fl_farm; fl_nm NM_FAKE_NO_TYPES=1 module load "$m"; fl_own > "$fx/own"; fl_partly "$fx/own"; }
        fl_do_net() { fl_mod net; fl_net; fl_nm module load "$m"; fl_own > "$fx/own"; fl_partly "$fx/own"; }
        fl_do_part() { fl_mod part; fl_farm; rm -rf "${m:?}$ft" "${m:?}/vendor"; ft=/vendor; ln -s "$app" "$m/vendor"; fl_nm module load "$m"; fl_own > "$fx/own"; fl_partly "$fx/own"; }
        fl_do_all() {
            fl_small all3; echo "0 /vendor/lib/all3.conf $fm/all3/vendor/lib/all3.conf" > "$fx/own"; fl_mod all2; fl_tall; fl_own >> "$fx/own"; fl_mod all1; fl_farm; fl_own >> "$fx/own"
            fl_nm module load --all --only=all1,all2,all3; fl_ended "module load --all" || return 0
            [ "$rc" = 1 ] || fl_not "rc=$rc $(fl_says)"; fl_sent "$fx/own"
            for at in all1 all2; do app="$fl/app/$at"; ft="$fm/$at/system/etc/theme"; fl_named; done
        }
        # what the driver lists for an unload or a list: the rules of the module itself and the one of the file beside the farm
        fl_listed() { { fl_own; echo "0 $ft/top.conf $app/top.conf"; } | sed 's/ / 0 0 0 0 /' > "$fx/rules"; }
        fl_deleted() {
            while read -r f f f f f v f; do [ "$v" = "$ft/top.conf" ] || grep -qxF "path=$v" "$fx/log" || fl_not "the rule of $v is not deleted"; done < "$fx/rules"
            grep -qxF "path=$ft/top.conf" "$fx/log" || { [ "$rc" = 1 ] || fl_not "a rule stays, rc=$rc"; fl_named; }
        }
        fl_do_unload() {
            fl_mod unload; fl_farm; fl_listed; fl_keep=400000; fl_nm "NM_FAKE_RULE_FILE=$fx/rules" NM_FAKE_PAGE=1000 module unload "$m"; fl_ended "module unload" || return 0
            [ "$rc" -le 1 ] && [ "$(tail -n 1 "$fx/err")" = "nm_unload_status=$rc" ] || fl_not "rc=$rc $(fl_says)"; fl_deleted
        }
        fl_do_unall() {
            fl_small un2; fl_mod un1; fl_farm; fl_listed; echo "0 0 0 0 0 /vendor/lib/un2.conf $fm/un2/vendor/lib/un2.conf" >> "$fx/rules"
            fl_keep=400000; fl_nm "NM_FAKE_RULE_FILE=$fx/rules" NM_FAKE_PAGE=1000 module unload --all --only=un1,un2; fl_ended "module unload --all" || return 0
            [ "$rc" -le 1 ] || fl_not "rc=$rc $(fl_says)"; fl_deleted
        }
        fl_do_round() { # the driver lists a file by its real path
            fl_mod round; fl_farm; fl_keep=400000; fl_nm module load "$m"; fl_ended "module load" || return 0
            fl_rules | LC_ALL=C awk -v "t=$ft/" -v "app=$app" 'index($2, t) == 1 { $3 = app ($2 ~ /last/ ? "/30/last.conf" : "/top.conf") } { print $1, "0 0 0 0", $2, $3 }' | LC_ALL=C sort -u > "$fx/rules"
            n=$(grep -c . "$fx/rules"); fl_nm "NM_FAKE_RULE_FILE=$fx/rules" NM_FAKE_PAGE=1000000 module unload "$m"; fl_ended "module unload of $n rules" || return 0
            sed -n 's/^path=//p' "$fx/log" > "$fx/gone"; k=$(LC_ALL=C awk 'NR == FNR { gone[$0]; next } !($6 in gone)' "$fx/gone" "$fx/rules" | grep -c .)
            [ "$k" -eq 0 ] && [ "$n" -ge 8 ] || fl_not "$k of $n rules are left"
        }
        fl_do_list() { # the list walks the modules for a rule whose file lies outside of all of them, here the one of top.conf
            fl_small list2; fl_mod list1; fl_farm; fl_listed; echo "0 0 0 0 0 /vendor/lib/list2.conf $fm/list2/vendor/lib/list2.conf" >> "$fx/rules"
            fl_nm "NM_FAKE_RULE_FILE=$fx/rules" NM_FAKE_PAGE=1000 module list --only=list1,list2; fl_ended "module list" || return 0
            case $(LC_ALL=C sort "$fx/out" | tr '\n' ';') in 'list1: list1, files: '[89]';list2: list2, files: 1;') ;; *) fl_not "rc=$rc $(cat "$fx/out") $(fl_says)" ;; esac
        }
        fl_do_boot() { # metamount.sh as it is, with the nm of this section
            fl_small boot2; fl_mod boot1; fl_farm; mkdir -p "$fx/me/bin" "$fx/mods"; mv "$m" "$fm/boot2" "$fx/mods/"; m="$fx/mods/boot1"; cp "$R"/module/*.sh "$R/module/module.prop" "$fx/me/"
            sed -i "s|> /dev/kmsg|>> \"$fx/kmsg\"|" "$fx/me/common.sh"; printf '#!/bin/sh\nexec "%s" "$@"\n' "$fl/nm" > "$fx/me/bin/nm"; chmod 755 "$fx/me/bin/nm"
            export "NOMOUNT_DATA=$fx/data" "NOMOUNT_MODULES_DIR=$fx/mods"; fl_by="sh $fx/me/metamount.sh"; fl_nm
            fl_ended "module load at boot (metamount.sh)" || return 0
            { fl_own; echo "0 /vendor/lib/boot2.conf $fx/mods/boot2/vendor/lib/boot2.conf"; } > "$fx/own"; fl_sent "$fx/own"; fl_named
            [ "$rc" = 1 ] && grep -q 'failed loading module boot1$' "$fx/kmsg" && ! grep -q 'failed loading module boot2' "$fx/kmsg" || fl_not "rc=$rc $(tail -n 3 "$fx/kmsg")"
        }
        fl_t="a linked folder with links from folder to folder"
        if [ -n "$fl_to" ]; then
            fl_row farm "nm module load: $fl_t: the load ends, the module's own files are injected, what is left out is named, nm_load_status=1"
            fl_row older "nm module load (older driver): $fl_t and a dead link: the same, and a link of the module that comes to life later is injected"
            fl_row types "nm module load (filesystem without entry types): $fl_t: the load ends, the module's own files are injected, nm_load_status=1"
            fl_row net "nm module load: a linked folder with 12 folders that all link to each other: the load ends, the module's own files are injected, nm_load_status=1"
            fl_row part "nm module load: a partition of the module is the link to such a folder: the load ends, the other partition is injected, nm_load_status=1"
            fl_row all "nm module load --all: $fl_t, and a too deep one in the next module: all modules are loaded, both are named, exit code 1"
            fl_row unload "nm module unload: $fl_t: the unload ends, the module's rules are deleted"
            fl_row unall "nm module unload --all: $fl_t: the run ends, the module behind it is unloaded too"
            fl_row round "nm module load, then unload: $fl_t: every rule that the load made is deleted, in seconds"
            fl_row list "nm module list: $fl_t: the list ends and has every module with its files"
            fl_row boot "metamount.sh + nm: $fl_t: the boot goes on, the modules are injected, the kernel log names the one that is not whole"
            wait
            for f in $fl_rows; do fl_wrong="[the row did not end]"; [ -e "$fl/rows/$f.wrong" ] && fl_wrong=$(cat "$fl/rows/$f.wrong"); fl_end "$(cat "$fl/rows/$f")"; done
        else skp "nm module load, unload and list: $fl_t (timeout missing)"; fi
        rm -rf "${fm:?}" "$fl/run" "$fl/app"; mkdir "$fm"

        # - what stopped the whole walk: one folder or link of the app that nm cannot follow
        for how in "" "older driver" "filesystem without entry types"; do
            case $how in older*) o=NM_FAKE_ONE_PAGE=1 ;; file*) o=NM_FAKE_NO_TYPES=1 ;; *) o= ;; esac
            fl_case tall; fl_mod tall; fl_tall
            # shellcheck disable=SC2086
            fl_nm $o module load "$m"; fl_own > "$fx/own"; fl_partly "$fx/own"
            fl_end "nm module load${how:+ ($how)}: folders in the linked folder that grow longer than a path can be: the module's own files are injected, the rest is named, nm_load_status=1"
        done
        # fl_open: nothing with a rule was left out, so a load that calls itself whole is right, too
        fl_open() { fl_own > "$fx/own"; if [ "$rc" = 0 ]; then fl_whole; fl_sent "$fx/own"; else fl_partly "$fx/own"; fi; }
        fl_case many; fl_mod many; n=$(printf '%01500d' 0 | sed 's|0|d/|g'); ( cd -P "$app" && mkdir -p "$n" ) 2> /dev/null || fl_not "the deep folder could not be made"
        rc=$(ulimit -n 1024; fl_nm module load "$m"; echo "$rc"); fl_open; fl_end "nm module load: more folders in each other than nm can have open: the module's own files are injected"
        fl_case text; fl_mod text; ln -s "$(printf '%0256d' 0)" "$app/long"; fl_nm module load "$m"; fl_open
        fl_end "nm module load: a link in the linked folder to a name of 256 bytes: the module's own files are injected"
        t="nm module load: a folder in the linked folder that nm may not read: the module's own files are injected, it is named, nm_load_status=1"
        if [ "$(id -u)" != 0 ]; then
            fl_case shut; fl_mod shut; mkdir "$app/shut"; : > "$app/shut/f"; chmod 0 "$app/shut"; fl_nm module load "$m"; chmod 700 "$app/shut"; fl_own > "$fx/own"; fl_partly "$fx/own"; fl_end "$t"
        else skp "$t (root reads every folder)"; fi
        # a link of the module comes to life with the first walk, although that one left something out ($fx/root: NM_FAKE_ROOT)
        fl_case late; fl_mod late; fl_tall; mkdir "$fx/root"; echo x > "$m/vendor/lib/lib.so.1.2"; ln -s "$fx/root/vendor/lib/lib.so.1.2" "$m/vendor/lib/lib.so.1"; ln -s "$fx/root/vendor/lib/lib.so.1" "$m/vendor/lib/lib.so"
        fl_nm "NM_FAKE_ROOT=$fx/root" module load "$m"; { fl_own; for f in lib.so lib.so.1 lib.so.1.2; do echo "0 /vendor/lib/$f $m/vendor/lib/$f"; done; } > "$fx/own"; fl_partly "$fx/own"
        fl_end "nm module load: a chain of links in the module is injected although a linked folder is too deep"
        fl_case refused; fl_mod refused; fl_tall; fl_nm NM_FAKE_ADD_FAIL=/system/etc/z.conf:22 module load "$m"; fl_own > "$fx/own"; fl_partly "$fx/own"
        grep -q 'errno 22$' "$fx/err" || fl_not "the refused rule is not reported: $(fl_says)"
        fl_end "nm module load: a linked folder is too deep and the driver refuses a rule of the module: its errno is on stderr, the other rules are sent"

        # - the limit of a path: nm holds 4095 bytes. fl_long <folder> <length>: a file below that folder with a path so long, $fl_path
        fl_long() {
            n=$(($2 - ${#1} - 1)); r=; while [ "$n" -gt 201 ]; do r="$r$(printf '%0150d' 0)/"; n=$((n - 151)); done
            r="$r$(printf "%0${n}d" 7)"; fl_path="$1/$r"; ( cd -P "$1" && mkdir -p "./${r%/*}" && : > "./$r" ) 2> /dev/null && [ "${#fl_path}" -eq "$2" ] || fl_not "the long path could not be made"
        }
        fl_has() { grep -qxF "rule flags=0 ${fl_path#"$m"} -> $fl_path" "$fx/log"; }
        # fl_bytes <own|linked> <length>: a module with one file of that length in the partition vendor. The files of system fill
        # the first request, which an nm that does not know its driver yet keeps to one page
        fl_bytes() {
            at="$1, $2 bytes"; fl_mod bytes; rm "$m$ft" "$app/top.conf"; ft=/vendor/theme; if [ "$1" = own ]; then mkdir "$m$ft"; else ln -s "$app" "$m$ft"; fi
            fl_own > "$fx/own"; i=10; while [ "$i" -lt 50 ]; do f=system/etc/$(printf '%0150d' "$i"); : > "$m/$f"; echo "0 /$f $m/$f"; i=$((i + 1)); done >> "$fx/own"
            fl_long "$m$ft" "$2"
        }
        fl_case bytes
        for f in "own 4094" "own 4095" "linked 4094" "linked 4095"; do
            # shellcheck disable=SC2086
            fl_bytes $f; fl_nm module load "$m"; fl_whole; fl_sent "$fx/own"; fl_has || fl_not "the long path is not sent"
        done
        fl_end "nm module load: a path of 4094 and of 4095 bytes is injected, in the module and in a linked folder"
        fl_case bytes; fl_bytes linked 4096; fl_nm module load "$m"; fl_partly "$fx/own"
        fl_end "nm module load: a path of 4096 bytes in a linked folder is left out and named, the module's files are injected, nm_load_status=1"
        fl_case bytes; fl_bytes own 4096; fl_nm module load "$m"
        [ "$rc" = 1 ] && [ "$(tail -n 1 "$fx/err")" = nm_load_status=1 ] && ! fl_has || fl_not "rc=$rc $(fl_says)"
        fl_end "nm module load: a path of 4096 bytes in the module itself is not sent, nm_load_status=1"
        # a rule for an older driver is one page at most: path and real path together
        fl_case bytes; fl_bytes own 3000; fl_nm NM_FAKE_ONE_PAGE=1 module load "$m"; fl_sent "$fx/own"
        [ "$rc" = 1 ] && [ "$(tail -n 1 "$fx/err")" = nm_load_status=1 ] && ! fl_has || fl_not "rc=$rc $(fl_says)"
        fl_end "nm module load (older driver): a file of the module whose rule does not fit into a page is not sent, the others are, nm_load_status=1"
        fl_case bytes; fl_bytes linked 3000; fl_nm NM_FAKE_ONE_PAGE=1 module load "$m"; fl_partly "$fx/own"
        fl_end "nm module load (older driver): a file of a linked folder whose rule does not fit into a page is left out and named, nm_load_status=1"

        # - what is loaded whole. fl_find: what find sees through the links of the module, in the order of the folders, as rules
        fl_find() {
            ( cd "$m" && LC_ALL=C find -L system vendor 2> /dev/null | while read -r v; do
                case $v in */.replace) continue ;; esac
                if [ -f "$v" ]; then echo "0 /$v $m/$v"; elif [ -e "$v/.replace" ]; then echo "8 /$v $m/$v"; fi; done )
        }
        # fl_equal <file with rules> <walks>: exactly these, so many times
        fl_equal() {
            i=0; while [ "$i" -lt "$2" ]; do cat "$1"; i=$((i + 1)); done | LC_ALL=C sort > "$fx/want"; fl_rules | LC_ALL=C sort > "$fx/got"
            cmp -s "$fx/want" "$fx/got" && [ -s "$1" ] || fl_not "$(grep -c . "$fx/got") rules sent, want $(grep -c . "$fx/want"): $(diff "$fx/want" "$fx/got" | head -n 3 | cut -c 1-200)"
        }
        # the requests of an ordinary module, worked out from its rules: nm sends when 64 KiB are queued or the next rule does not
        # fit. The first request is one page; then nm asks (command 1, which an older driver does not see) for more room. In a
        # later walk an older driver gets one rule in a request
        fl_requests() {
            LC_ALL=C awk -v "one=$1" -v "walks=$2" '
                function send() { if (size) print "cmd=2 uid=0 arg1=0 size=" size; if (size && !asked++ && !one) { print "cmd=1 uid=0 arg1=0 size=0"; room = 1048576 - 4096 }; size = 0 }
                { path[++n] = $2; len[n] = 24 + length($2) + length($3) }
                END { room = 4068; while (pass++ < walks) { for (i = 1; i <= n; i++) { if (size >= 65536 || size + len[i] > room) send(); print "path=" path[i]; size += len[i]; if (one && pass > 1) send() } send() } }' "$3"
        }
        for how in "" "older driver"; do
            o='' one=''; [ -n "$how" ] && o=NM_FAKE_ONE_PAGE=1 one=1; fl_case order
            for walks in 1 2; do
                at="walks: $walks"; fl_plain order; mkdir -p "$m/system/etc/fonts.d/x" "$m/system/app/A" "$m/vendor/lib" "$app/sub"; : > "$m/system/app/A/.replace"; : > "$m/system/app/A/base.apk"; : > "$app/sub/s.conf"; : > "$app/f.conf"
                i=100; while [ "$i" -lt 500 ]; do : > "$m/system/etc/fonts.d/x/$(printf '%040d' "$i")"; : > "$m/vendor/lib/$(printf '%050d' "$i")"; i=$((i + 1)); done
                ln -s "$app" "$m$ft"; ln -s theme/f.conf "$m/system/etc/f.conf"; ln -s fonts.d/x "$m/system/etc/fonts"; [ "$walks" = 1 ] || ln -s missing "$m/vendor/dead"
                fl_find > "$fx/rules"
                # shellcheck disable=SC2086
                fl_nm $o module load "$m"; fl_whole; fl_requests "$one" "$walks" "$fx/rules" | grep '^path=' > "$fx/want"; grep '^path=' "$fx/log" > "$fx/got"
                cmp -s "$fx/want" "$fx/got" || fl_not "another order: $(diff "$fx/want" "$fx/got" | head -n 3 | cut -c 1-200)"
                fl_requests "$one" "$walks" "$fx/rules" | grep '^cmd=' > "$fx/want"; grep '^cmd=' "$fx/log" > "$fx/got"
                cmp -s "$fx/want" "$fx/got" && [ "$(grep -c . "$fx/got")" -ge 4 ] || fl_not "other requests: $(diff "$fx/want" "$fx/got" | head -n 4 | tr '\n' ' ')"
            done
            fl_end "nm module load${how:+ ($how)}: an ordinary module with links is sent in the order of its folders, in the same requests as ever"
        done
        # thousands of files and folders without a link among them
        fl_case large; fl_plain large; mkdir "$app/large"; i=0; while [ "$i" -lt 1500 ]; do echo "d$i/sub"; i=$((i + 1)); done > "$fx/names"
        ( cd "$app/large" && xargs mkdir -p < "$fx/names" && sed 's|^\(d[0-9]*\)/sub$|\1/f \1/sub/g \1/sub/h|' "$fx/names" | xargs touch ); ln -s "$app/large" "$m$ft"; : > "$m/vendor/own"; fl_find > "$fx/rules"
        fl_nm module load "$m"; fl_whole; fl_equal "$fx/rules" 1; [ "$(grep -c . "$fx/rules")" -eq 4501 ] || fl_not "find sees $(grep -c . "$fx/rules")"
        at="in 64 MB"; rc=$(ulimit -v 65536; fl_nm module load "$m"; echo "$rc"); fl_whole; fl_equal "$fx/rules" 1
        fl_end "nm module load: a linked folder with 3000 folders and 4500 files is injected whole, each once, in little memory"
        # the driver lists the files of that folder by their real path
        sed "s| $m$ft/| $app/large/|; s/ / 0 0 0 0 /" "$fx/rules" > "$fx/listed"; fl_nm "NM_FAKE_RULE_FILE=$fx/listed" NM_FAKE_PAGE=100000 module list --only=large
        [ "$rc" = 0 ] && [ "$(cat "$fx/out")" = 'large: large, files: 4501' ] || fl_not "rc=$rc $(cat "$fx/out") $(fl_says)"; fl_end "nm module list: counts all files of a large linked folder"
        fl_nm "NM_FAKE_RULE_FILE=$fx/listed" NM_FAKE_PAGE=100000 module unload "$m"; sed -n 's/^path=//p' "$fx/log" | LC_ALL=C sort > "$fx/got"; cut -d' ' -f2 "$fx/rules" | LC_ALL=C sort | cmp -s - "$fx/got" || fl_not "$(grep -c . "$fx/got") deleted"
        [ "$rc" = 0 ] && [ "$(cat "$fx/err")" = nm_unload_status=0 ] || fl_not "rc=$rc $(fl_says)"; fl_end "nm module unload: all rules of a large linked folder are deleted, each once"
        ln -s missing "$m/vendor/dead"; ln -s "$app/large" "$m/vendor/two"; fl_find > "$fx/rules"
        for how in "" "older driver"; do
            o=; [ -n "$how" ] && o=NM_FAKE_ONE_PAGE=1
            # shellcheck disable=SC2086
            fl_nm $o module load "$m"; fl_whole; fl_equal "$fx/rules" 2
            fl_end "nm module load${how:+ ($how)}: a large folder that two links lead to is injected at both places, also in a second walk"
        done
        rm "$m/vendor/dead" "$m/vendor/two"; cp -R "$m" "$fm/large2"; fl_find > "$fx/rules"; sed "s| $m/| $fm/large2/|" "$fx/rules" > "$fx/rules2"; cat "$fx/rules" >> "$fx/rules2"
        fl_nm module load --all --only=large,large2; fl_equal "$fx/rules2" 1; [ "$rc" = 0 ] && [ ! -s "$fx/err" ] || fl_not "rc=$rc $(fl_says)"
        fl_end "nm module load --all: two modules that link to the same large folder are both injected whole"; rm -rf "$fm/large" "$fm/large2" "${app:?}"

        # links to folders that are no farm: two to one folder, a version link in the linked folder, folders of the module with links to
        # each other. A loop in the linked folder is named and no error
        fl_case links; fl_plain links; mkdir -p "$app/font-2.1/ttf" "$app/hide" "$app/rep"; : > "$app/font-2.1/ttf/a.ttf"; : > "$app/font-2.1/b.ttf"; ln -s font-2.1 "$app/font"; : > "$app/rep/.replace"; : > "$app/rep/r"
        ln -s "$app" "$m$ft"; ln -s "$app" "$m/vendor/theme"; ln -s "$app/font" "$m/vendor/font"
        k=0; mkdir "$m/system/w5"; : > "$m/system/w5/f"; while [ "$k" -lt 5 ]; do mkdir "$m/system/w$k"; : > "$m/system/w$k/f"; ln -s "../w$((k + 1))" "$m/system/w$k/a"; ln -s "../w$((k + 1))" "$m/system/w$k/b"; k=$((k + 1)); done
        fl_find > "$fx/rules"; : > "$app/hide/.remove"; : > "$app/hide/under"; printf '4 %s/hide -\n' "$ft" /vendor/theme >> "$fx/rules"
        fl_nm module load "$m"; fl_whole; fl_equal "$fx/rules" 1
        at=loops; ln -s . "$app/font-2.1/up"; ln -s self "$app/self"; fl_nm module load "$m"; fl_equal "$fx/rules" 1
        for f in "$ft/self" "$ft/font/up" "$ft/font-2.1/up" /vendor/theme/self /vendor/theme/font/up /vendor/theme/font-2.1/up /vendor/font/up; do echo "nm: skipping symlink loop: $m$f"; done | { cat; echo nm_load_status=0; } | LC_ALL=C sort > "$fx/want"
        [ "$rc" = 0 ] && LC_ALL=C sort "$fx/err" | cmp -s - "$fx/want" || fl_not "rc=$rc $(fl_says)"
        fl_end "nm module load: ordinary links in and to a linked folder and between folders of the module are all followed, a loop is named and no error"
        fl_case deep; fl_plain deep; n=$(printf '%0300d' 0 | sed 's|0|d/|g'); ( cd "$m/system/etc" && mkdir -p "$n" && : > "${n}own" ); n=$(printf '%040d' 0 | sed 's|0|folder/|g'); ( cd "$app" && mkdir -p "$n" && : > "${n}linked" ); ln -s "$app" "$m$ft"
        fl_find > "$fx/rules"; [ "$(grep -c . "$fx/rules")" -eq 2 ] || fl_not "find sees $(grep -c . "$fx/rules")"; rc=$(ulimit -n 1024; fl_nm module load "$m"; echo "$rc"); fl_whole; fl_equal "$fx/rules" 1
        fl_end "nm module load: a file 300 folders deep in the module and one 40 folders deep in a linked folder are injected"
        # a name has 255 bytes at most: a link to one of 255 bytes that is not there is a dead link, one to 256 bytes is an error
        fl_case names; fl_plain names; ln -s "$app" "$m$ft"; n=$(printf '%0254d' 0)
        if ( : > "$m/system/etc/${n}1" && : > "$app/${n}2" ) 2> /dev/null; then
            : > "$m/vendor/$n"; : > "$app/$n"; fl_find > "$fx/rules"; ln -s "${n}9" "$m/vendor/dead"; ln -s "${n}9" "$app/dead"; fl_nm module load "$m"; fl_whole; fl_equal "$fx/rules" 2
            at="256 in the module"; ln -s "${n}99" "$m/vendor/over"; fl_nm module load "$m"; [ "$rc" = 1 ] && [ "$(tail -n 1 "$fx/err")" = nm_load_status=1 ] && ! grep -q '^path=.*/over$' "$fx/log" || fl_not "rc=$rc $(fl_says)"
            fl_end "nm module load: names of 254 and 255 bytes are injected, a link of the module to a name of 256 bytes fails the load"
        else skp "nm module load: names of 254 and 255 bytes (the filesystem does not take them)"; fi
        # a farm that the command does not walk changes nothing
        fl_case beside; fl_mod beside; fl_farm; rm "$m$ft"; ft=/vendor/theme; ln -s "$app" "$m$ft"; fl_own | grep ' /system/' > "$fx/own"
        for a in load unload; do fl_nm module "$a" "$m" --targets=system; [ "$rc" = 0 ] && [ "$(cat "$fx/err")" = "nm_${a}_status=0" ] || fl_not "$a --targets=system: rc=$rc $(fl_says)"; [ "$a" = unload ] || fl_sent "$fx/own"; done
        fl_small next; for at in disable remove skip_mount --only; do
            n=beside,next; if [ "$at" = --only ]; then n=next; else : > "$m/$at"; fi
            fl_nm module load --all "--only=$n"; [ "$rc" = 0 ] && [ ! -s "$fx/err" ] && [ "$(grep '^path=' "$fx/log")" = path=/vendor/lib/next.conf ] || fl_not "rc=$rc $(fl_says)"; rm -f "$m/$at"
        done
        fl_end "nm module load and unload: a linked folder that --targets, --only, skip_mount, disable or remove leave out is not walked"
        # a folder of the app goes between the reading of the linked folder and its opening
        fl_case going; fl_mod going; mkdir -p "$app/leaving/in" "$app/stay"; : > "$app/leaving/in/f"; : > "$app/stay/f"; { fl_own; for f in stay/f top.conf; do echo "0 $ft/$f $m$ft/$f"; done; } > "$fx/rules"
        # shellcheck disable=SC2086
        ( export "NM_FAKE_LOG=$fx/log" "NM_FAKE_DIRS=/system /vendor" "NM_FAKE_VANISH=$app/leaving"; exec $to "$fl/nm" module load "$m" ) 2> "$fx/err"; rc=$?
        fl_whole; fl_equal "$fx/rules" 1; [ -e "$fx/log.gone" ] && [ ! -e "$app/leaving" ] || fl_not "nothing went"
        fl_end "nm module load: a folder that goes from the linked folder during the walk is no error, the rest is injected"

        # - a driver that keeps its rules (NM_FAKE_STATE) and lists them by their real path (NM_FAKE_DPATH)
        fl_kept() { fl_nm "NM_FAKE_STATE=$fx/state" NM_FAKE_DPATH=1 NM_FAKE_PAGE=1000 "$@"; }
        fl_paths() { cut -d' ' -f6 "$fx/state/rules" | LC_ALL=C sort | tr '\n' ' '; }
        # the files behind the link in vendor lie outside of the module: only the walk leads the unload to their rules
        fl_case later; fl_mod later; mkdir "$fx/state" "$fl/app/second"; : > "$fx/state/rules"; : > "$fl/app/second/s"; ln -s "$fl/app/second" "$m/vendor/second"
        fl_kept module load "$m"; fl_whole; [ "$(grep -c . "$fx/state/rules")" -eq 10 ] || fl_not "$(grep -c . "$fx/state/rules") rules loaded"; fl_tall; fl_kept module unload "$m"
        [ -z "$(fl_paths | tr ' ' '\n' | grep -v "^$ft/")" ] || fl_not "rules are left: $(fl_paths)"; [ "$rc" -le 1 ] && grep -qx "nm_unload_status=$rc" "$fx/err" || fl_not "rc=$rc $(fl_says)"
        fl_end "nm module unload: a linked folder became too deep after the load: all other rules of the module go, also those of another link"
        fl_case again; fl_mod again; mkdir "$fx/state"; : > "$fx/state/rules"; fl_tall; fl_kept module load "$m"; n=$(fl_paths | tr ' ' '\n' | grep -c -v -e "^$ft/" -e '^$'); [ "$n" -eq 8 ] || fl_not "$n of 8 rules of the module are loaded"
        fl_kept module unload "$m"; [ ! -s "$fx/state/rules" ] || fl_not "rules are left: $(fl_paths)"; fl_end "nm module load, then unload: a linked folder that is too deep: the module's rules are there, and then none is left"
        # the app takes the folder away again: the next load is whole, with the rules still there and after a reboot
        fl_case clean; fl_mod clean; { fl_own; echo "0 $ft/top.conf $m$ft/top.conf"; } > "$fx/own"; mkdir "$fx/state"; : > "$fx/state/rules"; n=$(cut -d' ' -f2 "$fx/own" | LC_ALL=C sort | tr '\n' ' ')
        for at in "rules there" "after a reboot"; do
            k=$n; fl_tall; n=$k; fl_kept module load "$m"; rm -rf "${app:?}"; mkdir "$app"; : > "$app/top.conf"; [ "$at" = "rules there" ] || : > "$fx/state/rules"
            fl_kept module load "$m"; fl_whole; fl_equal "$fx/own" 1; [ "$(fl_paths)" = "$n" ] || fl_not "rules: $(fl_paths)"
        done
        fl_end "nm module load: once the too deep folder is gone, the next load is whole, nm_load_status=0"
        fl_case shown; fl_small shown2; fl_mod shown1; fl_listed; echo "0 0 0 0 0 /vendor/lib/shown2.conf $fm/shown2/vendor/lib/shown2.conf" >> "$fx/rules"
        fl_shown() { fl_nm "NM_FAKE_RULE_FILE=$fx/rules" NM_FAKE_PAGE=1000 module list --only=shown1,shown2; [ "$(LC_ALL=C sort "$fx/out" | tr '\n' ';')" = 'shown1: shown1, files: 9;shown2: shown2, files: 1;' ] || fl_not "rc=$rc $(cat "$fx/out") $(fl_says)"; }
        fl_shown; fl_end "nm module list: counts the file of a linked folder and all of the module"
        fl_tall; fl_shown; fl_end "nm module list: a linked folder of one module that is too deep costs no module of the list and no file"

        # - what an app adds to the linked folder after the load: the unload takes every rule of the module that is still reached, and its
        # status says whether one is left, not whether the walk went everywhere.
        # fl_more: so many links from folder to folder in $app that no walk follows them all: each leads to 150 names of 200 bytes
        fl_more() { mkdir "$app/big"; n=$(printf '%0196d' 0); ( cd "$app/big" && i=1000 && while [ "$i" -lt 1150 ]; do echo "$n$i"; i=$((i + 1)); done | xargs touch ); i=10; while [ "$i" -lt 70 ]; do ln -s big "$app/l$i"; i=$((i + 1)); done; }
        # fl_version: a version link in $app with one of each kind behind it, 6 rules for each
        fl_version() {
            mkdir -p "$app/v2/sub" "$app/v2/rep" "$app/v2/hide"; for f in a sub/b rep/r rep/.replace hide/.remove; do : > "$app/v2/$f"; done
            ln -s sub/b "$app/v2/c"; ln -s v2 "$app/current"
        }
        # fl_off: the last nm was an unload that leaves no rule and says so
        fl_off() { fl_ended "module unload" || return 0; [ ! -s "$fx/state/rules" ] || fl_not "rules are left: $(fl_paths)"; [ "$rc" = 0 ] && [ "$(tail -n 1 "$fx/err")" = nm_unload_status=0 ] || fl_not "rc=$rc $(fl_says)"; }
        if [ -n "$fl_to" ]; then
            for how in "" "older driver" "filesystem without entry types"; do
                case $how in older*) o=NM_FAKE_ONE_PAGE=1 ;; file*) o=NM_FAKE_NO_TYPES=1 ;; *) o=NM_FAKE_PAGE=1000 ;; esac
                fl_case since; mkdir "$fx/state"; fl_mod since; ln -s "$app" "$m/system/vendor"; : > "$fx/state/rules"; fl_version
                fl_kept "$o" module load "$m"; fl_whole; n=$(grep -c . "$fx/state/rules"); [ "$n" -eq 34 ] || fl_not "$n rules loaded"; cp "$fx/state/rules" "$fx/loaded"; fl_more
                # some filesystems list the newest name first, others the oldest: the version link older than the others, then younger
                for at in "version link first" "version link last"; do
                    [ "$at" = "version link first" ] || { rm "$app/current"; ln -s v2 "$app/current"; }
                    cp "$fx/loaded" "$fx/state/rules"; fl_kept "$o" module unload "$m"; fl_off
                done
                fl_end "nm module unload${how:+ ($how)}: links came into the linked folder after the load: every rule of the load goes, nm_unload_status=0"
            done
            # the unload goes into a folder with .remove and the load does not: what lies there is no reason to leave a rule
            fl_case hidden; mkdir "$fx/state"; fl_mod hidden; : > "$fx/state/rules"; mkdir "$fl/app/hidden2"; : > "$fl/app/hidden2/new"; mkdir "$app/old"
            fl_more; mv "$app/big" "$app"/l* "$app/old/"; : > "$app/old/.remove"
            for at in "other links first" "other links last"; do
                i=10; while [ "$i" -lt 16 ]; do rm -f "$app/cur$i"; ln -s "$fl/app/hidden2" "$app/cur$i"; i=$((i + 1)); done
                [ "$at" = "other links first" ] || { mv "$app/old" "$fx/old"; mv "$fx/old" "$app/old"; }
                fl_kept module load "$m"; fl_whole; n=$(grep -c . "$fx/state/rules"); [ "$n" -eq 16 ] || fl_not "$n rules loaded"; fl_kept module unload "$m"; fl_off
            done
            fl_end "nm module load, then unload: a large folder with .remove in the linked folder: every rule of the load goes, nm_unload_status=0"
            # the time of an unload: 200000 rules in the driver, 40000 paths in the folder that have none
            fl_case crowd; fl_mod crowd; fl_listed; n=$(grep -c . "$fx/rules"); LC_ALL=C awk 'BEGIN { for (i = 0; i < 200000; i++) print "0 0 0 0 0 /data/user/" i " /data/mine/" i }' >> "$fx/rules"
            mkdir "$app/b"; ( cd "$app/b" && i=0 && while [ "$i" -lt 2000 ]; do echo "$i"; i=$((i + 1)); done | xargs touch ); i=10; while [ "$i" -lt 40 ]; do ln -s b "$app/$i"; i=$((i + 1)); done
            fl_keep=0; fl_nm "NM_FAKE_RULE_FILE=$fx/rules" NM_FAKE_PAGE=1000000 module unload "$m"; fl_ended "module unload" && { [ "$rc" = 0 ] && [ "$(grep -c '^del ' "$fx/log")" -ge "$((n - 1))" ] || fl_not "rc=$rc $(fl_says)"; }
            fl_end "nm module unload: many files in the linked folder and many rules in the driver: it ends in seconds"
        else skp "nm module unload: what came into the linked folder after the load (timeout missing)"; fi
        # fl_after <rules left>: only these, "<flags> <uid> <uid_end> <path>;"
        fl_after() { n=$(cut -d' ' -f1-3,6 "$fx/state/rules" | LC_ALL=C sort | tr '\n' ';'); [ "$n" = "$1" ] || fl_not "left '$n', want '$1'"; }
        # rules of somebody else at paths that the walk does not come to: the file of another module, a folder that the user hides, a rule
        # for one uid, one at a path that the module has not, one that the module has only through a loop. They stay as without these links
        fl_case others; mkdir "$fx/state"; fl_mod others; : > "$fx/state/rules"; fl_version; ln -s v2 "$app/zz"; fl_kept module load "$m"; fl_whole
        mkdir -p "$fm/others2$ft/v2/sub"; : > "$fm/others2$ft/v2/sub/b"; ln -s ../../../../app/others/rep "$fm/others2/system/etc/around"; mkdir "$app/rep"; : > "$app/rep/a.conf"; fl_kept module load "$fm/others2"; fl_whole; ln -s . "$m/system/etc/around"
        { echo "4 0 0 0 0 $ft/v2/sub -"; echo "0 10001 10001 0 0 $ft/v2/a $app/v2/a"; echo "0 0 0 0 0 $ft/v2/no $app/v2/a"; echo "0 0 0 0 0 /etc/theme/v2/a $app/v2/a"; } >> "$fx/state/rules"; cp "$fx/state/rules" "$fx/loaded"
        n="0 0 0 /etc/theme/v2/a;0 0 0 /system/etc/around/a.conf;0 0 0 $ft/v2/no;0 0 0 $ft/v2/sub/b;0 10001 10001 $ft/v2/a;4 0 0 $ft/v2/sub;"; r=$n
        for at in "no links" "links"; do
            [ "$at" = "no links" ] || fl_more; cp "$fx/loaded" "$fx/state/rules"; fl_kept module unload "$m"; fl_after "$r"
        done
        fl_end "nm module unload: links in the linked folder: the rules of another module and of the user stay"
        fl_case parts; mkdir "$fx/state"; fl_mod parts; : > "$fx/state/rules"; rm "$m$ft"; mkdir -p "$m/system/vendor" "$app/two"; : > "$app/two/f"; ln -s "$app" "$m/vendor/own"; ln -s "$app" "$m/system/vendor/sys"; ln -s two "$app/current"
        fl_kept module load "$m"; fl_whole; fl_more; fl_own | cut -d' ' -f1,2 | sed 's/ / 0 0 /' > "$fx/own"; cp "$fx/state/rules" "$fx/loaded"
        for at in system vendor; do
            cp "$fx/loaded" "$fx/state/rules"; fl_kept module unload "$m" "--targets=$at"; [ "$rc" = 0 ] || fl_not "rc=$rc $(fl_says)"
            # the files that the module keeps for vendor in its folder system go with system
            if [ "$at" = system ]; then r="0 0 0 /vendor/lib/v.conf;0 0 0 /vendor/own/current/f;0 0 0 /vendor/own/top.conf;0 0 0 /vendor/own/two/f;"
            else r=$({ grep ' /system/' "$fx/own"; for f in current/f top.conf two/f; do echo "0 0 0 /vendor/sys/$f"; done; } | LC_ALL=C sort | tr '\n' ';'); fi
            fl_after "$r"
        done
        fl_end "nm module unload --targets: links in the linked folder: the rules of these partitions go, those of the others stay"
        t="nm module unload: a folder of the module that nm may not read: status 1 and its errno, the rules behind a link out of the module go all the same"
        if [ "$(id -u)" != 0 ]; then
            fl_case barred; mkdir "$fx/state"; fl_mod barred; : > "$fx/state/rules"; fl_version; mv "$m$ft" "$m/vendor/theme"; fl_kept module load "$m"; fl_whole; chmod 0 "$m/system/etc/sub"; fl_kept module unload "$m"; chmod 700 "$m/system/etc/sub"
            [ ! -s "$fx/state/rules" ] || fl_not "rules are left: $(fl_paths)"; [ "$rc" = 1 ] && grep -qx 'nm: module unload: errno 13' "$fx/err" || fl_not "rc=$rc $(fl_says)"; fl_end "$t"
        else skp "$t (root reads every folder)"; fi
        fl_case offall; mkdir "$fx/state"; : > "$fx/state/rules"; fl_small off2; fl_mod off1; fl_version; fl_kept module load --all --only=off1,off2; n=$(grep -c . "$fx/state/rules"); [ "$rc" = 0 ] && [ "$n" -eq 22 ] || fl_not "rc=$rc, $n rules loaded"
        cp "$fx/state/rules" "$fx/loaded"; fl_more; fl_kept module unload --all --only=off1,off2; [ ! -s "$fx/state/rules" ] || fl_not "rules are left: $(fl_paths)"
        [ "$rc" = 0 ] && ! grep -q "^nm: $fm/off[12]: errno" "$fx/err" || fl_not "rc=$rc $(fl_says)"
        fl_end "nm module unload --all: links in the linked folder of one module: every rule goes, exit code 0, no module is named as failed"
        cp "$fx/loaded" "$fx/state/rules"; fl_kept "NM_FAKE_DEL_FAIL=$ft/v2/a:5" module unload "$m"; n=$(fl_paths)
        [ "$rc" = 1 ] && [ "$(tail -n 1 "$fx/err")" = nm_unload_status=1 ] && grep -qx 'nm: module unload: errno 5' "$fx/err" && [ "$n" = "$ft/v2/a /vendor/lib/off2.conf " ] || fl_not "rc=$rc $(fl_says) left: $n"
        fl_end "nm module unload: links in the linked folder and a rule that the driver does not let go: it alone is left, its errno is on stderr, nm_unload_status=1"

        # - what an app can make nm say. fl_few [status line]: nm said no more than 100 lines, and that one at the end
        fl_few() { n=$(grep -c . "$fx/err"); [ "$n" -le 100 ] || fl_not "$n lines, $(wc -c < "$fx/err") bytes on stderr"; [ -z "${1:-}" ] || [ "$(tail -n 1 "$fx/err")" = "$1" ] || fl_not "the last line is no $1: $(fl_says)"; }
        # fl_edge: folders in $app up to a path that has no room for a name of six bytes, and 300 such names in the last one
        fl_edge() {
            n=$m$ft; r=; while [ "${#n}" -lt 4090 ]; do i=$((4092 - ${#n})); [ "$i" -le 200 ] || i=150; i=$(printf "%0${i}d" 0); r="$r$i/"; n="$n/$i"; done
            ( cd -P "$app" && mkdir -p "$r" && cd -P "./$r" && i=100000 && while [ "$i" -lt 100300 ]; do echo "$i"; i=$((i + 1)); done | xargs touch ) 2> /dev/null || fl_not "the deep folder could not be made"
        }
        fl_loops() { i=100; while [ "$i" -lt 250 ]; do echo "s$i"; i=$((i + 1)); done | ( cd "$app" && while read -r f; do ln -s "$f" "$f"; done ); }
        fl_case edge; fl_mod edge; fl_edge; fl_listed; fl_own > "$fx/own"; fl_nm module load "$m"; fl_partly "$fx/own"; fl_few nm_load_status=1
        at=unload; fl_nm "NM_FAKE_RULE_FILE=$fx/rules" NM_FAKE_PAGE=1000 module unload "$m"; fl_few "nm_unload_status=$rc"; at=list; fl_nm "NM_FAKE_RULE_FILE=$fx/rules" NM_FAKE_PAGE=1000 module list --only=edge; fl_few
        fl_end "nm module load, unload and list: 300 names in a linked folder that a path has no room for: few lines on stderr"
        # a loop and a dead end of the module itself, in the partition walked last, are named whatever lies in the linked folder
        fl_case loops; fl_mod loops; fl_loops; ln -s mine "$m/vendor/mine"; fl_listed; { fl_own; echo "0 $ft/top.conf $m$ft/top.conf"; } > "$fx/own"; fl_nm module load "$m"; fl_equal "$fx/own" 1
        [ "$rc" = 0 ] || fl_not "rc=$rc $(fl_says)"; fl_few nm_load_status=0; grep -qxF "nm: skipping symlink loop: $m/vendor/mine" "$fx/err" || fl_not "the loop of the module is not named"
        at=unload; fl_nm "NM_FAKE_RULE_FILE=$fx/rules" NM_FAKE_PAGE=1000 module unload "$m"; fl_few nm_unload_status=0; at=list; fl_nm "NM_FAKE_RULE_FILE=$fx/rules" NM_FAKE_PAGE=1000 module list --only=loops; fl_few
        fl_end "nm module load, unload and list: 150 loops in a linked folder: few lines on stderr, a loop of the module is named"
        # an older driver takes one page: 120 files whose rule is longer. In its second walk each rule is a request of its own
        fl_case pages; fl_mod pages; fl_long "$m$ft" 3000; ( cd -P "$app" && cd -P "./${r%/*}" && i=100 && while [ "$i" -lt 220 ]; do : > "$i"; i=$((i + 1)); done ); fl_own > "$fx/own"; fl_nm NM_FAKE_ONE_PAGE=1 module load "$m"; fl_partly "$fx/own"; fl_few nm_load_status=1
        fl_end "nm module load (older driver): 120 files of a linked folder whose rule does not fit into a page: few lines on stderr"
        fl_case refuse; fl_mod refuse; ( cd "$app" && i=1000 && while [ "$i" -lt 5000 ]; do echo "$i"; i=$((i + 1)); done | xargs touch ); fl_nm NM_FAKE_ONE_PAGE=1 NM_FAKE_ADD_ERRNO=18 module load "$m"; fl_few nm_load_status=1
        grep -q '(EXDEV)' "$fx/err" && [ "$rc" = 1 ] || fl_not "rc=$rc $(fl_says)"; fl_end "nm module load (older driver): a linked folder with 4000 files that the driver refuses (EXDEV): few lines on stderr"

        # - a link of the module that leads out of it and cannot be followed, because of what the app puts there: the module's own files are
        # injected, whatever the text of the link looks like. fl_out <kind>: makes the link $ft
        fl_out() {
            at="$1"; fl_mod out; rm "$m$ft"; mkdir "$app/theme" "$m/files"; : > "$app/theme/f"
            case $1 in
                absolute) ln -s "$app/theme" "$m$ft" ;;
                relative) ln -s ../../../../app/out/theme "$m$ft" ;;
                "by a link of the module") ln -s ../../../app/out/theme "$m/files/way"; ln -s ../../files/way "$m$ft" ;;
                "by three links of the module") ln -s "$app" "$m/files/app"; ln -s app/theme "$m/files/way"; ln -s "$m/files/way" "$m/files/way2"; ln -s ../../files/way2 "$m$ft" ;;
                "a partition") rm -rf "${m:?}/vendor"; ft=/vendor; ln -s ../../app/out/theme "$m/vendor" ;;
                "a file") ln -s ../../../../app/out/theme/f "$m$ft" ;;
            esac
        }
        fl_case out
        for k in absolute relative "by a link of the module" "by three links of the module" "a partition" "a file"; do
            fl_out "$k"; fl_nm module load "$m"; r=$ft/f; [ "$k" != "a file" ] || r=$ft; { fl_own; echo "0 $r $m$r"; } > "$fx/own"; fl_equal "$fx/own" 1; fl_whole; fl_own > "$fx/own"
            rm -r "$app/theme"; ln -s "$(printf '%0300d' 0)" "$app/theme"; at="$k, a name of 300 bytes"; fl_nm module load "$m"; fl_partly "$fx/own"
            # the walk of a list, too, for a rule whose file lies outside of all modules: it goes on
            { cat "$fx/own"; echo "0 /x $app/x"; } | sed 's/ / 0 0 0 0 /' > "$fx/rules"; fl_nm "NM_FAKE_RULE_FILE=$fx/rules" NM_FAKE_PAGE=1000 module list --only=out; [ "$rc" = 0 ] || fl_not "list: rc=$rc $(fl_says)"
            [ "$(id -u)" != 0 ] || continue
            rm "$app/theme"; mkdir "$app/theme"; : > "$app/theme/f"; at="$k, a folder that nm may not read"; chmod 0 "$app"; fl_nm module load "$m"; chmod 700 "$app"; fl_partly "$fx/own"
        done
        fl_end "nm module load: a link out of the module, absolute, relative or by other links of it, that the app makes impossible to follow: the module's own files are injected, it is named, nm_load_status=1"
        # the same inside of the module: the load ends there, as ever
        fl_case inside; n=$(printf '%0300d' 0)
        for k in "$n" "../etc/$n" "sub/../../etc/sub/$n" "$fm/inside/system/etc/$n" way; do
            at="link to $(printf '%s' "$k" | cut -c 1-60)"; fl_mod inside; rm "$m$ft"; ln -s "etc/$n" "$m/system/way"; [ "$k" != way ] || k=../way; ln -s "$k" "$m$ft"; fl_nm module load "$m"
            [ "$rc" = 1 ] && [ "$(tail -n 2 "$fx/err" | tr '\n' ';')" = 'nm: module load: errno 36;nm_load_status=1;' ] && ! grep -q '^path=/vendor' "$fx/log" || fl_not "rc=$rc $(fl_says)"
        done
        fl_end "nm module load: a link inside of the module that cannot be followed ends the load with its errno"
        rm -rf "${fl:?}"
    else bad "nm.c build for the rows on linked folders"; cat "$W/cc.out"
    fi
else
    if [ -n "$CC" ]; then bad "nm.c fake-driver build"; cat "$W/cc.out"; else skp "nm CLI fake-driver tests (no C compiler)"; fi
fi
# the version of a driver that names its build: nm prints the text as the driver gives it
if [ -x "$W/nm-fake" ]; then
    NM_FAKE_VERSION='24 (1165)' nm_split version; rc=$?
    [ "$rc" -eq 0 ] && [ "$(cat "$W/nm.stdout")" = '24 (1165)' ] && [ ! -s "$W/nm.stderr" ] && ok "nm version: a version with a build number is printed whole" ||
        bad "nm version with a build number (rc=$rc): $(cat "$W/nm.stdout" "$W/nm.stderr")"
else skp "nm version with a build number (nm not built)"; fi

# --- driver readdir cursors: kernel/src/nomount_readdir.h in a host model of a hijacked directory stream
if [ -n "$CC" ] && "$CC" -std=gnu11 -O2 -Wall -Wextra -Werror "$R/tests/readdir_model.c" -o "$W/readdir-model" 2>"$W/cc.out"; then
    check "readdir model: every real and virtual entry once, telldir/seekdir, rewind" "$W/readdir-model"
elif [ -n "$CC" ]; then bad "readdir model build"; cat "$W/cc.out"
else skp "readdir model (no C compiler)"; fi

# --- driver stat answer on 6.18: tests/driver_model.c, the whole driver in the model of tests/driver
if [ -n "$CC" ] && CC=$CC sh "$R/tests/driver/cc.sh" "$R/tests/driver_model.c" "$W/driver-model" >"$W/cc.out" 2>&1; then
    check "driver stat: size, times and blocks of an edited backing file, no birth time" "$W/driver-model" times
    check "driver stat: on 6.18 a field that is not marked valid is 0 (birth time, direct I/O and atomic write sizes)" "$W/driver-model" cleared
    check "driver stat: the immutable attribute on erofs only" "$W/driver-model" immutable
elif [ -n "$CC" ]; then bad "driver model build"; cat "$W/cc.out"
else skp "driver model (no C compiler)"; fi

# --- the lists of the real nm from the real driver (tests/nm_lists.c, in the model of tests/driver): what the first rule of the
# driver's list does to nm rule list, nm module list and nm module unload
NL="$W/nm-lists"; mkdir -p "$NL"; NL=$(cd "$NL" && pwd -P); nlto=; have timeout && nlto="timeout 60"
if [ -z "$CC" ] || [ ! -d /etc ] || [ ! -d /usr ]; then skp "nm and the real driver (no C compiler, /etc or /usr)"
elif "$CC" -std=gnu11 -w -Dsyscall=nm_test_syscall -Dmain=nm_main "-DNM_MODULES_DIR=\"$NL/phone/modules\"" -DNM_DEFAULT_TARGETS='"usr etc"' -c "$R/userspace/src/nm.c" -o "$NL/nm.o" > "$W/cc.out" 2>&1 &&
    CC=$CC sh "$R/tests/driver/cc.sh" "$R/tests/nm_lists.c" "$NL/program" "$NL/nm.o" >> "$W/cc.out" 2>&1 && "$NL/program" > "$NL/cases" && [ -s "$NL/cases" ]; then
    while read -r c text; do
        rm -rf "${NL:?}/phone"; mkdir "$NL/phone"
        # shellcheck disable=SC2086
        check "nm and the real driver: $text" env NM_TOP="$NL/phone" $nlto "$NL/program" "$c" < /dev/null
    done < "$NL/cases"
else bad "nm and the real driver: build"; sed 's/^/     /' "$W/cc.out"; fi

# --- the whole driver in a model of the kernel's file system layer (tests/driver/README.md): each tests/driver/*.c is a
# program that prints its cases (<name> <text>) and runs the one it is given; a new file needs no change here
for f in "$R"/tests/driver/*.c; do
    prog=${f##*/}; prog=${prog%.c}
    if [ -z "$CC" ]; then skp "driver $prog (no C compiler)"; continue; fi
    if ! CC=$CC sh "$R/tests/driver/cc.sh" "$f" "$W/driver-$prog" > "$W/cc.out" 2>&1; then bad "driver $prog build"; sed 's/^/     /' "$W/cc.out"; continue; fi
    if ! "$W/driver-$prog" > "$W/cases" 2>&1 || [ ! -s "$W/cases" ]; then bad "driver $prog names no cases"; sed 's/^/     /' "$W/cases"; continue; fi
    while read -r c text; do check "driver $prog: $text" "$W/driver-$prog" "$c" < /dev/null; done < "$W/cases"
done

# --- what README.md says on mmap: the line that promises ENODEV names every filesystem whose files the driver refuses to
# map (the cases incfs_map and map_kinds of tests/driver/backing.c), and the read-only shared mapping
grep 'mmap' "$R/README.md" | grep 'ENODEV' > "$W/readme-mmap"
grep -qi 'incfs' "$W/readme-mmap" &&
    ok "README: mmap of a file on incfs is named as refused" || bad "README: mmap of a file on incfs is not named as refused"
grep -q 'FUSE' "$W/readme-mmap" && grep -q 'tmpfs' "$W/readme-mmap" && grep -qi 'overlayfs' "$W/readme-mmap" && grep -q 'EACCES' "$W/readme-mmap" &&
    ok "README: mmap is named as refused on FUSE, tmpfs and overlayfs, and as read-only when shared" || bad "README: the sentence on mmap lacks FUSE, tmpfs, overlayfs or the read-only shared mapping"

# --- what README.md says on a rename that the driver never sees (it starts in a folder without any rule), by an app that a
# rule leaves out: the others read that app's file. The words are its own matter, as long as one line names both; the cases
# of tests/driver/rename.c leave this rename out
grep -i 'renam' "$R/README.md" | grep -qiE 'exclu|le(aves?|ft) out|outside|not cover|not apply' &&
    ok "README: a rename onto a name with a rule by an app that the rule leaves out" || bad "README: no line on renames names an app that a rule leaves out"

# --- what README.md says on nm module unload: the rules of a module's own scripts go too, and what becomes of the file of
# another module at the same path. Which words it uses is its own matter, as long as a line with "unload" names both
grep -i 'unload' "$R/README.md" | grep -qi 'script' &&
    ok "README: nm module unload also removes the rules that a module's scripts added" || bad "README: no line on unload names the rules that a module's scripts added"
grep -i 'unload' "$R/README.md" | grep -qiE '(an)?other module' &&
    ok "README: the file of another module after an unload" || bad "README: no line on unload says what becomes of the file of another module"

# --- what README.md says on exclusions: a paragraph or list on them, outside the table of the nm commands, names the isolated
# processes of an app together with the switch for them. Which words it uses is its own matter
if awk 'BEGIN { RS = "" } { n = split(tolower($0), l, "\n"); t = ""; for (i = 1; i <= n; i++) if (l[i] !~ /^\|/) t = t " " l[i]
    if (t ~ /exclu|uid filter/ && t ~ /isolated ?process/ && t ~ /block.isolated/) found = 1 } END { exit !found }' "$R/README.md"; then
    ok "README: an exclusion leaves the isolated processes of the app open while their switch is off"
else bad "README: what it says on exclusions does not name the switch for the isolated processes of an app"; fi

# --- release cleanup (module-ci.sh release): delete only a release the forge still reports as a draft.
# The publish PATCH may be applied by the forge while its reply is lost; deleting on "PUBLISHED != 1"
# alone then removes a published release. Real: log/die/jget/api/cleanup and the publish statements
# (REQ= .. PUBLISHED=1) cut from .forgejo/module-ci.sh; stubbed: curl (fake forge at https://forge.invalid).
CI="$R/.forgejo/module-ci.sh"
if have bash && have python3; then
    mkdir -p "$W/relstub"
    {
        echo 'set -euo pipefail'
        echo 'API=https://forge.invalid/api/v1/repos/example/mod RELEASE_ID=7 PUBLISHED=0 SRC_SHA=0123456789abcdef0123456789abcdef01234567'
        echo 'DRAFT_REQUESTED=0 TAG=v9.9-ci7 REQ={}'
        echo 'AUTH_DIR=$(mktemp -d) AUTH_H=$AUTH_DIR/header; : > "$AUTH_H"'
        sed -n '/^log() {/p; /^die() {/p; /^jget() {/,/^print(d)/p; /^cleanup() {/,/^}/p' "$CI"
        # the forge helpers as one block: api() may use a function or a variable that stands beside it
        sed -n '/^auth() {/,/^REL=/{ /^REL=/!p; }' "$CI"
        echo 'trap cleanup EXIT'
        echo 'if [ "$1" = create ]; then RELEASE_ID=""'
        sed -n '/^DRAFT_REQUESTED=1$/,/^RELEASE_ID="\$(api POST \/releases /p' "$CI"
        echo 'elif [ "$1" = publish ]; then'
        sed -n '/^REQ="\$(python3 -I -c .import json,sys;print(json.dumps({"draft":False/,/^PUBLISHED=1$/p' "$CI"
        echo 'else die "upload failed"; fi'
    } > "$W/rel.sh"
    # fake curl: logs "METHOD URL"; POST exits $POST_RC, PATCH $PATCH_RC; GET of the release answers draft=$DRAFT or fails (DRAFT=fail).
    # As the real one it writes the answer to the file of -o, and the status (000: none came) to its output with -w
    cat > "$W/relstub/curl" <<EOF
#!/bin/sh
m=GET; o=; w=; p=; for a in "\$@"; do case \$p in -X) m=\$a ;; -o) o=\$a ;; -w) w=1 ;; esac; p=\$a; u=\$a; done
echo "\$m \$u" >> "$W/calls"
exec 3>&1; [ -z "\$w" ] || trap '[ \$? = 0 ] && printf 200 >&3 || printf 000 >&3' EXIT
[ -z "\$o" ] || exec > "\$o"
case "\$m" in
  POST) exit "\${POST_RC:-0}" ;;
  PATCH) exit "\${PATCH_RC:-0}" ;;
  GET) [ "\$DRAFT" = fail ] && exit 22; printf '{"id": 7, "draft": %s}' "\$DRAFT" ;;
esac
EOF
    chmod +x "$W/relstub/curl"
    rel() { mode=$1; shift; : > "$W/calls"; env PATH="$W/relstub:$PATH" TMPDIR="$W" "$@" bash "$W/rel.sh" "$mode" > "$W/rel.err" 2>&1; }
    if ! grep -q '^PUBLISHED=1$' "$W/rel.sh" || ! grep -q '^cleanup() {' "$W/rel.sh" || ! grep -q '^api() {' "$W/rel.sh"; then
        bad "release cleanup: cleanup()/api()/publish statements not found in module-ci.sh"
    else
        rel publish PATCH_RC=28 DRAFT=false; rc=$?
        [ "$rc" -ne 0 ] && grep -q '^PATCH ' "$W/calls" && ! grep -q '^DELETE ' "$W/calls" &&
            ok "release cleanup: failed PATCH, forge reports published: release kept, job fails" ||
            bad "release cleanup: failed PATCH, published (rc=$rc): $(tr '\n' ';' < "$W/calls")"
        rel upload DRAFT=true; rc=$?
        [ "$rc" -ne 0 ] && grep -qx 'DELETE https://forge.invalid/api/v1/repos/example/mod/releases/7' "$W/calls" &&
            ok "release cleanup: failure before publish deletes the draft" ||
            bad "release cleanup: draft not deleted (rc=$rc): $(tr '\n' ';' < "$W/calls")"
        rel publish PATCH_RC=28 DRAFT=fail; rc=$?
        [ "$rc" -ne 0 ] && ! grep -q '^DELETE ' "$W/calls" && grep -q 'release 7' "$W/rel.err" &&
            ok "release cleanup: unreadable state: nothing deleted, release id logged" ||
            bad "release cleanup: unreadable state (rc=$rc): $(tr '\n' ';' < "$W/calls") $(cat "$W/rel.err")"
        rel publish DRAFT=false; rc=$?
        [ "$rc" -eq 0 ] && ! grep -q '^DELETE ' "$W/calls" &&
            ok "release cleanup: good publish deletes nothing, exit 0" ||
            bad "release cleanup: good publish (rc=$rc): $(tr '\n' ';' < "$W/calls")"
        rel create POST_RC=28 DRAFT=true; rc=$?
        [ "$rc" -ne 0 ] && grep -q '^POST ' "$W/calls" && ! grep -q '^DELETE ' "$W/calls" &&
            grep -q 'the draft request for v9.9-ci7 failed or its reply was lost' "$W/rel.err" && ! grep -q 'unbound variable' "$W/rel.err" &&
            ok "release cleanup: failed or unanswered draft request: tag logged for a check by hand" ||
            bad "release cleanup: lost draft reply (rc=$rc): $(tr '\n' ';' < "$W/calls") $(cat "$W/rel.err")"
    fi
else
    skp "release cleanup (bash/python3 missing)"
fi

# build step (module-ci.sh build): whatever the build user started is killed after the build,
# failed or not. setpriv and chown are stubs: the stub records a kill and never runs it (here the
# test user may well be the build uid, and `kill -9 -- -1` would end this session).
# This run may itself be a step of a runner: the build steps below never see that runner's command files.
for k in ENV PATH OUTPUT STATE STEP_SUMMARY ACTIONS; do unset "GITHUB_$k" "FORGEJO_$k"; done
if ! command -v bash >/dev/null 2>&1 || ! command -v git >/dev/null 2>&1; then
    skp "module-ci.sh build step (bash/git missing)"
else
    BW="$(mktemp -d "$W/case.XXXXXX")"; mkdir -p "$BW/bin"
    cat > "$BW/bin/setpriv" <<'EOF'
#!/bin/sh
case " $* " in *" kill "*) echo "kill-requested $*" >> "$SETPRIV_LOG"; exit 0 ;; esac
while [ $# -gt 0 ]; do case "$1" in --*) shift ;; *) break ;; esac; done
exec "$@"
EOF
    printf '#!/bin/sh\nexit 0\n' > "$BW/bin/chown"
    chmod 755 "$BW/bin/setpriv" "$BW/bin/chown"
    # build_step <ok|failed>: a work tree with this module-ci.sh and a conf whose build() passes or fails
    build_step() {
        _b="$BW/$1"; mkdir -p "$_b/.forgejo"
        cp "$R/.forgejo/module-ci.sh" "$_b/.forgejo/"
        if [ "$1" = ok ]; then
            printf 'build() { echo zip > "$OUT/module.zip"; env | sed "s/=.*//" > "$OUT/env.names"; }\n' > "$_b/.forgejo/module-ci.conf"
        else
            printf 'build() { echo "stub build failed" >&2; return 1; }\n' > "$_b/.forgejo/module-ci.conf"
        fi
        (cd "$_b" && git init -q && git add -A && git -c user.name=t -c user.email=t@example.invalid commit -qm t) > /dev/null 2>&1
        : > "$_b/setpriv.log"
        if [ "$(PATH="$BW/bin:$PATH" command -v setpriv)" != "$BW/bin/setpriv" ]; then
            bad "build step $1: setpriv stub not first on PATH, not run"; return
        fi
        _rc=0; _envbad=
        # the build user gets no cache dir (Gradle home) and none of the signing or SDK variables of the job
        (cd "$_b" && env PATH="$BW/bin:$PATH" SETPRIV_LOG="$_b/setpriv.log" SERVER_URL=https://forge.invalid \
            JAVA_HOME=/opt/jdk SIGN_KEY_PASSWORD=fixture GRADLE_USER_HOME=/ci/gradle ANDROID_HOME=/opt/android-sdk \
            REPOSITORY=owner/repo BASE_SHA="$(git rev-parse HEAD)" bash .forgejo/module-ci.sh build "$_b") > "$_b/out.log" 2>&1 || _rc=$?
        if [ "$1" = ok ]; then _want=0; [ -f "$_b/.ci-out/module.zip" ] && _res=zip || _res=missing
            grep -qx OUT "$_b/.ci-out/env.names" && ! grep -qE '^(GRADLE_USER_HOME|JAVA_HOME.*|ANDROID_.*|SIGN_.*)$' "$_b/.ci-out/env.names" ||
                { _res=missing; _envbad="build user env: $(grep -E '^(GRADLE_USER_HOME|JAVA_HOME|ANDROID_|SIGN_)' "$_b/.ci-out/env.names" 2>&1 | tr '\n' ' ')"; }
        else _want=1; grep -q "stub build failed" "$_b/out.log" && grep -q "^ERROR: module-ci.sh line [0-9]*: .* exited 1\$" "$_b/out.log" &&
            _res=stub-failure || _res=missing; fi
        if [ "$([ "$_rc" = 0 ] && echo 0 || echo 1)" = "$_want" ] && [ "$_res" != missing ] \
            && ! grep -q "unbound variable" "$_b/out.log" && grep -q 'kill-requested .*--reuid=1000 .*kill -9 -- -1' "$_b/setpriv.log"; then
            ok "module-ci.sh build step $1: exit as expected (a failed build() is named in the log), build user's processes killed$([ "$1" = ok ] && echo ', no cache dir or signing variables in its environment')"
        else
            bad "module-ci.sh build step $1 (rc=$_rc, $_res, kills: $(grep -c kill-requested "$_b/setpriv.log")) $_envbad: $(tail -n 2 "$_b/out.log" | tr '\n' ' ')"
        fi
    }
    build_step ok
    build_step failed
    # the build user owns .ci-out until the kill: a link it leaves there must stop the build step before
    # root reads or writes through it (desc is written after the check)
    # build_link <case> <build() body> <expected error>
    build_link() {
        _b="$BW/link-$1"; mkdir -p "$_b/.forgejo"
        cp "$R/.forgejo/module-ci.sh" "$_b/.forgejo/"
        printf 'build() { %s; }\n' "$2" > "$_b/.forgejo/module-ci.conf"
        (cd "$_b" && git init -q && git add -A && git -c user.name=t -c user.email=t@example.invalid commit -qm t) > /dev/null 2>&1
        echo keep > "$_b/target"; : > "$_b/setpriv.log"
        if [ "$(PATH="$BW/bin:$PATH" command -v setpriv)" != "$BW/bin/setpriv" ]; then
            bad "build step $1: setpriv stub not first on PATH, not run"; return
        fi
        _rc=0
        (cd "$_b" && env PATH="$BW/bin:$PATH" SETPRIV_LOG="$_b/setpriv.log" SERVER_URL=https://forge.invalid \
            REPOSITORY=owner/repo BASE_SHA="$(git rev-parse HEAD)" bash .forgejo/module-ci.sh build "$_b") > "$_b/out.log" 2>&1 || _rc=$?
        if [ "$_rc" -ne 0 ] && grep -q "$3" "$_b/out.log" && ! grep -q 'build done' "$_b/out.log" && [ "$(cat "$_b/target")" = keep ]; then
            ok "module-ci.sh build step: $1 is refused, nothing written through it"
        else
            bad "module-ci.sh build step $1 (rc=$_rc, target: $(cat "$_b/target")): $(tail -n 2 "$_b/out.log" | tr '\n' ' ')"
        fi
    }
    build_link "symlinked module.zip" 'ln -s "$PWD/target" "$OUT/module.zip"' 'module.zip is not a regular file'
    build_link "symlinked desc" 'echo zip > "$OUT/module.zip"; ln -s "$PWD/target" "$OUT/desc"' 'desc is not a regular file'
    build_link "symlinked .ci-out" 'mv "$OUT" "$OUT.real"; ln -s "$OUT.real" "$OUT"; echo zip > "$OUT/module.zip"' 'is not a directory'
    build_link "hard-linked desc" 'echo zip > "$OUT/module.zip"; ln "$PWD/target" "$OUT/desc"' 'desc is not a regular file'
    # the build is of the dispatched commit as it is: an upstream named in the conf with commits the commit
    # lacks is neither fetched nor merged (upstream reaches a release only through a merge committed to main)
    build_upstream() {
        _b="$BW/upstream"; _u="$BW/upstream.git"; mkdir -p "$_b/.forgejo"
        cp "$R/.forgejo/module-ci.sh" "$_b/.forgejo/"
        printf 'UPSTREAM_URL=file://%s\nUPSTREAM_BRANCH=main\nbuild() { git rev-parse HEAD > "$OUT/module.zip"; }\n' "$_u" > "$_b/.forgejo/module-ci.conf"
        (cd "$_b" && git init -q && git add -A && git -c user.name=t -c user.email=t@example.invalid commit -qm t &&
         git init -q --bare "$_u" && git checkout -q -b up && echo up > up-only &&
         git add up-only && git -c user.name=t -c user.email=t@example.invalid commit -qm up-only &&
         git push -q "$_u" up:refs/heads/main && git checkout -q - && git branch -q -D up) > /dev/null 2>&1 || return 1
        _base=$(git -C "$_b" rev-parse HEAD); : > "$_b/setpriv.log"
        if [ "$(PATH="$BW/bin:$PATH" command -v setpriv)" != "$BW/bin/setpriv" ]; then
            echo "setpriv stub not first on PATH, not run"; return 1
        fi
        (cd "$_b" && env PATH="$BW/bin:$PATH" SETPRIV_LOG="$_b/setpriv.log" SERVER_URL=https://forge.invalid \
            REPOSITORY=owner/repo BASE_SHA="$_base" bash .forgejo/module-ci.sh build "$_b") > "$_b/out.log" 2>&1 ||
            { tail -n 2 "$_b/out.log"; return 1; }
        [ "$(cat "$_b/.ci-out/module.zip")" = "$_base" ] && [ "$(git -C "$_b" rev-parse HEAD)" = "$_base" ] &&
            [ ! -e "$_b/.ci-out/merge.bundle" ] ||
            { echo "built $(cat "$_b/.ci-out/module.zip"), HEAD $(git -C "$_b" log -1 --format=%s), bundle $(ls "$_b/.ci-out")"; return 1; }
    }
    check "module-ci.sh build step: an upstream ahead of the dispatched commit is not merged into the build" build_upstream
fi

# --- the command files of the runner. Before each step forgejo-runner (act/runner/step.go, v13.3.0) makes the files behind
# GITHUB_ENV, GITHUB_PATH, GITHUB_OUTPUT, GITHUB_STATE and GITHUB_STEP_SUMMARY (FORGEJO_* names the same ones) with mode 0666,
# always at the same place, and gives all later steps what they say: a build user who can write them runs his code in the
# Release step, as root and with the token. The build step locks them before the build user starts and looks after his end
# whether they are still the same.
# Real: module-ci.sh and the run blocks of module-release.yml. Stand-ins: the runner's folder (0755, the files 0666, reached
# through a linked /var/run as in the images), chown, and setpriv: one user owns all here, so a build user who keeps to his
# rights asks for the permission bits of others, and one who got past the lock (sudo in the image, a socket of a
# service) just writes. A kill is logged and never run; what a process left behind does until then stands in at-kill.sh.
if have bash && have git && have timeout && have sha256sum; then
    CF="$W/cmdfiles"; CFK="ENV PATH OUTPUT STATE STEP_SUMMARY"; cf_dir=run/act/workflow
    mkdir -p "$CF/tpl/tree/.forgejo" "$CF/tpl/bin" "$CF/tpl/var" "$CF/tpl/$cf_dir"
    ln -s ../run "$CF/tpl/var/run"; chmod 755 "$CF/tpl/run" "$CF/tpl/run/act" "$CF/tpl/$cf_dir"
    cp "$R/.forgejo/module-ci.sh" "$CF/tpl/tree/.forgejo/"
    cat > "$CF/tpl/tree/.forgejo/module-ci.conf" <<'EOF'
build() {
    : > "$PWD/../started"
    [ ! -e "$PWD/../hook.sh" ] || . "$PWD/../hook.sh"
    echo zip > "$OUT/module.zip"
}
EOF
    cat > "$CF/tpl/bin/setpriv" <<'EOF'
#!/bin/sh
d=${0%/*}/..
case " $* " in *" kill "*) echo "$*" >> "$d/kills"; [ ! -e "$d/at-kill.sh" ] || (cd "$d/tree" && sh ../at-kill.sh); exit 0 ;; esac
tr '\0' '\n' < /proc/$$/environ | sed 's/=.*//' | sort > "$d/names"; ls -l /proc/$$/fd > "$d/fds"
while [ $# -gt 0 ]; do case $1 in --*) shift ;; *) break ;; esac; done
exec "$@"
EOF
    printf '#!/bin/sh\nexit 0\n' > "$CF/tpl/bin/chown"; chmod 755 "$CF/tpl/bin/setpriv" "$CF/tpl/bin/chown"
    (cd "$CF/tpl/tree" && git init -q && git add -A && git -c user.name=t -c user.email=t@example.invalid commit -qm t) > "$CF/git.log" 2>&1
    cf_base=$(git -C "$CF/tpl/tree" rev-parse HEAD 2>/dev/null)

    cf_file() { case $1 in ENV) echo envs.txt ;; PATH) echo pathcmd.txt ;; OUTPUT) echo outputcmd.txt ;; STATE) echo statecmd.txt ;; *) echo SUMMARY.md ;; esac; }
    # cf_new <case>: a job at the start of its build step; the step has written a line into each file already
    cf_new() {
        c=$CF/$1; cf_act="GITHUB_ACTIONS=true FORGEJO_ACTIONS=true"; cf_key=; cf_val=
        cp -a "$CF/tpl" "$c"
        for _k in $CFK; do echo SEEN=1 > "$c/$cf_dir/$(cf_file "$_k")"; chmod 666 "$c/$cf_dir/$(cf_file "$_k")"; done
    }
    # cf_run: the build step in $c. $cf_act: what says that this is a runner; the names in $cf_key get the value $cf_val
    # in place of their file, - for no such variable. Sets cf_rc (124: it hung)
    cf_run() {
        if [ -z "$cf_base" ] || [ "$(PATH="$c/bin:$PATH" command -v setpriv)" != "$c/bin/setpriv" ]; then
            echo "no fixture repo, or the setpriv stub is not first on PATH: not run" > "$c/log"; cf_rc=99; return
        fi
        # shellcheck disable=SC2086
        set -- PATH="$c/bin:$PATH" SERVER_URL=https://forge.invalid REPOSITORY=owner/repo BASE_SHA="$cf_base" $cf_act
        for _k in $CFK; do
            _v=$c/var/run/act/workflow/$(cf_file "$_k")
            case " $cf_key " in *" $_k "*) _v=$cf_val ;; esac
            [ "$_v" = - ] || set -- "$@" "GITHUB_$_k=$_v" "FORGEJO_$_k=$_v"
        done
        cf_rc=0
        (cd "$c/tree" && env "$@" timeout -k 5 20 bash .forgejo/module-ci.sh build "$c/tree") > "$c/log" 2>&1 < /dev/null || cf_rc=$?
    }
    cf_died() { [ "$cf_rc" -ne 0 ] && [ "$cf_rc" -ne 99 ] && [ "$cf_rc" -ne 124 ] && [ "$cf_rc" -ne 137 ]; }
    cf_built() { [ "$cf_rc" -eq 0 ] && [ -f "$c/tree/.ci-out/module.zip" ] && [ -s "$c/kills" ]; }
    # cf_say <name> <what went wrong>
    cf_say() { if [ -z "$2" ]; then ok "module-ci.sh build in a runner: $1"; else bad "module-ci.sh build in a runner: $1:$2"; fi; }

    # the build user finds no file that others or his group may read or write
    cf_new locked; cf_why=
    echo 'for f in envs.txt pathcmd.txt outputcmd.txt statecmd.txt SUMMARY.md; do echo "$f $(stat -c %a "$PWD/../run/act/workflow/$f" 2>/dev/null || echo 0)"; done > "$PWD/../modes"' > "$c/hook.sh"
    cf_run
    cf_built || cf_why=" rc=$cf_rc $(tail -n 1 "$c/log")"
    [ "$(wc -l < "$c/modes" 2>/dev/null)" = 5 ] || cf_why="$cf_why modes not seen"
    while read -r _f _m; do [ $((0$_m & 077)) -eq 0 ] || cf_why="$cf_why $_f=$_m"; done < "$c/modes"
    cf_say "the build user may neither read nor write a command file" "$cf_why"

    # cf_change <hook|at-kill> <name> <commands on "$f">: each of the five files is changed alone, while the build user runs or by
    # what he left behind, just before the kill
    cf_change() {
        cf_why=
        for k in $CFK; do
            cf_new "$1-$(echo "$2" | tr -c 'a-z0-9\n' -)-$k"
            printf 'f=$PWD/../%s/%s\n%s\n: > "$PWD/../changed"\n' "$cf_dir" "$(cf_file "$k")" "$3" > "$c/$1.sh"
            cf_run
            cf_died && [ -s "$c/kills" ] || cf_why="$cf_why GITHUB_$k(rc=$cf_rc$([ -e "$c/changed" ] || echo ', not reached'))"
        done
        cf_say "a command file $2 fails the step" "$cf_why"
    }
    cf_change hook "with one byte more" 'printf x >> "$f"'
    cf_change hook "with other text of the same size and time" 't=$(stat -c %y "$f"); echo SEEN=2 > "$f"; touch -d "$t" "$f"'
    cf_change hook "that was emptied" ': > "$f"'
    cf_change hook "with another mode" 'chmod 644 "$f"'
    cf_change hook "that is another file with the same text and mode" 'cp -p "$f" "$f.new"; mv -f "$f.new" "$f"'
    cf_change hook "that became a link to itself under another name" 'mv "$f" "$f.real"; ln -s "$f.real" "$f"'
    cf_change hook "that is gone" 'rm -f "$f"'
    cf_change at-kill "changed by a process left behind, after the build and before the kill," 'echo BASH_ENV=/x >> "$f"'

    # cf_refuse <name> <commands that prepare "$f", the file of $k>: the step fails before the build user starts, and nothing is
    # done to what a link names ($c/target)
    cf_refuse() {
        cf_why=
        for k in $CFK; do
            cf_new "refuse-$(echo "$1" | tr -c 'a-z0-9\n' -)-$k"; f=$c/$cf_dir/$(cf_file "$k")
            echo SEEN=1 > "$c/target"; chmod 644 "$c/target"; _t=$(stat -c '%i %a %s' "$c/target")
            eval "$2" || cf_why="$cf_why (no fixture)"
            cf_run
            cf_died && [ ! -e "$c/started" ] && [ "$(stat -c '%i %a %s' "$c/target")" = "$_t" ] ||
                cf_why="$cf_why GITHUB_$k(rc=$cf_rc$([ ! -e "$c/started" ] || echo ', the build ran')$([ "$(stat -c '%i %a %s' "$c/target")" = "$_t" ] || echo ', target changed'))"
        done
        cf_say "$1 is refused before the build user starts" "$cf_why"
    }
    cf_refuse "a command file that is a link" 'rm "$f"; ln -s "$c/target" "$f"'
    cf_refuse "a command file that is a link to nothing" 'rm "$f"; ln -s "$c/none" "$f"'
    cf_refuse "a folder in place of a command file" 'rm "$f"; mkdir "$f"'
    cf_refuse "a pipe in place of a command file" 'rm "$f"; mkfifo "$f"'
    # a file of somebody else: without root only one that is there already
    if [ "$(stat -c %u /etc/passwd)" != "$(id -u)" ]; then cf_other='cf_key=$k; cf_val=/etc/passwd'; else cf_other='chown 1000 "$f"'; fi
    cf_refuse "a command file of another user" "$cf_other"
    for m in 777 775 1777; do
        cf_refuse "a command file in a folder of mode $m" "cf_key=\$k; cf_val=\$c/open/file; mkdir \"\$c/open\" && mv \"\$f\" \"\$c/open/file\" && chmod $m \"\$c/open\""
    done

    # cf_missing <name> <value>: GITHUB_ENV or GITHUB_PATH without a file, where one of the two names says that this is a runner
    cf_missing() {
        cf_why=
        for a in GITHUB_ACTIONS FORGEJO_ACTIONS; do for k in ENV PATH; do
            cf_new "missing-$(echo "$1" | tr -c 'a-z0-9\n' -)-$a-$k"; cf_act="$a=true"; cf_key=$k; cf_val=$2
            cf_run
            cf_died && [ ! -e "$c/started" ] || cf_why="$cf_why GITHUB_$k with $a=true(rc=$cf_rc$([ ! -e "$c/started" ] || echo ', the build ran'))"
        done; done
        cf_say "GITHUB_ENV or GITHUB_PATH $1 is refused before the build user starts" "$cf_why"
    }
    cf_missing "not set" -
    cf_missing "empty" ""
    cf_missing "naming a file that is not there" "$CF/none"

    # what stays. The runner reads the files after the step: what the step wrote before the build is still in them
    cf_kept() {
        cf_built || cf_why="$cf_why $1: rc=$cf_rc $(tail -n 1 "$c/log")"
        for k in $CFK; do
            f=$c/$cf_dir/$(cf_file "$k")
            [ -f "$f" ] && [ ! -L "$f" ] && [ "$(cat "$f")" = SEEN=1 ] || cf_why="$cf_why $1: GITHUB_$k lost its text"
        done
    }
    cf_why=; cf_new good; cf_run; cf_kept "folder 755"
    cf_run; cf_kept "the same files a second time"
    cf_new good-700; chmod 700 "$c/$cf_dir"; cf_run; cf_kept "folder 700"
    cf_new good-600; chmod 600 "$c/$cf_dir"/*; cf_run; cf_kept "files 600, as a build that was cut off leaves them"
    cf_new good-empty; for k in $CFK; do : > "$c/$cf_dir/$(cf_file "$k")"; done; cf_run
    cf_built && [ -z "$(cat "$c/$cf_dir"/*)" ] || cf_why="$cf_why empty files: rc=$cf_rc"
    cf_say "builds with the files as the runner makes them, their text stays" "$cf_why"

    cf_why=
    for a in "" "GITHUB_ACTIONS= FORGEJO_ACTIONS=" "GITHUB_ACTIONS=false FORGEJO_ACTIONS=false"; do for v in - ""; do
        cf_new "local-$(echo "$a$v" | tr -c 'a-zA-Z\n' -)"; cf_act=$a; cf_key=$CFK; cf_val=$v; cf_run
        cf_built || cf_why="$cf_why '$a' '$v': rc=$cf_rc $(tail -n 1 "$c/log")"
    done; done
    if [ -z "$cf_why" ]; then ok "module-ci.sh build outside of a runner: works without command files"
    else bad "module-ci.sh build outside of a runner without command files:$cf_why"; fi

    cf_why=
    for h in 'true' 'echo X=1 >> "$PWD/../run/act/workflow/envs.txt"'; do
        cf_new "failed-$(echo "$h" | cksum | tr -d ' ')"; printf '%s\necho "stub build failed" >&2; return 1\n' "$h" > "$c/hook.sh"; cf_run
        cf_died && [ -s "$c/kills" ] && grep -q '^stub build failed$' "$c/log" && grep -q '^ERROR: ' "$c/log" || cf_why="$cf_why after '$h': rc=$cf_rc"
    done
    cf_say "a failed build fails the step and the build user is killed, also when a command file changed with it" "$cf_why"

    # what setpriv is started with is what the build user gets: the same names in and outside of a runner, no open command file
    cf_why=
    for a in "GITHUB_ACTIONS=true FORGEJO_ACTIONS=true" ""; do
        cf_new "env-${a:+runner}"; cf_act=$a; [ -n "$a" ] || { cf_key=$CFK; cf_val=-; }
        echo 'echo "$HOME $OUT" > "$PWD/../values"' > "$c/hook.sh"
        cf_run
        cf_built && [ "$(grep -vxE 'PWD|OLDPWD|SHLVL|_' "$c/names" | tr '\n' ' ')" = "BASE_SHA HOME LANG OUT PATH REPOSITORY SERVER_URL " ] &&
            [ "$(cat "$c/values")" = "$c/tree/.ci-home $c/tree/.ci-out" ] && ! grep -q '/act/workflow/' "$c/fds" ||
            cf_why="$cf_why '$a': rc=$cf_rc, $(cat "$c/names" "$c/values" 2>&1 | tr '\n' ' ')$(grep '/act/workflow/' "$c/fds" 2>&1)"
    done
    cf_say "the build user gets the seven variables made for him, none of the runner and no open command file" "$cf_why"

    # the job as the runner runs it: the run blocks of the workflow in order, the command files made new before each step (0666),
    # read after it and given to the later steps; a step that fails ends the job. The forge is a local bare repo, curl
    # hands out module-ci.sh and nothing else, so the release ends at the zip, which is none; the token is made up.
    if have python3; then
        cat > "$CF/runner.py" <<'PY'
import os, re, subprocess, sys
wf, c, tools, sha, token = sys.argv[1:]
act, job = c + "/var/run/act/workflow", c + "/job"
known = {"github.server_url": "file://" + c + "/forge", "github.repository": "owner/repo", "github.sha": sha,
         "github.run_number": "7", "secrets.MODULE_RELEASE_TOKEN": token}
fill = lambda t: re.sub(r"\$\{\{\s*(.*?)\s*\}\}", lambda m: known[m.group(1)], t)
steps, part = [], None
for l in open(wf).read().split("\n"):
    if re.match(r"      - name: ", l):
        steps.append({"name": l[14:], "env": {}, "run": []}); part = None
    elif steps and re.match(r" {0,8}\S", l):
        part = l.strip() if l.strip() in ("env:", "run: |") else None
    elif part == "env:" and re.match(r"          [A-Z_]+: ", l):
        k, v = l.strip().split(": ", 1); steps[-1]["env"][k] = v
    elif part == "run: |":
        steps[-1]["run"].append(l[10:])
shared, paths = {}, []
for n, s in enumerate(s for s in steps if s["run"]):
    env = dict(os.environ, HOME=c + "/home", TMPDIR=c, GITHUB_ACTIONS="true", FORGEJO_ACTIONS="true")
    env.update(shared); env.update({k: fill(v) for k, v in s["env"].items()})
    env["PATH"] = ":".join(paths + [tools, env["PATH"]])
    files = {}
    for k, f in (("ENV", "envs.txt"), ("PATH", "pathcmd.txt"), ("OUTPUT", "outputcmd.txt"), ("STATE", "statecmd.txt"), ("STEP_SUMMARY", "SUMMARY.md")):
        f = files[k] = act + "/" + f
        if os.path.lexists(f): os.remove(f)
        open(f, "w").close(); os.chmod(f, 0o666)
        env["GITHUB_" + k] = env["FORGEJO_" + k] = f
    script = "%s/%d" % (act, n)
    with open(script, "w") as f: f.write(fill("\n".join(s["run"])))
    p = subprocess.run(["bash", "--noprofile", "--norc", "-e", "-o", "pipefail", script], cwd=job, env=env, stdin=subprocess.DEVNULL,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=60)
    print(p.stdout + "step %s: exit %d" % (s["name"].split(" ")[0], p.returncode), flush=True)
    for l in open(files["ENV"]).read().split("\n"):
        if "=" in l: k, v = l.split("=", 1); shared[k] = v
    paths = [l for l in open(files["PATH"]).read().split("\n") if l] + paths
    if p.returncode: break
PY
        # cf_job <case> <what the build user does>: his code takes the token to $c/loot as soon as it sees it
        cf_job() {
            cf_new "$1"; mkdir -p "$c/job" "$c/home" "$c/forge/owner" "$c/seed/kernel/src" "$c/evil"
            printf '#!/bin/sh\no=; p=; for a; do [ "$p" = -o ] && o=$a; p=$a; done\ncase $a in */.forgejo/module-ci.sh) cp "%s" "$o" ;; *) exit 22 ;; esac\n' "$R/.forgejo/module-ci.sh" > "$c/bin/curl"
            printf '[ -z "${RELEASE_TOKEN:-}" ] || echo "$RELEASE_TOKEN" > "%s/loot"\n' "$c" > "$c/evil/start"
            { echo "#!$(command -v bash)"; cat "$c/evil/start"; printf 'exec "%s" "$@"\n' "$(command -v bash)"; } > "$c/evil/bash"
            chmod 755 "$c/bin/curl" "$c/evil/bash"
            cp -r "$R/.forgejo" "$c/seed/"; echo x > "$c/seed/kernel/src/f"
            printf 'to() { [ $((0$(stat -c %%a "%s/$1") & 2)) -eq 0 ] || echo "$2" >> "%s/$1"; }\nbuild() { : > "%s/started"; %s; echo zip > "$OUT/module.zip"; }\n' \
                "$c/$cf_dir" "$c/$cf_dir" "$c" "$2" > "$c/seed/.forgejo/module-ci.conf"
            (cd "$c/seed" && git init -q -b main && git add -A && git -c user.name=t -c user.email=t@example.invalid commit -qm t &&
                git clone -q --bare . "$c/forge/owner/repo.git") > "$c/git.log" 2>&1
            (unset BASH_ENV MCI_ENV_CLEAN; GIT_ALLOW_PROTOCOL=file python3 -I "$CF/runner.py" "$R/.forgejo/workflows/module-release.yml" "$c" "$c/bin" \
                "$(git -C "$c/seed" rev-parse HEAD)" "$(printf 'made-%s' up)") > "$c/log" 2>&1
            cf_why=
            [ -e "$c/started" ] || cf_why=" the build was not reached: $(tail -n 1 "$c/log")"
        }
        cf_released() { grep -q '^==> release run 7 of owner/repo' "$c/log"; }
        for k in "ENV|to envs.txt BASH_ENV=@/evil/start|a start file for bash in GITHUB_ENV" "PATH|to pathcmd.txt @/evil|a folder with his own bash in GITHUB_PATH"; do
            _h=${k#*|}; _h=${_h%|*}
            cf_job "job-${k%%|*}" "$(echo "$_h" | sed "s|@|$CF/job-${k%%|*}|")"
            [ ! -e "$c/loot" ] || cf_why="$cf_why the build user's code got the token"
            # the lock held and the release ran, or the build step failed and it did not
            cf_released || { grep -q '^step Build: exit [1-9]' "$c/log" && ! grep -q '^step Release' "$c/log"; } || cf_why="$cf_why $(tail -n 1 "$c/log")"
            if [ -z "$cf_why" ]; then ok "module-release.yml: ${k##*|} does not reach the Release step"
            else bad "module-release.yml: ${k##*|} and the Release step:$cf_why"; fi
        done
        cf_job job-good true
        cf_released && grep -q '^step Build: exit 0' "$c/log" || cf_why="$cf_why $(tail -n 1 "$c/log")"
        if [ -z "$cf_why" ]; then ok "module-release.yml: after a good build in a runner the Release step starts with its token"
        else bad "module-release.yml: good build in a runner:$cf_why"; fi
    else
        skp "module-release.yml with the command files of the runner (python3 missing)"
    fi
else
    skp "module-ci.sh build in a runner (bash/git/timeout/sha256sum missing)"
fi

# --- release mode end to end against an offline fake forge: the versionCode it ships must exceed the one main's
# update.json and the published releases already offer. The forge repo is a local bare repo (file://), the
# API is a curl stub that logs every call and its argv; nothing leaves the test dir.
if have bash && have python3 && have git && have zip && have unzip; then
    RV="$W/relvc"
    # rel_vc <case> <update.json content or ""> [env...]: runs `module-ci.sh release`, sets rv_rc
    rel_vc() {
        _c=$RV/$1; _uj=$2; shift 2; _rg=$(command -v git)
        # set before the early return below: the checks read them all under set -u
        rv_shipped=; rv_published=; rv_moved=; rv_token=; rv_parent=; rv_target=
        rm -rf "$_c"; mkdir -p "$_c/stub" "$_c/seed/.forgejo" "$_c/work/.ci-out" "$_c/job" "$_c/forge/owner" "$_c/zip"
        export GIT_CONFIG_GLOBAL=/dev/null GIT_CONFIG_NOSYSTEM=1
        printf 'ZIP_PREFIX=Mod\nVERSION_CODE_FLOOR=0\nVERSION_CODE_OFFSET=5\n' > "$_c/seed/.forgejo/module-ci.conf"
        [ -n "$_uj" ] && printf '%s\n' "$_uj" > "$_c/seed/.forgejo/update.json"
        [ -n "${RV_CHANGELOG:-}" ] && { printf '%s\n' "$RV_CHANGELOG" > "$_c/seed/CHANGELOG.md"; echo CHANGELOG_PATH=CHANGELOG.md >> "$_c/seed/.forgejo/module-ci.conf"; }
        git init -q --bare "$_c/forge/owner/repo.git" && git init -q "$_c/seed" &&
            (cd "$_c/seed" && git add -A && git -c user.name=t -c user.email=t@example.invalid commit -qm seed &&
             git push -q "$_c/forge/owner/repo.git" HEAD:refs/heads/main) || { rv_rc=99; return; }
        _base=$(git -C "$_c/seed" rev-parse HEAD)
        # RV_NEWER: main has a commit after the dispatched one, and LIST_JSON names it as NEWER
        if [ -n "${RV_NEWER:-}" ]; then
            (cd "$_c/seed" && git -c user.name=t -c user.email=t@example.invalid commit -q --allow-empty -m newer &&
             git push -q "$_c/forge/owner/repo.git" HEAD:refs/heads/main) || { rv_rc=99; return; }
        fi
        _newer=$(git -C "$_c/seed" rev-parse HEAD)
        [ -n "${RV_SRC:-}" ] && printf '%s\n%s\n' "$RV_SRC" "$RV_SRC" > "$_c/work/.ci-out/src"; echo x > "$_c/work/.ci-out/desc"
        printf 'id=mod\nversion=v1.0 (100-abc-dev)\nversionCode=100\n' > "$_c/zip/module.prop"
        (cd "$_c/zip" && zip -q "$_c/work/.ci-out/module.zip" module.prop)
        cat > "$_c/stub/curl" <<'EOF'
#!/bin/sh
m=GET; o=; w=; att=; prev=; u=
for a in "$@"; do case $prev in -X) m=$a ;; -o) o=$a ;; -w) w=1 ;; -F) att=${a#attachment=@} ;; esac; prev=$a; u=$a; done
echo "$m $u" >> "$C/calls"; printf '%s\n' "$*" >> "$C/argv"
# the checks before the draft ask for a status only: no such release or tag. Otherwise as the real one: the answer goes to
# the file of -o, with -w the status (000: none came) to the output
case "$w $u" in "1 "*"/tags/"*) grep -q '^PATCH ' "$C/calls" || { printf 404; exit 0; } ;; esac
exec 3>&1; [ -z "$w" ] || trap '[ $? = 0 ] && printf 200 >&3 || printf 000 >&3' EXIT
[ -z "$o" ] || exec > "$o"
case "$m $u" in
    "GET "*"/releases?"*) [ -n "${LIST_FAIL:-}" ] && { echo "forge error" >&2; exit 22; }; printf '%s' "${LIST_JSON:-[]}" | sed "s/NEWER/$NEWER/g; s/SAME/$BASE/g" ;;
    "POST "*"/releases/7/assets"*) cp "$att" "$C/asset.zip"; printf '{"id": 9}' ;;
    "POST "*"/releases") printf '{"id": 7}' ;;
    "GET "*"/releases/7/assets/9") printf '{"browser_download_url": "https://forge.invalid/dl/asset.zip"}' ;;
    "GET https://forge.invalid/dl/"*|"GET "*"/releases/download/"*) cp "$C/asset.zip" "$o" ;;
    "GET "*"/releases/7") printf '{"draft": true}' ;;
    "PATCH "*|"DELETE "*) printf '{}' ;;
    "GET "*"/tags/"*) printf '{"commit": {"sha": "%s"}}' "$BASE" ;;
    "GET "*"/raw/branch/main/"*) git --git-dir="$C/forge/owner/repo.git" show main:.forgejo/update.json ;;
    *) exit 22 ;;
esac
EOF
        chmod +x "$_c/stub/curl"; : > "$_c/calls"; : > "$_c/argv"
        [ -z "${RV_HEAD_FAIL:-}" ] || { printf '#!/bin/sh\nexit 141\n' > "$_c/stub/head"; chmod +x "$_c/stub/head"; }
        # RV_RACE: just before the release's first push to main, another push lands a commit there (the release's
        # fetch is then behind main and its push is refused)
        if [ -n "${RV_RACE:-}" ]; then
            printf '#!/bin/sh\ncase " $* " in *" push "*) [ -e "$C/raced" ] || { : > "$C/raced"; (unset GIT_CONFIG_COUNT; "%s" clone -q -b main "$C/forge/owner/repo.git" "$C/racer" && cd "$C/racer" && echo x > foreign && "%s" add foreign && "%s" -c user.name=t -c user.email=t@example.invalid commit -qm foreign && "%s" push -q origin HEAD:refs/heads/main) > "$C/race.log" 2>&1; } ;; esac\nexec "%s" "$@"\n' \
                "$_rg" "$_rg" "$_rg" "$_rg" "$_rg" > "$_c/stub/git"
            chmod +x "$_c/stub/git"
        fi
        _tok=$(printf 'tok-%s-%s' fixture 4711)
        (cd "$_c/job" && env PATH="$_c/stub:$PATH" C="$_c" BASE="$_base" NEWER="$_newer" TMPDIR="$_c" SERVER_URL="file://$_c/forge" REPOSITORY=owner/repo \
            BASE_SHA="$_base" RELEASE_TOKEN="$_tok" RUN_NUMBER=7 "$@" bash "$R/.forgejo/module-ci.sh" release "$_c/work") > "$_c/out" 2>&1
        rv_rc=$?
        unset GIT_CONFIG_GLOBAL GIT_CONFIG_NOSYSTEM
        rv_shipped=$(git --git-dir="$_c/forge/owner/repo.git" show main:.forgejo/update.json 2>/dev/null | python3 -I -c 'import json,sys; print(json.load(sys.stdin)["versionCode"])' 2>/dev/null)
        rv_published=$(grep -c '^POST \|^PATCH ' "$_c/calls")
        rv_moved=$([ "$(git --git-dir="$_c/forge/owner/repo.git" rev-parse main)" = "$_base" ] && echo no || echo yes)
        grep -q "$_tok" "$_c/argv" "$_c/out" && rv_token=leaked || rv_token=clean
        rv_parent=$(git --git-dir="$_c/forge/owner/repo.git" rev-parse main^ 2>/dev/null)
        rv_target=$(grep -c "\"target_commitish\": \"$_base\"" "$_c/argv")
    }
    rel_vc normal ""
    [ "$rv_rc" -eq 0 ] && [ "$rv_shipped" = 105 ] && [ "$rv_token" = clean ] && ok "module-ci.sh release: versionCode = built + offset when nothing newer is published" ||
        { bad "release normal (rc=$rv_rc shipped=$rv_shipped token=$rv_token)"; tail -n 3 "$RV/normal/out"; }
    # the Release step in a runner: the command files are there, new and 0666; it neither needs them nor writes to them
    mkdir "$RV/act"; for k in ENV PATH; do : > "$RV/act/$k"; chmod 666 "$RV/act/$k"; done
    rel_vc runner "" GITHUB_ACTIONS=true FORGEJO_ACTIONS=true GITHUB_ENV="$RV/act/ENV" FORGEJO_ENV="$RV/act/ENV" GITHUB_PATH="$RV/act/PATH" FORGEJO_PATH="$RV/act/PATH"
    [ "$rv_rc" -eq 0 ] && [ "$rv_shipped" = 105 ] && [ "$rv_token" = clean ] && [ -f "$RV/act/ENV" ] && [ -f "$RV/act/PATH" ] && [ -z "$(cat "$RV/act/ENV" "$RV/act/PATH")" ] &&
        ok "module-ci.sh release: releases in a runner as outside of one, nothing in the command files" ||
        { bad "release in a runner (rc=$rv_rc shipped=$rv_shipped token=$rv_token)"; tail -n 3 "$RV/runner/out"; }
    rel_vc seeded '{"version": "v1.0-ci6", "versionCode": 105}'
    [ "$rv_rc" -eq 0 ] && [ "$rv_shipped" = 106 ] && [ "$rv_token" = clean ] && ok "module-ci.sh release: main's update.json already at built + offset -> one more" ||
        { bad "release seeded update.json (rc=$rv_rc shipped=$rv_shipped)"; tail -n 3 "$RV/seeded/out"; }
    rel_vc listed "" LIST_JSON='[{"id": 3, "draft": true, "body": "versionCode 900"}, {"id": 2, "draft": false, "body": "Built by module-release #6.\nversionCode 110\nsha256 x"}]'
    [ "$rv_rc" -eq 0 ] && [ "$rv_shipped" = 111 ] && ok "module-ci.sh release: a published release with a higher versionCode -> one more (drafts ignored)" ||
        { bad "release listed (rc=$rv_rc shipped=$rv_shipped)"; tail -n 3 "$RV/listed/out"; }
    # a build output naming another commit (a merge, as the build step once wrote) changes nothing: the release is
    # published at the dispatched commit and main gets only the update.json commit on top of it
    RV_SRC=1111111111111111111111111111111111111111; rel_vc othersrc ""; RV_SRC=
    [ "$rv_rc" -eq 0 ] && [ "$rv_parent" = "$_base" ] && [ "$rv_target" = 1 ] && ok "module-ci.sh release: publishes the dispatched commit, no merge pushed" ||
        { bad "release othersrc (rc=$rv_rc main^=$rv_parent target=$rv_target)"; tail -n 3 "$RV/othersrc/out"; }
    # the release text ends with the changelog's last section (its last "## "/"### " heading to the end), after an empty line
    RV_CHANGELOG=$(printf '## Mod v1.0\n\nintro\n\n### Fork fixes after 1\n- old fix\n\n### Fork fixes after 2\n- new fix\n- versionCode 900 named in a note\n')
    rel_vc notes ""; RV_CHANGELOG=
    [ "$rv_rc" -eq 0 ] && [ "$rv_shipped" = 105 ] && grep -F '"body": "Built by module-release #7' "$RV/notes/argv" | grep -qF '\nupdateJson ' &&
        grep -F '"body": "Built by' "$RV/notes/argv" | grep -qF '\n\n### Fork fixes after 2\n- new fix\n- versionCode 900 named in a note"' &&
        ! grep -qF 'old fix' "$RV/notes/argv" && ok "module-ci.sh release: the release text carries the changelog's newest section" ||
        { bad "release notes (rc=$rv_rc shipped=$rv_shipped): $(grep -F '"body"' "$RV/notes/argv")"; tail -n 3 "$RV/notes/out"; }
    # a versionCode line in a release's changelog section (below its first empty line) is not the release's versionCode
    rel_vc notesvc "" LIST_JSON='[{"id": 2, "draft": false, "body": "Built by module-release #6.\nsha256 x\n\n### Fork fixes\nversionCode 900"}]'
    [ "$rv_rc" -eq 0 ] && [ "$rv_shipped" = 105 ] && ok "module-ci.sh release: a versionCode line in a release's changelog section is not read as its versionCode" ||
        { bad "release changelog versionCode (rc=$rv_rc shipped=$rv_shipped)"; tail -n 3 "$RV/notesvc/out"; }
    # a release text edited in the forge's web editor has CRLF line ends: its versionCode line is still read, its
    # changelog section still is not
    rel_vc notescrlf "" LIST_JSON='[{"id": 2, "draft": false, "body": "Built by module-release #6.\r\nversionCode 110\r\nsha256 x\r\n\r\n### Fork fixes\r\nversionCode 900"}]'
    [ "$rv_rc" -eq 0 ] && [ "$rv_shipped" = 111 ] && ok "module-ci.sh release: a release text with CRLF line ends gives its versionCode, not its changelog's" ||
        { bad "release CRLF text (rc=$rv_rc shipped=$rv_shipped)"; tail -n 3 "$RV/notescrlf/out"; }
    rel_vc notnum '{"versionCode": "abc"}'
    [ "$rv_rc" -ne 0 ] && [ "$rv_published" = 0 ] && [ "$rv_moved" = no ] && ok "module-ci.sh release: non-number versionCode in update.json -> nothing published" ||
        { bad "release non-number update.json (rc=$rv_rc published=$rv_published pushed=$rv_moved)"; tail -n 3 "$RV/notnum/out"; }
    rel_vc nolist "" LIST_FAIL=1
    [ "$rv_rc" -ne 0 ] && [ "$rv_published" = 0 ] && [ "$rv_moved" = no ] && ok "module-ci.sh release: unreadable release list -> nothing published" ||
        { bad "release unreadable list (rc=$rv_rc published=$rv_published pushed=$rv_moved)"; tail -n 3 "$RV/nolist/out"; }
    # an old run that is run again builds its own old commit: with a release of a later one it would offer the older code to
    # every device as the newest version
    RV_NEWER=1
    rel_vc older "" LIST_JSON='[{"id": 4, "draft": true, "target_commitish": "main", "body": ""}, {"id": 3, "draft": false, "tag_name": "v1.0-ci8", "target_commitish": "NEWER", "body": "versionCode 103"}]'
    [ "$rv_rc" -ne 0 ] && [ "$rv_rc" -ne 99 ] && [ "$rv_published" = 0 ] && [ -z "$rv_shipped" ] && grep -q '^ERROR: .*v1.0-ci8' "$RV/older/out" && ok "module-ci.sh release: a later commit is released already -> nothing published" ||
        { bad "release of an older commit (rc=$rv_rc published=$rv_published shipped=$rv_shipped)"; tail -n 3 "$RV/older/out"; }
    # not a release of a later commit: a draft, the same commit once more, a branch name, a commit that is not in this repo
    rel_vc notolder "" LIST_JSON='[{"id": 6, "draft": true, "tag_name": "a", "target_commitish": "NEWER"}, {"id": 5, "draft": false, "tag_name": "b", "target_commitish": "SAME"}, {"id": 4, "draft": false, "tag_name": "c", "target_commitish": "main"}, {"id": 3, "draft": false, "tag_name": "d", "target_commitish": "1111111111111111111111111111111111111111"}]'
    RV_NEWER=
    [ "$rv_rc" -eq 0 ] && [ "$rv_shipped" = 105 ] && ok "module-ci.sh release: main has a later commit that is not released -> published" ||
        { bad "release before an unreleased commit (rc=$rv_rc shipped=$rv_shipped)"; tail -n 3 "$RV/notolder/out"; }
    # a command that stops the release under set -e (here head, killed as by SIGPIPE) is named in the log with its
    # line and status, after the line that says which run started
    RV_HEAD_FAIL=1; rel_vc errline ""; RV_HEAD_FAIL=
    _el=$(sed -n 's/^ERROR: module-ci.sh line \([0-9][0-9]*\): .*head -c 200 .* exited 141$/\1/p' "$RV/errline/out" | sed -n 1p)
    _ell=$(grep -n 'head -c 200' "$R/.forgejo/module-ci.sh" | sed -n 's/:.*//p' | sed -n 1p)
    [ "$rv_rc" -ne 0 ] && [ "$rv_published" = 0 ] && [ -n "$_el" ] && [ "$_el" = "$_ell" ] &&
        [ "$(sed -n 1p "$RV/errline/out")" = "==> release run 7 of owner/repo at $_base" ] &&
        ok "module-ci.sh release: a failing command is logged with its line and exit status after the start line" ||
        { bad "release failing command not named (rc=$rv_rc published=$rv_published line=[$_el] want [$_ell])"; tail -n 3 "$RV/errline/out"; }
    # main moved between the release's fetch and its push (a push to main while the release ran): the refused push
    # is made again on the new tip, which keeps the other commit
    RV_RACE=1; rel_vc race ""; RV_RACE=
    [ "$rv_rc" -eq 0 ] && [ "$rv_shipped" = 105 ] && [ -e "$RV/race/raced" ] &&
        git --git-dir="$RV/race/forge/owner/repo.git" cat-file -e main:foreign 2>/dev/null &&
        [ "$(git --git-dir="$RV/race/forge/owner/repo.git" log -1 --format=%s main^)" = foreign ] &&
        ok "module-ci.sh release: an update.json push refused because main moved is made again on the new tip" ||
        { bad "release push race (rc=$rv_rc shipped=$rv_shipped raced=$([ -e "$RV/race/raced" ] && echo yes || echo no))"; tail -n 3 "$RV/race/out"; cat "$RV/race/race.log" 2>/dev/null; }
    # the helper's early return (its fixture repo cannot be made) still sets every result the checks read under set -u
    mkdir -p "$W/gitfail"; printf '#!/bin/sh\nexit 1\n' > "$W/gitfail/git"; chmod +x "$W/gitfail/git"
    ( unset rv_shipped rv_published rv_moved rv_token rv_parent rv_target; PATH="$W/gitfail:$PATH"; rel_vc early ""
      echo "rel_vc rc=$rv_rc shipped=[$rv_shipped] published=[$rv_published] moved=[$rv_moved] token=[$rv_token]" ) > "$RV/early.out" 2>&1
    grep -q '^rel_vc rc=99 ' "$RV/early.out" && ok "module-ci.sh release helper: a fixture that cannot be made is reported, the run goes on" ||
        bad "release helper early return: $(cat "$RV/early.out")"
else
    skp "module-ci.sh release versionCode (bash/python3/git/zip/unzip missing)"
fi

# --- release mode on a bad line: the real curl and git of `module-ci.sh release` against a small forge that gives the
# faults a case lists: 5xx answers, connections that end without an answer or in the middle of one, a change that is made
# while its reply is lost. The forge listens on a unix socket in the test dir (no network), its git side is a local bare
# repo behind a git stand-in; sleep is a stand-in. All cases run at the same time, the rows below read what each one left.
if have bash && have python3 && have git && have zip && have unzip && have curl && curl --help all 2>/dev/null | grep -q -e '--unix-socket'; then
    FL="$W/line"; mkdir -p "$FL/bin" "$FL/zip"
    printf 'tok-%s-%s' line 4712 > "$FL/token"
    # forge.py <dir>: http://<case>.forge.invalid. <dir>/<case>/faults has one line per kind of request: its name and what
    # its first, second .. request gets; a word with a + is for all later ones too, a request without a word is answered
    # well. <status>: that answer; drop: no answer; half: half of the good answer; lost: the change is made, no answer;
    # other: a good answer with other content. <dir>/<case>/calls lists every request: name, fault, token or none.
    cat > "$FL/forge.py" <<'PY'
import http.server, json, os, re, socketserver, subprocess, sys, threading, time
os.chdir(sys.argv[1])
TOKEN = "token " + open("token").read()
API = "/api/v1/repos/owner/repo"
class Case:
    def __init__(self, name):
        self.dir, self.rel, self.zip = name, None, b""
        self.plan = {w[0]: w[1:] for w in map(str.split, open(name + "/faults")) if w}
    def fault(self, what):
        p = self.plan.get(what) or ["ok"]
        return p[0][:-1] if p[0].endswith("+") else p.pop(0)
    def note(self):
        open(self.dir + "/release", "w").write("none" if not self.rel else "draft" if self.rel["draft"] else "published")
cases, lock = {}, threading.Lock()
class Forge(http.server.BaseHTTPRequestHandler):
    def log_message(self, *a): pass
    def send(self, code, body, part=None):
        b = body if isinstance(body, bytes) else json.dumps(body).encode()
        self.send_response(code); self.send_header("Content-Length", str(len(b))); self.end_headers()
        self.wfile.write(b[:part])
    def which(self, c, m, p):
        r = c.rel
        if p == API + "/releases": return {"GET": "list", "POST": "draft"}.get(m)
        if p.startswith(API + "/releases/tags/"): return "relcheck"
        if p.startswith(API + "/tags/"): return "tag" if r and not r["draft"] else "tagcheck"
        if p == API + "/releases/7/assets": return "upload"
        if p == API + "/releases/7/assets/9": return "asset"
        if p == API + "/releases/7": return {"GET": "state", "PATCH": "publish", "DELETE": "delete"}.get(m)
        if p.startswith("/owner/repo/releases/download/"): return "anon" if r and not r["draft"] else "back"
        if p.startswith("/owner/repo/raw/branch/main/"): return "feed"
    def answer(self, c, what, p, body, base):
        r, none = c.rel, (404, {"message": "not found"})
        if what == "list": return 200, [r] if r else []
        if what == "draft":
            c.rel = dict(json.loads(body), id=7, assets=[]); return 201, c.rel
        if what == "relcheck": return (200, r) if r and p.endswith("/" + r["tag_name"]) else none
        if what == "tag": return (200, {"name": r["tag_name"], "commit": {"sha": r["target_commitish"]}}) if p.endswith("/" + r["tag_name"]) else none
        if what == "feed":
            g = subprocess.run(["git", "--git-dir=" + c.dir + "/forge/owner/repo.git", "show", "main:" + p.split("/main/")[1]], capture_output=True)
            return none if g.returncode else (200, g.stdout)
        if not r: return none
        if what == "upload":
            name = self.path.split("name=")[1]; c.zip = body[body.index(b"\r\n\r\n") + 4:body.rindex(b"\r\n--")]
            r["assets"] = [{"id": 9, "name": name, "browser_download_url": base + "/owner/repo/releases/download/" + r["tag_name"] + "/" + name}]
            return 201, r["assets"][0]
        if what == "asset": return (200, r["assets"][0]) if r["assets"] else none
        if what == "state": return 200, r
        if what == "publish": r.update(json.loads(body)); return 200, r
        if what == "delete": c.rel = None; return 204, b""
        if what in ("anon", "back") and r["assets"] and p == r["assets"][0]["browser_download_url"][len(base):]: return 200, c.zip
        return none
    def serve(self):
        name = self.headers["Host"].split(".")[0]; p = self.path.split("?")[0]; m = self.command
        body = self.rfile.read(int(self.headers.get("Content-Length") or 0))
        with lock: c = cases.get(name) or cases.setdefault(name, Case(name))
        what = self.which(c, m, p) or "unknown"; f = c.fault(what); auth = self.headers.get("Authorization")
        open(c.dir + "/calls", "a").write("%s %s %s\n" % (what, f, "token" if auth == TOKEN else "wrong" if auth else "none"))
        self.close_connection = True
        if f == "drop": return
        if f.isdigit():
            return self.send(int(f), {} if f < "400" else b"<html><body>" + f.encode() + b" from the proxy</body></html>\n" if f > "500" else {"message": "", "url": "http://forge.invalid/api/swagger"})
        if auth != TOKEN and what in ("draft", "upload", "asset", "state", "publish", "delete", "back"): return self.send(401, {"message": "token is required"})
        code, good = self.answer(c, what, p, body, "http://" + self.headers["Host"]); c.note()
        if f == "lost": return
        if f == "other": good = {"tag": {"commit": {"sha": "0" * 40}}, "feed": {"versionCode": 90}}.get(what, b"another zip")
        if f == "half": good = good if isinstance(good, bytes) else json.dumps(good).encode()
        self.send(code, good, len(good) // 2 if f == "half" else None)
    do_GET = do_POST = do_PATCH = do_DELETE = serve
class Server(socketserver.ThreadingMixIn, socketserver.UnixStreamServer):
    daemon_threads = True; request_queue_size = 128
s = Server("sock", Forge); open("ready", "w").close()
threading.Thread(target=s.serve_forever, daemon=True).start()
while os.path.exists("ready"): time.sleep(0.2)
PY
    # curl: the real one on the forge's socket; its waits between retries are cut short where it takes parts of a second
    _d=1; curl -q --retry-delay 0.01 --version > /dev/null 2>&1 && _d=0.01
    cat > "$FL/bin/curl" <<EOF
#!/bin/sh
printf 'curl %s\n' "\$*" >> "\$C/argv"
! env | grep -qF -f "$FL/token" || echo "curl's environment" >> "\$C/leaks"
"$(command -v curl)" -q --unix-socket /proc/self/fd/9/sock "\$@" --retry-delay $_d 9< "$FL"
EOF
    printf '#!/bin/sh\necho "$*" >> "$C/sleeps"\n' > "$FL/bin/sleep"
    # git: the real one, but a clone, fetch, push or commit gets the fault of its turn in the case's faults file. drop: the
    # connection ends, nothing done; race: somebody else's commit reaches main first, the real push is then refused;
    # landed: the push is done, its reply is lost; landed-race: the same, and somebody else's commit follows on main;
    # full: the disk is full, nothing done
    cat > "$FL/bin/git" <<EOF
#!/bin/sh
g="$(command -v git)"
printf 'git %s\n' "\$*" >> "\$C/argv"
op=; for a in "\$@"; do case \$a in clone|fetch|push|commit) op=\$a; break ;; esac; done
[ -n "\$op" ] || exec "\$g" "\$@"
echo "\$op" >> "\$C/gitcalls"
f=\$(awk -v op="\$op" -v n="\$(grep -c "^\$op\\\$" "\$C/gitcalls")" '\$1 == op { print (n < NF) ? \$(n + 1) : (\$NF ~ /[+]\$/) ? \$NF : "ok" }' "\$C/faults")
foreign() {
    n=\$(grep -c "" "\$C/gitcalls"); export GIT_DIR="\$C/forge/owner/repo.git" GIT_INDEX_FILE="\$C/index.\$n"
    "\$g" read-tree main && b=\$(echo x | "\$g" hash-object -w --stdin) && "\$g" update-index --add --cacheinfo "100644,\$b,foreign\$n" &&
        c=\$("\$g" commit-tree -p main -m foreign "\$("\$g" write-tree)") && "\$g" update-ref refs/heads/main "\$c"
    unset GIT_DIR GIT_INDEX_FILE
}
case \${f%+} in
    drop) echo "fatal: unable to access 'http://forge.invalid/owner/repo.git/': Empty reply from server" >&2; exit 128 ;;
    race) foreign ;;
    full) echo "fatal: unable to write new index file: No space left on device" >&2; exit 128 ;;
    landed*)
        "\$g" "\$@" || exit 99
        [ "\$f" = landed ] || foreign
        echo "error: RPC failed; HTTP 504 curl 22 The requested URL returned error: 504" >&2
        echo "fatal: the remote end hung up unexpectedly" >&2; exit 1 ;;
esac
exec "\$g" "\$@"
EOF
    chmod +x "$FL/bin/curl" "$FL/bin/sleep" "$FL/bin/git"
    printf 'id=mod\nversion=v1.0 (100-abc-dev)\nversionCode=100\n' > "$FL/zip/module.prop"
    (cd "$FL/zip" && zip -q "$FL/module.zip" module.prop)
    # fl_seed <name>: a forge repo whose main has the conf read from stdin and an update feed at versionCode 90
    fl_seed() (
        export GIT_CONFIG_GLOBAL=/dev/null GIT_CONFIG_NOSYSTEM=1
        mkdir -p "$FL/$1/.forgejo" && cat > "$FL/$1/.forgejo/module-ci.conf" && cd "$FL/$1" &&
            printf '{"version": "v1.0-ci6", "versionCode": 90, "zipUrl": "x", "changelog": ""}\n' > .forgejo/update.json &&
            printf 'id=mod\nversion=v0.9\nversionCode=90\nupdateJson=x\n' > module.prop &&
            git init -q . && git add -A && git -c user.name=t -c user.email=t@example.invalid commit -qm seed &&
            git init -q --bare "$FL/$1.git" && git push -q "$FL/$1.git" HEAD:refs/heads/main
    )
    # fl_once <case dir>: one release job of the case
    fl_once() (
        unset GIT_DIR GIT_WORK_TREE GIT_CONFIG_COUNT MCI_ENV_CLEAN http_proxy https_proxy all_proxy HTTP_PROXY HTTPS_PROXY ALL_PROXY
        cd "$1/job" && env PATH="$FL/bin:$PATH" C="$1" TMPDIR="$1/tmp" GIT_CONFIG_NOSYSTEM=1 GIT_CONFIG_GLOBAL="$1/gitconfig" \
            SERVER_URL="http://${1##*/}.forge.invalid" REPOSITORY=owner/repo BASE_SHA="$(cat "$1/base")" RELEASE_TOKEN="$(cat "$FL/token")" \
            RUN_NUMBER=7 bash "$R/.forgejo/module-ci.sh" release "$1/work" > "$1/out" 2>&1
    )
    fl_git() { _g=$1; shift; GIT_CONFIG_NOSYSTEM=1 GIT_CONFIG_GLOBAL=/dev/null git --git-dir="$_g/forge/owner/repo.git" "$@" 2>/dev/null; }
    # fl_job <case dir>: the job (twice with FL_TWICE, the first one's traces kept aside), then what it left, in the file res
    fl_job() {
        if [ -n "${FL_TWICE:-}" ]; then
            fl_once "$1"; echo "$?" > "$1/first.rc"; for _f in out calls gitcalls; do mv "$1/$_f" "$1/first.$_f"; done; : > "$1/calls"; : > "$1/gitcalls"
        fi
        fl_once "$1"; _rc=$?
        {
            echo "fl_rc=$_rc"
            echo "fl_feed='$(fl_git "$1" show main:.forgejo/update.json -- | sed -n 's/.*"versionCode": \([0-9]*\).*/\1/p')'"
            echo "fl_updates=$(fl_git "$1" log --format=%s "$(cat "$1/base")..main" | grep -c '^update\.json: ')"
            echo "fl_foreign=$(fl_git "$1" ls-tree --name-only main | grep -c '^foreign')"
            echo "fl_leaks='$( (cat "$1/leaks" 2>/dev/null; cd "$1" && grep -rlF -f "$FL/token" argv out tmp job) | tr '\n' ' ')'"
        } > "$1/res"
    }
    # fl_case <case> [<faults line>...]: starts the case in the background; FL_SEED names its forge repo
    fl_case() {
        _c="$FL/$1"; shift
        mkdir -p "$_c/work/.ci-out" "$_c/job" "$_c/tmp" "$_c/forge/owner"
        cp -R "$FL/$FL_SEED.git" "$_c/forge/owner/repo.git"; git -C "$FL/$FL_SEED" rev-parse HEAD > "$_c/base"
        cp "$FL/module.zip" "$_c/work/.ci-out/"; echo x > "$_c/work/.ci-out/desc"
        printf '[url "file://%s/forge/"]\n\tinsteadOf = http://%s.forge.invalid/\n' "$_c" "${_c##*/}" > "$_c/gitconfig"
        printf '%s\n' "$@" > "$_c/faults"; : > "$_c/calls"; : > "$_c/gitcalls"; echo none > "$_c/release"
        fl_job "$_c" > "$_c/job.log" 2>&1 &
        fl_pids="$fl_pids $!"
    }
    # fl_row <row> <case> <green|red> <published|draft|none> <versionCode on main> [<what>=<n> | <what>~<n> | says:<text>]...:
    # how the job ended, what became of the release and the feed; <what>=<n>: a request, clone, fetch, push or commit made n times (~ at
    # most n times), updates: update.json commits on main, foreign: other people's commits there; says: a text in the job's log
    fl_row() {
        _n=$1; _c="$FL/$2"; _why=; fl_rc=none; fl_feed=; fl_updates=; fl_foreign=
        [ -f "$_c/res" ] && . "$_c/res"
        [ "$fl_rc" = 0 ] && _e=green || _e=red
        [ "$_e" = "$3" ] && grep -q '^==> release run 7 ' "$_c/out" || _why="$_why job $_e (exit $fl_rc);"
        [ "$(cat "$_c/release")" = "$4" ] || _why="$_why release: $(cat "$_c/release");"
        [ "$fl_feed" = "$5" ] || _why="$_why feed: $fl_feed;"
        shift 5
        for _w in "$@"; do
            case $_w in says:*) grep -qF -e "${_w#says:}" "$_c/out" || _why="$_why log lacks '${_w#says:}';"; continue ;; esac
            _k=${_w%%[=~]*}
            case $_k in updates) _h=$fl_updates ;; foreign) _h=$fl_foreign ;; *) _h=$(cat "$_c/calls" "$_c/gitcalls" | grep -c "^$_k\( \|\$\)") ;; esac
            case $_w in *=*) [ "$_h" -eq "${_w#*=}" ] ;; *) [ "$_h" -le "${_w#*~}" ] ;; esac || _why="$_why $_k: $_h times;"
        done
        if [ -z "$_why" ]; then ok "module-ci.sh release: $_n"; else bad "module-ci.sh release: $_n:$_why"; tail -n 4 "$_c/out" | sed 's/^/     /'; fi
    }
    python3 -I "$FL/forge.py" "$FL" > "$FL/forge.log" 2>&1 &
    fl_forge=$!; fl_pids=; _i=0
    while [ ! -e "$FL/ready" ] && [ "$_i" -lt 100 ]; do sleep 0.1; _i=$((_i + 1)); done
    echo 'ZIP_PREFIX=Mod' | fl_seed plain
    # a fork whose module.prop on main follows the release, with one more feed file of its own
    printf '%s\n' 'ZIP_PREFIX=Mod SYNC_ROOT_PROP=module.prop' \
        'release_files() { printf "%s %s %s\n" "$VERSION" "$VC" "$ZIP_SHA" > extra.txt; RELEASE_FILES=extra.txt; }' | fl_seed synced
    if [ ! -e "$FL/ready" ] || [ ! -d "$FL/plain.git" ] || [ ! -d "$FL/synced.git" ]; then
        bad "module-ci.sh release on a bad line: no forge or no fixture repo: $(tail -n 1 "$FL/forge.log")"
    else
        FL_SEED=plain
        fl_case clean
        fl_case list5xx 'list 503'
        fl_case asset5xx 'asset 500'
        fl_case tag5xx 'tag 500'
        fl_case tag5xx2 'tag 502 504'
        fl_case state5xx 'back other+' 'state 503'
        fl_case listdrop 'list drop'
        fl_case listhalf 'list half'
        fl_case assetdrop 'asset drop'
        fl_case tagdrop 'tag drop'
        fl_case taghalf 'tag half'
        fl_case statedrop 'back other+' 'state drop'
        fl_case clonedrop 'clone drop'
        fl_case checkdrop 'relcheck drop' 'tagcheck drop'
        fl_case check5xx 'relcheck 502' 'tagcheck 503'
        fl_case backdrop 'back half'
        fl_case fetchdrop 'fetch drop'
        fl_case fetchdrop2 'fetch drop drop'
        fl_case fetchpush 'fetch drop' 'push race'
        fl_case landed 'push landed'
        fl_case landedrace 'push landed-race'
        fl_case racelanded 'push race landed'
        fl_case landedold 'push landed' 'feed other+'
        fl_case landedfetch 'fetch ok drop' 'push landed'
        fl_case allonce 'list 503' 'asset drop' 'tag 500 half' 'fetch drop' 'push landed' 'anon half' 'feed drop'
        FL_SEED=synced
        fl_case syncrace 'push race'
        fl_case synclanded 'push landed'
        FL_SEED=plain
        fl_case draft5xx 'draft 503+'
        fl_case draftlost 'draft lost'
        fl_case upload5xx 'upload 503+'
        fl_case uploaddrop 'upload drop+'
        fl_case publish5xx 'publish 503+'
        fl_case publishlost 'publish lost'
        fl_case delete5xx 'back other+' 'delete 503+'
        fl_case list401 'list 401+'
        fl_case listgone 'list drop+'
        fl_case list5xxs 'list 503+'
        fl_case relthere 'relcheck 200+'
        fl_case tagthere 'tagcheck 200+'
        fl_case check401 'relcheck 401+'
        fl_case checkgone 'tagcheck drop+'
        fl_case asset404 'asset 404+'
        fl_case tag404 'tag 404+'
        fl_case taggone 'tag drop+'
        fl_case tag5xxs 'tag 500+'
        fl_case tagother 'tag other+'
        fl_case backother 'back other+'
        fl_case back404 'back 404+'
        fl_case anonlast 'anon drop half 503 404 ok'
        fl_case anonother 'anon 404+'
        fl_case feedlast 'feed drop 503 other other ok'
        fl_case feedother 'feed other+'
        fl_case pushlast 'push race race'
        fl_case pushnever 'push race+'
        fl_case fetchgone 'fetch drop+'
        fl_case fetchpushes 'fetch drop' 'push race+'
        fl_case commitfull 'commit full+'
        fl_case clonegone 'clone drop+'
        FL_TWICE=1
        fl_case again
        fl_case afterfail 'back other'
        FL_TWICE=
        # shellcheck disable=SC2086
        wait $fl_pids

        # an answer that says "try again" (5xx), then the good one: only the good one is used
        fl_row "a 5xx answer to the release list, then the good one: released" list5xx green published 100 updates=1
        fl_row "a 5xx answer to the read of the uploaded file's record, then the good one: released" asset5xx green published 100 updates=1
        fl_row "a 5xx answer to the read of the new tag, then the good one: the update feed offers the release" tag5xx green published 100 updates=1
        fl_row "two 5xx answers to the read of the new tag, then the good one: the update feed offers the release" tag5xx2 green published 100 updates=1
        fl_row "a failure before the publish, the draft's state answered with a 5xx first: the draft is deleted" state5xx red none 90 delete=1 publish=0
        fl_row "5xx answers to the checks for an existing release and tag, then the good ones: released" check5xx green published 100 draft=1
        # curl before 8.6.0 ends a retry with "Failed to truncate file" when the answer before it went to /dev/null
        grep -q -e '--retry ' "$FL/check5xx/argv" && ! grep -h -e '--retry ' "$FL"/*/argv | grep -q -e '-o /dev/null' &&
            ok "module-ci.sh release: no request that is retried writes its answer to /dev/null" || bad "module-ci.sh release: a retried request writes to /dev/null, an older curl cannot empty that"
        # one connection that ends without the whole answer
        fl_row "the read of the release list dropped once: released" listdrop green published 100 updates=1
        fl_row "the release list cut off in the middle once: released" listhalf green published 100 updates=1
        fl_row "the read of the uploaded file's record dropped once: released" assetdrop green published 100 updates=1
        fl_row "the read of the new tag dropped once: the update feed offers the release" tagdrop green published 100 updates=1
        fl_row "the answer for the new tag cut off in the middle once: the update feed offers the release" taghalf green published 100 updates=1
        fl_row "a failure before the publish, the read of the draft's state dropped once: the draft is deleted" statedrop red none 90 delete=1 publish=0
        fl_row "the clone of main dropped once: released" clonedrop green published 100 draft=1 updates=1
        fl_row "the checks for an existing release and tag dropped once each: released" checkdrop green published 100 draft=1
        fl_row "the download back of the draft's zip cut off once: released" backdrop green published 100 upload=1
        # the loop for the update feed: a fetch that fails uses up one of its three tries
        fl_row "the fetch of main dropped once after the publish: the next try pushes the update feed" fetchdrop green published 100 fetch=2 push=1 updates=1
        fl_row "the fetch of main dropped twice after the publish: the last try pushes the update feed" fetchdrop2 green published 100 fetch=3 push=1 updates=1
        fl_row "one dropped fetch and one refused push after the publish: the last try pushes the update feed" fetchpush green published 100 fetch=3 push=2 updates=1 foreign=1
        # a push of the update feed that is on main although it reported an error
        fl_row "a push of update.json that landed with its reply lost: done at the next try, one commit on main" landed green published 100 updates=1
        fl_row "a landed push with its reply lost and another commit on main after it: done, that commit kept" landedrace green published 100 updates=1 foreign=1
        fl_row "a refused push, then one that landed with its reply lost: done at the last try" racelanded green published 100 updates=1 foreign=1
        fl_row "a landed push with its reply lost, then a dropped fetch: done at the last try" landedfetch green published 100 updates=1
        fl_row "a landed push with its reply lost, the update feed stays old: red after five reads, the release is kept" landedold \
            red published 100 feed=5 updates=1 delete=0 "says:answers versionCode '90', expected 100"
        fl_row "a landed push with its reply lost, with a synced module.prop and one more feed file: done at the next try" synclanded green published 100 updates=1
        fl_row "5xx answers, cut and dropped connections and a lost push reply in one release: released, every change sent once" allonce \
            green published 100 draft=1 upload=1 publish=1 delete=0 updates=1

        # what must stay: a release without a fault, and one whose loops need all their tries
        fl_row "without a fault: each change is sent once, one update.json commit" clean green published 100 draft=1 upload=1 publish=1 delete=0 fetch=1 push=1 updates=1
        [ -s "$FL/clean/calls" ] && ! awk '$1 == "anon" || $1 == "feed" { if ($3 != "none") b = 1; n++; next } $3 != "token" { b = 1 } END { exit !(b || n < 2) }' "$FL/clean/calls" &&
            ok "module-ci.sh release: the public download and the update feed are read without the token, every other request has it" ||
            bad "module-ci.sh release: token on the wrong requests: $(tr '\n' ';' < "$FL/clean/calls")"
        fl_row "the public download fails four times, the fifth is good: released" anonlast green published 100 updates=1
        fl_row "the update feed is right only at the fifth read: released" feedlast green published 100 updates=1
        fl_row "two refused pushes of update.json: the third lands on the new tip" pushlast green published 100 fetch=3 push=3 updates=1 foreign=2
        fl_row "a refused push with a synced module.prop and one more feed file: made again" syncrace green published 100 push=2 updates=1 foreign=1
        _s=$(for _f in module.prop extra.txt; do fl_git "$FL/syncrace" show "main:$_f" --; done | tr '\n' ' ')
        case $_s in "id=mod version=v1.0 (100-abc-dev)-ci7 versionCode=100 updateJson=http://syncrace.forge.invalid/owner/repo/raw/branch/main/.forgejo/update.json v1.0 (100-abc-dev)-ci7 100 "*)
            ok "module-ci.sh release: the synced module.prop and the additional feed file on main are the release's after a refused push" ;;
        *) bad "module-ci.sh release: synced module.prop and additional feed file after a refused push: $_s" ;; esac
        # a request that changes something is sent once, whatever comes back
        fl_row "a 5xx answer to the draft request: sent once, named in the log" draft5xx red none 90 draft=1 upload=0 delete=0 "says:failed or its reply was lost; the forge may hold that draft"
        fl_row "a draft made with its reply lost: sent once, named in the log" draftlost red draft 90 draft=1 upload=0 delete=0 "says:failed or its reply was lost; the forge may hold that draft"
        fl_row "a 5xx answer to the upload: sent once, the draft is deleted" upload5xx red none 90 draft=1 upload=1 publish=0 delete=1 "says:deleting draft release 7"
        fl_row "a dropped upload: sent once, the draft is deleted" uploaddrop red none 90 draft=1 upload=1 publish=0 delete=1 "says:deleting draft release 7"
        fl_row "a 5xx answer to the publish: sent once, the draft is deleted" publish5xx red none 90 publish=1 delete=1 push=0 "says:deleting draft release 7"
        fl_row "a publish that was made with its reply lost: sent once, the release is kept" publishlost red published 90 publish=1 delete=0 push=0 "says:release 7 not deleted"
        fl_row "a 5xx answer to the deletion of the draft: sent once" delete5xx red draft 90 delete=1 "says:downloaded asset sha256 differs"
        # a real failure before the publish: red with its reason, nothing published, no draft left
        fl_row "the release list answers 401: nothing made" list401 red none 90 draft=0 "says:ERROR: release list unreadable"
        fl_row "the release list never answers: nothing made" listgone red none 90 draft=0 "says:ERROR: release list unreadable"
        fl_row "the release list answers only 5xx: nothing made" list5xxs red none 90 draft=0 "says:ERROR: release list unreadable"
        fl_row "the release exists: nothing made" relthere red none 90 draft=0 "says:ERROR: release v1.0-100-abc-dev-ci7 exists (or the check failed)"
        fl_row "the tag exists: nothing made" tagthere red none 90 draft=0 "says:ERROR: tag v1.0-100-abc-dev-ci7 exists (or the check failed)"
        fl_row "the check for the release answers 401: nothing made" check401 red none 90 draft=0 "says:ERROR: release v1.0-100-abc-dev-ci7 exists (or the check failed)"
        fl_row "the check for the tag never answers: nothing made" checkgone red none 90 draft=0 "says:ERROR: tag v1.0-100-abc-dev-ci7 exists (or the check failed)"
        fl_row "the clone of main never works: nothing made" clonegone red none 90 list=0 draft=0 "says:Empty reply from server"
        fl_row "the uploaded file's record is a 404: the draft is deleted" asset404 red none 90 publish=0 delete=1 "says:returned error: 404"
        fl_row "the draft's zip comes back with other content: the draft is deleted" backother red none 90 publish=0 delete=1 "says:ERROR: downloaded asset sha256 differs"
        fl_row "the download back of the draft's zip is a 404: the draft is deleted" back404 red none 90 publish=0 delete=1 "says:returned error: 404"
        # a real failure after the publish: red with its reason, the release is kept
        fl_row "the new tag is a 404: red, the release is kept" tag404 red published 90 delete=0 push=0 "says:returned error: 404"
        fl_row "the read of the new tag never answers: red, the release is kept" taggone red published 90 delete=0 push=0 "says:Empty reply from server"
        fl_row "the read of the new tag answers only 5xx: red, the release is kept" tag5xxs red published 90 delete=0 push=0 "says:returned error: 500"
        fl_row "the new tag is at another commit: red, the release is kept" tagother red published 90 delete=0 push=0 "says:ERROR: published tag v1.0-100-abc-dev-ci7 points at 0000000000"
        fl_row "the public download never works: red, the release is kept" anonother red published 90 delete=0 push=0 "says:ERROR: anonymous download of http://"
        fl_row "the fetch of main never works after the publish: red after its three tries at most, the release is kept" fetchgone red published 90 fetch~3 push=0 delete=0 "says:Empty reply from server"
        fl_row "the commit of update.json fails: red with its reason, no push and no wait for the update feed, the release is kept" commitfull \
            red published 90 push=0 feed=0 delete=0 "says:No space left on device"
        fl_row "the push of update.json is refused three times: red, the release is kept" pushnever red published 90 push=3 updates=0 delete=0 "says:ERROR: push of update.json failed 3 times"
        fl_row "a dropped fetch and then only refused pushes: red after three tries at most, the release is kept" fetchpushes red published 90 fetch~3 push~2 updates=0 delete=0
        fl_row "the update feed stays old: red after five reads, the release is kept" feedother red published 100 feed=5 push=1 delete=0 "says:answers versionCode '90', expected 100"
        # the job started again
        fl_row "a finished release started again: red, nothing sent a second time" again red published 100 draft=0 publish=0 delete=0 push=0 updates=1 "says:ERROR: release v1.0-100-abc-dev-ci7 exists (or the check failed)"
        fl_row "started again after a failure before the publish: released" afterfail green published 100 draft=1 publish=1 delete=0 updates=1
        # the token of all the cases above: never in arguments, in curl's environment, in the log or in a file left behind
        _l=; for _f in "$FL"/*/res; do fl_leaks=unread; . "$_f"; [ -z "$fl_leaks" ] || { _f=${_f%/res}; _l="$_l ${_f##*/}: $fl_leaks"; }; done
        [ -z "$_l" ] && [ -s "$FL/clean/argv" ] && [ -s "$FL/taggone/argv" ] &&
            ok "module-ci.sh release: with and without faults the token is in no argument, output or file that stays" || bad "module-ci.sh release: the token is left in:$_l"
        # release-check.sh reads the same forge without a token
        : > "$FL/clean/calls"
        fl_check() { env PATH="$FL/bin:$PATH" C="$FL/clean" TMPDIR="$FL/clean/tmp" SERVER_URL=http://clean.forge.invalid REPOSITORY=owner/repo bash "$R/.forgejo/release-check.sh" "$1" > "$FL/check.out" 2>&1; }
        fl_check v1.0-100-abc-dev-ci7 && [ "$(grep -c '^ok ' "$FL/check.out")" = 4 ] && [ "$(cut -d' ' -f1,3 "$FL/clean/calls" | tr '\n' ' ')" = "relcheck none anon none feed none " ] &&
            ok "release-check.sh: passes on what module-ci.sh released, without a token" || { bad "release-check.sh on a release of module-ci.sh: $(tr '\n' ';' < "$FL/clean/calls")"; cat "$FL/check.out"; }
        ! fl_check v0.9 && grep -q '^FAIL release v0.9 not found$' "$FL/check.out" &&
            ok "release-check.sh: a release that does not exist fails with its reason" || { bad "release-check.sh: a release that does not exist"; cat "$FL/check.out"; }
    fi
    rm -f "$FL/ready"; kill "$fl_forge" 2>/dev/null; wait "$fl_forge" 2>/dev/null
else
    skp "module-ci.sh release on a bad line (bash/python3/git/zip/unzip or a curl with --unix-socket missing)"
fi

# --- release-check.sh against an offline fake forge: a curl stub answers the release, its zip and the update feed
if have bash && have python3 && have zip && have unzip && have sha256sum; then
    RC="$W/relcheck"; mkdir -p "$RC/stub" "$RC/zip"
    printf '#!/bin/sh\no=; prev=; u=\nfor a in "$@"; do [ "$prev" = -o ] && o=$a; prev=$a; u=$a; done\ncase $u in\n    *"/api/v1/repos/owner/repo/releases/tags/v1-ci7") src=$RC/release.json ;;\n    https://forge.invalid/dl/Mod-v1-ci7.zip) src=${RC_ZIP:-$RC/Mod.zip} ;;\n    https://forge.invalid/owner/repo/raw/branch/main/.forgejo/update.json) src=$RC/update.json ;;\n    *) exit 22 ;;\nesac\ncp "$src" "$o"\n' > "$RC/stub/curl"
    chmod +x "$RC/stub/curl"
    feed=https://forge.invalid/owner/repo/raw/branch/main/.forgejo/update.json
    printf 'id=mod\nversion=v1-ci7\nversionCode=105\nupdateJson=%s\n' "$feed" > "$RC/zip/module.prop"
    (cd "$RC/zip" && zip -q "$RC/Mod.zip" module.prop)
    zsha=$(sha256sum "$RC/Mod.zip" | cut -d' ' -f1)
    # zips whose module.prop disagrees with the release text: another versionCode, another updateJson
    printf 'id=mod\nversion=v1-ci7\nversionCode=104\nupdateJson=%s\n' "$feed" > "$RC/zip/module.prop"
    (cd "$RC/zip" && zip -q "$RC/Propvc.zip" module.prop); pvsha=$(sha256sum "$RC/Propvc.zip" | cut -d' ' -f1)
    printf 'id=mod\nversion=v1-ci7\nversionCode=105\nupdateJson=https://forge.invalid/other.json\n' > "$RC/zip/module.prop"
    (cd "$RC/zip" && zip -q "$RC/Propfeed.zip" module.prop); pfsha=$(sha256sum "$RC/Propfeed.zip" | cut -d' ' -f1)
    # rc_case <name> <draft> <sha in the text> <feed versionCode> <feed zip name> [<assets of the zip's name> [<versionCode
    # line of the text head, - for none> [<zip served>]]]: runs the check, sets rc_rc
    rc_case() {
        python3 -I -c 'import json,sys
d, sha, feed, n, hvc = sys.argv[1:6]
body = "Built by module-release #7 from 0123456789ab (x).\n%ssha256 %s  Mod-v1-ci7.zip\nupdateJson %s\n\n### Fork fixes\nversionCode 900" % ("" if hvc == "-" else "versionCode %s\n" % hvc, sha, feed)
print(json.dumps({"draft": d == "1", "body": body, "assets": [{"name": "Mod-v1-ci7.zip", "browser_download_url": "https://forge.invalid/dl/Mod-v1-ci7.zip"}] * int(n)}))' \
            "$2" "$3" "$feed" "${6:-1}" "${7:-105}" > "$RC/release.json"
        printf '{"version": "v", "versionCode": %s, "zipUrl": "https://forge.invalid/owner/repo/releases/download/%s"}\n' "$4" "$5" > "$RC/update.json"
        env PATH="$RC/stub:$PATH" RC="$RC" RC_ZIP="$RC/${8:-Mod.zip}" TMPDIR="$RC" SERVER_URL=https://forge.invalid REPOSITORY=owner/repo \
            bash "$R/.forgejo/release-check.sh" v1-ci7 > "$RC/$1.out" 2>&1
        rc_rc=$?
    }
    rc_case good 0 "$zsha" 105 v1-ci7/Mod-v1-ci7.zip
    [ "$rc_rc" -eq 0 ] && [ "$(grep -c '^ok ' "$RC/good.out")" = 4 ] && grep -q '^ok   update feed offers this release, versionCode 105$' "$RC/good.out" &&
        ok "release-check.sh: a release whose text, zip and update feed agree passes" || { bad "release-check.sh good release (rc=$rc_rc)"; cat "$RC/good.out"; }
    rc_case newer 0 "$zsha" 106 v1-ci8/Mod-v1-ci8.zip
    [ "$rc_rc" -eq 0 ] && grep -q '^ok   update feed offers a newer release, versionCode 106 ' "$RC/newer.out" &&
        ok "release-check.sh: an update feed already at a newer release passes" || { bad "release-check.sh newer feed (rc=$rc_rc)"; cat "$RC/newer.out"; }
    for c in "badsha 0 $(printf '%064d' 0) 105 v1-ci7/Mod-v1-ci7.zip|downloads with sha256" "draft 1 $zsha 105 v1-ci7/Mod-v1-ci7.zip|is a draft" \
             "feedvc 0 $zsha 104 v1-ci7/Mod-v1-ci7.zip|offers this release with versionCode 104" "feedold 0 $zsha 104 v1-ci6/Mod-v1-ci6.zip|not above this release" \
             "feedsame 0 $zsha 105 v1-ci6/Mod-v1-ci6.zip|not above this release" "propvc 0 $pvsha 105 v1-ci7/Mod-v1-ci7.zip 1 105 Propvc.zip|module.prop versionCode '104'" \
             "propfeed 0 $pfsha 105 v1-ci7/Mod-v1-ci7.zip 1 105 Propfeed.zip|module.prop updateJson" "twoassets 0 $zsha 105 v1-ci7/Mod-v1-ci7.zip 2|has 2 assets" \
             "headnovc 0 $zsha 105 v1-ci7/Mod-v1-ci7.zip 1 -|text lacks a versionCode"; do
        # shellcheck disable=SC2086
        rc_case ${c%%|*}
        n=${c%% *}
        [ "$rc_rc" -eq 1 ] && grep -q "^FAIL .*${c#*|}" "$RC/$n.out" && ok "release-check.sh: $n fails with its reason" ||
            { bad "release-check.sh $n (rc=$rc_rc)"; cat "$RC/$n.out"; }
    done
else
    skp "release-check.sh (bash/python3/zip/unzip/sha256sum missing)"
fi

# --- module-release.yml: the job builds the dispatched commit even when main has moved since. The
# steps whose run text clones or calls `module-ci.sh build` (the merged tree for the kernel modules
# and the build) run against local bare repos: the fork's main has a commit after BASE_SHA, the
# upstream has a commit the dispatched one lacks (never merged by the job). The fixture's .forgejo/module-ci.sh is
# a marker script that records which commit's copy ran; the real pipeline is never reachable from
# here, and git may use the file protocol only. Run blocks are read without PyYAML.
wf_dispatched() {
    _wf=$W/workflow
    mkdir -p "$_wf/job" "$_wf/forge/owner" "$_wf/seed/.forgejo" "$_wf/seed/kernel/src" || return 1
    git init -q --bare "$_wf/forge/owner/repo.git" && git init -q --bare "$_wf/up.git" && git init -q "$_wf/seed" || return 1
    printf 'UPSTREAM_URL=file://%s/up.git\nUPSTREAM_BRANCH=main\n' "$_wf" > "$_wf/seed/.forgejo/module-ci.conf"
    for _c in dispatched later-on-main; do
        printf '#!/bin/sh\necho "%s $*" >> "$MARKER_LOG"\n' "$_c" > "$_wf/seed/.forgejo/module-ci.sh"
        printf '%s\n' "$_c" > "$_wf/seed/kernel/src/version"
        (cd "$_wf/seed" && git add -A && git -c user.name=t -c user.email=t@example.invalid commit -qm "$_c") || return 1
        [ "$_c" = dispatched ] && _base=$(git -C "$_wf/seed" rev-parse HEAD)
    done
    git -C "$_wf/seed" push -q "$_wf/forge/owner/repo.git" HEAD:refs/heads/main || return 1
    # upstream has a commit the dispatched one lacks: the job must not fetch or merge it
    (cd "$_wf/seed" && git checkout -q -b up "$_base" && echo up > up-only && git add up-only &&
     git -c user.name=t -c user.email=t@example.invalid commit -qm up-only && git push -q "$_wf/up.git" up:refs/heads/main) > /dev/null 2>&1 ||
        return 1
    python3 -I - "$R/.forgejo/workflows/module-release.yml" > "$_wf/steps.sh" <<'PY'
import re, sys
steps, cur = [], None
for l in open(sys.argv[1]).read().split("\n"):
    if re.match(r"^      - name:", l):
        cur = {"run": [], "in": False}; steps.append(cur); continue
    if cur is None:
        continue
    if re.match(r"^        run: \|\s*$", l):
        cur["in"] = True; continue
    m = re.match(r"^        run: (.+)$", l)
    if m:
        cur["run"].append(m.group(1)); continue
    if cur["in"]:
        if l.startswith("          ") or not l.strip():
            cur["run"].append(l[10:])
        else:
            cur["in"] = False
for st in steps:
    text = "\n".join(st["run"])
    if "git clone" in text or "module-ci.sh build" in text:
        print("(\n" + text + "\n)")
PY
    : > "$_wf/marker.log"
    (cd "$_wf/job" && env GIT_ALLOW_PROTOCOL=file SERVER_URL="file://$_wf/forge" REPOSITORY=owner/repo BASE_SHA="$_base" \
        MARKER_LOG="$_wf/marker.log" sh "$_wf/steps.sh") > "$_wf/out.log" 2>&1 || { tail -n 2 "$_wf/out.log"; return 1; }
    [ "$(git -C "$_wf/job/pre" rev-parse HEAD)" = "$_base" ] && [ "$(git -C "$_wf/job/src" rev-parse HEAD)" = "$_base" ] &&
        [ "$(cat "$_wf/job/lkm/tree")" = "$(git -C "$_wf/seed" rev-parse "$_base:kernel/src")" ] &&
        [ "$(cat "$_wf/marker.log")" = "dispatched build src" ] ||
        { echo "pre $(git -C "$_wf/job/pre" log -1 --format=%s 2>&1), src $(git -C "$_wf/job/src" log -1 --format=%s 2>&1), ran: $(tr '\n' ';' < "$_wf/marker.log")"; return 1; }
}
if have python3 && have git; then
    check "module-release.yml: kernel modules, checkout and build use the dispatched commit after main moved, upstream not merged" wf_dispatched
else
    skp "module-release.yml dispatched-commit check (python3/git missing)"
fi
# one release at a time (two runs would read the same published versionCode), a running one is never cancelled
awk '/^concurrency:/ { on = 1; next } on && /^[^ ]/ { on = 0 } on' "$R/.forgejo/workflows/module-release.yml" > "$W/concurrency"
grep -qE '^  group: [^ ]+' "$W/concurrency" && grep -qx '  cancel-in-progress: false' "$W/concurrency" &&
    ok "module-release.yml: one release run at a time, a running one is not cancelled" || bad "module-release.yml: no top-level concurrency group with cancel-in-progress: false"

# every step image or action of the release workflow is pinned: a docker:// image by @sha256 digest, an action by a
# full commit sha (a tag can be re-pushed and change what builds the release)
unpinned_uses() {
    _n=0
    for _f in "$R"/.forgejo/workflows/*.yml; do
        grep -nE '^[[:space:]-]*uses:' "$_f" > "$W/uses" || continue
        while IFS= read -r _l; do
            _n=$((_n + 1))
            _v=$(printf '%s\n' "$_l" | sed -E 's/^[0-9]+:[[:space:]-]*uses:[[:space:]]*//; s/[[:space:]]+#.*$//')
            case $_v in
                docker://*@sha256:*) printf '%s\n' "${_v##*@sha256:}" | grep -qxE '[0-9a-f]{64}' && continue ;;
                docker://*) ;;
                *@*) printf '%s\n' "${_v##*@}" | grep -qxE '[0-9a-f]{40}' && continue ;;
            esac
            echo "${_f#"$R"/}:${_l%%:*}: $_v"; return 1
        done < "$W/uses"
    done
    [ "$_n" -gt 0 ] || { echo "no uses: lines found"; return 1; }
}
check "module-release.yml: every step image and action is pinned by digest or commit" unpinned_uses

# --- the version text of the drivers: kernel/src/Makefile adds the number of commits it finds in the clone around it. The
# steps of module-release.yml up to the last driver build run in order, on a local forge: a run step in bash, a docker step
# as the runner starts its container (the entrypoint as one word, args split as a shell does, in the workspace, with the
# variables and outputs of earlier steps) but with a PATH that has no git, or a git that refuses the folder of another owner.
# The real nomount-lkm.sh runs whole, /opt/ddk lies in the test folder. make stands in for kbuild: it reads the real Makefile
# as kbuild does (src, srctree, variables of the command line and the environment) and writes the version the real nomount.h
# then has into nomount.ko. From 6.13 on kbuild runs in the module's folder and src is "./." there: the Makefile then looks
# for a clone around the kernel, not around the module, so only a number that is handed over reaches such a driver.
if have bash && have python3 && have git && have make && [ -n "$CC" ]; then
    V="$W/driver-version"; mkdir -p "$V/bin" "$V/nogit" "$V/refuses" "$V/ddk" "$V/home" "$V/forge/owner"
    vgit() { GIT_AUTHOR_NAME=t GIT_AUTHOR_EMAIL=t@example.invalid GIT_COMMITTER_NAME=t GIT_COMMITTER_EMAIL=t@example.invalid \
        GIT_CONFIG_NOSYSTEM=1 GIT_CONFIG_GLOBAL=/dev/null GIT_ALLOW_PROTOCOL=file git "$@"; }
    # kb <folder with the Makefile> <src> <srctree> [VAR=value ...]: the version text of a driver built from there
    cat > "$V/bin/kb" <<EOF
#!/bin/sh
dir=\$1 src=\$2 top=\$3; shift 3
n=\$#; while [ "\$n" -gt 0 ]; do a=\$1; shift; case \$a in M=*|O=*) ;; [A-Za-z]*=*) set -- "\$@" "\$a" ;; esac; n=\$((n - 1)); done
flags=\$(printf 'include %s/Makefile\n\$(info FLAGS \$(filter -D%%,\$(ccflags-y) \$(KCFLAGS) \$(CFLAGS_MODULE)))\nall: ;@:\n' "\$dir" |
    '$(command -v make)' -s -f - "\$@" src="\$src" srctree="\$top" all) || exit 2
eval "set -- \$(printf '%s\n' "\$flags" | sed -n 's/^FLAGS//p')"
{ sed '/^#[[:space:]]*include[[:space:]]*</d' "\$dir/nomount.h"; echo 'VERSION_IS NOMOUNT_VERSION'; } |
    '$CC' -E -P -I"\$dir" -DLINUX_VERSION_CODE=0 '-DKERNEL_VERSION(a,b,c)=1' '-DIS_ENABLED(x)=0' "\$@" -x c - |
    sed -n 's/^VERSION_IS//p' | sed 's/"[[:space:]]*"//g; s/^[[:space:]]*"//; s/"[[:space:]]*\$//'
EOF
    cat > "$V/bin/make" <<EOF
#!/bin/sh
M= C=.
p=; for a; do [ "\$p" = -C ] && C=\$a; p=\$a; case \$a in M=*) M=\${a#M=} ;; esac; done
[ -n "\$M" ] || exit 0
cd "\$C" && C=\$PWD && cd "\$M" && M=\$PWD || exit 2
k=\${C##*/}; k=\${k%-kg*}; k=\${k##*-}
if [ "\${k%%.*}" -gt 6 ] || { [ "\${k%%.*}" -eq 6 ] && [ "\${k#*.}" -ge 13 ]; }; then s=./.; else s=\$M; cd "\$C"; fi
v=\$('$V/bin/kb' "\$M" "\$s" "\$C" "\$@") && [ -n "\$v" ] || exit 2
echo "\$v" > "\$M/nomount.ko"; echo "\$v" > "\$M/nomount.o"
EOF
    printf '#!/bin/sh\nexit 0\n' > "$V/bin/llvm-strip"; cp "$V/bin/llvm-strip" "$V/bin/llvm-nm"
    printf '#!/bin/sh\ncase "$1 $2" in "-F version") cat "$3" ;; esac\nexit 0\n' > "$V/bin/modinfo"; chmod +x "$V/bin/"*
    # every command of this host but git
    (IFS=:; for d in $PATH; do [ -d "$d" ] && ln -s "$d"/* "$V/nogit/" 2>/dev/null; done; rm -f "$V/nogit"/git "$V/nogit"/git-*)
    printf '#!/bin/sh\nGIT_TEST_ASSUME_DIFFERENT_OWNER=1 GIT_CONFIG_NOSYSTEM=1 GIT_CONFIG_GLOBAL=/dev/null exec "%s" "$@"\n' "$(command -v git)" > "$V/refuses/git"; chmod +x "$V/refuses/git"
    for kmi in $(sed -n 's/^ *args: .*nomount-lkm\.sh \([^ ]*\) .*/\1/p' "$R/.forgejo/workflows/module-release.yml"); do
        t="$V/ddk/src/${kmi%-kg*}/scripts"; mkdir -p "$t/mod" "$V/ddk/kdir/$kmi"; : > "$t/mod/modpost.c"; cp "$V/bin/llvm-strip" "$t/config"
        printf '0x00000000\tdput\tvmlinux\tEXPORT_SYMBOL\t\n' > "$V/ddk/kdir/$kmi/Module.symvers"; : > "$V/ddk/kdir/$kmi/Makefile"
    done
    # the forge: the dispatched commit is a merge, main has moved on since. $V itself is a repository without an origin,
    # where the Makefile's way up ends: one that holds the test folder is not taken
    vgit init -q "$V" 2>/dev/null; vgit init -q "$V/seed" 2>/dev/null
    cp -r "$R/kernel" "$R/.forgejo" "$V/seed/"; sed -i "s,/opt/ddk,$V/ddk,g" "$V/seed/.forgejo/nomount-lkm.sh"
    (cd "$V/seed" && vgit checkout -q -b main && vgit add -A && vgit commit -qm one && vgit checkout -q -b side && vgit commit -q --allow-empty -m side &&
        vgit checkout -q main && vgit commit -q --allow-empty -m two && vgit merge -q --no-ff -m merge side && vgit tag dispatched &&
        vgit commit -q --allow-empty -m later && vgit clone -q --bare . "$V/forge/owner/nomount.git") > "$V/seed.log" 2>&1
    base=$(vgit -C "$V/seed" rev-parse dispatched); bare=$(sed -n 's/^#define NOMOUNT_BASE_VERSION "\(.*\)"$/\1/p' "$R/kernel/src/nomount.h")
    cat > "$V/steps.py" <<'PY'
# steps.py <workflow> <job folder> <forge> <commit> <PATH of the containers> <their /opt/ddk> <their HOME> [<only this image>]
import os, re, shlex, subprocess, sys
wf, job, forge, commit, cpath, ddk, home = sys.argv[1:8]
only = sys.argv[8] if len(sys.argv) > 8 else None

def scalar(rest, lines, i, ind):
    if rest[:1] in ("|", ">"):
        body = []
        while i < len(lines) and (not lines[i].strip() or len(lines[i]) - len(lines[i].lstrip()) > ind):
            body.append(lines[i]); i += 1
        cut = min([len(l) - len(l.lstrip()) for l in body if l.strip()] or [0])
        body = [l[cut:] for l in body]
        return ("\n" if rest[0] == "|" else " ").join(body).rstrip() + "\n", i
    if rest[:1] in ("'", '"'):
        return rest[1:rest.index(rest[0], 1)], i
    return re.sub(r"\s+#.*$", "", rest), i

lines, steps, i, sub = open(wf).read().split("\n"), [], 0, None
while i < len(lines):
    l = lines[i]; i += 1
    if re.match(r"      - ", l):
        steps.append({}); l = l.replace("- ", "  ", 1)
    m = re.match(r"( *)([\w-]+):\s*(.*)$", l)
    if not steps or not m:
        continue
    ind, key = len(m.group(1)), m.group(2)
    if ind == 8 and not m.group(3):
        sub = steps[-1].setdefault(key, {})
        continue
    if ind not in (8, 10):
        continue
    value, i = scalar(m.group(3), lines, i, ind)
    (steps[-1] if ind == 8 else sub)[key] = value

last = max(n for n, s in enumerate(steps) if s.get("uses", "").startswith("docker://"))
github = {"workspace": job, "sha": commit, "server_url": "file://" + forge, "repository": "owner/nomount", "run_number": "7", "ref": "refs/heads/main", "ref_name": "main"}
shared, outputs = {}, {}

def keep(path, into):
    text = open(path).read().split("\n"); n = 0
    while n < len(text):
        m = re.match(r"([\w-]+)(=|<<)(.*)$", text[n]); n += 1
        if not m:
            continue
        if m.group(2) == "=":
            into[m.group(1)] = m.group(3); continue
        end = text.index(m.group(3), n); into[m.group(1)] = "\n".join(text[n:end]); n = end + 1

for step in steps[:last + 1]:
    env = dict(shared)
    # the runner knows a step's own env: in its script only, not in the args of a docker step
    def fill(text, known=shared):
        def one(m):
            e = m.group(1).split(".")
            if e[0] == "github" and len(e) == 2 and e[1] in github: return github[e[1]]
            if e[0] == "env" and len(e) == 2: return known.get(e[1], "")
            if e[0] == "steps" and len(e) == 4 and e[2] == "outputs": return outputs.get(e[1], {}).get(e[3], "")
            sys.exit("this test does not know the expression " + m.group(0))
        return re.sub(r"\$\{\{\s*(.*?)\s*\}\}", one, text)
    env.update({k: fill(v) for k, v in step.get("env", {}).items()})
    files = {"ENV": os.path.join(home, "env"), "OUTPUT": os.path.join(home, "output")}
    for f in files.values(): open(f, "w").close()
    for p in ("GITHUB_", "FORGEJO_"):
        env.update({p + "WORKSPACE": job, p + "SHA": commit, p + "REPOSITORY": "owner/nomount", p + "SERVER_URL": "file://" + forge, p + "ENV": files["ENV"], p + "OUTPUT": files["OUTPUT"]})
    if "run" in step:
        env = {"PATH": os.environ["PATH"], "HOME": home, "GIT_CONFIG_NOSYSTEM": "1", "GIT_ALLOW_PROTOCOL": "file", **env}
        cmd = ["bash", "--noprofile", "--norc", "-e", "-o", "pipefail", "-c", fill(step["run"], env)]
    elif step.get("uses", "").startswith("docker://"):
        kmi = re.match(r"docker://[^@]*:([^:@]+)(@|$)", step["uses"]).group(1)
        if only and kmi != only:
            continue
        env = {"PATH": cpath, "HOME": home, "KDIR": ddk + "/kdir/" + kmi, **env}
        cmd = [e for e in [fill(step["with"].get("entrypoint", ""))] if e] + shlex.split(fill(step["with"]["args"]))
    else:
        continue
    if subprocess.run(cmd, cwd=os.path.join(job, fill(step.get("working-directory", "."))), env=env, stdin=subprocess.DEVNULL).returncode:
        sys.exit("step failed: " + step.get("name", "?"))
    keep(files["ENV"], shared); keep(files["OUTPUT"], outputs.setdefault(step.get("id", ""), {}))
PY
    # v_job <name> <PATH of the containers> [<only this image>]
    v_job() {
        mkdir -p "$V/$1"
        python3 -I "$V/steps.py" "$R/.forgejo/workflows/module-release.yml" "$V/$1" "$V/forge" "$base" "$2" "$V/ddk" "$V/home" ${3:+"$3"} > "$V/$1.log" 2>&1
    }
    # the version texts of the drivers in a folder, each once
    v_texts() { cat "$1"/*.ko 2>/dev/null | sort -u; }
    v_job job "$V/bin:$V/nogit"; rc=$?
    # what a build inside the clone says: the Makefile itself, on the clone the drivers were built from
    J="$V/job"; count=$(vgit -C "$V/seed" rev-list --count dispatched); want="$bare ($count)"
    inside=$("$V/bin/kb" "$J/pre/kernel/src" "$J/pre/kernel/src" "$V/ddk" 2>&1)
    if [ "$rc" -ne 0 ] || [ "$inside" != "$want" ]; then bad "module-release.yml: the driver steps do not run here (rc=$rc), a build inside the clone says '$inside', want '$want'"; tail -n 5 "$V/job.log"
    else
        ok "kernel/src/Makefile: a build inside the clone names the number of commits"
        [ "$(v_texts "$J/lkm")" = "$want" ] && ok "release drivers: every one carries the version text of a build inside the clone, the images have no git" ||
            bad "release drivers: every one carries the version text of a build inside the clone, the images have no git: want '$want', came '$(v_texts "$J/lkm" | tr '\n' ',')'"
        v_job refused "$V/refuses:$V/bin:$V/nogit" android15-6.6; rc=$?
        [ "$rc" -eq 0 ] && [ "$(v_texts "$V/refused/lkm")" = "$want" ] && ok "release drivers: the version text is the same when git refuses the folder of another owner" ||
            { bad "release drivers: the version text is the same when git refuses the folder of another owner (rc=$rc): want '$want', came '$(v_texts "$V/refused/lkm" | tr '\n' ',')'"; tail -n 3 "$V/refused.log"; }
        n=0 wrong=; for f in "$J"/lkm/*.ko; do n=$((n + 1)); grep -qE "^$bare( \([0-9]+\))?\$" "$f" && [ "$(wc -l < "$f")" -eq 1 ] || wrong="$wrong ${f##*/}: $(cat "$f")"; done
        [ "$n" -gt 0 ] && [ -z "$wrong" ] && ok "release drivers: the version text starts with the version number, nothing but a number in brackets follows" ||
            bad "release drivers: version text of another form ($n drivers):$wrong"

        # build() takes these drivers when they are all there and from its own kernel/src, and stops otherwise
        vgit clone -q "$V/forge/owner/nomount.git" "$J/src" 2>/dev/null; vgit -C "$J/src" checkout -q --detach "$base" 2>/dev/null
        v_accepts() { (cd "$J/src" && HOME="$V/home" OUT="$V/home" bash -c 'set -euo pipefail; . .forgejo/module-ci.conf; fetch() { echo accepted; exit 0; }; build') > "$V/accepts" 2>&1; grep -qx accepted "$V/accepts"; }
        v_accepts && [ "$(cat "$J/lkm/tree")" = "$(vgit -C "$V/seed" rev-parse dispatched:kernel/src)" ] &&
            ok "module-ci.conf: build() takes the drivers the steps before it left" || bad "module-ci.conf: build() refuses the drivers the steps before it left: $(cat "$V/accepts")"
        one=$(ls "$J"/lkm/*.ko | head -n 1); mv "$one" "$V/one"; v_accepts; less=$?; mv "$V/one" "$one"
        cp "$one" "$J/lkm/nomount-more.ko"; v_accepts; more=$?; rm "$J/lkm/nomount-more.ko"
        [ "$less$more" = 11 ] && ok "module-ci.conf: build() refuses one driver too few and one too many" || bad "module-ci.conf: build() with one driver too few ($less) or too many ($more), want 1 and 1"
        (cd "$J/src" && echo '/* other */' >> kernel/src/nomount.c && vgit commit -qam other); v_accepts; rc=$?
        [ "$rc" -eq 1 ] && grep -q 'built from another kernel/src' "$V/accepts" && ok "module-ci.conf: build() refuses drivers of another kernel/src" || bad "module-ci.conf: build() with drivers of another kernel/src (rc=$rc): $(cat "$V/accepts")"
    fi

    # nomount-lkm.sh by hand, with its three arguments: a source without a clone, no number given
    cp -r "$R/kernel/src" "$V/plain"
    # v_hand <kmi> <out dir> [<source> <PATH>]; v_both <kmi> <out dir> [<version text>]
    v_hand() { env -i PATH="${4:-$V/bin:$V/nogit}" HOME="$V/home" KDIR="$V/ddk/kdir/$1" bash "$V/seed/.forgejo/nomount-lkm.sh" "$1" "${3:-$V/plain}" "$2" > "$V/hand-$1.log" 2>&1; }
    v_both() { [ "$(cat "$2/nomount-$1.ko")" = "${3:-$bare}" ] && [ "$(cat "$2/nomount-$1-x86_64.ko")" = "${3:-$bare}" ]; }
    # the folder still holds what a build that was ended left
    H="$V/hand"; mkdir -p "$H/build-android15-6.6-arm64" "$H/build-android15-6.6-x86_64"; echo old | tee "$H/nomount-android15-6.6.ko" "$H/build-android15-6.6-arm64/nomount.ko" > "$H/build-android15-6.6-x86_64/nomount.ko"
    v_hand android15-6.6 "$H"; rc=$?
    [ "$rc" -eq 0 ] && v_both android15-6.6 "$H" && [ "$(ls "$H" | grep -c '\.ko$')" -eq 2 ] && [ -z "$(find "$H" -name 'build*')" ] &&
        ok "nomount-lkm.sh: by hand, after a build that was ended: both drivers, the bare version" || { bad "nomount-lkm.sh by hand (rc=$rc): $(ls "$H" | tr '\n' ' ')"; tail -n 3 "$V/hand-android15-6.6.log"; }
    # the out dir lies in a clone and git is there: the Makefile finds the number itself, "no number given" must not hide it
    vgit clone -q "$V/forge/owner/nomount.git" "$V/clone" 2>/dev/null; H="$V/clone/out"
    v_hand android15-6.6 "$H" "$V/clone/kernel/src" "$V/bin:$PATH"; rc=$?
    [ "$rc" -eq 0 ] && v_both android15-6.6 "$H" "$bare ($((count + 1)))" && ok "nomount-lkm.sh: by hand into a folder of the clone: both drivers name the number of commits" ||
        { bad "nomount-lkm.sh by hand into a folder of the clone (rc=$rc): want '$bare ($((count + 1)))', came '$(v_texts "$H" | tr '\n' ',')'"; tail -n 3 "$V/hand-android15-6.6.log"; }
    # two images at once into one folder
    H="$V/two"; v_hand android14-6.1 "$H" & v_hand android13-5.15 "$H"; rc=$?; wait $!; rc=$rc$?
    [ "$rc" = 00 ] && v_both android14-6.1 "$H" && v_both android13-5.15 "$H" && ok "nomount-lkm.sh: two images at once build into one folder" ||
        { bad "nomount-lkm.sh: two images at once (rc=$rc): $(ls "$H" 2>&1 | tr '\n' ' ')"; tail -n 3 "$V/hand-android14-6.1.log" "$V/hand-android13-5.15.log"; }

    # the owners' own kernel builds: kernel/setup.sh's link in a kernel tree that is a repository of its own, with src and
    # srctree as the kernel lines give them: <form>|<folder make runs in>|<src>|<srctree>; a module as before 6.13
    N="$V/k"; mkdir -p "$N/fs" "$N/out"; vgit init -q "$N" 2>/dev/null; vgit -C "$N" remote add origin https://example.invalid/kernel.git
    vgit -C "$N" commit -q --allow-empty -m kernel; vgit clone -q "$V/forge/owner/nomount.git" "$N/NoMount" 2>/dev/null; ln -s ../NoMount/kernel/src "$N/fs/nomount"
    want="$bare ($((count + 1)))"; wrong=
    for f in "built in|$N|fs/nomount|." "built in, src with a dot|$N|./fs/nomount|." "built in, O=out|$N/out|fs/nomount|.." "built in, O= elsewhere|$V/home|fs/nomount|$N" \
             "built in, O= elsewhere, src from 6.10 on|$V/home|$N/fs/nomount|$N" "module|$N|$N/fs/nomount|." "module, a slash after the folder|$N/out|$N/fs/nomount/|$N"; do
        IFS='|' read -r n d s t <<EOF
$f
EOF
        got=$(cd "$d" && "$V/bin/kb" "$N/fs/nomount" "$s" "$t" 2>&1); [ "$got" = "$want" ] || wrong="$wrong $n: '$got';"
    done
    [ -z "$wrong" ] && ok "kernel/src/Makefile: a kernel with setup.sh's link names the number of commits of the NoMount clone, built in or as a module" ||
        bad "kernel/src/Makefile: through setup.sh's link, want '$want':$wrong"
    # no number to be found: the bare version, and the build goes on
    v_bare() { [ "$rc" -eq 0 ] && [ "$got" = "$bare" ] && ok "kernel/src/Makefile: $1: the bare version" || bad "kernel/src/Makefile: $1 (rc=$rc): want '$bare', came '$got'"; }
    got=$("$V/bin/kb" "$V/plain" "$V/plain" "$N" 2>&1); rc=$?; v_bare "a source outside a clone"
    got=$(PATH="$V/bin:$V/nogit" "$V/bin/kb" "$N/fs/nomount" "$N/fs/nomount" "$N" 2>/dev/null); rc=$?; v_bare "a clone, no git installed"
    rm "$N/fs/nomount"; cp -r "$R/kernel/src" "$N/fs/nomount"
    got=$(cd "$N" && "$V/bin/kb" fs/nomount fs/nomount . 2>&1); rc=$?; v_bare "a source copied into a kernel's own repository"
    vgit -C "$N/NoMount" remote set-url origin https://example.invalid/other.git
    got=$("$V/bin/kb" "$N/NoMount/kernel/src" "$N/NoMount/kernel/src" "$N" 2>&1); rc=$?; v_bare "a clone of another name"
else
    skp "version text of the drivers (bash/python3/git/make/C compiler missing)"
fi

# this file: a check that cannot run says so. Every if block (here-documents left out) whose body runs ok or check
# has an else or elif at its own indent, so a false test prints a skip or a failure instead of nothing
silent_checks() {
    awk 'hd != "" { t = $0; gsub(/[ \t]/, "", t); if (t == hd) hd = ""; next }
    {
        ind = match($0, /[^ \t]/) - 1; line = substr($0, ind + 1)
        if (match($0, /<<-?[ \t]*.?[A-Za-z0-9_]+/)) { hd = substr($0, RSTART + 2, RLENGTH - 2); gsub(/[^A-Za-z0-9_]/, "", hd) }
        if (n && ind == lvl[n] && line ~ /^(else|elif)([ \t;]|$)/) { n--; next }
        if (n && ind == lvl[n] && line ~ /^fi([ \t;]|$)/) { if (hasok[n]) { print "if block at line " start[n] " prints nothing when its test is false"; bad++ } n--; next }
        if (line ~ /^if[ \t]/ && line !~ /^if[ \t]*\(/ && line !~ /;[ \t]*fi[ \t]*$/) { n++; lvl[n] = ind; start[n] = NR; hasok[n] = 0 }
        if (line ~ /(^|[ \t;&|({])(ok|check) /) for (i = 1; i <= n; i++) hasok[i] = 1
    }
    END { exit bad != 0 }' "$1"
}
check "tests/run.sh: every check block reports a skip or a failure when it cannot run" silent_checks "$R/tests/run.sh"

if command -v bash >/dev/null 2>&1; then
# release env: an environment entry whose name is no shell identifier stays exported in bash and
# reaches every child; release mode must drop it. Real: the start block cut from module-ci.sh, then a
# child (env) that records its environment.
XW="$W/release-xenv"; rm -rf "$XW"; mkdir -p "$XW"
{ echo 'set -euo pipefail'; sed -n '/^# bash hands environment entries whose names are no shell identifier/,/^fi$/p' "$R/.forgejo/module-ci.sh"; echo 'env > "$XENV_OUT"'; } > "$XW/x.sh"
if (cd "$XW" && env 'X-TOKEN=fixture' 'A.B-TOKEN=fixture' XENV_OUT="$XW/env" bash "$XW/x.sh" release) > "$XW/err" 2>&1 && grep -q '^XENV_OUT=' "$XW/env" && ! grep -q -e '^X-TOKEN=' -e '^A\.B-TOKEN=' "$XW/env"; then
    ok "release env: an environment entry whose name is no shell identifier (X-TOKEN=..., A.B-TOKEN=...) reaches no child of release mode, the other variables do"
else
    bad "release env: an environment entry whose name is no shell identifier (X-TOKEN=..., A.B-TOKEN=...) reaches no child of release mode, the other variables do: $(grep -c -e '^X-TOKEN=' -e '^A\.B-TOKEN=' "$XW/env" 2>/dev/null) in the child, $(tail -n 1 "$XW/err")"
fi

# release token: the token is a shell variable of module-ci.sh only; no child (curl, git, python3,
# unzip) carries it in its environment, and the workflow's fetch of module-ci.sh runs without it.
# Real: the statements from the RELEASE_TOKEN check through git_auth(), cut from module-ci.sh, and
# the Release step's run block, cut from the workflow; stubbed: curl, git and bash, which record
# whether RELEASE_TOKEN is in their environment; as the real curl, the stub makes the file of -o and prints a status with -w.
EW="$W/release-env"; mkdir -p "$EW/bin"
{
    echo 'set -euo pipefail'
    echo 'SERVER_URL=https://forge.invalid REPOSITORY=example/mod'
    awk '/^: "\$\{RELEASE_TOKEN:\?\}"/ { on = 1 } on { print } on && /^git_auth\(\) \{/ { g = 1 } g && /^}$/ { exit }' "$R/.forgejo/module-ci.sh"
    echo 'api GET /releases > /dev/null'
    echo 'git_auth version > /dev/null'
} > "$EW/env.sh"
awk '/- name: Release/ { r = 1; next }
     r && !on && /^ *run: \|/ { match($0, /^ */); ind = RLENGTH + 2; on = 1; next }
     on && /^ *$/ { print ""; next }
     on { if (match($0, /^ */) && RLENGTH >= ind) { print substr($0, ind + 1); next } exit }' "$R/.forgejo/workflows/module-release.yml" > "$EW/step.sh"
for t in curl git bash; do
    printf '#!/bin/sh\nif [ -n "${RELEASE_TOKEN+x}${FORGEJO_TOKEN+x}${GITHUB_TOKEN+x}" ]; then echo "%s token-in-env"; else echo "%s clean"; fi >> "%s"\np=; for a in "$@"; do case $p in -o) : > "$a" ;; -w) printf 200 ;; esac; p=$a; done\n' "$t" "$t" "$EW/calls" > "$EW/bin/$t"
    chmod 755 "$EW/bin/$t"
done
REALBASH="$(command -v bash)"
FTOK="$(printf 'fixture-%s' token)"
: > "$EW/calls"
if ! grep -q '^git_auth() {' "$EW/env.sh" || ! grep -q '^api() {' "$EW/env.sh"; then
    bad "release token: RELEASE_TOKEN check, api() or git_auth() not found in module-ci.sh"
elif env PATH="$EW/bin:$PATH" TMPDIR="$EW" FORGEJO_TOKEN="$(printf 'fixture-%s' forge)" GITHUB_TOKEN="$(printf 'fixture-%s' gh)" RELEASE_TOKEN="$FTOK" RUN_NUMBER=7 "$REALBASH" "$EW/env.sh" > "$EW/err" 2>&1 \
    && [ "$(sort "$EW/calls" | tr '\n' ' ')" = "curl clean git clean " ]; then
    ok "release token: module-ci.sh runs curl and git without RELEASE_TOKEN, FORGEJO_TOKEN or GITHUB_TOKEN in their environment"
else
    bad "release token: in a child's environment: $(tr '\n' ' ' < "$EW/calls") $(tail -n 1 "$EW/err")"
fi
: > "$EW/calls"
if ! grep -q 'module-ci.sh release' "$EW/step.sh"; then
    bad "release token: the Release step's run block was not found in the workflow"
elif (cd "$EW" && env PATH="$EW/bin:$PATH" FORGEJO_TOKEN="$(printf 'fixture-%s' forge)" GITHUB_TOKEN="$(printf 'fixture-%s' gh)" RELEASE_TOKEN="$FTOK" SERVER_URL=https://forge.invalid \
        REPOSITORY=example/mod BASE_SHA=0123 RUN_NUMBER=7 "$REALBASH" -e step.sh) > "$EW/step.err" 2>&1 \
    && [ "$(tr '\n' ' ' < "$EW/calls")" = "curl clean bash token-in-env " ]; then
    ok "release token: the Release step fetches module-ci.sh without RELEASE_TOKEN, FORGEJO_TOKEN or GITHUB_TOKEN, the script gets it"
else
    bad "release token: Release step children: $(tr '\n' ' ' < "$EW/calls") $(tail -n 1 "$EW/step.err")"
fi

else
    skp "release token environment (no bash)"
fi

# module-ci.sh prop_get under pipefail, cut from the script and run as it runs it: the first value of
# a key with many lines (module.prop in the zip is build-user data), not a SIGPIPE exit (status 141,
# no error line) from a reader that quits after line 1
if have bash; then
    PGD="$W/pipefail"; mkdir -p "$PGD"
    { printf 'id=x\nversion=v1-first\n'; awk 'BEGIN { for (i = 0; i < 40000; i++) print "version=v0-dup" }'; } > "$PGD/module.prop"
    pg_out=$(bash -c 'set -euo pipefail; eval "$(sed -n "/^prop_get() /p" "$1")"; v="$(prop_get version "$2")"; echo "v=$v"' _ "$R/.forgejo/module-ci.sh" "$PGD/module.prop" 2>&1); pg_rc=$?
    check "release: prop_get of a key on 40000 lines under pipefail: the first value, no SIGPIPE exit" [ "$pg_rc:$pg_out" = "0:v=v1-first" ]
else
    skp "release prop_get under pipefail (no bash)"
fi

echo "summary: $pass passed, $fail failed, $skip skipped"
[ "$fail" -eq 0 ]
