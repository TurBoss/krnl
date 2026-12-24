// Host test: gpu-srv instance arguments, and that an instance maps only the PCI device it was given
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "drivers/probe.cc"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void* usr::malloc(size_t n) { return ::malloc(n); }
void usr::free(void* p) { ::free(p); }
void usr::init_heap(abi::IoRing*) {}

namespace {

// Functions the probe maps, in order; kDevMap fails, so no driver runs
uint32_t g_mapped[64];
size_t g_nmapped = 0;

int fails = 0, checks = 0;
void check(bool ok, const char* what) {
    ++checks;
    if (!ok) ++fails, printf("FAIL %s\n", what);
}

} // namespace

intptr_t abi::sys_ring_enter(IoRing* ring, uintptr_t) {
    for (; ring->sq_head != ring->sq_tail; ++ring->sq_head) {
        const Sqe& q = ring->sq[ring->sq_head & ring->mask];
        int32_t r = 0;
        if (q.opcode == static_cast<uint8_t>(OpCode::kDevMap)) {
            if (g_nmapped < sizeof(g_mapped) / sizeof(g_mapped[0])) g_mapped[g_nmapped++] = static_cast<uint32_t>(q.aux[0]);
            r = kErrInval;
        } else if (q.opcode == static_cast<uint8_t>(OpCode::kOpen)) {
            r = 3;
        } else if (q.opcode == static_cast<uint8_t>(OpCode::kWrite)) {
            r = static_cast<int32_t>(q.len);
        } else if (q.opcode == static_cast<uint8_t>(OpCode::kGetId)) {
            r = 42;
        }
        ring->cq[ring->cq_tail & ring->mask] = Cqe{};
        ring->cq[ring->cq_tail & ring->mask].user_data = q.user_data;
        ring->cq[ring->cq_tail & ring->mask].result = r;
        ++ring->cq_tail;
    }
    return 0;
}

namespace {

constexpr uint32_t bdf(uint8_t b, uint8_t s, uint8_t f) { return abi::pci_encode_bdf(b, s, f); }

bool parse(const char* text, fb::ProbeScope& sc) { return fb::parse_probe_scope(text, strlen(text), sc); }

void test_parse() {
    fb::ProbeScope sc;
    check(parse("", sc) && sc.bdf == fb::kAnyPci && sc.card == 0 && sc.console, "no arguments: everything, card 0, console");
    check(parse("gpu-srv pci=01:00.0 card=2", sc) && sc.bdf == bdf(1, 0, 0) && sc.card == 2 && !sc.console, "pci= and card=");
    check(parse("pci=0000:00:1f.7 card=0 console", sc) && sc.bdf == bdf(0, 31, 7) && sc.console, "domain 0000, console");
    static constexpr char kArgv[] = "/nfs/x86_64/bin/gpu-srv\0" "02:03.1\0" "card=1";
    check(fb::parse_probe_scope(kArgv, sizeof(kArgv), sc) && sc.bdf == bdf(2, 3, 1) && sc.card == 1, "bare address, NUL apart");
    sc = fb::ProbeScope{};
    sc.card = 7;
    check(!parse("pci=0001:00:02.0", sc) && sc.card == 7, "other domain refused, scope kept");
    check(!parse("pci=00:20.0", sc), "slot 32 refused");
    check(!parse("pci=00:02.8", sc), "function 8 refused");
    check(!parse("pci=0:2.0", sc), "short address refused");
    check(!parse("card=", sc) && !parse("card=1x", sc) && !parse("card=12345", sc), "malformed card refused");
    check(parse("card=1234", sc) && sc.card == 1234 && sc.console, "card without pci= keeps everything");
}

constexpr const char kPci[] =
    "00:00.0 8086:1237 cls=06:00 enabled=1 bar0=0x00000000(mmio) irq=0 bm=0 drv=none name=host-bridge\n"
    "00:02.0 1234:1111 cls=03:00 enabled=1 bar0=0xc0000000(mmio,16777216) irq=0 bm=0 drv=none name=bochs-vga\n"
    "00:03.0 10de:0a20 cls=03:00 enabled=1 bar0=0xc1000000(mmio,16777216) irq=11 bm=0 drv=none name=nv\n"
    "00:05.0 8086:100e cls=02:00 enabled=1 bar0=0xc2000000(mmio,131072) irq=10 bm=0 drv=none name=e1000\n"
    "01:00.0 121a:0002 cls=04:00 enabled=1 bar0=0xd0000000(mmio,16777216) irq=11 bm=0 drv=none name=3dfx-voodoo2\n";

size_t walk(const fb::ProbeScope& sc, bool fallback) {
    fb::g_probe_scope = sc;
    g_nmapped = 0;
    abi::IoRing ring{};
    usr::ring_init(ring);
    if (fallback) (void)fb::probe_pci_table(ring, fb::kPciFbDrivers, sizeof(fb::kPciFbDrivers) / sizeof(fb::kPciFbDrivers[0]));
    else (void)fb::probe_pci_table(ring, fb::kNativeGpuDrivers, sizeof(fb::kNativeGpuDrivers) / sizeof(fb::kNativeGpuDrivers[0]));
    return g_nmapped;
}

void test_walk() {
    usr::g_test_pci = kPci;
    fb::ProbeScope all;
    check(walk(all, false) == 2 && g_mapped[0] == bdf(0, 3, 0) && g_mapped[1] == bdf(1, 0, 0), "everything: both native devices");
    check(walk(all, true) == 1 && g_mapped[0] == bdf(0, 2, 0), "everything: the fallback driver's device");
    fb::ProbeScope one;
    check(parse("pci=01:00.0 card=1", one), "scope parsed");
    check(walk(one, false) == 1 && g_mapped[0] == bdf(1, 0, 0), "pci=01:00.0: only it");
    check(walk(one, true) == 0, "pci=01:00.0: no fallback device");
    check(parse("pci=00:02.0 card=0 console", one), "scope parsed");
    check(walk(one, false) == 0, "pci=00:02.0: no native driver");
    check(walk(one, true) == 1 && g_mapped[0] == bdf(0, 2, 0), "pci=00:02.0: its fallback driver");
    check(parse("pci=00:05.0", one) && walk(one, false) == 0 && walk(one, true) == 0, "a network card: nothing");
}

} // namespace

int main() {
    test_parse();
    test_walk();
    printf("%s: %d of %d checks failed\n", fails ? "FAIL" : "PASS", fails, checks);
    return fails != 0;
}
