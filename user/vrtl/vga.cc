// vrtl: the VGA's ports
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "vga.h"

namespace vrtl {

using namespace hw;

// 400 lines at 70 Hz: 449 lines of 800 dots at 25.175 MHz, the picture in the first 640
static uint8_t beam(uint64_t now) {
    constexpr uint64_t kLineNs = 31'778, kLines = 449, kShown = 400, kRetrace = 412, kRetraceEnd = 414, kShownNs = kLineNs * 640 / 800;
    const uint64_t t = now % (kLineNs * kLines), line = t / kLineNs;
    if (line >= kRetrace && line < kRetraceEnd) return kVgaStatusBlank | kVgaStatusRetrace;
    return line >= kShown || t % kLineNs >= kShownNs ? kVgaStatusBlank : 0;
}

void Vga::io(uint16_t port, bool in, uint8_t& v, uint64_t now) {
    if (in) v = 0xFF;
    const bool mono = port < kVgaAttrIndex;
    if (mono || port >= kVgaColourFirst) { // these move with misc output bit 0
        if (mono == ((misc_ & kVgaMiscColour) != 0)) return;
        if (mono) port += kVgaColourFirst - kVgaFirst;
    }
    auto reg = [&](uint8_t* regs, uint32_t count, uint8_t index) {
        if (index >= count) return;
        if (in) v = regs[index];
        else regs[index] = v;
    };
    switch (port) {
    case kVgaAttrIndex:
        if (in) {
            v = attr_index_;
        } else if (attr_data_) {
            reg(attr_, kVgaAttrRegs, attr_index_ & 0x1Fu);
            attr_data_ = false;
        } else {
            attr_index_ = v & 0x3Fu, attr_data_ = true;
        }
        return;
    case kVgaAttrRead:
        if (in) reg(attr_, kVgaAttrRegs, attr_index_ & 0x1Fu);
        return;
    case kVgaMiscWrite:
        if (in) v = 0x10; // a colour monitor
        else misc_ = v;
        return;
    case kVgaMiscRead:
        if (in) v = misc_;
        return;
    case kVgaSeqIndex: return in ? void(v = seq_index_) : void(seq_index_ = v);
    case kVgaSeqData: return reg(seq_, kVgaSeqRegs, seq_index_);
    case kVgaGcIndex: return in ? void(v = gc_index_) : void(gc_index_ = v);
    case kVgaGcData: return reg(gc_, kVgaGcRegs, gc_index_);
    case kVgaCrtcIndex: return in ? void(v = crtc_index_) : void(crtc_index_ = v);
    case kVgaCrtcData:
        if (!in && crtc_index_ <= kVgaCrtcOverflow && (crtc_[kVgaCrtcRetraceEnd] & kVgaCrtcProtect)) {
            if (crtc_index_ == kVgaCrtcOverflow) crtc_[kVgaCrtcOverflow] = static_cast<uint8_t>((crtc_[kVgaCrtcOverflow] & ~0x10u) | (v & 0x10u));
            return;
        }
        return reg(crtc_, kVgaCrtcRegs, crtc_index_);
    case kVgaStatus:
        if (in) v = beam(now), attr_data_ = false;
        return;
    case kVgaDacMask: return in ? void(v = dac_mask_) : void(dac_mask_ = v);
    case kVgaDacRead:
        if (!in) dac_read_ = v, dac_part_ = 0;
        else v = 0;
        return;
    case kVgaDacWrite:
        if (in) v = dac_write_;
        else dac_write_ = v, dac_part_ = 0;
        return;
    case kVgaDacData: {
        uint8_t& index = in ? dac_read_ : dac_write_;
        uint8_t& part = dac_[index][dac_part_];
        if (in) v = part;
        else part = v & 0x3Fu;
        if (++dac_part_ == 3) dac_part_ = 0, ++index;
        return;
    }
    default: return;
    }
}

} // namespace vrtl
