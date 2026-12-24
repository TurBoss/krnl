// Host checks of the kernel-only AMD K7 SYSCFG/IORR allow-list (hal::x86::k7_reg_check)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "hal/common/x86_hwreg.h"
#include <cstdio>
#include <initializer_list>

using namespace hal;
using namespace hal::x86;

static int g_checks = 0, g_failed = 0;
static void check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) ++g_failed, std::printf("FAIL: %s\n", what);
}

int main() {
    constexpr uint64_t kSys = 0x00160601u;
    check(k7_reg_check(false, 6, kMsrK7Syscfg, false, 0, 0) == kHwRegAbsent, "non-AMD vendor");
    check(k7_reg_check(false, 6, kMsrK7IorrFirst, true, 0, 0x18) == kHwRegAbsent, "non-AMD vendor, IORR write");
    check(k7_reg_check(true, 15, kMsrK7IorrFirst, true, 0, 0x18) == kHwRegAbsent, "family 15");
    check(k7_reg_check(true, 5, kMsrK7Syscfg, false, 0, 0) == kHwRegAbsent, "family 5");
    for (uint32_t bit = 0; bit < 64; ++bit) {
        const uint64_t v = kSys ^ (uint64_t{1} << bit);
        check(k7_reg_check(true, 6, kMsrK7Syscfg, true, kSys, v) == (bit == 20 ? kHwRegOk : kHwRegDenied), "SYSCFG bit");
    }
    check(k7_reg_check(true, 6, kMsrK7Syscfg, true, kSys, kSys ^ (1u << 20 | 1u << 16)) == kHwRegDenied, "SYSCFG two bits");
    check(k7_reg_check(true, 6, kMsrK7Syscfg, true, kSys, kSys) == kHwRegOk, "SYSCFG unchanged");
    check(k7_reg_check(true, 6, kMsrK7Syscfg, false, 0, 0) == kHwRegOk, "SYSCFG read");
    for (uint32_t r = kMsrK7IorrFirst; r <= kMsrK7IorrLast; ++r) {
        check(k7_reg_check(true, 6, r, true, 0, 0xe0000018u) == kHwRegOk, "IORR write");
        check(k7_reg_check(true, 6, r, false, 0, 0) == kHwRegOk, "IORR read");
    }
    for (const uint32_t r : {0xC0010011u, 0xC0010015u, 0xC001001Au, 0x200u, 0x1Bu, 0xC0000080u, 0u})
        check(k7_reg_check(true, 6, r, false, 0, 0) == kHwRegDenied && k7_reg_check(true, 6, r, true, 0, 0) == kHwRegDenied,
              "register outside the list");
    std::printf("k7_regs: %s: %d checks, %d failed\n", g_failed ? "FAIL" : "PASS", g_checks, g_failed);
    return g_failed != 0;
}
