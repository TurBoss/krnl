#!/bin/bash
# Type one line into the krnl shell on a serial console and print what comes back
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
#
# usage: hw-serial.sh <seconds> <command...>   (HW_TTY, default /dev/ttyUSB0, 115200 8N1)
# Returns when the shell prompt is back (HW_UNTIL, an ERE, overrides it), at the latest after <seconds>;
# the exit status is 1 on a timeout. HW_RETRY=<n> resends the line up to n times when the shell answers
# "unknown command" (default 2: the first run of a binary just copied to NFS often does).
# The line is written in one burst; HW_PACE=<ms> spaces the characters instead.
set -u
tty=${HW_TTY:-/dev/ttyUSB0}
w=$1; shift
until_re=${HW_UNTIL:-'^krnl\$ ?$'}
tries=${HW_RETRY:-2}
stty -F "$tty" 115200 cs8 -cstopb -parenb raw -echo -crtscts clocal
mkdir -p "${HW_LOG:-tmp/hw}"
log=$(mktemp "${HW_LOG:-tmp/hw}/serial.XXXXXX")
line="$*"$'\n'

send() {
	if [ "${HW_PACE:-0}" -gt 0 ]; then
		for ((i = 0; i < ${#line}; i++)); do printf '%s' "${line:i:1}" > "$tty"; sleep "0.$(printf '%03d' "$HW_PACE")"; done
	else
		printf '%s' "$line" > "$tty"
	fi
}

# Output since byte offset $1 of the log.
since() { tail -c +$(($1 + 1)) "$log" | tr -d '\r'; }

timeout $((w * (tries + 1) + 2)) cat "$tty" > "$log" & p=$!
sleep 0.3
rc=1
while :; do
	from=$(stat -c %s "$log")
	send
	end=$((SECONDS + w))
	rc=1
	while [ $SECONDS -lt $end ] && kill -0 $p 2>/dev/null; do
		sleep 0.2
		since "$from" | grep -a -q -E "$until_re" && { rc=0; break; }
	done
	if [ $tries -gt 0 ] && since "$from" | grep -a -q 'unknown command:'; then
		tries=$((tries - 1))
		continue
	fi
	break
done
sleep 0.2
kill $p 2>/dev/null; wait $p 2>/dev/null
tr -d '\r' < "$log"
rm -f "$log"
[ $rc -eq 0 ] || echo "hw-serial: no end pattern within ${w} s" >&2
exit $rc
