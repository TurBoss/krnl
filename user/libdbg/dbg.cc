// Debugger's side of kDebug: controls, reads and changes another process
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "libdbg/dbg.h"
#include "common/ring_client.h"

namespace dbg {

int32_t Process::call(abi::DebugOp op, uint32_t id, const void* buf, size_t len, uint64_t offset, uint64_t aux0, uint64_t aux1) {
    abi::Sqe sqe = usr::make_sqe(abi::OpCode::kDebug, id, reinterpret_cast<uintptr_t>(buf), static_cast<uint32_t>(len),
                                 static_cast<uint32_t>(op), 0);
    sqe.offset = offset;
    sqe.aux[0] = aux0;
    sqe.aux[1] = aux1;
    int32_t r = abi::kErrAgain;
    while (r == abi::kErrAgain) r = usr::ring_call(ring_, sqe);
    return r;
}

int32_t Process::wait(abi::DebugEvent& ev, uint32_t ms) { return call(abi::DebugOp::kWait, pid_, &ev, 0, 0, ms); }

int32_t Process::info(abi::DebugInfo& out, usr::Vec<abi::DebugThread>* threads) {
    int32_t n = call(abi::DebugOp::kInfo, pid_, &out);
    while (threads && n >= 0) {
        const auto room = static_cast<size_t>(n);
        if (!threads->resize(room)) return abi::kErrNoMem;
        n = call(abi::DebugOp::kInfo, pid_, &out, 0, 0, reinterpret_cast<uintptr_t>(threads->data()), room);
        if (n < 0 || static_cast<size_t>(n) > room) continue; // more threads by now
        threads->resize(static_cast<size_t>(n));
        break;
    }
    return n;
}

int32_t Process::regs(uint32_t tid, usr::Vec<abi::DebugReg>& out) {
    const int32_t n = call(abi::DebugOp::kRegs, tid);
    if (n < 0) return n;
    if (!out.resize(static_cast<size_t>(n))) return abi::kErrNoMem;
    return call(abi::DebugOp::kRegs, tid, out.data(), out.size());
}

int32_t Process::set_reg(uint32_t tid, uint32_t index, uint64_t value) {
    return call(abi::DebugOp::kSetReg, tid, nullptr, index, value);
}

int32_t Process::set_pc(uint32_t tid, uint64_t value) {
    usr::Vec<abi::DebugReg> r;
    int32_t rc = regs(tid, r);
    if (rc < 0) return rc;
    const int32_t pc = find_reg(r, abi::kDebugRegPc), npc = find_reg(r, "npc");
    if (pc < 0) return abi::kErrNotImpl;
    rc = set_reg(tid, static_cast<uint32_t>(pc), value);
    if (rc == 0 && npc >= 0) rc = set_reg(tid, static_cast<uint32_t>(npc), value + 4u);
#if defined(__powerpc64__)
    if (rc == 0) rc = set_reg(tid, static_cast<uint32_t>(find_reg(r, "r12")), value); // a function finds its TOC with it
#endif
    return rc;
}

size_t Process::read(uint64_t addr, void* buf, size_t len) {
    size_t done = 0;
    while (done < len) {
        const int32_t n = call(abi::DebugOp::kRead, pid_, static_cast<uint8_t*>(buf) + done, len - done, addr + done);
        if (n <= 0) break;
        done += static_cast<size_t>(n);
    }
    return done;
}

size_t Process::write(uint64_t addr, const void* buf, size_t len) {
    size_t done = 0;
    while (done < len) {
        const int32_t n = call(abi::DebugOp::kWrite, pid_, static_cast<const uint8_t*>(buf) + done, len - done, addr + done);
        if (n <= 0) break;
        done += static_cast<size_t>(n);
    }
    return done;
}

int32_t find_reg(const usr::Vec<abi::DebugReg>& regs, abi::DebugRegRole role) {
    for (size_t i = 0; i < regs.size(); ++i)
        if (regs[i].role == role) return static_cast<int32_t>(i);
    return -1;
}

int32_t find_reg(const usr::Vec<abi::DebugReg>& regs, const char* name) {
    for (size_t i = 0; i < regs.size(); ++i)
        if (usr::str_eq(regs[i].name, name)) return static_cast<int32_t>(i);
    return -1;
}

} // namespace dbg
