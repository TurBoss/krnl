// Debugger's side of kDebug: controls, reads and changes another process
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "common/vec.h"
#include "usr/usr.h"

namespace dbg {

// Results are those of kDebug: 0 or more, or a negative abi error.
class Process {
public:
    Process(abi::IoRing& ring, uint32_t pid) : ring_(ring), pid_(pid) {}
    uint32_t pid() const { return pid_; }

    int32_t attach() { return call(abi::DebugOp::kAttach, pid_); }
    int32_t detach() { return call(abi::DebugOp::kDetach, pid_); }
    int32_t stop() { return call(abi::DebugOp::kStop, pid_); }
    int32_t cont() { return call(abi::DebugOp::kCont, pid_, 0, abi::kDebugAll); }
    int32_t cont_thread(uint32_t tid) { return call(abi::DebugOp::kCont, tid); }
    int32_t wait(abi::DebugEvent& ev, uint32_t ms = 0);
    int32_t info(abi::DebugInfo& out, usr::Vec<abi::DebugThread>* threads = nullptr);
    int32_t regs(uint32_t tid, usr::Vec<abi::DebugReg>& out);
    int32_t set_reg(uint32_t tid, uint32_t index, uint64_t value);
    // Continues a thread at the entry of a function.
    int32_t set_pc(uint32_t tid, uint64_t value);
    // Number of bytes up to the first address that cannot be accessed.
    size_t read(uint64_t addr, void* buf, size_t len);
    size_t write(uint64_t addr, const void* buf, size_t len);

private:
    int32_t call(abi::DebugOp op, uint32_t id, const void* buf = nullptr, size_t len = 0, uint64_t offset = 0, uint64_t aux0 = 0,
                 uint64_t aux1 = 0);

    abi::IoRing& ring_;
    uint32_t pid_;
};

int32_t find_reg(const usr::Vec<abi::DebugReg>& regs, abi::DebugRegRole role); // index or -1
int32_t find_reg(const usr::Vec<abi::DebugReg>& regs, const char* name);

} // namespace dbg
