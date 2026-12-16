#!/bin/bash
# Runner list of the built piglit C tests with the command lines piglit's opengl profile runs them with
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
#
# usage: piglit-list.sh <piglit src> <build piglit dir with tests.tsv> [bin prefix on the target] [target piglit src] > list.txt
#   Each line is "label<TAB>command". A binary piglit runs once keeps its name as label; one run with several
#   argument sets gets "name@args" per run. Binaries piglit does not list run plainly. Multisample variants
#   (-samples=N) and shader_runner are left out, and -fbo is dropped unless FBO=1 (window rendering as in earlier lists).
#   Data file arguments under <piglit src> point to the target's piglit tree, by default the parent of the bin prefix.
set -eu
src=$1 out=$2 bin=${3:-/nfs/TWO/x86/piglit/bin}
tsrc=${4:-${bin%/bin}}
asrc=$(cd "$src" && pwd)
cmds=$(mktemp "${TMPDIR:-$out}/cmds.XXXXXX")
trap 'rm -f "$cmds"' EXIT
(cd "$src" && python3 piglit-print-commands.py tests/opengl.py 2> /dev/null) > "$cmds"
# piglit executable -> source file (directory of its CMakeLists), from piglit_add_executable (name file ...)
for d in $(cut -f2 "$out/tests.tsv" | xargs -n1 dirname | sort -u); do
    for f in "$d"/CMakeLists.gl.txt "$d"/CMakeLists.txt; do
        [ -f "$f" ] || continue
        tr '\n' ' ' < "$f" | grep -o 'piglit_add_executable *( *[^ )]* *[^ )]*' |
            sed -E "s#piglit_add_executable *\( *([^ ]+) +([^ ]+)#\1\t$d/\2#"
    done
done | awk -F'\t' -v bin="$bin" -v asrc="$asrc/" -v tsrc="$tsrc/" -v cmds="$cmds" -v fbo="${FBO:-0}" '
    FILENAME == "-" { exe_src[$1] = $2; next }
    FILENAME != cmds { name_of[$2] = $1; is_name[$1] = 1; order[++n] = $1; next }
    {
        i = index($0, " ::: "); label = substr($0, 1, i - 1); cmd = substr($0, i + 5)
        if (cmd !~ /^bin\// || cmd ~ /-samples=/) next
        split(substr(cmd, 5), w, " "); exe = w[1]
        # executables of several sources are listed under their own name
        if (exe in is_name) k = exe
        else if ((exe in exe_src) && (exe_src[exe] in name_of)) k = name_of[exe_src[exe]]
        else next
        args = substr(cmd, 5 + length(exe))
        if (fbo != 1) sub(/ -fbo$/, "", args)
        gsub(/  +/, " ", args)
        while ((i = index(args, asrc)) > 0) args = substr(args, 1, i - 1) tsrc substr(args, i + length(asrc))
        if ((k SUBSEP args) in seen) next
        seen[k SUBSEP args] = 1; runs[k] = runs[k] args "\n"; ++nruns[k]
    }
    END {
        for (j = 1; j <= n; ++j) {
            k = order[j]
            # shader_runner only runs .shader_test files, which the shader profile lists, not opengl.py
            if (k ~ /shader_runner$/) continue
            if (!(k in runs)) { printf "%s\t%s/%s -auto\n", k, bin, k; continue }
            m = split(runs[k], a, "\n")
            for (r = 1; r < m; ++r) {
                tag = a[r]; sub(/ -auto.*$/, "", tag); sub(/^ /, "", tag); gsub(/ /, "_", tag)
                printf "%s\t%s/%s%s\n", (nruns[k] == 1 || tag == "") ? k : k "@" tag, bin, k, a[r]
            }
        }
    }
' - "$out/tests.tsv" "$cmds"
