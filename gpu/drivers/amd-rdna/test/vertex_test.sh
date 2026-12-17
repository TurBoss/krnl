#!/bin/sh
# Disassemble generated fetch, transform, control flow and export instructions.
# SPDX-License-Identifier: GPL-2.0-only
set -eu
cd "$(dirname "$0")/../../../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
drv=gpu/drivers/amd-rdna
"${CXX:-g++}" -std=c++20 -O2 -Wall -Wextra -Werror -Iinclude -Iuser -Igpu \
    "$drv"/rdna_cg.cc gpu/core/shader/ir.cc "$drv"/test/vertex_test.cc -o "$tmp/test"
python3 - "$tmp/test" <<'PY'
import os
import re
import shutil
import subprocess
import sys

mc = os.getenv("LLVM_MC") or shutil.which("llvm-mc") or "llvm-mc-19"
code = subprocess.check_output([sys.argv[1]], text=True)
shaders = code.split("0x00 0x00 0x81 0xbf\n")
assert len(shaders) == 3 and not shaders[-1]
for cpu, program in zip(("gfx1010", "gfx1032"), shaders):
    program += "0x00 0x00 0x81 0xbf\n"
    args = [mc, "-triple=amdgcn", "-mcpu=" + cpu, "-show-encoding"]
    dis = subprocess.run(args + ["-disassemble"], input=program, text=True, capture_output=True, check=True)
    assert not dis.stderr, dis.stderr
    asm = subprocess.check_output(args, input=dis.stdout, text=True)
    assert [b for inst in re.findall(r"encoding: \[(.*?)\]", asm) for b in inst.split(",")] == program.split()
    ops = [" ".join(line.split(";")[0].split()) for line in dis.stdout.splitlines() if "encoding:" in line]
    assert ops[0] == "s_mov_b32 s4, exec_lo"
    assert ops.count("v_mul_lo_u32 v11, v11, v0") == 2
    assert sum(op.startswith("v_cmp_ge_u32") and op.endswith(", v0") for op in ops) == 2
    assert ops.count("v_cndmask_b32_e32 v11, -16, v11, vcc_lo") == 2
    assert "buffer_load_dwordx3 v[20:22], v11, s[12:15], 0 offen glc dlc" in ops
    assert "buffer_load_dwordx2 v[24:25], v11, s[12:15], 0 offen glc dlc" in ops
    assert "buffer_load_dwordx4 v[28:31], v11, s[12:15], 0 offen glc dlc" in ops
    assert ops.count("s_load_dwordx4 s[12:15], s[2:3], 0x30") == 1
    assert ops[-4:] == ["s_mov_b32 exec_lo, s4", "exp pos0 v36, v37, v38, v39 done",
                        "exp param0 v32, v33, v34, v35", "s_endpgm"]
    print(cpu + ": vertex shader ABI and LLVM round-trip passed")
PY
