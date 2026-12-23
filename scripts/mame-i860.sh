#!/bin/sh
# Boot a krnl disk image in the MAME Samsung MAGIC Station II model; serial A goes to a file or a TCP port.
# usage: mame-i860.sh <bootdisk.img> <console.log | socket:PORT> [MAME arguments]
# I860_MAME: MAME binary; I860_MAME_DIR: directory with roms/ and the NVRAM that boots from disk
# I860_RAM: 8M, 16M, 32M or 64M (default)
# KRNL_SNAP="seconds ...": screen snapshots as PNG files in mame/snap/ next to the disk image
# KRNL_FLOPPY="seconds:image;...": floppy disk inserted at that time, absolute path (see mame-i860.lua)
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
set -e
disk=$(realpath "$1") console=$2
shift 2
here=$(dirname "$(realpath "$0")")
mame=${I860_MAME:-$HOME/src/i860/objs/mame-mame0289/magicst2}
ref=${I860_MAME_DIR:-$HOME/src/i860/tmp/mame}
state=$(dirname "$disk")/mame
# Own NVRAM and configuration, so that runs of other trees do not interfere
if [ ! -d "$state/nvram" ]; then
	mkdir -p "$state"
	cp -r "$ref/nvram" "$ref/cfg" "$state/"
fi
case "$console" in
socket:*) set -- -serial0 null_modem -bitb "socket.127.0.0.1:${console#socket:}" "$@" ;;
*)	console=$(realpath "$console")
	: > "$console"
	set -- -serial0 printer -prin "$console" "$@" ;;
esac
export SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy
rm -rf "$state/snap"
cd "$state"
exec "$mame" magicst2 -rompath "$ref/roms" -video none -sound none -frameskip 10 -nothrottle -skip_gameinfo -ramsize "${I860_RAM:-64M}" \
	-hard "$disk" -snapshot_directory snap -snapname '%g/%i' -autoboot_script "$here/mame-i860.lua" "$@"
