#!/bin/bash
# Host test: volumes of cryptsetup opened with user/common/luks.h, and the other way round. Needs no root.
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only

cd "$(dirname "$0")/.." || exit 1
export PATH=$PATH:/usr/sbin:/sbin
command -v cryptsetup > /dev/null || { echo "test-luks: skipped, no cryptsetup"; exit 0; }
mkdir -p objs tmp
g++ -std=c++20 -O2 -g -fsanitize=address,undefined -Wall -Wextra -Werror -Iinclude -Iuser scripts/test-luks.cc -o objs/test-luks -lcrypto || exit 1
t=$PWD/objs/test-luks
dir=$(mktemp -d tmp/luks.XXXXXX) || exit 1
trap 'rm -rf "$dir"' EXIT
cd "$dir" || exit 1
failed=0
check() { # name, command
    local name=$1 out
    shift
    if out=$("$@" 2>&1); then echo "$name: ${out:-ok}"; else echo "FAIL $name: $out"; failed=1; fi
}
fails() { ! "$@"; }
cs() { cryptsetup --batch-mode --disable-locks "$@"; }

printf 'correct horse' > pass; printf 'second key' > pass2; printf 'wrong' > wrong
head -c 100 /dev/urandom > file; head -c 64 /dev/urandom > key512; head -c 32 /dev/urandom > key256
old="--type luks1 --pbkdf-force-iterations 2000"
new="--type luks2 --pbkdf-force-iterations 4 --pbkdf-memory 32768 --pbkdf-parallel 4"
make() { # name, bits, options
    truncate -s 20M "$1"
    cs luksFormat --key-file pass --volume-key-file "key$2" --key-size "$2" "${@:3}" "$1" || failed=1
}
check json "$t" json
for hash in sha1 sha256 sha512; do make "luks1-$hash" 512 $old --hash $hash; done
make luks1-128 256 $old --hash sha256
make luks2-argon2id 512 $new --pbkdf argon2id
make luks2-argon2i-1024 512 $new --pbkdf argon2i --sector-size 1024 --hash sha1
make luks2-argon2id-4096 512 $new --pbkdf argon2id --sector-size 4096 --hash sha512
make luks2-pbkdf2-2048 512 --type luks2 --pbkdf pbkdf2 --pbkdf-force-iterations 2000 --sector-size 2048 --hash sha512
make luks2-128 256 $new --pbkdf argon2id
for i in luks[12]-*; do
    bits=512; [[ $i == *-128 ]] && bits=256
    check "$i" "$t" open "$i" pass key$bits 0
done
for i in luks1-sha256 luks2-argon2id; do
    for k in pass2 file; do cs luksAddKey --pbkdf pbkdf2 --pbkdf-force-iterations 1000 --key-file pass "$i" $k || failed=1; done
    check "$i, slot 1" "$t" open "$i" pass2 key512 1
    check "$i, slot 2, key file" "$t" open "$i" file key512 2
    check "$i, wrong passphrase" "$t" open "$i" wrong key512 -1
done
cs config --priority prefer --key-slot 1 luks2-argon2id; cs config --priority ignore --key-slot 2 luks2-argon2id
check "slot priorities" "$t" open luks2-argon2id pass2 key512 1

damage() { cp luks2-argon2id damaged; for at in "$@"; do printf 'XXXX' | dd of=damaged bs=1 seek="$at" conv=notrunc status=none; done; }
damage 5000; check "damaged first header" "$t" open damaged pass key512 0
damage 0; check "first header without magic" "$t" open damaged pass key512 0
damage 20000; check "damaged second header" "$t" open damaged pass key512 0
damage 5000 20000; check "both damaged" "$t" refuse damaged
cp luks2-argon2id newer; cs luksKillSlot --key-file pass newer 2
dd if=luks2-argon2id of=newer bs=16K count=1 conv=notrunc status=none
check "older first header" fails "$t" open newer file key512 2

truncate -s 20M cbc serpent
cs luksFormat $new --pbkdf argon2id --cipher aes-cbc-essiv:sha256 --key-size 256 --key-file pass cbc && check cbc "$t" refuse cbc
cs luksFormat $old --cipher serpent-xts-plain64 --key-file pass serpent && check serpent "$t" refuse serpent
head -c 1M /dev/zero > none; check "no LUKS" "$t" refuse none

for size in 512 4096; do
    head -c 20M /dev/urandom > "created$size"
    check "create $size" "$t" create "created$size" pass $size
    check "cryptsetup opens it" cs open --test-passphrase --key-file pass "created$size"
    check "cryptsetup refuses a wrong passphrase" fails cs open --test-passphrase --key-file wrong "created$size"
    cs luksDump --dump-volume-key --volume-key-file "dumped$size" --key-file pass "created$size" > dump || failed=1
    check "the same key" "$t" open "created$size" pass "dumped$size" 0
    check "cryptsetup changes it" cs luksAddKey --pbkdf pbkdf2 --pbkdf-force-iterations 1000 --key-file pass "created$size" pass2
    check "and it still opens" "$t" open "created$size" pass2 "dumped$size" 1
done

fuzz=${FUZZ:-20000}
for i in luks1-sha256 luks2-argon2id luks2-pbkdf2-2048; do check "fuzz $i" "$t" fuzz $i "$fuzz" & done
wait
[ $failed = 0 ] && echo "test-luks: all passed"
exit $failed
