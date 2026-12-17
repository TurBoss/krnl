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
    return dis.stdout
