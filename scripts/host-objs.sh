# Sourced from the top directory by the host test scripts, which compile with -MD: host_stale <object> is true when the
# object is missing or older than its source or any header it read (rivr and system ones too) by its dependency file.
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
host_stale() {
    [ -f "$1" ] && [ -f "${1%.o}.d" ] || return 0
    for dep in $(sed -e 's/^[^:]*://' -e 's/\\$//' "${1%.o}.d"); do
        [ -f "$dep" ] && [ ! "$dep" -nt "$1" ] || return 0
    done
    return 1
}
