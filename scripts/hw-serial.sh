#!/bin/bash
# Type one line into the krnl shell on a serial console and print what comes back
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
#
# usage: hw-serial.sh <seconds> <command...>   (HW_TTY, default /dev/ttyUSB0, 115200 8N1)
# The line is written in one burst; HW_PACE=<ms> spaces the characters instead.
set -u
tty=${HW_TTY:-/dev/ttyUSB0}
w=$1; shift
stty -F "$tty" 115200 cs8 -cstopb -parenb raw -echo -crtscts clocal
mkdir -p "${HW_LOG:-tmp/hw}"
log=$(mktemp "${HW_LOG:-tmp/hw}/serial.XXXXXX")
timeout $((w + 1)) cat "$tty" > "$log" & p=$!
sleep 0.3
line="$*"$'\n'
if [ "${HW_PACE:-0}" -gt 0 ]; then
	for ((i = 0; i < ${#line}; i++)); do printf '%s' "${line:i:1}" > "$tty"; sleep "0.$(printf '%03d' "$HW_PACE")"; done
else
	printf '%s' "$line" > "$tty"
fi
wait $p 2>/dev/null
tr -d '\r' < "$log"
rm -f "$log"
