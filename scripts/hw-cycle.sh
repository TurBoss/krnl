#!/bin/bash
# Reset the test machine, wait for the krnl shell on its serial console, then run commands
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
#
# usage: hw-cycle.sh <tag> [command...]   logs: $HW_LOG/boot-<tag>.log and run-<tag>.log (default tmp/hw)
# HW_RESET is the reset command (default "$HOME/nanokvm.sh reset"), WAIT the seconds per command (30).
set -u
d=$(dirname "$0"); tty=${HW_TTY:-/dev/ttyUSB0}; logs=${HW_LOG:-tmp/hw}; tag=$1; shift
mkdir -p "$logs"
stty -F "$tty" 115200 cs8 -cstopb -parenb raw -echo -crtscts clocal
timeout 240 cat "$tty" > "$logs/boot-$tag.log" & cp=$!
sleep 0.5
${HW_RESET:-$HOME/nanokvm.sh reset} > /dev/null
for i in $(seq 1 45); do
    sleep 5
    grep -a -q 'krnl\$' "$logs/boot-$tag.log" && break
done
sleep 3
kill $cp 2>/dev/null; wait $cp 2>/dev/null
grep -a -q 'krnl\$' "$logs/boot-$tag.log" || { echo "no shell after $((i * 5)) s"; exit 1; }
echo "shell after $((i * 5)) s"
for c in "$@"; do HW_LOG=$logs "$d/hw-serial.sh" "${WAIT:-30}" "$c"; done | tee "$logs/run-$tag.log"
