# Disassemble with LLVM and check the result reassembles to the same instructions.
# Fields the hardware ignores, like src2 of two-operand VOP3, are re-encoded
# differently by LLVM releases, so compare the disassembly, not the bytes.
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only

import re
import subprocess


def _listing(text):
    out = []
    for line in text.splitlines():
        if "encoding:" not in line:
            continue
        inst, encoding = line.split(";", 1)
        out.append((" ".join(inst.split()), encoding.count("0x")))
    return out


def disassemble(mc, cpu, code):
    args = [mc, "-triple=amdgcn", "-mcpu=" + cpu, "-show-encoding"]
    dis = subprocess.run(args + ["-disassemble"], input=code, text=True, capture_output=True, check=True)
    assert not dis.stderr, dis.stderr
    first = _listing(dis.stdout)
    assert sum(size for _, size in first) == len(code.split()), "undecoded bytes"
    asm = subprocess.check_output(args, input=dis.stdout, text=True)
    again = " ".join(b for inst in re.findall(r"encoding: \[(.*?)\]", asm) for b in inst.split(","))
    second = subprocess.run(args + ["-disassemble"], input=again, text=True, capture_output=True, check=True)
    assert not second.stderr, second.stderr
    assert _listing(second.stdout) == first, "LLVM round-trip changed instructions"
    check_export_hazard([inst for inst, _ in first])
    return dis.stdout


def _vgprs(operand):
    m = re.fullmatch(r"v(\d+)", operand) or re.fullmatch(r"v\[(\d+):(\d+)\]", operand)
    if not m:
        return set()
    lo = int(m.group(1))
    return set(range(lo, int(m.group(m.lastindex)) + 1))


def check_export_hazard(insts):
    """Exports read their VGPRs after issue: none may be written before
    S_WAITCNT EXPCNT(0) or the end of the program."""
    for i, inst in enumerate(insts):
        if not inst.startswith("exp "):
            continue
        sources = set().union(*(_vgprs(o) for o in re.findall(r"v\[\d+:\d+\]|v\d+", inst.split(None, 2)[2])))
        for later in insts[i + 1:]:
            if "expcnt(0)" in later or later.startswith(("s_endpgm", "s_waitcnt_expcnt null, 0x0")):
                break
            name, _, ops = later.partition(" ")
            if not name.startswith(("v_", "buffer_load", "global_load", "lds_param_load", "image_")) or not ops:
                continue
            written = _vgprs(ops.split(",")[0].strip())
            assert not written & sources, "%s overwrites a VGPR of %s before EXPCNT(0)" % (later, inst)
