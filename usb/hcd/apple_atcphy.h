// Apple Silicon Type-C / USB4 ATC PHY bring-up helper (M1/M2/M3/M4/M5)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/endian.h"

namespace usb {

enum class AtcPhyGen : uint8_t {
    kUnknown = 0,
    kM1      = 1, // apple,t8103-atcphy (M1 / T600x)
    kM2      = 2, // apple,t8112-atcphy (M2 / T602x)
    kM3      = 3, // apple,t8122-atcphy (M3 / T603x)
    kM4      = 4, // apple,t8132-atcphy (M4 / T604x)
    kM5      = 5, // apple,t8142-atcphy (M5 / T605x)
};

inline AtcPhyGen atcphy_gen_from_compat(const char* compat) {
    if (!compat) return AtcPhyGen::kUnknown;
    auto eq = [](const char* a, const char* b) {
        while (*a && *b) {
            if (*a != *b) return false;
            ++a, ++b;
        }
        return *a == *b;
    };
    if (eq(compat, "apple,t8103-atcphy") || eq(compat, "apple,t6000-atcphy") ||
        eq(compat, "apple,t6001-atcphy") || eq(compat, "apple,t6002-atcphy")) {
        return AtcPhyGen::kM1;
    }
    if (eq(compat, "apple,t8112-atcphy") || eq(compat, "apple,t6020-atcphy") ||
        eq(compat, "apple,t6021-atcphy") || eq(compat, "apple,t6022-atcphy")) {
        return AtcPhyGen::kM2;
    }
    if (eq(compat, "apple,t8122-atcphy") || eq(compat, "apple,t6030-atcphy") ||
        eq(compat, "apple,t6031-atcphy") || eq(compat, "apple,t6034-atcphy")) {
        return AtcPhyGen::kM3;
    }
    if (eq(compat, "apple,t8132-atcphy") || eq(compat, "apple,t6040-atcphy") ||
        eq(compat, "apple,t6041-atcphy")) {
        return AtcPhyGen::kM4;
    }
    if (eq(compat, "apple,t8142-atcphy") || eq(compat, "apple,t6050-atcphy") ||
        eq(compat, "apple,t6051-atcphy")) {
        return AtcPhyGen::kM5;
    }
    return AtcPhyGen::kUnknown;
}

inline const char* atcphy_gen_name(AtcPhyGen gen) {
    switch (gen) {
    case AtcPhyGen::kM1: return "M1";
    case AtcPhyGen::kM2: return "M2";
    case AtcPhyGen::kM3: return "M3";
    case AtcPhyGen::kM4: return "M4";
    case AtcPhyGen::kM5: return "M5";
    default:             return "unknown";
    }
}

enum class AtcPhyRegion : uint8_t {
    kUsb2 = 0, // USB 2.0 PHY control/signaling block
    kPipe = 1, // USB3/USB4 PIPE handler & DWC3 reset/clamp block
    kCore = 2, // ACIOPHY core & lane crossbar block
};

enum class AtcPhyMode : uint8_t {
    kOff      = 0,
    kUsb2Only = 1,
    kUsb3Host = 2,
    kUsb4     = 3,
};

enum class AtcLanePolarity : uint8_t {
    kNormal  = 0, // CC1 normal orientation
    kFlipped = 1, // CC2 flipped orientation (lane swap)
};

// USB2 PHY register offsets and bit definitions.
inline constexpr uintptr_t kAtcUsb2PhyCtl      = 0x0004u;
inline constexpr uintptr_t kAtcUsb2PhySig      = 0x0008u;
inline constexpr uintptr_t kAtcUsb2PhyCfg0     = 0x000Cu;
inline constexpr uintptr_t kAtcUsb2PhyMiscTune = 0x001Cu;

inline constexpr uint32_t kAtcUsb2CtlReset     = 1u << 0;
inline constexpr uint32_t kAtcUsb2CtlPortReset = 1u << 1;
inline constexpr uint32_t kAtcUsb2CtlApbResetN = 1u << 2;
inline constexpr uint32_t kAtcUsb2CtlSiddq     = 1u << 3;

inline constexpr uint32_t kAtcUsb2SigVbusDetVal = 1u << 0;
inline constexpr uint32_t kAtcUsb2SigVbusDetEn  = 1u << 1;
inline constexpr uint32_t kAtcUsb2SigVbusVldVal = 1u << 2;
inline constexpr uint32_t kAtcUsb2SigVbusVldEn  = 1u << 3;
inline constexpr uint32_t kAtcUsb2SigHost       = (1u << 12) | (1u << 13) | (1u << 14);

inline constexpr uint32_t kAtcUsb2MiscApbGateOff = 1u << 29;
inline constexpr uint32_t kAtcUsb2MiscRefGateOff = 1u << 30;

// PIPE handler register offsets and bit definitions.
inline constexpr uintptr_t kAtcPipeMuxCtrl      = 0x000Cu;
inline constexpr uintptr_t kAtcPipeLockReq      = 0x0010u;
inline constexpr uintptr_t kAtcPipeLockAck      = 0x0014u;
inline constexpr uintptr_t kAtcPipeAonGen       = 0x001Cu;
inline constexpr uintptr_t kAtcPipeNonSelOvr    = 0x0020u;

inline constexpr uint32_t kAtcPipeMuxClkMask    = 0x07u;
inline constexpr uint32_t kAtcPipeMuxDataShift  = 3u;
inline constexpr uint32_t kAtcPipeMuxDataMask   = 0x07u << kAtcPipeMuxDataShift;
inline constexpr uint32_t kAtcPipeMuxModeUsb3   = 0x00u;
inline constexpr uint32_t kAtcPipeMuxModeUsb4   = 0x01u;
inline constexpr uint32_t kAtcPipeMuxModeDummy  = 0x02u;

inline constexpr uint32_t kAtcPipeLockEn        = 1u << 0;
inline constexpr uint32_t kAtcPipeAonDwc3ResetN = 1u << 0;
inline constexpr uint32_t kAtcPipeAonDwc3Clamp  = 1u << 4;
inline constexpr uint32_t kAtcPipeNonSelReset   = 1u << 12;

// ACIOPHY core & USB3/USB4 crossbar register offsets and bit definitions.
inline constexpr uintptr_t kAtcCoreCfg0         = 0x0000u;
inline constexpr uintptr_t kAtcCoreLaneMode     = 0x0048u;
inline constexpr uintptr_t kAtcCoreCrossbar     = 0x004Cu;

inline constexpr uint32_t kAtcCoreCfgResetN     = 1u << 0;
inline constexpr uint32_t kAtcCoreCfgClkEn      = 1u << 1;
inline constexpr uint32_t kAtcCoreLaneUsb3      = 0x01u;
inline constexpr uint32_t kAtcCoreLaneUsb4      = 0x02u;
inline constexpr uint32_t kAtcCoreXbarDpSingle  = 1u << 0;
inline constexpr uint32_t kAtcCoreXbarSwap      = 1u << 1;
inline constexpr uint32_t kAtcCoreXbarUsb3En    = 1u << 2;

// Contiguous single-base fallback sub-block offsets (when mapped as one aperture).
inline constexpr uintptr_t kAtcContigCoreOff    = 0x0000u;
inline constexpr uintptr_t kAtcContigUsb2Off    = 0x1000u;
inline constexpr uintptr_t kAtcContigPipeOff    = 0x2000u;
inline constexpr uint32_t  kAtcContigMinSize    = 0x3000u;

// Pluggable MMIO + delay hooks so AtcPhy is directly host-testable.
struct AtcPhyMmioOps {
    void* ctx = nullptr;
    uint32_t (*read32)(void* ctx, AtcPhyRegion region, uintptr_t off) = nullptr;
    void     (*write32)(void* ctx, AtcPhyRegion region, uintptr_t off, uint32_t val) = nullptr;
    void     (*delay_us)(void* ctx, uint32_t us) = nullptr;
};

// Apple Silicon Type-C / USB4 combo PHY helper for DWC3 host bring-up.
class AtcPhy {
public:
    bool init(uintptr_t usb2_base, uintptr_t pipe_base, uintptr_t core_base,
              AtcPhyGen gen, const AtcPhyMmioOps* ops = nullptr) {
        _bases[0] = usb2_base;
        _bases[1] = pipe_base;
        _bases[2] = core_base;
        _gen = gen;
        _ops = AtcPhyMmioOps{};
        _mode = AtcPhyMode::kOff;
        _polarity = AtcLanePolarity::kNormal;
        _usb2_ready = false;
        _usb3_ready = false;

        if (ops && ops->read32 && ops->write32) {
            _ops = *ops;
            _ready = true;
            return true;
        }
        if (!usb2_base || !pipe_base || !core_base) {
            _ready = false;
            return false;
        }
        if (ops && ops->delay_us) {
            _ops.ctx = ops->ctx;
            _ops.delay_us = ops->delay_us;
        }
        _ready = true;
        return true;
    }

    bool init_contiguous(uintptr_t base, uint32_t mmio_size, AtcPhyGen gen,
                         const AtcPhyMmioOps* ops = nullptr) {
        if (!ops && (!base || mmio_size < kAtcContigMinSize)) {
            _ready = false;
            return false;
        }
        return init(base + kAtcContigUsb2Off, base + kAtcContigPipeOff, base + kAtcContigCoreOff, gen, ops);
    }

    bool ready() const { return _ready; }
    AtcPhyGen gen() const { return _gen; }
    AtcPhyMode mode() const { return _mode; }
    AtcLanePolarity polarity() const { return _polarity; }
    bool usb2_ready() const { return _usb2_ready; }
    bool usb3_ready() const { return _usb3_ready; }

    // Power on USB2 PHY analog block, run reset pulse, and mux signaling into host mode.
    bool power_on_usb2_host() {
        if (!_ready) return false;

        // 1. Ensure APB & reference clocks are un-gated during initialization.
        uint32_t misc = r32(AtcPhyRegion::kUsb2, kAtcUsb2PhyMiscTune);
        misc |= kAtcUsb2MiscApbGateOff | kAtcUsb2MiscRefGateOff;
        w32(AtcPhyRegion::kUsb2, kAtcUsb2PhyMiscTune, misc);

        // 2. Exit SIDDQ isolation, release APB reset, and hold core/port reset.
        uint32_t ctl = r32(AtcPhyRegion::kUsb2, kAtcUsb2PhyCtl);
        ctl &= ~kAtcUsb2CtlSiddq;
        ctl |= kAtcUsb2CtlApbResetN | kAtcUsb2CtlReset | kAtcUsb2CtlPortReset;
        w32(AtcPhyRegion::kUsb2, kAtcUsb2PhyCtl, ctl);
        delay(20u);

        // 3. De-assert PHY core reset, then port reset.
        ctl &= ~kAtcUsb2CtlReset;
        w32(AtcPhyRegion::kUsb2, kAtcUsb2PhyCtl, ctl);
        delay(20u);

        ctl &= ~kAtcUsb2CtlPortReset;
        w32(AtcPhyRegion::kUsb2, kAtcUsb2PhyCtl, ctl);
        delay(20u);

        // 4. Configure USB2 host-mode signaling & force VBUS valid for root hub operation.
        uint32_t sig = r32(AtcPhyRegion::kUsb2, kAtcUsb2PhySig);
        sig |= kAtcUsb2SigHost | kAtcUsb2SigVbusDetEn | kAtcUsb2SigVbusDetVal |
               kAtcUsb2SigVbusVldEn | kAtcUsb2SigVbusVldVal;
        w32(AtcPhyRegion::kUsb2, kAtcUsb2PhySig, sig);

        _usb2_ready = true;
        if (_mode == AtcPhyMode::kOff) _mode = AtcPhyMode::kUsb2Only;
        return true;
    }

    // Configure ACIOPHY crossbar lane polarity and switch PIPE handler mux to USB3 host mode.
    bool configure_usb3_pipe_host(AtcLanePolarity polarity = AtcLanePolarity::kNormal) {
        if (!_ready) return false;

        // 1. Enable ACIOPHY core clock & release reset, select USB3 lane mode and polarity crossbar.
        uint32_t cfg = r32(AtcPhyRegion::kCore, kAtcCoreCfg0);
        cfg |= kAtcCoreCfgClkEn | kAtcCoreCfgResetN;
        w32(AtcPhyRegion::kCore, kAtcCoreCfg0, cfg);

        w32(AtcPhyRegion::kCore, kAtcCoreLaneMode, kAtcCoreLaneUsb3);

        uint32_t xbar = r32(AtcPhyRegion::kCore, kAtcCoreCrossbar);
        xbar &= ~(kAtcCoreXbarDpSingle | kAtcCoreXbarSwap);
        xbar |= kAtcCoreXbarUsb3En;
        if (polarity == AtcLanePolarity::kFlipped) xbar |= kAtcCoreXbarSwap;
        w32(AtcPhyRegion::kCore, kAtcCoreCrossbar, xbar);

        // 2. Release DWC3 AON clamp and de-assert DWC3 reset in the PIPE handler.
        uint32_t aon = r32(AtcPhyRegion::kPipe, kAtcPipeAonGen);
        aon &= ~kAtcPipeAonDwc3Clamp;
        aon |= kAtcPipeAonDwc3ResetN;
        w32(AtcPhyRegion::kPipe, kAtcPipeAonGen, aon);

        // 3. Acquire PIPE handler lock before switching clock/data mux to native USB3.
        const bool locked = pipe_lock(true);

        uint32_t mux = r32(AtcPhyRegion::kPipe, kAtcPipeMuxCtrl);
        mux &= ~(kAtcPipeMuxClkMask | kAtcPipeMuxDataMask);
        mux |= kAtcPipeMuxModeUsb3 | (kAtcPipeMuxModeUsb3 << kAtcPipeMuxDataShift);
        w32(AtcPhyRegion::kPipe, kAtcPipeMuxCtrl, mux);

        uint32_t ovr = r32(AtcPhyRegion::kPipe, kAtcPipeNonSelOvr);
        ovr &= ~kAtcPipeNonSelReset;
        w32(AtcPhyRegion::kPipe, kAtcPipeNonSelOvr, ovr);

        if (locked) (void)pipe_lock(false);

        _polarity = polarity;
        _usb3_ready = true;
        _mode = AtcPhyMode::kUsb3Host;
        return true;
    }

    // Complete host-mode bring-up: USB2 PHY + USB3 PIPE & crossbar.
    bool bring_up_host(AtcLanePolarity polarity = AtcLanePolarity::kNormal) {
        if (!power_on_usb2_host()) return false;
        return configure_usb3_pipe_host(polarity);
    }

    // Quiesce USB3 PIPE mux to dummy mode and power down USB2 PHY.
    void power_off() {
        if (!_ready) return;
        const bool locked = pipe_lock(true);
        uint32_t mux = r32(AtcPhyRegion::kPipe, kAtcPipeMuxCtrl);
        mux &= ~(kAtcPipeMuxClkMask | kAtcPipeMuxDataMask);
        mux |= kAtcPipeMuxModeDummy | (kAtcPipeMuxModeDummy << kAtcPipeMuxDataShift);
        w32(AtcPhyRegion::kPipe, kAtcPipeMuxCtrl, mux);
        if (locked) (void)pipe_lock(false);

        uint32_t ctl = r32(AtcPhyRegion::kUsb2, kAtcUsb2PhyCtl);
        ctl |= kAtcUsb2CtlSiddq | kAtcUsb2CtlReset | kAtcUsb2CtlPortReset;
        w32(AtcPhyRegion::kUsb2, kAtcUsb2PhyCtl, ctl);

        _usb2_ready = false;
        _usb3_ready = false;
        _mode = AtcPhyMode::kOff;
    }

private:
    bool pipe_lock(bool acquire) {
        uint32_t req = r32(AtcPhyRegion::kPipe, kAtcPipeLockReq);
        if (acquire) req |= kAtcPipeLockEn;
        else req &= ~kAtcPipeLockEn;
        w32(AtcPhyRegion::kPipe, kAtcPipeLockReq, req);

        // Newer generations (M3/M4/M5) may require slightly more cycles to settle PIPE clock switches.
        const uint32_t polls = (_gen >= AtcPhyGen::kM3) ? 128u : 64u;
        for (uint32_t i = 0; i < polls; ++i) {
            const bool ack = (r32(AtcPhyRegion::kPipe, kAtcPipeLockAck) & kAtcPipeLockEn) != 0u;
            if (ack == acquire) return true;
            delay(5u);
        }
        return false;
    }

    void delay(uint32_t us) const {
        if (_ops.delay_us) {
            _ops.delay_us(_ops.ctx, us);
            return;
        }
        for (uint32_t i = 0; i < us * 16u; ++i) {
#if defined(__x86_64__) || defined(__i386__)
            asm volatile("pause" ::: "memory");
#elif defined(__aarch64__) || defined(__arm__)
            asm volatile("yield" ::: "memory");
#else
            asm volatile("" ::: "memory");
#endif
        }
    }

    uint32_t r32(AtcPhyRegion region, uintptr_t off) const {
        if (_ops.read32) return _ops.read32(_ops.ctx, region, off);
        const uintptr_t addr = _bases[static_cast<uint8_t>(region)] + off;
        return abi::le32_to_cpu(*reinterpret_cast<const volatile uint32_t*>(addr));
    }

    void w32(AtcPhyRegion region, uintptr_t off, uint32_t val) const {
        if (_ops.write32) {
            _ops.write32(_ops.ctx, region, off, val);
            return;
        }
        const uintptr_t addr = _bases[static_cast<uint8_t>(region)] + off;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        *reinterpret_cast<volatile uint32_t*>(addr) = abi::cpu_to_le32(val);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
    }

    uintptr_t       _bases[3]{};
    AtcPhyMmioOps   _ops{};
    AtcPhyGen       _gen = AtcPhyGen::kUnknown;
    AtcPhyMode      _mode = AtcPhyMode::kOff;
    AtcLanePolarity _polarity = AtcLanePolarity::kNormal;
    bool            _ready = false;
    bool            _usb2_ready = false;
    bool            _usb3_ready = false;
};

} // namespace usb
