// NVIDIA GPFIFO push buffer writer (cl906f/cla06f method headers) shared by the Fermi and Kepler drivers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/endian.h"
#include <stdint.h>

namespace fb::nv {

// DMA method header SEC_OP values (NV906F_DMA_SEC_OP / NVA06F_DMA_SEC_OP, bits 31:29).
inline constexpr uint32_t kPbIncr = 0x20000000, kPbNonIncr = 0x60000000, kPbImm = 0x80000000, kPbOneIncr = 0xa0000000;

constexpr uint32_t pb_hdr(uint32_t op, uint32_t subc, uint32_t mthd, uint32_t n) {
    return op | n << 16 | subc << 13 | mthd >> 2;
}

// Writes method packets straight into reserved ring space of Ctx: push_reserve(ctx, words) gives the space,
// push_commit(ctx, end) hands it to the channel, ctx.fail() reports an overflow (both found by ADL).
template <class Ctx> class Pb {
public:
    Pb(Ctx& c, uint32_t words) : c_(c), p_(push_reserve(c, words)), end_(p_ ? p_ + words : nullptr) {}
    ~Pb() {
        if (p_) push_commit(c_, p_);
    }
    Pb(const Pb&) = delete;
    Pb& operator=(const Pb&) = delete;

    [[nodiscard]] bool ok() const { return p_ != nullptr; }
    void word(uint32_t v) {
        if (p_ && p_ < end_) *p_++ = abi::cpu_to_le32(v);
        else if (p_) c_.fail("push: reservation overflow");
    }
    void hdr(uint32_t op, uint32_t subc, uint32_t mthd, uint32_t n) { word(pb_hdr(op, subc, mthd, n)); }
    template <class... V> void sq(uint32_t subc, uint32_t mthd, V... v) {
        hdr(kPbIncr, subc, mthd, sizeof...(v));
        (word(static_cast<uint32_t>(v)), ...);
    }
    void ni(uint32_t subc, uint32_t mthd, uint32_t n) { hdr(kPbNonIncr, subc, mthd, n); }
    void one_inc(uint32_t subc, uint32_t mthd, uint32_t n) { hdr(kPbOneIncr, subc, mthd, n); }
    // Immediate form carries 13 data bits; wider values use a one-word method packet.
    void imm(uint32_t subc, uint32_t mthd, uint32_t v) {
        if (v <= 0x1fff) hdr(kPbImm, subc, mthd, v);
        else sq(subc, mthd, v);
    }

private:
    Ctx& c_;
    volatile uint32_t* p_;
    volatile uint32_t* end_;
};

} // namespace fb::nv
