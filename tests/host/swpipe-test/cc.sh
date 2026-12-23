#!/bin/sh
# Cross compile check: cc.sh file... (objects in objs/host/swpipe-test/obj, undefined symbols listed)
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../.." || exit 1
mkdir -p objs/host/swpipe-test/obj
COMMON="-ffreestanding -fno-pic -fno-pie -Iinclude -Iuser -Wall -Wextra -Werror -std=c++20 -O2 -fno-exceptions -fno-rtti -fno-threadsafe-statics -fno-use-cxa-atexit -nostdinc++ -ffunction-sections -fdata-sections -Igpu"
rc=0
for f in "$@"; do
  b=$(basename "$f" .cc)
  clang++ --target=x86_64-unknown-none-elf -mno-red-zone -mcmodel=large $COMMON -c "$f" -o objs/host/swpipe-test/obj/$b.x64.o || rc=1
  clang++ --target=i686-unknown-none-elf -march=i686 -mno-mmx -mno-sse -mno-sse2 $COMMON -c "$f" -o objs/host/swpipe-test/obj/$b.i686.o || rc=1
  for o in objs/host/swpipe-test/obj/$b.*.o; do [ -f "$o" ] && echo "$o: $(nm "$o" | grep ' U ' | awk '{print $2}' | tr '\n' ' ')"; done
done
exit $rc
