#!/bin/sh
# Gate for changes of the reference code (sw_pipe, shader interpreter and JIT, gpu-srv): runs every host rig that
# compares against the software pipe, serially, and writes one summary line per rig; two summaries diff base and change
#   scripts/ref-gate.sh [--quick] [-o summary] [rig pattern...]   (default summary: objs/ref-gate/summary.txt)
#   scripts/ref-gate.sh --diff base.txt change.txt
#   scripts/ref-gate.sh --list [--quick]
#   scripts/ref-gate.sh --resum [-o summary] [--quick] [rig pattern...]   (summary again from the logs of the last run)
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/.." || exit 1
OUT=objs/ref-gate
JOBS=${JOBS:-4} # parallel compiles of a rig (scripts/host-jobs.sh), the rigs run one after another

# rig|variant|env|full args|quick args ("-": not in --quick); rigs without a line run with their defaults
overrides() {
    cat <<'EOF'
sgi-crime/crime3d|s1||300 1|30 1
sgi-crime/crime3d|closest|FIXED_CLOSEST=1|300 5|-
nv-common/nv40_pipe|s11||8 11|2 11
nv-common/nv40_pipe|s2026||8 2026|-
nv-common/nv40_pipe|s7920||8 7920|-
amd-r300/r300|60||60|10
amd-r300/r300|env||8 1 1|-
amd-r600/pipe|s1||1 1|1 1
amd-r600/pipe|s4||1 4|-
amd-r600/pipe|s5||1 5|-
amd-r600/pipe|s6||1 6|-
amd-r600/pipe|s7||1 7|-
amd-r600/r600|||300|30
vivante-gc/draw|s11||200 11|20 11
3dlabs-glint/glint|||300|30
3dlabs-permedia/permedia|||300|30
matrox-mga/mga|||300|30
s3-savage/savage|||300|30
EOF
}

# the interpreter of a runner's #! line
shell() { sed -n '1s/^#! *//p' "$1" | grep . || echo sh; }

# rig|command: driver and gpu-srv runners that build the software pipe, then the host tests of run_tests.sh doing so
rigs() {
    for s in gpu/drivers/*/test/*.sh gpu/core/util/test/*.sh; do
        grep -q "sw_pipe" "$s" || continue
        d=${s%/test/*}; d=${d#gpu/drivers/}; d=${d#gpu/}
        n=${s##*/}; n=${n%.sh}; n=${n#run_}
        echo "$(echo "$d" | tr / -)/$n|$(shell "$s") $s"
    done
    for s in gpu/gpu-srv/test/run_*.sh; do
        grep -qE "sw_pipe|run_fixed.sh" "$s" || continue
        n=${s##*/}; n=${n%.sh}
        echo "gpu-srv/${n#run_}|$(shell "$s") $s"
    done
    # run NAME ... $SW and built NAME script, with continuation lines joined
    awk '/\\$/ { sub(/\\$/, ""); l = l $0; next } { print l $0; l = "" }' tests/host/run_tests.sh | sed 's/^ *if //; s/;/ /g' |
        while read -r w name rest; do
            case "$w" in
            run) case "$rest" in *'$SW'*) echo "host/$name|sh tests/host/run_tests.sh $name" ;; esac ;;
            built) set -- $rest; grep -q "sw_pipe" "$1" 2>/dev/null && echo "host/$name|sh tests/host/run_tests.sh $name" ;;
            esac
        done
    for t in interp_test g80_test; do echo "host/$t|sh tests/host/run_tests.sh $t"; done
    echo "host/tnl_jit_test|sh tests/host/tnl-jit-test/build.sh && objs/host/bin/tnl_jit_test"
}

# label|env|command with arguments, one per run
runs() {
    ov=$(overrides)
    rigs | awk -F'|' '!seen[$1]++' | while IFS='|' read -r rig cmd; do
        lines=$(echo "$ov" | awk -F'|' -v r="$rig" '$1 == r')
        if [ -z "$lines" ]; then echo "$rig||$cmd"; continue; fi
        echo "$lines" | while IFS='|' read -r r v e full quick; do
            a=$full
            if [ -n "$QUICK" ]; then [ "$quick" = - ] && continue; a=$quick; fi
            echo "$rig${v:+/$v}|$e|$cmd $a"
        done
    done
}

selected() {
    l=$1; shift
    [ $# -eq 0 ] && return 0
    for p in "$@"; do case "$l" in *$p*) return 0 ;; esac; done
    return 1
}

# status checks failed differ apart from a log: the "... TEST PASS|FAIL (n checks, m failed)" lines, else all "n checks"
# lines; ERROR without such a line or when a signal ended the rig
summarize() {
    awk -v rc="$2" '
    function num(re,   s) { if (!match($0, re)) return -1; s = substr($0, RSTART, RLENGTH); sub(/[^0-9].*/, "", s); return s + 0 }
    {
        st = 0
        if (match($0, /[0-9]+ of [0-9]+ checks failed/)) {
            s = substr($0, RSTART, RLENGTH); split(s, a, " "); f += a[1]; c += a[3]; st = 1
        } else if (match($0, /[0-9]+ passed, [0-9]+ failed/)) {
            s = substr($0, RSTART, RLENGTH); split(s, a, " "); f += a[3]; c += a[1] + a[3]; st = 1
        } else if ((n = num("[0-9]+ (checks?|cases)")) >= 0) {
            m = num("[0-9]+ (failed|failures)")
            c += n; st = 1; if (m > 0) f += m
            if ($0 ~ /TEST (PASS|FAIL)/) { tl = 1; tc += n; if (m > 0) tf += m }
        }
        if ($0 ~ /TEST (PASS|FAIL)|[A-Z] (PASS|FAIL) \(|^(PASS|FAIL) /) st = 1
        if ($0 ~ /TEST FAIL|[A-Z] FAIL \(|^FAIL |FAILED/) { fail = 1; st = 1 }
        if (st) seen = 1
        s = $0
        while (match(s, /[0-9]+ differ([^s]|$)/)) { d += substr(s, RSTART, RLENGTH) + 0; s = substr(s, RSTART + RLENGTH) }
        s = $0
        while (match(s, /[0-9]+ of [0-9]+ pixels apart/)) { p += substr(s, RSTART, RLENGTH) + 0; s = substr(s, RSTART + RLENGTH) }
    }
    END {
        if (tl) { c = tc; f = tf }
        status = !seen || rc > 128 ? "ERROR" : (fail || f > 0 || rc != 0) ? "FAIL" : "PASS"
        printf "%-5s checks %9d failed %6d differ %9d apart %9d rc %d\n", status, c, f, d, p, rc
    }' "$1"
}

case "$1" in
--diff)
    [ $# -eq 3 ] || { echo "usage: $0 --diff base.txt change.txt"; exit 2; }
    awk 'NR == FNR { b[$1] = $0; next }
         { seen[$1] = 1; if (!($1 in b)) { print "new:     " $0; x = 1 } else if (b[$1] != $0) { print "base:    " b[$1]; print "change:  " $0; x = 1 } }
         END { for (k in b) if (!(k in seen)) { print "missing: " b[k]; x = 1 } if (!x) print "no differences"; exit x }' "$2" "$3"
    exit $?
    ;;
esac

QUICK="" LIST="" RESUM="" SUM=$OUT/summary.txt
while [ $# -gt 0 ]; do
    case "$1" in
    --quick) QUICK=1 ;;
    --list) LIST=1 ;;
    --resum) RESUM=1 ;;
    -o) SUM=$2; shift ;;
    *) break ;;
    esac
    shift
done
if [ -n "$LIST" ]; then runs | while IFS='|' read -r l e c; do selected "$l" "$@" && echo "$l: ${e:+$e }$c"; done; exit 0; fi

mkdir -p $OUT
: > "$SUM.tmp"
rc=0
runs > $OUT/runs.txt
while IFS='|' read -r label env cmd; do
    selected "$label" "$@" || continue
    log=$OUT/$(echo "$label" | tr / _).log
    start=$(date +%s)
    if [ -n "$RESUM" ]; then
        r=$(sed -n 's/^ref-gate: rc //p' "$log" 2>/dev/null)
        [ -n "$r" ] || r=255
    else
        env $env JOBS=$JOBS nice -n 10 sh -c "$cmd" > "$log" 2>&1 < /dev/null
        r=$?
        echo "ref-gate: rc $r" >> "$log"
    fi
    line=$(printf "%-34s %s %ds" "$label" "$(summarize "$log" $r)" $(($(date +%s) - start)))
    echo "$line"
    echo "$line" | sed 's/ [0-9]*s$//' >> "$SUM.tmp"
    case "$line" in *" PASS "*) ;; *) rc=1 ;; esac
done < $OUT/runs.txt
mv "$SUM.tmp" "$SUM"
echo "summary: $SUM, logs in $OUT"
exit $rc
