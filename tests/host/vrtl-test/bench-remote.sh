#!/bin/sh
# Syncs the minimal vrtl + rivr sources to a remote Linux host (e.g. ARM64), builds native Linux binaries, and runs benchmarks.
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
#
# Usage: tests/host/vrtl-test/bench-remote.sh [user@host] [bench args...]
set -eu
HOST="${1:-user@192.168.1.2}"
if [ $# -gt 0 ]; then shift; fi
cd "$(dirname "$0")/../../.."
REMOTE_DIR="vrtl-bench"

echo "==> Syncing vrtl + rivr harness to $HOST:~/$REMOTE_DIR"
tar -cf - \
    --exclude='rivr/build' --exclude='rivr/.git' --exclude='*.o' --exclude='*.a' \
    include user/common user/vrtl rivr scripts/host-rivr.sh \
    tests/host/vrtl-test tests/host/shader-test/host_usr.cc \
    assets/font8x8.psf assets/font8x16.psf \
    | ssh "$HOST" "mkdir -p $REMOTE_DIR && tar -xf - -C $REMOTE_DIR"

echo "==> Building natively on $HOST"
ssh "$HOST" "cd $REMOTE_DIR && uname -a &&
    case \$(uname -m) in
        aarch64|arm64) B=arm ;;
        x86_64|i?86) B=x86 ;;
        riscv64) B=riscv ;;
        *) B='' ;;
    esac &&
    BACKENDS=\$B sh tests/host/vrtl-test/build.sh"

echo "==> Running vrtl_jit_test + vrtl_dos_bench on $HOST"
ssh "$HOST" "cd $REMOTE_DIR && ./objs/host/bin/vrtl_jit_test 200 && ./objs/host/bin/vrtl_dos_bench $*"
