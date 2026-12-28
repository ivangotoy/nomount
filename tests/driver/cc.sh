#!/bin/sh
# cc.sh <case.c> <program> [more flags]: compiles a program of tests/driver; the only place with its compiler flags.
# The headers that the driver includes are empty here: kernel.h has all of it in front of nomount.c.
set -e
here=$(cd "$(dirname "$0")" && pwd)
src=$(cd "$here/../../kernel/src" && pwd)
case_c=$1 program=$2
shift 2
inc=$(mktemp -d)
trap 'rm -rf "$inc"' EXIT
trap 'exit 1' HUP INT TERM
sed -n 's/^#include <\(.*\)>.*/\1/p' "$src"/nomount.c "$src"/nomount*.h | sort -u | while read -r h; do
    mkdir -p "$inc/${h%/*}"
    : > "$inc/$h"
done
CC=${CC:-cc}
echo 'int main(void) { return 0; }' > "$inc/try.c"
asan=-fsanitize=address
"$CC" $asan "$inc/try.c" -o "$inc/try" 2>/dev/null && "$inc/try" 2>/dev/null || asan=
"$CC" -std=gnu11 -g -O0 -Wall -Werror $asan -fno-omit-frame-pointer -pthread -I"$inc" -I"$src" -I"$here" "$@" "$case_c" -o "$program"
