// Sets up idle states and speed control of the CPUs at boot, then ends
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "power/cpu/idle.h"
#include "power/cpu/perf.h"

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t) {
    abi::IoRing ring;
    usr::ring_init(ring);
    usr::init_heap(&ring);
    power::IdleCount states;
    uint32_t set = 0;
    const power::CpuPerf perf(ring);
    for (uint32_t c = 0; perf.method() != power::Method::kNone && c < perf.cpus(); ++c) set += perf.set(c, power::kBalanced);
    {
        acpi::Client acpi(ring);
        states = power::add_firmware_idle_states(ring, acpi);
    }
    char b[128];
    size_t n = usr::append_str(b, 0, "[cpu-power] speed control ");
    n = usr::append_str(b, n, perf.name());
    if (perf.method() != power::Method::kNone) n = usr::append_str(b, n, " on "), n = usr::append_uint(b, n, set), n = usr::append_str(b, n, " CPUs");
    n = usr::append_str(b, n, ", ");
    n = usr::append_uint(b, n, states.found);
    n = usr::append_str(b, n, " idle states from the firmware, ");
    n = usr::append_uint(b, n, states.used);
    n = usr::append_str(b, n, " used\n");
    const int32_t fd = usr::p9_open(ring, "/dev/cons", abi::kOpenWrite);
    if (fd >= 0) (void)usr::write(ring, fd, b, n);
    usr::exit(ring, 0);
}
