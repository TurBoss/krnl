#!/bin/sh
# Assemble the expected graphics shaders independently using LLVM.
# SPDX-License-Identifier: GPL-2.0-only
set -eu
cd "$(dirname "$0")/../../../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
drv=gpu/drivers/amd-rdna
"${CXX:-g++}" -std=c++20 -O2 -Wall -Wextra -Werror -Iinclude -Iuser -Igpu \
    "$drv"/rdna_graphics_cg.cc "$drv"/rdna_cg.cc gpu/core/shader/ir.cc "$drv"/test/graphics_test.cc -o "$tmp/test"
python3 - "$tmp/test" <<'PY'
import os
import re
import shutil
import subprocess
import sys

mc = os.getenv("LLVM_MC") or shutil.which("llvm-mc") or "llvm-mc-19"
data = iter(subprocess.check_output([sys.argv[1]], text=True).splitlines())
vs = """
v_lshlrev_b32_e32 v0, 5, v0
buffer_load_dwordx4 v[1:4], v0, s[0:3], 0 offen glc dlc
buffer_load_dwordx4 v[5:8], v0, s[0:3], 0 offen offset:16 glc dlc
s_waitcnt vmcnt(0)
exp pos0 v1, v2, v3, v4 done
exp param0 v5, v6, v7, v8
s_endpgm
"""
tail = "exp mrt0 v2, v3, v4, v5 done vm\ns_endpgm\n"
smooth = [f"v_interp_p1_f32 v{2+i}, v0, attr0.{c}\nv_interp_p2_f32 v{2+i}, v1, attr0.{c}\n"
          for i, c in enumerate("xyzw")]
flat = [f"v_interp_mov_f32 v{2+i}, p0, attr0.{c}\n" for i, c in enumerate("xyzw")]
sample = "image_sample_lz v[2:5], v[2:3], s[0:7], s[8:11] dmask:0xf dim:SQ_RSRC_IMG_2D glc dlc\ns_waitcnt vmcnt(0)\n"
other = "image_sample_lz v[4:7], v[12:13], s[16:23], s[24:27] dmask:0xf dim:SQ_RSRC_IMG_2D glc dlc\ns_waitcnt vmcnt(0)\n"
for cpu in ("gfx1010", "gfx1032"):
    for expected in (vs, "s_mov_b32 m0, s0\n" + "".join(smooth) + tail,
                     "s_mov_b32 m0, s0\n" + "".join(flat) + tail,
                     "s_mov_b32 m0, s12\n" + "".join(smooth[:2]) + sample + tail, other):
        spec = subprocess.run([mc, "-triple=amdgcn", "-mcpu=" + cpu, "-show-encoding"],
                              input=expected, text=True, capture_output=True, check=True)
        assert not spec.stderr, spec.stderr
        assert "".join(re.findall(r"0x([0-9a-f]{2})", spec.stdout)) == next(data), expected
    print(cpu + ": graphics descriptor and LLVM shader checks passed")
assert next(data, None) is None
PY
