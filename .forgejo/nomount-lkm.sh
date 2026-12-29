#!/usr/bin/env bash
# Builds nomount.ko for one KMI, arm64 and x86_64, inside ghcr.io/ylarod/ddk-min:<kmi>
# (steps of upstream .github/workflows/build-lkm.yml).
#   nomount-lkm.sh <kmi> <kernel/src of the dispatched commit> <out dir>
set -euo pipefail
kmi=$1 src=$(cd "$2" && pwd) out=$3
mkdir -p "$out"; out=$(cd "$out" && pwd)
# the copies built below lie outside the clone, where kernel/src/Makefile finds no commit count for the version: the
# workflow leaves it in the out dir. Without that file the Makefile looks for itself.
commits=$(cat "$out/commits" 2>/dev/null) || :
[ -n "${KDIR:-}" ] && [ -f "$KDIR/Makefile" ] || { echo "KDIR not available: ${KDIR:-<empty>}" >&2; exit 1; }
for tool in llvm-strip llvm-nm modinfo; do command -v "$tool" >/dev/null || { echo "$tool not available" >&2; exit 1; }; done

# The kernel refuses to load a module that uses a symbol it does not export, or an exported symbol whose namespace
# the module does not import (MODULE_IMPORT_NS); the images' prebuilt modpost does not check namespaces. Every
# undefined symbol of an arm64 .ko must be in the KMI's Module.symvers, and its namespace in the .ko's import_ns.
#   check_imports <ko> <Module.symvers>
check_imports() {
    local bad
    # an empty list would let every symbol through (awk would read the module's symbols as the list)
    [ -s "$2" ] || { echo "$2 is missing or empty: cannot check $1" >&2; return 1; }
    bad=$(llvm-nm -u "$1" | awk '{print $NF}' | awk -v imp=" $(modinfo -F import_ns "$1" | tr '\n' ' ') " '
        NR == FNR { split($0, f, "\t"); ns[f[2]] = f[5]; next }
        !($1 in ns) { print "  " $1 ": not exported by the kernel"; next }
        ns[$1] != "" && !index(imp, " " ns[$1] " ") { print "  " $1 ": namespace " ns[$1] " not imported" }
    ' "$2" -)
    [ -z "$bad" ] || { printf '%s would not load:\n%s\n' "$1" "$bad" >&2; return 1; }
}

# Kernels that build NoMount in (CONFIG_NOMOUNT=y) compile the code without what only a module has (#ifdef MODULE,
# unused-only-in-modules statics) and stop on warnings: the source is also compiled that way against the arm64 kdir,
# and a failed compile or any warning stops the build.
#   check_builtin <kernel/src> <work dir>
check_builtin() {
    local log rc=0
    rm -rf "$2"; cp -r "$1" "$2"
    log=$(CONFIG_NOMOUNT=y make -j"$(nproc)" -C "$KDIR" ARCH=arm64 LLVM=1 LLVM_IAS=1 M="$2" nomount.o 2>&1) || rc=$?
    rm -rf "$2"
    printf '%s\n' "$log" >&2
    [ "$rc" -eq 0 ] || { echo "built-in compile of $1 failed" >&2; return 1; }
    # matched in the shell: a pipe into grep -q would end its writer with SIGPIPE on a long log, and pipefail would
    # turn the match into "no warning"
    case $log in *warning:*) echo "built-in compile of $1 has warnings" >&2; return 1 ;; esac
}

# x86_64 kdir, as upstream (.github/workflows/build-lkm.yml): x86_64_defconfig + modules_prepare
# without vmlinux, so modpost prints "Module.symvers is missing" for every x86_64 build. That
# defconfig leaves MODVERSIONS and MODULE_SIG off, so the x86_64 .ko has no symbol CRCs and a plain
# defconfig vermagic: it is best-effort and not load-tested. The arm64 .ko is built against the
# KMI's own kdir and its Module.symvers.
KDIR_X64="/opt/ddk/kdir-x64/$kmi"
(
    unset ARCH CROSS_COMPILE
    mkdir -p "$KDIR_X64"
    cd "/opt/ddk/src/${kmi%-kg*}"  # the kg5 and kg6 images both name their tree android17-6.18
    MODPOST=scripts/mod/modpost.c
    sed -i -E 's/^([[:space:]]*)check_exports\(mod\);/\1\/\/ check_exports(mod);/' "$MODPOST"
    sed -i -E 's/^([[:space:]]*)s->module = exp->module;/\1\/\/ s->module = exp->module;/' "$MODPOST"
    sed -i 's/^static void check_exports(/static void __attribute__((unused)) check_exports(/' "$MODPOST"
    sed -i 's/__version_ext_names\\") =\\n/__version_ext_names\\") = \\"\\"\\n/' "$MODPOST"
    make ARCH=x86_64 O="$KDIR_X64" LLVM=1 LLVM_IAS=1 -j"$(nproc)" x86_64_defconfig
    scripts/config --file "$KDIR_X64/.config" -d LTO_CLANG -e LTO_NONE -d LTO_CLANG_THIN -d LTO_CLANG_FULL -d THINLTO
    make ARCH=x86_64 O="$KDIR_X64" LLVM=1 LLVM_IAS=1 -j"$(nproc)" modules_prepare
) >&2

# strip page pinner symbols, as upstream
for MM in /opt/ddk/src/*/include/linux/mm.h /opt/ddk/kdir/*/include/linux/mm.h /opt/ddk/kdir-x64/*/include/linux/mm.h; do
    [ -f "$MM" ] || continue
    if grep -q '^#include <linux/page_pinner.h>' "$MM"; then
        sed -i 's|^#include <linux/page_pinner.h>|/* NoMount CI: page_pinner disabled */|' "$MM"
        sed -i 's|^\tpage_pinner_put_page(page);|\t/* NoMount CI: page_pinner disabled */|' "$MM"
    fi
done

for arch in arm64 x86_64; do
    w="$out/build-$kmi-$arch"
    rm -rf "$w"; cp -r "$src" "$w"
    if [ "$arch" = x86_64 ]; then
        (unset ARCH CROSS_COMPILE; CONFIG_NOMOUNT=m make -j"$(nproc)" -C "$KDIR_X64" ARCH=x86_64 LLVM=1 LLVM_IAS=1 M="$w" ${commits:+NOMOUNT_COMMITS="$commits"} modules) >&2
        name="nomount-$kmi-x86_64.ko"
    else
        CONFIG_NOMOUNT=m make -j"$(nproc)" -C "$KDIR" ARCH=arm64 LLVM=1 LLVM_IAS=1 M="$w" ${commits:+NOMOUNT_COMMITS="$commits"} modules >&2
        check_builtin "$src" "$out/builtin-$kmi"
        name="nomount-$kmi.ko"
    fi
    install -Dm644 "$w/nomount.ko" "$out/$name"
    if [ "$arch" = arm64 ]; then check_imports "$out/$name" "$KDIR/Module.symvers"; fi
    llvm-strip --strip-unneeded -R .BTF "$out/$name"
    rm -rf "$w"
    ls -l "$out/$name"
done
chmod -R a+rX "$out"
