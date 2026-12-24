#!/bin/sh
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
# mkfs.fat and fsck.fat of krnl against dosfstools and mtools of the host: volumes of many sizes, and random damage.
# usage: test-fat-tools.sh [seed [volumes]]
set -eu
cd "$(dirname "$0")/.."
export PATH=$PATH:/usr/sbin:/sbin MTOOLS_SKIP_CHECK=1
seed=${1:-1} count=${2:-400}
mkdir -p build
work=$(mktemp -d "$PWD/build/fat.XXXXXX")
[ -n "${KEEP:-}" ] || trap 'rm -rf "$work"' EXIT
c++ -std=c++20 -g -O1 -Wall -Wextra -fsanitize=address,undefined -Iinclude -Iuser tests/fat_tools.cc -o "$work/tools"
tool=$work/tools
fail() { echo "FAIL: $*"; exit 1; }

mkdir -p "$work/files/A directory with a löng näme €/below" "$work/files/empty"
i=0; while [ $i -lt 24 ]; do seq $i $((i * 40)) > "$work/files/f$i"; seq 1 $((i * 90)) > "$work/files/A directory with a löng näme €/a file number $i"; i=$((i + 1)); done
seq 1 9000 > "$work/files/A directory with a löng näme €/below/numbers"

fill() { mcopy -s -i "$1" "$work"/files/* ::/ < /dev/null; }

# Sizes in KiB, with types and cluster sizes; the others are for the tool to choose
sizes() {
    for s in 360:0 720:0 1440:0 2880:0 4096:0 9000:0 16384:0 40000:0 131072:0 300001:0 524287:0 524288:0 2097152:0 8388608:0 9000000:0 40000000:0 \
             2000:12 30000:12:16 8400:16 33000:16:8 60000:32 34000:32:1 270000:32:8; do echo $s; done
}
make_one() {
    IFS=: read -r kib bits spc <<X
$1
X
    img=$work/m$kib.$bits
    truncate -s "${kib}K" "$img"
    "$tool" make "$img" $bits ${spc:-0} > "$img.log" || fail "make $1: $(cat "$img.log")"
    fsck.fat -n "$img" > "$img.fsck" 2>&1 || fail "fsck.fat rejects $1: $(cat "$img.fsck")"
    ! grep -iE 'differ|wrong|warn|unused|dirty' "$img.fsck" || fail "fsck.fat about $1"
    fat=$(sed 's/,.*//' "$img.log")
    minfo -i "$img" :: 2>&1 | grep -iq "$fat" || fail "$1 is not $fat"
    if [ "$kib" -ge 720 ]; then
        fill "$img" && "$tool" check "$img" > "$img.check" || fail "check $1: $(cat "$img.check")"
        fsck.fat -n "$img" > /dev/null || fail "after mcopy: $1"
        mkdir "$img.d"; mcopy -s -n -i "$img" '::/*' "$img.d" && diff -r "$work/files" "$img.d" || fail "files on $1"
    fi
    rm -rf "$img" "$img".*
}

# A volume of dosfstools, damaged: both programs are to find it clean after the repair, also after one that was interrupted.
damage_one() {
    n=$1 img=$work/d$1
    case $((n % 4)) in
    0) truncate -s 1440K "$img"; mkfs.fat "$img" > /dev/null ;;
    1) truncate -s 12M "$img"; mkfs.fat -F 16 -s 2 "$img" > /dev/null ;;
    2) truncate -s 36M "$img"; mkfs.fat -F 32 -s 1 "$img" > /dev/null ;;
    3) truncate -s 5M "$img"; mkfs.fat -F 12 -s 4 "$img" > /dev/null ;;
    esac
    fill "$img"
    "$tool" check "$img" > "$img.log" || fail "check of a good volume, $n: $(cat "$img.log")"
    "$tool" damage "$img" "$n" > /dev/null || fail "damage $n"
    cp "$img" "$img.bad"
    before=$(fsck.fat -n "$img" > "$img.theirs" 2>&1; echo $?)
    s=0; "$tool" check "$img" > "$img.log" || s=$?
    cmp -s "$img" "$img.bad" || fail "check changes the volume, $n"
    [ $s = 0 ] || [ $s = 4 ] || fail "check of damage $n ends with $s: $(cat "$img.log")"
    [ "$before" = 0 ] || [ $s = 4 ] || fail "damage $n not found: $(cat "$img.theirs")"
    if [ $((n % 3)) = 0 ]; then "$tool" cut "$img" $((n % 7)) > /dev/null || true; fi
    how=repair; [ $((n % 2)) = 0 ] || how=save
    s=0; "$tool" $how "$img" > "$img.log" || s=$?
    [ $s -le 1 ] || fail "$how of damage $n ends with $s: $(cat "$img.log")"
    "$tool" check "$img" > "$img.again" || fail "damage $n is not repaired: $(cat "$img.log" "$img.again")"
    fsck.fat -n "$img" > "$img.theirs" 2>&1 || fail "fsck.fat after repair of $n: $(cat "$img.log" "$img.theirs")"
    rm -f "$img" "$img".*
}

pids=
for part in 0 1 2 3; do
    ( i=0; sizes | while read -r s; do [ $((i % 4)) != $part ] || make_one "$s" || exit 1; i=$((i + 1)); done ) & pids="$pids $!"
    ( i=$part; while [ $i -lt "$count" ]; do damage_one $((seed * 1000 + i)) || exit 1; i=$((i + 4)); done ) & pids="$pids $!"
done
failed=0
for p in $pids; do wait "$p" || failed=1; done
[ $failed = 0 ] && echo "test-fat-tools: passed, $count damaged volumes" || { echo "test-fat-tools: FAILED"; exit 1; }
