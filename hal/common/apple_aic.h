// Apple Interrupt Controller driver: AIC v1 (t8103), AIC v2 (t6000/t8112/t6020), and AIC v3 (M3/M4/M5)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/endian.h"

namespace hal::apple {

struct AppleAic {
    // AIC v1 register offsets
    static constexpr uint32_t kV1Info       = 0x0004u;
    static constexpr uint32_t kV1Config     = 0x0014u;
    static constexpr uint32_t kV1Whoami     = 0x2000u;
    static constexpr uint32_t kV1Event      = 0x2004u;
    static constexpr uint32_t kV1IpiSet     = 0x2008u;
    static constexpr uint32_t kV1IpiClr     = 0x200Cu;
    static constexpr uint32_t kV1IpiMaskSet = 0x2024u;
    static constexpr uint32_t kV1IpiMaskClr = 0x2028u;
    static constexpr uint32_t kV1TargetCpu  = 0x3000u;
    static constexpr uint32_t kV1SwSet      = 0x4000u;
    static constexpr uint32_t kV1SwClr      = 0x4080u;
    static constexpr uint32_t kV1MaskSet    = 0x4100u;
    static constexpr uint32_t kV1MaskClr    = 0x4180u;
    static constexpr uint32_t kV1MaxIrqs    = 1024u;

    // AIC v2 / v3 register offsets
    static constexpr uint32_t kV2Version          = 0x0000u;
    static constexpr uint32_t kV2Info1            = 0x0004u;
    static constexpr uint32_t kV2Info2            = 0x0008u;
    static constexpr uint32_t kV2Info3            = 0x000Cu;
    static constexpr uint32_t kV2Config           = 0x0014u;
    static constexpr uint32_t kV2IrqCfgBase       = 0x2000u;
    static constexpr uint32_t kV2EventFallback    = 0xC000u;
    static constexpr uint32_t kV3MaxDies          = 16u;

    static constexpr uint32_t kConfigEnable       = 1u << 0;
    static constexpr uint32_t kConfigPreferPcpu   = 1u << 28;
    static constexpr uint32_t kIpiOther           = 1u << 0;
    static constexpr uint32_t kIpiSelf            = 1u << 31;

    enum class EventType : uint8_t {
        kNone = 0,
        kHw   = 1,
        kIpi  = 4,
    };

    enum class FiqSource : uint8_t {
        kNone    = 0,
        kTimer   = 1,
        kFastIpi = 2,
        kBoth    = 3,
    };

    struct Event {
        EventType type = EventType::kNone;
        uint8_t   die  = 0;
        uint16_t  data = 0; // Local IRQ index (kHw) or IPI bits (kIpi)
        uint32_t  irq  = 0; // Flattened global IRQ: die * max_irq + data
        uint32_t  raw  = 0;
    };

    uintptr_t base         = 0;
    uintptr_t event_addr   = 0;
    uint8_t   version      = 0; // 1 = AIC v1, 2 = AIC v2, 3 = AIC v3
    uint8_t   hw_version   = 0; // Hardware VERSION[7:0] on AIC v2/v3
    bool      fast_ipi     = false;
    uint32_t  nr_irq       = 0; // Hardware IRQs per die
    uint32_t  max_irq      = 0; // Stride capacity in IRQs per die
    uint32_t  nr_dies      = 1;
    uint32_t  max_dies     = 1;
    uint32_t  die_stride   = 0;
    uint32_t  irq_cfg_off  = 0;
    uint32_t  sw_set_off   = 0;
    uint32_t  sw_clr_off   = 0;
    uint32_t  mask_set_off = 0;
    uint32_t  mask_clr_off = 0;
    uint32_t  hw_state_off = 0;

    static uint32_t rd32(uintptr_t addr) {
        return abi::le32_to_cpu(*reinterpret_cast<const volatile uint32_t*>(addr));
    }

    static void wr32(uintptr_t addr, uint32_t val) {
        *reinterpret_cast<volatile uint32_t*>(addr) = abi::cpu_to_le32(val);
    }

    bool active() const { return base != 0 && version >= 1u && version <= 3u; }
    bool is_v2_or_v3() const { return version == 2u || version == 3u; }
    uint32_t total_irqs() const { return nr_dies * max_irq; }

    void init_v1(uintptr_t reg_base, bool enable_fast_ipi = false) {
        base = reg_base;
        version = 1u;
        hw_version = 1u;
        fast_ipi = enable_fast_ipi;
        event_addr = reg_base + kV1Event;

        const uint32_t info = rd32(base + kV1Info);
        const uint32_t reported = info & 0xFFFFu;
        max_irq = kV1MaxIrqs;
        nr_irq = (reported > 0u && reported <= max_irq) ? reported : max_irq;
        nr_dies = 1u;
        max_dies = 1u;
        die_stride = 0u;
        irq_cfg_off = kV1TargetCpu;
        sw_set_off = kV1SwSet;
        sw_clr_off = kV1SwClr;
        mask_set_off = kV1MaskSet;
        mask_clr_off = kV1MaskClr;
        hw_state_off = 0x4200u;

        // Mask all hardware IRQs and clear pending software triggers.
        const uint32_t words = (nr_irq + 31u) / 32u;
        for (uint32_t i = 0; i < words; ++i) {
            wr32(base + mask_set_off + i * 4u, 0xFFFFFFFFu);
            wr32(base + sw_clr_off + i * 4u, 0xFFFFFFFFu);
        }
        // Route all IRQs to CPU 0 by default.
        for (uint32_t irq = 0; irq < nr_irq; ++irq) {
            wr32(base + kV1TargetCpu + irq * 4u, 1u);
        }
        if (fast_ipi) {
            wr32(base + kV1IpiMaskSet, kIpiOther | kIpiSelf);
        } else {
            wr32(base + kV1IpiClr, kIpiOther | kIpiSelf);
            wr32(base + kV1IpiMaskClr, kIpiOther | kIpiSelf);
        }
        wr32(base + kV1Config, rd32(base + kV1Config) | kConfigEnable);
    }

    // Shared AIC v2 / v3 initialization (`ver` = 2 or 3).
    // `event_reg` is the mapped address of FDT reg[1] (or 0 to compute 16 KiB-aligned fallback).
    // `cfg_base` allows overriding the IRQ_CFG base offset for extended AIC v3 layouts.
    void init_v2_v3(uintptr_t reg_base, uintptr_t event_reg, uint8_t ver,
                    bool enable_fast_ipi = true, uint32_t cfg_base = kV2IrqCfgBase) {
        base = reg_base;
        version = (ver == 3u) ? 3u : 2u;
        hw_version = static_cast<uint8_t>(rd32(base + kV2Version) & 0xFFu);
        fast_ipi = enable_fast_ipi;

        const uint32_t info1 = rd32(base + kV2Info1);
        const uint32_t info3 = rd32(base + kV2Info3);
        const uint32_t reported_irq = info1 & 0xFFFFu;
        const uint32_t reported_max = info3 & 0xFFFFu;
        const uint32_t last_die = (info1 >> 24) & 0xFu;
        const uint32_t max_die_field = (info3 >> 24) & 0xFu;

        nr_dies = last_die + 1u;
        if (nr_dies > kV3MaxDies) nr_dies = kV3MaxDies;
        max_dies = (max_die_field + 1u) >= nr_dies ? (max_die_field + 1u) : nr_dies;
        if (max_dies > kV3MaxDies) max_dies = kV3MaxDies;
        max_irq = reported_max ? ((reported_max + 31u) & ~31u) : (reported_irq ? ((reported_irq + 31u) & ~31u) : 1024u);
        nr_irq = (reported_irq > 0u && reported_irq <= max_irq) ? reported_irq : max_irq;

        const uint32_t start_off = cfg_base ? cfg_base : kV2IrqCfgBase;
        const uint32_t mask_bytes = (max_irq / 32u) * 4u;
        uint32_t off = start_off;
        irq_cfg_off = off;
        off += max_irq * 4u;
        sw_set_off = off;
        off += mask_bytes;
        sw_clr_off = off;
        off += mask_bytes;
        mask_set_off = off;
        off += mask_bytes;
        mask_clr_off = off;
        off += mask_bytes;
        hw_state_off = off;
        off += mask_bytes; // HW_STATE bitmap
        die_stride = off - start_off;

        if (event_reg != 0) {
            event_addr = event_reg;
        } else {
            const uint32_t after_dies = start_off + max_dies * die_stride;
            const uint32_t aligned = (after_dies + 0x3FFFu) & ~0x3FFFu;
            event_addr = base + (aligned < kV2EventFallback ? kV2EventFallback : aligned);
        }

        // Mask all IRQs and clear software pending bits across all active dies.
        const uint32_t words = (nr_irq + 31u) / 32u;
        for (uint32_t d = 0; d < nr_dies; ++d) {
            const uint32_t doff = d * die_stride;
            for (uint32_t i = 0; i < words; ++i) {
                wr32(base + doff + mask_set_off + i * 4u, 0xFFFFFFFFu);
                wr32(base + doff + sw_clr_off + i * 4u, 0xFFFFFFFFu);
            }
        }
        wr32(base + kV2Config, rd32(base + kV2Config) | kConfigEnable);
    }

    // Initialize AIC v2 (M1 Pro/Max/Ultra, M2 family). Fast IPI enabled by default.
    void init_v2(uintptr_t reg_base, uintptr_t event_reg = 0, bool enable_fast_ipi = true) {
        init_v2_v3(reg_base, event_reg, 2u, enable_fast_ipi, kV2IrqCfgBase);
    }

    // Initialize AIC v3 (M3/M4/M5 family, apple,aic3). Fast IPI enabled by default.
    void init_v3(uintptr_t reg_base, uintptr_t event_reg = 0, bool enable_fast_ipi = true,
                 uint32_t cfg_base = kV2IrqCfgBase) {
        init_v2_v3(reg_base, event_reg, 3u, enable_fast_ipi, cfg_base);
    }

    // Per-CPU setup (call on each CPU after boot or resume).
    void init_cpu() const {
        if (!active()) return;
        if (version == 1u && !fast_ipi) {
            wr32(base + kV1IpiClr, kIpiOther | kIpiSelf);
            wr32(base + kV1IpiMaskClr, kIpiOther | kIpiSelf);
        }
        if (fast_ipi) ack_fast_ipi();
    }

    bool split_irq(uint32_t irq, uint32_t& out_die, uint32_t& out_local) const {
        if (!active() || max_irq == 0u) return false;
        const uint32_t die = irq / max_irq;
        const uint32_t local = irq % max_irq;
        if (die >= nr_dies || local >= nr_irq) return false;
        out_die = die;
        out_local = local;
        return true;
    }

    void enable_irq(uint32_t irq) const {
        uint32_t die = 0u, local = 0u;
        if (!split_irq(irq, die, local)) return;
        const uintptr_t reg = base + die * die_stride + mask_clr_off + (local / 32u) * 4u;
        wr32(reg, 1u << (local & 31u));
    }

    void disable_irq(uint32_t irq) const {
        uint32_t die = 0u, local = 0u;
        if (!split_irq(irq, die, local)) return;
        const uintptr_t reg = base + die * die_stride + mask_set_off + (local / 32u) * 4u;
        wr32(reg, 1u << (local & 31u));
    }

    void set_sw_irq(uint32_t irq) const {
        uint32_t die = 0u, local = 0u;
        if (!split_irq(irq, die, local)) return;
        const uintptr_t reg = base + die * die_stride + sw_set_off + (local / 32u) * 4u;
        wr32(reg, 1u << (local & 31u));
    }

    void clr_sw_irq(uint32_t irq) const {
        uint32_t die = 0u, local = 0u;
        if (!split_irq(irq, die, local)) return;
        const uintptr_t reg = base + die * die_stride + sw_clr_off + (local / 32u) * 4u;
        wr32(reg, 1u << (local & 31u));
    }

    void set_target_cpu(uint32_t irq, uint32_t cpu_id) const {
        uint32_t die = 0u, local = 0u;
        if (!split_irq(irq, die, local)) return;
        if (version == 1u) {
            wr32(base + kV1TargetCpu + local * 4u, 1u << (cpu_id & 31u));
        } else {
            const uintptr_t reg = base + die * die_stride + irq_cfg_off + local * 4u;
            wr32(reg, (rd32(reg) & ~0xFu) | (cpu_id & 0xFu));
        }
    }

    uint32_t whoami() const {
        if (!active() || version != 1u) return 0u;
        return rd32(base + kV1Whoami);
    }

    Event ack_event() const {
        Event ev{};
        if (!active() || !event_addr) return ev;
        const uint32_t raw = rd32(event_addr);
        ev.raw = raw;
        const uint32_t type_val = (raw >> 16) & 0xFFu;
        ev.die = is_v2_or_v3() ? static_cast<uint8_t>((raw >> 24) & 0xFFu) : 0u;
        ev.data = static_cast<uint16_t>(raw & 0xFFFFu);
        if (type_val == static_cast<uint32_t>(EventType::kHw)) {
            ev.type = EventType::kHw;
            ev.irq = static_cast<uint32_t>(ev.die) * max_irq + ev.data;
        } else if (type_val == static_cast<uint32_t>(EventType::kIpi)) {
            ev.type = EventType::kIpi;
            ev.irq = ev.data;
        } else {
            ev.type = EventType::kNone;
        }
        return ev;
    }

    // AIC masks hardware IRQs upon reading EVENT; EOI unmasks the IRQ line.
    void eoi(uint32_t irq) const {
        enable_irq(irq);
    }

    // Encode Fast IPI MSR payload (local cluster vs global cross-cluster/die).
    static uint64_t encode_fast_ipi(uint64_t target_mpidr, uint64_t self_mpidr, bool& out_is_local) {
        const uint64_t target_aff0 = target_mpidr & 0xFFu;
        const uint64_t target_aff1 = (target_mpidr >> 8) & 0xFFu;
        const uint64_t self_aff1 = (self_mpidr >> 8) & 0xFFu;
        if (target_aff1 == self_aff1) {
            out_is_local = true;
            return target_aff0;
        }
        out_is_local = false;
        return (target_aff1 << 16) | target_aff0;
    }

    // Send an IPI using Fast IPI system registers when enabled on AArch64, else AIC v1 MMIO.
    void send_ipi(uint32_t target_cpu_id, uint64_t target_mpidr = 0, uint64_t self_mpidr = 0) const {
        if (!active()) return;
#ifdef __aarch64__
        if (fast_ipi) {
            bool is_local = false;
            const uint64_t val = encode_fast_ipi(target_mpidr, self_mpidr, is_local);
            asm volatile("dsb ishst" ::: "memory");
            if (is_local) {
                asm volatile("msr s3_5_c15_c0_0, %0; isb" : : "r"(val)); // SYS_IMP_APL_IPI_RR_LOCAL_EL1
            } else {
                asm volatile("msr s3_5_c15_c0_1, %0; isb" : : "r"(val)); // SYS_IMP_APL_IPI_RR_GLOBAL_EL1
            }
            return;
        }
#else
        (void)target_mpidr;
        (void)self_mpidr;
#endif
        if (version == 1u) {
            const uint32_t mask = (target_cpu_id == whoami()) ? kIpiSelf : (1u << (target_cpu_id & 31u));
            wr32(base + kV1IpiSet, mask);
        }
    }

    void ack_fast_ipi() const {
#ifdef __aarch64__
        if (fast_ipi) {
            asm volatile("msr s3_5_c15_c1_1, %0; isb" : : "r"(uint64_t{1})); // SYS_IMP_APL_IPI_SR_EL1
        }
#endif
    }

    void ack_ipi(uint32_t ipi_bits = (kIpiOther | kIpiSelf)) const {
        if (!active()) return;
        if (fast_ipi) {
            ack_fast_ipi();
            return;
        }
        if (version == 1u) {
            wr32(base + kV1IpiClr, ipi_bits);
            wr32(base + kV1IpiMaskClr, ipi_bits);
        }
    }

    // Pure classification helper for host tests and FIQ dispatch.
    // ARM generic timer fires when ENABLE(bit 0)=1, IMASK(bit 1)=0, ISTATUS(bit 2)=1.
    static FiqSource classify_fiq_state(uint64_t cntp_ctl, uint64_t cntv_ctl, uint64_t ipi_sr) {
        const bool timer_pending = ((cntp_ctl & 0x7u) == 0x5u) || ((cntv_ctl & 0x7u) == 0x5u);
        const bool ipi_pending = (ipi_sr & 1u) != 0u;
        if (timer_pending && ipi_pending) return FiqSource::kBoth;
        if (timer_pending) return FiqSource::kTimer;
        if (ipi_pending) return FiqSource::kFastIpi;
        return FiqSource::kNone;
    }

    FiqSource classify_fiq() const {
#ifdef __aarch64__
        uint64_t cntp_ctl = 0, cntv_ctl = 0, ipi_sr = 0;
        asm volatile("mrs %0, cntp_ctl_el0" : "=r"(cntp_ctl));
        asm volatile("mrs %0, cntv_ctl_el0" : "=r"(cntv_ctl));
        if (fast_ipi) {
            asm volatile("mrs %0, s3_5_c15_c1_1" : "=r"(ipi_sr)); // SYS_IMP_APL_IPI_SR_EL1
        }
        return classify_fiq_state(cntp_ctl, cntv_ctl, ipi_sr);
#else
        return FiqSource::kNone;
#endif
    }
};

} // namespace hal::apple
