// Host unit tests for Apple Silicon HAL, RTKit, SART, MacSMC, SPI, DCP, and AGX UAT drivers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "abi/endian.h"
#include "abi/platform.h"
#include "hal/common/apple_s5l_uart.h"
#include "hal/common/apple_aic.h"
#include "hal/common/apple_dart.h"
#include "hal/aarch64/apple-silicon/platform.h"
#include "hal/aarch64/apple-silicon/pcie.h"
#include "user/common/apple_rtkit.h"
#include "user/common/apple_sart.h"
#include "user/common/apple_smc.h"
#include "user/common/apple_cpufreq.h"
#include "user/common/apple_aop.h"
#include "user/common/apple_dockchannel.h"
#include "spi/apple_spi.h"
#include "usb/hcd/apple_atcphy.h"
#include "gpu/drivers/apple-dcp/dcp.h"
#include "gpu/drivers/apple-agx/regs.h"
#include "gpu/drivers/apple-agx/uat.h"

namespace {

int g_pass = 0, g_fail = 0;

void check(bool cond, const char* name) {
    if (cond) {
        ++g_pass;
    } else {
        ++g_fail;
        std::printf("FAIL: %s\n", name);
    }
}

void test_s5l_uart() {
    alignas(16) uint8_t regs[0x40]{};
    const auto base = reinterpret_cast<uintptr_t>(regs);
    hal::apple_s5l::init(base, 24000000u, 115200u);
    check(*reinterpret_cast<uint32_t*>(regs + hal::apple_s5l::kUlcon) == abi::cpu_to_le32(3u), "s5l ulcon 8N1");
    hal::apple_s5l::putc(base, 'K');
    check((*reinterpret_cast<uint32_t*>(regs + hal::apple_s5l::kUtxh) & 0xFFu) == 'K', "s5l putc");
    *reinterpret_cast<uint32_t*>(regs + hal::apple_s5l::kUtrstat) = abi::cpu_to_le32(1u);
    *reinterpret_cast<uint32_t*>(regs + hal::apple_s5l::kUrxh) = abi::cpu_to_le32('R');
    char ch = 0;
    check(hal::apple_s5l::getc_nonblock(base, &ch) && ch == 'R', "s5l getc_nonblock");
    hal::apple_s5l::enable_rx_irq(base);
    check((*reinterpret_cast<uint32_t*>(regs + hal::apple_s5l::kUcon) & (1u << 12)) != 0, "s5l rx irq en");
}

void test_aic_v1_v2() {
    using Aic = hal::apple::AppleAic;
    alignas(64) uint8_t mmio1[0x8000]{};
    const auto base1 = reinterpret_cast<uintptr_t>(mmio1);
    *reinterpret_cast<uint32_t*>(mmio1 + Aic::kV1Info) = abi::cpu_to_le32(256u);
    Aic aic1{};
    aic1.init_v1(base1);
    check(aic1.active() && aic1.nr_irq == 256u, "aic1 init");
    aic1.set_target_cpu(42u, 1u);
    aic1.enable_irq(42u);
    check((*reinterpret_cast<uint32_t*>(mmio1 + Aic::kV1MaskClr + (42u / 32u) * 4u) & (1u << (42u % 32u))) != 0,
          "aic1 mask_clr bit");
    *reinterpret_cast<uint32_t*>(mmio1 + Aic::kV1Event) = abi::cpu_to_le32((1u << 16) | 42u);
    const auto ev1 = aic1.ack_event();
    check(ev1.type == Aic::EventType::kHw && ev1.irq == 42u, "aic1 ack hw irq");

    alignas(64) uint8_t mmio2[0x10000]{};
    alignas(64) uint8_t ev2_reg[0x100]{};
    const auto base2 = reinterpret_cast<uintptr_t>(mmio2);
    *reinterpret_cast<uint32_t*>(mmio2 + Aic::kV2Info1) = abi::cpu_to_le32((1u << 24) | 128u);
    *reinterpret_cast<uint32_t*>(mmio2 + Aic::kV2Info3) = abi::cpu_to_le32((128u << 0) | (2u << 16));
    Aic aic2{};
    aic2.init_v2(base2, reinterpret_cast<uintptr_t>(ev2_reg), false);
    check(aic2.active() && aic2.nr_dies == 2u, "aic2 init multi-die");
    aic2.enable_irq(140u); // die 1, irq 12
    *reinterpret_cast<uint32_t*>(ev2_reg) = abi::cpu_to_le32((1u << 16) | (1u << 24) | 12u); // type=1, die=1, irq=12
    const auto ev2 = aic2.ack_event();
    check(ev2.type == Aic::EventType::kHw && ev2.die == 1u && ev2.data == 12u && ev2.irq == 140u, "aic2 multi-die ack");
    check(Aic::classify_fiq_state(0x5u, 0u, 0u) == Aic::FiqSource::kTimer, "aic fiq phys timer");
    check(Aic::classify_fiq_state(0u, 0u, 1u) == Aic::FiqSource::kFastIpi, "aic fiq fast ipi");
}

struct MockPagePool {
    static constexpr uint64_t kBasePa = 0x80000000ULL;
    alignas(16384) uint8_t pages[8][16384]{};
    size_t used = 0;

    static uint64_t dart_alloc(void* ctx, size_t bytes) {
        auto* p = static_cast<MockPagePool*>(ctx);
        if (bytes > 16384u || p->used >= 8u) return 0u;
        const size_t idx = p->used++;
        std::memset(p->pages[idx], 0, bytes);
        return kBasePa + idx * 16384ULL;
    }
    static void* dart_p2v(void* ctx, uint64_t phys) {
        auto* p = static_cast<MockPagePool*>(ctx);
        if (phys < kBasePa) return nullptr;
        const size_t idx = static_cast<size_t>((phys - kBasePa) / 16384ULL);
        return idx < 8u ? p->pages[idx] : nullptr;
    }
    static bool uat_alloc(void* ctx, fb::apple_agx::uat::TablePage& out) {
        auto* p = static_cast<MockPagePool*>(ctx);
        if (p->used >= 8u) return false;
        const size_t idx = p->used++;
        std::memset(p->pages[idx], 0, 16384u);
        out.cpu = reinterpret_cast<uint64_t*>(p->pages[idx]);
        out.pa = kBasePa + idx * 16384ULL;
        return true;
    }
    static void uat_release(void*, const fb::apple_agx::uat::TablePage&) {}
};

void test_dart() {
    alignas(64) uint8_t mmio[0x4000]{};
    const auto base = reinterpret_cast<uintptr_t>(mmio);
    MockPagePool pool{};
    hal::apple::DartPageAlloc alloc{&pool, MockPagePool::dart_alloc, MockPagePool::dart_p2v};

    // t8020 4K page table test
    hal::apple::AppleDart d1{};
    d1.init(base, hal::apple::DartType::kT8020, 4096u);
    check(d1.active() && d1.max_streams == 16u, "dart t8020 init");
    d1.enable_bypass(3u);
    check((*reinterpret_cast<uint32_t*>(mmio + 0x100 + 3u * 4u) & (1u << 8)) != 0, "dart t8020 bypass");
    const uint32_t rw = hal::apple::kDartProtRead | hal::apple::kDartProtWrite;
    check(d1.map_page(1u, 0x100000ULL, 0x80040000ULL, rw, alloc), "dart t8020 map");
    uint64_t pa = 0;
    check(d1.query_page(1u, 0x100000ULL, alloc, &pa) && pa == 0x80040000ULL, "dart t8020 query");
    check(d1.unmap_page(1u, 0x100000ULL, alloc), "dart t8020 unmap");
    check(!d1.query_page(1u, 0x100000ULL, alloc, &pa), "dart t8020 unmapped");

    // t8110 16K 256-stream test
    std::memset(mmio, 0, sizeof(mmio));
    *reinterpret_cast<uint32_t*>(mmio + hal::apple::AppleDart::kParams4) = abi::cpu_to_le32(256u);
    MockPagePool pool2{};
    hal::apple::DartPageAlloc alloc2{&pool2, MockPagePool::dart_alloc, MockPagePool::dart_p2v};
    hal::apple::AppleDart d2{};
    d2.init(base, hal::apple::DartType::kT8110, 16384u);
    check(d2.active() && d2.max_streams == 256u, "dart t8110 init");
    check(d2.map_page(65u, 0x40000ULL, 0x900000000ULL, rw, alloc2), "dart t8110 map 42-bit PA");
    check(d2.query_page(65u, 0x40000ULL, alloc2, &pa) && pa == 0x900000000ULL, "dart t8110 query 42-bit PA");
}

void test_pcie_and_pmgr() {
    alignas(64) uint8_t pmgr[0x40]{};
    *reinterpret_cast<uint32_t*>(pmgr) = abi::cpu_to_le32(0xFFu);
    check(apple_silicon::pmgr_power_on(reinterpret_cast<uintptr_t>(pmgr)), "pmgr power_on");

    alignas(64) uint8_t ecam[0x2000]{};
    alignas(64) uint8_t port_regs[0x1000]{};
    apple_silicon::PcieRc rc{};
    rc.init(reinterpret_cast<uintptr_t>(ecam), 0x2000u, 1u);
    rc.add_port(reinterpret_cast<uintptr_t>(port_regs));
    rc.cfg_write32(0u, 0u, 0u, 0x10u, 0x12345678u);
    check(rc.cfg_read32(0u, 0u, 0u, 0x10u) == 0x12345678u, "pcie ecam rw");
    check(rc.map_rid_to_sid(0u, 0x0100u, 5u), "pcie rid2sid");
    rc.configure_msi(0xFFFFF000ULL, 100u, 8u);
    uint64_t msi_addr = 0;
    uint32_t msi_data = 0, irq = 0;
    check(rc.alloc_msi(&msi_data, &irq, &msi_addr) && msi_addr == 0xFFFFF000ULL && irq == 100u, "pcie msi alloc");
}

struct MockRtkitBus {
    uint64_t tx_d0[16]{};
    uint32_t tx_d1[16]{};
    size_t tx_n = 0;
    uint64_t rx_d0[16]{};
    uint32_t rx_d1[16]{};
    size_t rx_head = 0, rx_tail = 0;
    uint64_t pending_d0 = 0;

    void push_rx(uint64_t d0, uint32_t d1) {
        rx_d0[rx_tail] = d0;
        rx_d1[rx_tail] = d1;
        ++rx_tail;
    }

    static uint32_t rd32(void* ctx, uintptr_t off) {
        auto* m = static_cast<MockRtkitBus*>(ctx);
        if (off == apple::kAscV4Regs.a2i_ctrl) return 0u;
        if (off == apple::kAscV4Regs.i2a_ctrl) return (m->rx_head == m->rx_tail) ? apple::kMboxCtrlEmpty : 0u;
        return 0u;
    }
    static void wr32(void*, uintptr_t, uint32_t) {}
    static uint64_t rd64(void* ctx, uintptr_t off) {
        auto* m = static_cast<MockRtkitBus*>(ctx);
        if (off == apple::kAscV4Regs.i2a_recv0) return m->rx_d0[m->rx_head];
        if (off == apple::kAscV4Regs.i2a_recv1) {
            const uint64_t d1 = m->rx_d1[m->rx_head];
            ++m->rx_head;
            return d1;
        }
        return 0u;
    }
    static void wr64(void* ctx, uintptr_t off, uint64_t v) {
        auto* m = static_cast<MockRtkitBus*>(ctx);
        if (off == apple::kAscV4Regs.a2i_send0) m->pending_d0 = v;
        if (off == apple::kAscV4Regs.a2i_send1 && m->tx_n < 16u) {
            m->tx_d0[m->tx_n] = m->pending_d0;
            m->tx_d1[m->tx_n] = static_cast<uint32_t>(v);
            ++m->tx_n;
        }
    }
};

void test_rtkit_sart_smc() {
    alignas(64) uint8_t sart_regs[0x100]{};
    apple::Sart sart{};
    sart.init(reinterpret_cast<uintptr_t>(sart_regs), apple::SartVersion::kV3);
    check(sart.add_allowed_region(0x800000000ULL, 0x20000u), "sart v3 add region");
    check(sart.remove_allowed_region(0x800000000ULL, 0x20000u), "sart v3 remove region");

    MockRtkitBus bus{};
    apple::MmioOps ops{&bus, MockRtkitBus::rd32, MockRtkitBus::wr32, MockRtkitBus::rd64, MockRtkitBus::wr64, nullptr};
    apple::Rtkit rt{};
    rt.init(0u, apple::MboxKind::kAscV4, &ops);
    bus.push_rx(apple::rtkit_make_msg(apple::kMgmtHello, (12ULL << 16) | 11ULL), apple::kEpMgmt);
    bus.push_rx(apple::rtkit_make_msg(apple::kMgmtEpMap, (1ULL << 51) | (1ULL << 32) | 1ULL), apple::kEpMgmt);
    bus.push_rx(apple::rtkit_make_msg(apple::kMgmtIopPwrStateAck, apple::kPwrStateOn), apple::kEpMgmt);
    check(rt.boot(100u), "rtkit boot handshake");
    check(rt.has_endpoint(0x20u), "rtkit epmap discovered ep 0x20");

    const uint32_t fcc = apple::fourcc("TC0P");
    char fcc_str[5]{};
    apple::fourcc_to_str(fcc, fcc_str);
    check(std::strcmp(fcc_str, "TC0P") == 0, "smc fourcc roundtrip");
    const uint64_t packed = apple::smc_pack_msg(apple::kSmcCmdReadKey, 3u, 1u, 4u, fcc);
    check((packed & 0xFFu) == apple::kSmcCmdReadKey && static_cast<uint32_t>(packed >> 32) == fcc, "smc pack msg");
}

void test_apple_spi() {
    alignas(64) uint8_t regs[0x200]{};
    *reinterpret_cast<uint32_t*>(regs + spi::AppleSpi::kRegFifoStat) = abi::cpu_to_le32(4u << 24);
    *reinterpret_cast<uint32_t*>(regs + spi::AppleSpi::kRegRxData) = abi::cpu_to_le32(0xA5u);
    spi::AppleSpi ctrl{};
    ctrl.init(reinterpret_cast<uintptr_t>(regs), 24000000u);
    ctrl.configure(8000000u, 0u, 8u);
    ctrl.set_cs(true);
    *reinterpret_cast<uint32_t*>(regs + spi::AppleSpi::kRegIfXfer) =
        abi::cpu_to_le32(spi::AppleSpi::kIfXferTxComplete | spi::AppleSpi::kIfXferRxComplete);
    const uint8_t tx[2] = {0x11u, 0x22u};
    uint8_t rx[2]{};
    check(ctrl.transfer(tx, rx, 2u) && rx[0] == 0xA5u && rx[1] == 0xA5u, "apple_spi transfer");
}

void test_dcp_and_agx() {
    alignas(64) uint8_t ring_mem[512]{};
    fb::apple_dcp::afk::RingBuffer rb{};
    rb.init(ring_mem, sizeof(ring_mem));
    const uint8_t payload[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    check(rb.push(0x23u, 1u, payload, sizeof(payload)), "dcp afk push");
    fb::apple_dcp::afk::QeHeader hdr{};
    uint8_t out[16]{};
    uint32_t out_len = 0;
    check(rb.pop(hdr, out, sizeof(out), out_len) && hdr.channel == 0x23u && out_len == sizeof(payload) &&
          std::memcmp(out, payload, sizeof(payload)) == 0, "dcp afk pop");

    const auto* m1 = fb::apple_agx::lookup_chip("apple,agx-t8103");
    const auto* m2max = fb::apple_agx::lookup_chip("apple,agx-t6021");
    check(m1 && m1->gen == fb::apple_agx::Gen::kG13, "agx lookup t8103");
    check(m2max && m2max->gen == fb::apple_agx::Gen::kG14, "agx lookup t6021");

    MockPagePool uat_pool{};
    fb::apple_agx::uat::UatPageTable pt{};
    check(pt.init(MockPagePool::uat_alloc, MockPagePool::uat_release, &uat_pool), "agx uat init");
    check(pt.map_page(0x1000000ULL, 0xA00040000ULL, fb::apple_agx::uat::kAttrsUserRw), "agx uat map 16K");
    uint64_t out_pa = 0;
    check(pt.translate(0x1000000ULL, out_pa) && out_pa == 0xA00040000ULL, "agx uat translate");
    check(pt.unmap_page(0x1000000ULL), "agx uat unmap");
    check(!pt.translate(0x1000000ULL, out_pa), "agx uat unmapped");

    // M3/M4/M5 AGX G15/G16/G17 & DCPext verification
    const auto* m3max = fb::apple_agx::lookup_chip("apple,agx-t6031");
    const auto* m4 = fb::apple_agx::lookup_chip("apple,agx-t8132");
    const auto* m5pro = fb::apple_agx::lookup_chip("apple,agx-t6050");
    check(m3max && m3max->gen == fb::apple_agx::Gen::kG15 &&
          fb::apple_agx::has_cap(*m3max, fb::apple_agx::kCapHwRayTracing), "agx lookup t6031 G15 RT");
    check(m4 && m4->gen == fb::apple_agx::Gen::kG16 && m4->uat_va_bits == 48u, "agx lookup t8132 G16");
    check(m5pro && m5pro->gen == fb::apple_agx::Gen::kG17, "agx lookup t6050 G17");
    check(fb::apple_agx::is_supported_fw_abi(fb::apple_agx::kFwAbi15_0) &&
          fb::apple_agx::is_supported_fw_abi(fb::apple_agx::kFwAbi16_0), "agx fw abi 15/16");

    fb::apple_dcp::DcpSession ext{};
    ext.reset(true);
    check(ext.is_external(), "dcpext session external flag");
    uint8_t edid[128]{};
    edid[1] = edid[2] = edid[3] = edid[4] = edid[5] = edid[6] = 0xFFu;
    uint8_t sum = 0;
    for (int i = 0; i < 127; ++i) sum = static_cast<uint8_t>(sum + edid[i]);
    edid[127] = static_cast<uint8_t>(0u - sum);
    check(ext.store_edid_block(0u, edid) && ext.edid_len() == 128u, "dcpext store valid edid");
}

void test_m3_m4_m5_subsystems() {
    using Aic = hal::apple::AppleAic;
    // AIC3 multi-die + Fast IPI
    alignas(64) uint8_t mmio3[0x10000]{};
    alignas(64) uint8_t ev3_reg[0x100]{};
    *reinterpret_cast<uint32_t*>(mmio3 + Aic::kV2Info1) = abi::cpu_to_le32((3u << 24) | 128u); // 4 dies
    *reinterpret_cast<uint32_t*>(mmio3 + Aic::kV2Info3) = abi::cpu_to_le32((128u << 0) | (4u << 16));
    Aic aic3{};
    aic3.init_v3(reinterpret_cast<uintptr_t>(mmio3), reinterpret_cast<uintptr_t>(ev3_reg));
    check(aic3.active() && aic3.version == 3u && aic3.nr_dies == 4u && aic3.fast_ipi, "aic3 multi-die init");

    // DART M3/M4/M5 compat + unlock
    check(hal::apple::dart_type_from_compat("apple,t8122-dart") == hal::apple::DartType::kT8122, "dart compat t8122");
    check(hal::apple::dart_type_from_compat("apple,t8132-dart") == hal::apple::DartType::kT8132, "dart compat t8132");
    check(hal::apple::dart_type_from_compat("apple,t8142-dart") == hal::apple::DartType::kT8132, "dart compat t8142");

    // PCIe M3/M4/M5 decoupled PHY & REFCLK mode
    check(apple_silicon::soc_gen_from_compat("apple,t8132-pcie") == apple_silicon::PcieSocGen::kM4, "pcie gen t8132");
    check(apple_silicon::refclk_mode_from_compat("apple,t8142-pcie") == apple_silicon::PcieRefclkMode::kFirmwareManaged,
          "pcie refclk m5");
    check(apple_silicon::classify_soc_gen("apple,t6041") == apple_silicon::SocGen::kM4, "soc gen t6041");
    check(apple_silicon::classify_soc_gen("apple,t8142") == apple_silicon::SocGen::kM5, "soc gen t8142");

    // SART M3/M4/M5 compat
    check(apple::sart_version_from_compat("apple,t8132-sart") == apple::SartVersion::kV3, "sart compat t8132");
    check(apple::sart_version_from_compat("apple,t8142-sart") == apple::SartVersion::kV3, "sart compat t8142");

    // CPUFreq ClusterDvfs (M1 4-bit vs M4 5-bit)
    alignas(64) uint8_t dvfs_regs[0x100]{};
    *reinterpret_cast<uint32_t*>(dvfs_regs + 0x50u) = abi::cpu_to_le32((7u << 5) | 7u); // CUR=7, TGT=7
    *reinterpret_cast<uint32_t*>(dvfs_regs + 0xC8u) = abi::cpu_to_le32((120u << 16) | 1u); // 24MHz * 120 = 2880MHz
    apple::ClusterDvfs dvfs{};
    dvfs.init(reinterpret_cast<uintptr_t>(dvfs_regs), apple::dvfs_variant_from_compat("apple,t8132-cluster-cpufreq"));
    check(dvfs.current_pstate() == 7u && dvfs.read_pll_hz() == 2880000000ULL, "cpufreq m4 read pstate+pll");

    // DockChannel 3-region FIFO
    alignas(64) uint8_t dc_irq[0x40]{}, dc_cfg[0x40]{}, dc_data[0x40]{};
    *reinterpret_cast<uint32_t*>(dc_data + 0x14u) = abi::cpu_to_le32(16u); // TX_FREE = 16
    *reinterpret_cast<uint32_t*>(dc_data + 0x2Cu) = abi::cpu_to_le32(1u);  // RX_COUNT = 1
    *reinterpret_cast<uint32_t*>(dc_data + 0x1Cu) = abi::cpu_to_le32(0x5A00u); // DATA_RX8 byte in bits [15:8] or [7:0]
    apple::DockChannel dc{};
    dc.init(reinterpret_cast<uintptr_t>(dc_irq), reinterpret_cast<uintptr_t>(dc_cfg),
            reinterpret_cast<uintptr_t>(dc_data));
    check(dc.ready() && dc.tx_free() == 16u && dc.rx_count() == 1u, "dockchannel 3-region init");
    const uint8_t tx_b[2] = {0x12u, 0x34u};
    check(dc.write_bytes(tx_b, 2u) == 2u, "dockchannel write");

    // ATC Type-C PHY generation classification
    check(usb::atcphy_gen_from_compat("apple,t8122-atcphy") == usb::AtcPhyGen::kM3, "atcphy gen m3");
    check(usb::atcphy_gen_from_compat("apple,t8132-atcphy") == usb::AtcPhyGen::kM4, "atcphy gen m4");
    check(usb::atcphy_gen_from_compat("apple,t8142-atcphy") == usb::AtcPhyGen::kM5, "atcphy gen m5");

    // AOP service classification & PMP temp decoding
    check(apple::classify_aop_service("als") == apple::AopServiceKind::kAls, "aop classify als");
    check(apple::pmp_decode_temp_mc(45500u, false) == 45500 &&
          apple::pmp_decode_temp_mc((45u << 8) | 128u, true) == 45500, "pmp decode temp mc");
}

} // namespace

int main() {
    test_s5l_uart();
    test_aic_v1_v2();
    test_dart();
    test_pcie_and_pmgr();
    test_rtkit_sart_smc();
    test_apple_spi();
    test_dcp_and_agx();
    test_m3_m4_m5_subsystems();
    std::printf("apple_drivers_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
