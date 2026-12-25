# Sourced by the host test scripts: host_job <command> runs it in the background, at most ${JOBS:-4} at a time on the
# shared build machine; host_wait waits for the rest. Both return non-zero when a job failed.
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
host_pids="" host_n=0
host_wait_oldest() {
    set -- $host_pids
    host_p=$1
    shift
    host_pids="$*" host_n=$((host_n - 1))
    wait "$host_p"
}
host_job() {
    while [ $host_n -gt 0 ] && [ $host_n -ge "${JOBS:-4}" ]; do host_wait_oldest || return 1; done
    "$@" &
    host_pids="$host_pids $!" host_n=$((host_n + 1))
}
host_wait() {
    while [ $host_n -gt 0 ]; do host_wait_oldest || return 1; done
}
