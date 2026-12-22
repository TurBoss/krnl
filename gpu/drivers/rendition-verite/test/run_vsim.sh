#!/bin/sh
# The words of a small scene of the driver through the GL microcode in the simulator of mesa-remeber
# (tools/rendition/vreplay.py): all words consumed, as many triangles, the pixel engine registers the model has
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
tools=${RENDITION_TOOLS:-$HOME/src/mesa-remeber/tools/rendition}
uc=${VERITE_UC:-$HOME/src/mesa-remeber/docs/rendition/v2000gl.uc}
[ -f "$tools/vreplay.py" ] && [ -f "$uc" ] || { echo "vsim: no $tools/vreplay.py or $uc"; exit 1; }
[ -x objs/verite-test/verite_test ] || sh gpu/drivers/rendition-verite/test/run_verite.sh 1 > /dev/null || exit 1
mkdir -p tmp
VERITE_UC=$uc objs/verite-test/verite_test --dump tmp/verite.fifo > tmp/verite-model.txt || { cat tmp/verite-model.txt; exit 1; }
python3 -I "$tools/vreplay.py" tmp/verite.fifo --uc "$uc" --log > tmp/verite-vsim.txt || { tail -3 tmp/verite-vsim.txt; exit 1; }
awk -v names="SrcBase SrcMode SrcMask Stride DstBase DstMode DstFmt PMask . . . . . . ScissorX ScissorY ZBase . . . . FogColor . . . . . . . AlphaThres" '
    BEGIN { split(names, n, " ") }
    FNR == NR && /^model:/ { words = $2; tris = $4 }
    FNR == NR && /^pe / { want[n[$2 + 1]] = $3; next }
    FNR == NR { next }
    /^status/ { status = $2; consumed = $4; total = $6 }
    /^events:/ { for (i = 2; i <= NF; i += 2) if ($i == "tri") vtris = $(i + 1) + 0 }
    $1 == "spr" { split($2, r, "="); split($3, v, "="); got[r[2]] = v[2] }
    END {
        bad = (status != "fifo," || consumed != words || total != words || vtris != tris)
        printf "vsim: %s %s of %s words, %d triangles (model %d)\n", status, consumed, total, vtris, tris
        for (k in want) if (want[k] != got[k]) { printf "  %s: model %s, microcode %s\n", k, want[k], got[k]; bad = 1 }
        print bad ? "VSIM CHECK FAIL" : "VSIM CHECK PASS"
        exit bad
    }' tmp/verite-model.txt tmp/verite-vsim.txt
