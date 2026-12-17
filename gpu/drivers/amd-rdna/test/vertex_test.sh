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
python3 -B - "$tmp/test" "$drv/test" <<'PY'
import os
import re
import shutil
import subprocess
import sys

sys.path.insert(0, sys.argv[2])
from llvm_roundtrip import disassemble

mc = os.getenv("LLVM_MC") or shutil.which("llvm-mc") or "llvm-mc-19"
code = subprocess.check_output([sys.argv[1]], text=True)
shaders = code.split("end\n")
assert len(shaders) == 10 and not shaders[-1]
for i, cpu in enumerate(("gfx1010", "gfx1032", "gfx1102")):
    program, general, vertex_id = shaders[3 * i], shaders[3 * i + 1], shaders[3 * i + 2]
    dis = disassemble(mc, cpu, program)
    # LLVM releases differ in the comma after an export target.
    ops = [re.sub(r"^(exp \w+),", r"\1", " ".join(line.split(";")[0].split()))
           for line in dis.splitlines() if "encoding:" in line]
    gfx11 = cpu == "gfx1102"
    assert ops.count("v_mul_lo_u32 v11, v11, v0") == 2
    assert sum(op.startswith("v_cmp_ge_u32") and op.endswith(", v0") for op in ops) == 2
    assert ops.count("v_cndmask_b32_e32 v11, -16, v11, vcc_lo") == 2
    load = "buffer_load_b{} v[{}], v11, s[12:15], 0 offen glc dlc" if gfx11 else \
           "buffer_load_dwordx{} v[{}], v11, s[12:15], 0 offen glc dlc"
    for width, regs in (("96" if gfx11 else "3", "20:22"), ("64" if gfx11 else "2", "24:25"),
                        ("128" if gfx11 else "4", "28:31")):
        assert load.format(width, regs) in ops, (width, regs)
    smem = "s_load_b128" if gfx11 else "s_load_dwordx4"
    assert ops.count(smem + " s[12:15], s[2:3], 0x30") == 1
    if gfx11:
        assert ops[0] == "s_bfe_u32 s6, s3, 0x40018" and "exp prim v0, off, off, off done" in ops
        assert ops[ops.index("s_mov_b64 s[102:103], s[14:15]") + 1] == "v_mov_b32_e32 v0, v5"
        assert ops[-7:] == ["s_mov_b32 exec_lo, s4", "s_cbranch_execz 7", "v_mbcnt_lo_u32_b32 v10, -1, s6",
                            "buffer_store_b128 v[32:35], v10, s[100:103], s5 idxen", "s_waitcnt_vscnt null, 0x0",
                            "exp pos0 v36, v37, v38, v39 done", "s_endpgm"], ops[-7:]
        assert not any(op.startswith("v_and_b32") and op.endswith("0x3ff, v0") for op in ops)
    else:
        assert ops[0] == "s_mov_b32 s4, exec_lo"
        assert ops[-4:] == ["s_mov_b32 exec_lo, s4", "exp pos0 v36, v37, v38, v39 done",
                            "exp param0 v32, v33, v34, v35", "s_endpgm"]
    ops = [re.sub(r"^(exp \w+),", r"\1", " ".join(line.split(";")[0].split()))
           for line in disassemble(mc, cpu, general).splitlines() if "encoding:" in line]
    if gfx11:
        assert ops[-8:] == ["s_mov_b32 exec_lo, s4", "s_cbranch_execz 9", "v_mbcnt_lo_u32_b32 v10, -1, s6",
                            "buffer_store_b128 v[36:39], v10, s[100:103], s5 idxen",
                            "buffer_store_b128 v[32:35], v10, s[100:103], s5 idxen offset:16",
                            "s_waitcnt_vscnt null, 0x0", "exp pos0 v36, v37, v38, v39 done", "s_endpgm"], ops[-8:]
    else:
        assert ops[-5:] == ["s_mov_b32 exec_lo, s4", "exp pos0 v36, v37, v38, v39 done",
                            "exp param0 v36, v37, v38, v39", "exp param1 v32, v33, v34, v35", "s_endpgm"], ops[-5:]
    ops = [" ".join(line.split(";")[0].split())
           for line in disassemble(mc, cpu, vertex_id).splitlines() if "encoding:" in line]
    load = ("s_load_b32" if gfx11 else "s_load_dword") + " s12, s[0:1], 0x20"  # after two V#s
    assert ops[ops.index(load) + 2] == "v_add_nc_u32_e32 v20, s12, v0", ops
    for c in range(4):
        assert "v_mov_b32_e32 v%d, v%d" % (24 + c, 8 if gfx11 else 3) in ops, ops
    print(cpu + ": vertex shader ABI and LLVM round-trip passed")
PY
