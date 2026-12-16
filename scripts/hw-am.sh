#!/bin/bash
# Test runs on the AMD Kabini machine, whose tree is /mnt/AM (/nfs/AM on the target)
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
#
# usage: hw-am.sh up <tag>          reset, wait for the shell, mount NFS, start gpu-srv
#        hw-am.sh run <cmd...>      run shell lines, each waits for the prompt (WAIT seconds, 60)
#        hw-am.sh quake <tag>       timedemo of Quake from /nfs/AM, log in $HW_LOG/quake-<tag>.log
#        hw-am.sh check             compare the deployed kernel and clients with this tree's build
# The machine's serial console and reset have no defaults, so nothing reaches another test machine:
#   AM_TTY     serial device of the Kabini (required for up, run, quake)
#   AM_RESET   reset command (required for up)
#   AM_NFS     the tree on the target (/nfs/AM), AM_DIR the same on this host (/mnt/AM)
#   AM_TREE    the krnl tree whose build check compares (this one)
#   AM_ARCH    the deployed userland and kernel (x86_64; x86 stays as a fallback)
#   NFS_SERVER (192.168.0.1), NFS_EXPORT (/srv/nfsroot/krnl), HW_LOG (tmp/hw-am)
set -u
d=$(cd "$(dirname "$0")" && pwd)
nfs=${AM_NFS:-/nfs/AM}; host=${AM_DIR:-/mnt/AM}; logs=${HW_LOG:-tmp/hw-am}
arch=${AM_ARCH:-x86_64}
bin=$nfs/$arch/bin
need() { [ -n "${!1:-}" ] || { echo "hw-am: set $1" >&2; exit 2; }; }
cmd=${1:-}; shift || true
mkdir -p "$logs"
case $cmd in
up)
	need AM_TTY; need AM_RESET
	tag=${1:?tag}
	HW_TTY=$AM_TTY HW_RESET=$AM_RESET HW_LOG=$logs WAIT=${WAIT:-30} "$d/hw-cycle.sh" "$tag" "svc start nfs-srv" \
		"echo mount ${NFS_SERVER:-192.168.0.1} 2049 ${NFS_EXPORT:-/srv/nfsroot/krnl} > /nfs/ctl" "ls $nfs/firmware/amdgpu" \
		> /dev/null || exit 1
	grep -a -q 'kabini_me.bin' "$logs/run-$tag.log" || { echo "hw-am: $nfs not reachable, see $logs/run-$tag.log" >&2; exit 1; }
	HW_TTY=$AM_TTY HW_LOG=$logs HW_UNTIL='gpu-srv\] serving' "$d/hw-serial.sh" 60 "svc start gpu-srv" > "$logs/gpu-$tag.log"
	rc=$?
	grep -a -h 'gpu-srv\] serving\|\] ok \|amd-gcn\|\[gcn' "$logs/gpu-$tag.log"
	[ $rc -eq 0 ] || echo "hw-am: gpu-srv did not come up, see $logs/gpu-$tag.log" >&2
	exit $rc
	;;
run)
	need AM_TTY
	for c in "$@"; do HW_TTY=$AM_TTY HW_LOG=$logs "$d/hw-serial.sh" "${WAIT:-60}" "$c" || exit 1; done
	;;
quake)
	need AM_TTY
	tag=${1:?tag}
	HW_TTY=$AM_TTY HW_LOG=$logs "$d/hw-serial.sh" "${WAIT:-180}" \
		"$bin/tyr-glquake -basedir $nfs/quake -nosound -mem 48 +timedemo demo1" | tee "$logs/quake-$tag.log"
	;;
check)
	b=${AM_TREE:-$(cd "$d/.." && pwd)}/build
	rc=0
	# Multiboot kernels: x86 krnl.elf, x86_64 krnl64.elf with its bzImage
	case $arch in
	x86_64) for f in krnl64.elf krnl.bzImage; do cmp "$host/x86_64/$f" "$b/x86_64-efi/$f" || rc=1; done ;;
	*) cmp "$host/$arch/krnl.elf" "$b/$arch-pc-bios/krnl.elf" || rc=1 ;;
	esac
	for f in gpu-srv gltest glsuite vksuite; do cmp "$host/$arch/bin/$f" "$b/$arch/user/$f.elf" || rc=1; done
	ls -l --time-style=+%F.%T "$host/$arch/bin/tyr-glquake" "$host/$arch/piglit/bin/shader_runner" 2>/dev/null
	[ $rc -eq 0 ] && echo "hw-am: kernel and clients match $b"
	exit $rc
	;;
*)
	sed -n '6,17p' "$0"; exit 2
	;;
esac
