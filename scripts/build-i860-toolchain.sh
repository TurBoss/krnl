#!/bin/bash
# Build the i860 cross toolchain for krnl into objs/i860-tc: binutils with the undefined weak branch fix, and
# GCC with C++ and libgcc. I860_SRC: the tree with the binutils-gdb (branch i860) and gcc ports.
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
source /etc/profile
I=${I860_SRC:-$HOME/src/i860}
top=$(cd "$(dirname "$0")/.." && pwd)
D=$top/objs
T=i860-unknown-linux-gnu
fail() { echo "$1 failed, see $2"; exit 1; }

mkdir -p "$D" && cd "$D" || exit 1
if [ ! -d binutils-gdb ]; then
	git clone -q --shared --branch i860 "$I/binutils-gdb" binutils-gdb || exit 1
	git -C binutils-gdb apply "$top/scripts/binutils-i860-undefweak-branch.patch" || exit 1
fi
mkdir -p binutils-build && cd binutils-build || exit 1
if [ ! -f Makefile ]; then
	../binutils-gdb/configure --target=$T --prefix="$D/i860-tc" --disable-gdb --disable-gdbserver --disable-sim \
		--disable-readline --disable-libdecnumber --disable-gold --disable-gprofng --disable-nls \
		--disable-werror --disable-shared --disable-plugins MAKEINFO=true > configure.log 2>&1 ||
		fail "binutils configure" "$PWD/configure.log"
fi
nice make -j4 MAKEINFO=true > build.log 2>&1 || fail "binutils build" "$PWD/build.log"
make MAKEINFO=true install > install.log 2>&1 || fail "binutils install" "$PWD/install.log"

export PATH=$D/i860-tc/bin:$PATH
mkdir -p "$D/gcc-build" && cd "$D/gcc-build" || exit 1
if [ ! -f Makefile ]; then
	"$I/gcc/configure" --target=$T --prefix="$D/i860-tc" \
		--with-as="$D/i860-tc/bin/$T-as" --with-ld="$D/i860-tc/bin/$T-ld" \
		--enable-languages=c,c++ --disable-bootstrap --disable-multilib \
		--disable-shared --disable-threads --disable-nls --disable-werror \
		--without-headers --with-newlib --disable-lto \
		--disable-libstdcxx --disable-libssp --disable-libquadmath \
		--disable-libgomp --disable-libatomic > configure.log 2>&1 || fail "gcc configure" "$PWD/configure.log"
fi
nice make -j4 all-gcc > build.log 2>&1 || fail "gcc build" "$PWD/build.log"
nice make -j4 all-target-libgcc >> build.log 2>&1 || fail "libgcc build" "$PWD/build.log"
make install-gcc install-target-libgcc > install.log 2>&1 || fail "gcc install" "$PWD/install.log"
echo "i860 toolchain in $D/i860-tc"
