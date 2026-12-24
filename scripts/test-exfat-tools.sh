#!/bin/sh
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
# mkfs.exfat and fsck.exfat of krnl against those of the host: volumes of many sizes, files that the core of fat-srv writes, and random damage.
# Needs exfat-utils or exfatprogs. JUDGE names another fsck.exfat to ask as well, such as one in a build directory.
# usage: test-exfat-tools.sh [seed [volumes]]
set -eu
cd "$(dirname "$0")/.."
export PATH=$PATH:/usr/sbin:/sbin
seed=${1:-1} count=${2:-400}
mkdir -p build
work=$(mktemp -d "$PWD/build/exfat.XXXXXX")
[ -n "${KEEP:-}" ] || trap 'rm -rf "$work"' EXIT
c++ -std=c++20 -g -O2 -Wall -Wextra -fsanitize=address,undefined -I. -Iinclude -Iuser tests/exfat_tools.cc -o "$work/tools"
tool=$work/tools
fail() { echo "FAIL: $*"; exit 1; }

judge() { # image
    for j in fsck.exfat ${JUDGE:-}; do "$j" -n "$1" > "$1.theirs" 2>&1 || { echo "$j:"; cat "$1.theirs"; return 1; }; done
}

# Size, cluster, sector, boundary; 0 is for the tool to choose
sizes() {
    for s in 1M:0:0:0 1M:512:512:512 3M:0:0:0 7M:1024:0:4096 32M:0:0:0 32M:33554432:0:0 100M:33554432:0:0 256M:0:0:0 257M:0:0:0 300M:512:0:512 2G:0:0:0 \
             32G:0:0:0 33G:0:0:0 500G:0:0:0 3T:0:0:0 64M:0:4096:0 9G:0:4096:0 40M:4096:4096:4096 5M:0:1024:0; do echo $s; done
}
make_one() {
    IFS=: read -r size cluster sector boundary <<X
$1
X
    img=$work/m$size.$cluster.$sector
    truncate -s "$size" "$img"
    s=0; "$tool" make "$img" "$cluster" "$sector" "$boundary" > "$img.log" || s=$?
    if [ "$1" = 32M:33554432:0:0 ]; then [ $s = 1 ] || fail "$1 can have no layout"; rm "$img" "$img".*; return; fi
    [ $s = 0 ] || fail "make $1: $(cat "$img.log")"
    "$tool" check "$img" > "$img.check" || fail "check $1: $(cat "$img.check")"
    judge "$img" || fail "$1 is rejected"
    case $size in 7M|32M|256M|257M|300M|2G|64M|40M) # the others are too small for the files, or only slow to map
        "$tool" fill "$img" "$seed" && "$tool" check "$img" > "$img.check" || fail "files on $1: $(cat "$img.check")"
        judge "$img" || fail "$1 with files is rejected" ;;
    esac
    rm -f "$img" "$img".*
}

# All programs are to find a volume clean after its repair, also after one that was interrupted.
damage_one() {
    n=$1 img=$work/d$1 kind=
    case $((n % 4)) in
    0) truncate -s 8M "$img"; "$tool" make "$img" > /dev/null ;;
    1) truncate -s 6M "$img"; "$tool" make "$img" 512 512 512 > /dev/null ;;
    2) truncate -s 40M "$img"; "$tool" make "$img" 32768 > /dev/null ;;
    3) truncate -s 12M "$img"; mkfs.exfat "$img" > /dev/null ;;
    esac
    "$tool" fill "$img" "$n" || fail "files on volume $n"
    "$tool" check "$img" > "$img.log" || fail "check of a good volume, $n: $(cat "$img.log")"
    "$tool" list "$img" > "$img.before"
    case $((n % 5)) in 0) kind=space ;; 1) kind=size ;; esac
    "$tool" damage "$img" "$n" $kind || fail "damage $n"
    cp --sparse=always "$img" "$img.bad"
    s=0; "$tool" check "$img" > "$img.log" || s=$?
    cmp -s "$img" "$img.bad" || fail "check changes the volume, $n"
    [ $s = 0 ] || [ $s = 4 ] || fail "check of damage $n ends with $s: $(cat "$img.log")"
    [ $s = 4 ] || judge "$img" || fail "damage $n not found"
    if [ $((n % 3)) = 0 ]; then "$tool" cut "$img" $((n % 7)) > /dev/null || true; fi
    how=repair; [ $((n % 2)) = 0 ] || how=save
    s=0; "$tool" $how "$img" > "$img.log" || s=$?
    [ $s -le 1 ] || fail "$how of damage $n ends with $s: $(cat "$img.log")"
    "$tool" check "$img" > "$img.again" || fail "damage $n is not repaired: $(cat "$img.log" "$img.again")"
    judge "$img" || fail "after repair of $n: $(cat "$img.log")"
    "$tool" list "$img" > "$img.after" || fail "list after repair of $n: $(cat "$img.after")"
    if [ "$kind" = space ]; then grep -v '^/FSCK....\.REC ' "$img.after" | cmp -s - "$img.before" || fail "files differ after repair of $n: $(cat "$img.log")"; fi
    if [ "$kind" = size ]; then
        lost=$(LC_ALL=C comm -23 "$img.before" "$img.after")
        [ "$(printf '%s' "$lost" | grep -c /)" -le 1 ] || fail "other files changed by the repair of $n: $lost"
    fi
    rm -f "$img" "$img".*
}

pids=
for part in 0 1 2 3; do
    ( i=0; sizes | while read -r s; do [ $((i % 4)) != $part ] || make_one "$s" || exit 1; i=$((i + 1)); done ) & pids="$pids $!"
    ( i=$part; while [ $i -lt "$count" ]; do damage_one $((seed * 1000 + i)) || exit 1; i=$((i + 4)); done ) & pids="$pids $!"
done
failed=0
for p in $pids; do wait "$p" || failed=1; done
[ $failed = 0 ] && echo "test-exfat-tools: passed, $count damaged volumes" || { echo "test-exfat-tools: FAILED"; exit 1; }
