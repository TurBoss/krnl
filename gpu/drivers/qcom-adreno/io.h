// Qualcomm Adreno 7xx register access to the GPU, GMU, RSCC, PDC and CX_MISC blocks with timed polls
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "common/hwio.h"
#include "drivers/qcom-adreno/mmio.h"
#include "drivers/qcom-adreno/platform.h"

namespace fb::adreno {

enum class Block : uint8_t { kGpu, kGmu, kRscc, kPdc, kCx };

class Io {
public:
    explicit Io(const Platform& p) : p_(p) {
        gmu_base_ = p.gmu.pa > p.gpu.pa ? static_cast<uint32_t>((p.gmu.pa - p.gpu.pa) >> 2) : 0;
    }

    // Each block can be checked before use: a missing or too small DT region makes the access a no-op.
    bool has(Block b, uint32_t reg) const {
        const Region* r = region(b, reg);
        return r && r->va && reg < r->bytes / 4u;
    }
    uint32_t rd(Block b, uint32_t reg) const {
        const Region* r = region(b, reg);
        return r && r->va && reg < r->bytes / 4u ? mmio_rd(r->va + reg) : 0;
    }
    void wr(Block b, uint32_t reg, uint32_t v) const {
        const Region* r = region(b, reg);
        if (r && r->va && reg < r->bytes / 4u) mmio_wr(r->va + reg, v);
    }
    void wr64(Block b, uint32_t reg, uint64_t v) const {
        wr(b, reg, static_cast<uint32_t>(v));
        wr(b, reg + 1, static_cast<uint32_t>(v >> 32));
    }
    void rmw(Block b, uint32_t reg, uint32_t clear, uint32_t set) const { wr(b, reg, (rd(b, reg) & ~clear) | set); }

    uint32_t gpu(uint32_t reg) const { return rd(Block::kGpu, reg); }
    void gpu(uint32_t reg, uint32_t v) const { wr(Block::kGpu, reg, v); }
    uint32_t gmu(uint32_t reg) const { return rd(Block::kGmu, reg); }
    void gmu(uint32_t reg, uint32_t v) const { wr(Block::kGmu, reg, v); }

    // Polls until (reg & mask) == value, false after timeout_us
    bool poll(Block b, uint32_t reg, uint32_t mask, uint32_t value, uint32_t timeout_us, uint32_t step_us = 10) const {
        // Counts the delays it asked for, so a missing clock cannot make it spin forever
        for (uint64_t waited = 0;; waited += step_us) {
            if ((rd(b, reg) & mask) == value) return true;
            if (waited >= timeout_us) return false;
            delay(step_us);
        }
    }
    void delay(uint32_t us) const {
        if (p_.delay_us) p_.delay_us(p_.ctx, us);
    }
    uint64_t now() const { return p_.now_us ? p_.now_us(p_.ctx) : 0; }
    void barrier() const {
        if (p_.barrier) p_.barrier(p_.ctx);
        else usr::io_mb();
    }
    const Platform& platform() const { return p_; }

private:
    const Region* region(Block b, uint32_t& reg) const {
        switch (b) {
            case Block::kGpu: return &p_.gpu;
            case Block::kGmu:
                if (reg < gmu_base_) return nullptr;
                reg -= gmu_base_;
                return &p_.gmu;
            case Block::kRscc: return &p_.rscc;
            case Block::kPdc: return &p_.pdc;
            case Block::kCx: return &p_.cx_mem;
        }
        return nullptr;
    }

    const Platform& p_;
    uint32_t gmu_base_ = 0;
};

} // namespace fb::adreno
