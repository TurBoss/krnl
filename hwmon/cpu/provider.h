// CPU temperature provider runtime: kernel register ops, CPUID model, logging and /dev/hwmon serving
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/ring.h"
#include "core/hwmon.h"
#include "cpu/cpu_model.h"

namespace hwmon::cpu {

struct Runtime {
    abi::IoRing ring;
    int32_t     cons_fd = -1;
};

void init(Runtime& rt);
[[noreturn]] void exit(Runtime& rt, uint32_t code);

// One console log line.
struct Line {
    char   b[192];
    size_t n = 0;
    Line& s(const char* t);
    Line& c(char ch);
    Line& u(uint64_t v);
    Line& i(int64_t v);
    Line& hex(uint32_t v);
    Line& temp(int32_t mc); // "45.5C"
};
void log(Runtime& rt, Line& l);

// kDevMap register reads (kCapHwmon); 0 or a negative abi::ErrCode.
int32_t rdmsr(Runtime& rt, uint32_t cpu, uint32_t msr, uint64_t* out);
int32_t sideband(Runtime& rt, uint32_t space, uint32_t node, uint32_t addr, uint32_t* out);
int32_t pci_cfg(Runtime& rt, uint8_t bus, uint8_t slot, uint8_t func, uint16_t off, uint32_t* out);

// CPUID of the calling CPU (all CPUs of a system share family and model).
CpuModel identify();

// Whole kernel text file in a heap buffer, NUL-terminated; nullptr if unreadable.
char* read_text(Runtime& rt, const char* path, size_t* len);

// Linux-style module parameter "<name>" or "<name>=<n>" from /proc/cmdline; def if absent.
int32_t param(Runtime& rt, const char* name, int32_t def);

// What a text node shows.
struct Text {
    void (*fill)(void* ctx, Sink sink, void* out);
    void* ctx;
    bool root_only;
};

// Serves `path`; snapshots on every read at offset 0.
[[noreturn]] void serve(Runtime& rt, const char* path, const Text& text);
[[noreturn]] void serve(Runtime& rt, const char* path, Registry& reg);

} // namespace hwmon::cpu
