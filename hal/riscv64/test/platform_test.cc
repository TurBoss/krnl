// Host test: what the RISC-V HAL reads from the device trees of its boards
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <utility>
#include <vector>

#include "../common/platform.h"
#include "../mangopi-mq-pro/platform.h"

uintptr_t riscv::phys_ptr(uint64_t pa) { return static_cast<uintptr_t>(pa); }

using Ranges = std::vector<std::pair<uint64_t, uint64_t>>;

int g_checks = 0, g_failed = 0;

void expect(const char* what, uint64_t got, uint64_t want) {
    ++g_checks;
    if (got == want) return;
    ++g_failed;
    std::printf("FAIL %s: 0x%llx, expected 0x%llx\n", what, static_cast<unsigned long long>(got), static_cast<unsigned long long>(want));
}

// visionfive2.dtb, virt.dtb (4 harts, 3 GiB), virt.dtb with 40 reserved ranges, and d1.dtb
int main(int argc, char** argv) {
    if (argc != 5) return 2;
    const uint8_t extensions[] = {'i', 0, 'v', 0, 'z', 'v', 'b', 'b', 0};
    expect("V among extensions", riscv::has_vector(extensions, sizeof(extensions)), 1);
    expect("Zvbb alone", riscv::has_vector(extensions + 4, 5), 0);
    expect("truncated extensions", riscv::has_vector(extensions, 3), 0);
    expect("no extension list", riscv::has_vector(nullptr, 0), 0);
    constexpr uint8_t list[] = "i\0m\0zkne\0zbkc\0zknh";
    constexpr uint8_t legacy[] = "rv64imafdc_zknd_zbc";
    constexpr uint8_t vector[] = "rv64gcv_zvkned_zvknha_zkneextra";
    expect("scalar ISA list", riscv::crypto_features(list, sizeof(list)),
           abi::kCpuAes | abi::kCpuClmul | abi::kCpuSha256 | abi::kCpuSha512);
    expect("legacy ISA", riscv::crypto_features(legacy, sizeof(legacy)), abi::kCpuAesDecrypt | abi::kCpuClmul);
    expect("vector-only ISA", riscv::crypto_features(vector, sizeof(vector)), abi::kCpuZvkned | abi::kCpuZvknha);
    constexpr uint8_t full[] = "v\0zvbb\0zvbc\0zvkg\0zvkned\0zvknha\0zvknhb";
    const auto all = riscv::crypto_features(full, sizeof(full));
    expect("vector extensions", all, abi::kCpuVectorCrypto);
    expect("no context switching", riscv::user_features(all | abi::kCpuAes, 0), abi::kCpuAes);
    expect("V only", riscv::user_features(0, 16), abi::kCpuRvv);
    expect("common vector extensions", riscv::user_features(all & abi::kCpuZvkg, 32), abi::kCpuRvv | abi::kCpuZvkg);
    expect("truncated ISA", riscv::crypto_features(list, sizeof(list) - 1), 0);
    std::vector<char> blobs[4];
    hal::fdt::FdtView trees[4];
    for (int i = 0; i < 4; ++i) {
        std::ifstream f(argv[i + 1], std::ios::binary);
        blobs[i].assign(std::istreambuf_iterator<char>(f), {});
        if (!hal::fdt::FdtView::parse(reinterpret_cast<uintptr_t>(blobs[i].data()), trees[i])) {
            std::printf("FAIL %s is no device tree\n", argv[i + 1]);
            return 1;
        }
    }
    for (uint64_t hart = 1; hart <= 4; ++hart) {
        riscv::Platform hw{};
        Ranges ram;
        riscv::read_platform(trees[0], hart, hw, nullptr, [&](uint64_t b, uint64_t s) { ram.emplace_back(b, s); });
        expect("vf2 context", hw.plic_context, 2 * hart); // hart 0 has no supervisor mode
        expect("vf2 timer", hw.timer_hz, 4000000);
        expect("vf2 uart", hw.uart.base, 0x10000000);
        expect("vf2 uart irq", hw.uart.irq, 32);
        expect("vf2 console", hw.uart.console_kind(), abi::kConsoleDwApbMmio);
        expect("vf2 plic", hw.plic_base, 0x0c000000);
        expect("vf2 plic irqs", hw.plic_irqs, 136);
        expect("vf2 pci", hw.ecam_buses, 0);
        expect("vf2 ram", hw.ram_base, 0x40000000);
        expect("vf2 ram end", hw.ram_end, 0x240000000);
        expect("vf2 ranges", ram.size(), 1);
    }
    for (uint64_t hart = 0; hart < 4; ++hart) {
        riscv::Platform hw{};
        uint32_t nodes = 0;
        static uint32_t* count;
        count = &nodes;
        riscv::read_platform(trees[1], hart, hw, [](const hal::fdt::Node& n) { *count += n.has_compatible("virtio,mmio"); },
                             [](uint64_t, uint64_t) {});
        expect("virt context", hw.plic_context, 2 * hart + 1);
        expect("virt timer", hw.timer_hz, 10000000);
        expect("virt uart irq", hw.uart.irq, 10);
        expect("virt console", hw.uart.console_kind(), abi::kConsole16550Mmio);
        expect("virt pci", hw.ecam_buses, 256);
        expect("virt ram", hw.ram_base, 0x80000000);
        expect("virt ram end", hw.ram_end, 0x140000000);
        expect("virt virtio", nodes, 8);
    }
    expect("context without a description", riscv::plic_context(nullptr, 0, 5, 7), 7);
    Ranges reserved;
    trees[2].for_each_reserved([&](uint64_t b, uint64_t s) { reserved.emplace_back(b, s); });
    expect("reserved ranges", reserved.size(), 41); // one in the reservation block
    for (size_t i = 0; i < reserved.size(); ++i) {
        expect("reserved base", reserved[i].first, i == 0 ? 0x90000000 : 0xa0000000 + (i - 1) * 0x200000);
        expect("reserved size", reserved[i].second, 0x10000);
    }
    {
        riscv::Platform hw{};
        static d1::Platform* d1_ptr;
        d1::Platform d1_plat{};
        d1_ptr = &d1_plat;
        riscv::read_platform(trees[3], 0, hw, [](const hal::fdt::Node& n) { d1_ptr->on_node(n); },
                             [](uint64_t, uint64_t) {});
        expect("d1 thead_mae", hw.thead_mae, 1);
        expect("d1 no ratified V", hw.vector, 0);
        expect("d1 rvv 0.7.1", hw.vector_07, 1);
        expect("d1 timer", hw.timer_hz, 24000000);
        expect("d1 uart", hw.uart.base, 0x02500000);
        expect("d1 uart irq", hw.uart.irq, 18);
        expect("d1 console", hw.uart.console_kind(), abi::kConsoleDwApbMmio);
        expect("d1 plic", hw.plic_base, 0x10000000);
        expect("d1 plic irqs", hw.plic_irqs, 176);
        expect("d1 plic context", hw.plic_context, 1);
        expect("d1 ram", hw.ram_base, 0x40000000);
        expect("d1 ram end", hw.ram_end, 0x80000000);
        // Expect MMC0 (not MMC1), USB0/1 EHCI+OHCI, and EMAC = 6 platform devices.
        expect("d1 device count", d1_plat.count, 6);
        expect("d1 mmc0 kind", d1_plat.devices[0].kind, abi::kPlatformSunxiMmc);
        expect("d1 mmc0 phys", d1_plat.devices[0].phys, 0x04020000);
        expect("d1 mmc0 irq", d1_plat.devices[0].irq, 56);
        expect("d1 usb0 ehci", d1_plat.devices[1].kind, abi::kPlatformEhci);
        expect("d1 usb0 ohci", d1_plat.devices[2].kind, abi::kPlatformOhci);
        expect("d1 usb1 ehci", d1_plat.devices[3].kind, abi::kPlatformEhci);
        expect("d1 usb1 ohci", d1_plat.devices[4].kind, abi::kPlatformOhci);
        expect("d1 emac kind", d1_plat.devices[5].kind, abi::kPlatformSun8iEmac);
        expect("d1 emac mac0", d1_plat.devices[5].mac[0], 0x02);
        expect("d1 emac mac5", d1_plat.devices[5].mac[5], 0x55);
    }
    std::printf("[platform] %d checks, %d failed\n", g_checks, g_failed);
    return g_failed != 0;
}
