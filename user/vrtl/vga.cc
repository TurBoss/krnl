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
    if (mono || port >= kVgaColorFirst) { // these move with misc output bit 0
        if (mono == ((_misc & kVgaMiscColor) != 0)) return;
        if (mono) port += kVgaColorFirst - kVgaFirst;
    }
    auto reg = [&](uint8_t* regs, uint32_t count, uint8_t index) {
        if (index >= count) return;
        if (in) v = regs[index];
        else regs[index] = v;
    };
    switch (port) {
    case kVgaAttrIndex:
        if (in) {
            v = _attr_index;
        } else if (_attr_data) {
            reg(_attr, kVgaAttrRegs, _attr_index & 0x1Fu);
            _attr_data = false;
        } else {
            _attr_index = v & 0x3Fu, _attr_data = true;
        }
        return;
    case kVgaAttrRead:
        if (in) reg(_attr, kVgaAttrRegs, _attr_index & 0x1Fu);
        return;
    case kVgaMiscWrite:
        if (in) v = 0x10; // a color monitor
        else _misc = v;
        return;
    case kVgaMiscRead:
        if (in) v = _misc;
        return;
    case kVgaSeqIndex: return in ? void(v = _seq_index) : void(_seq_index = v);
    case kVgaSeqData: return reg(_seq, kVgaSeqRegs, _seq_index);
    case kVgaGcIndex: return in ? void(v = _gc_index) : void(_gc_index = v);
    case kVgaGcData: return reg(_gc, kVgaGcRegs, _gc_index);
    case kVgaCrtcIndex: return in ? void(v = _crtc_index) : void(_crtc_index = v);
    case kVgaCrtcData:
        if (!in && _crtc_index <= kVgaCrtcOverflow && (_crtc[kVgaCrtcRetraceEnd] & kVgaCrtcProtect)) {
            if (_crtc_index == kVgaCrtcOverflow) _crtc[kVgaCrtcOverflow] = static_cast<uint8_t>((_crtc[kVgaCrtcOverflow] & ~0x10u) | (v & 0x10u));
            return;
        }
        return reg(_crtc, kVgaCrtcRegs, _crtc_index);
    case kVgaStatus:
        if (in) v = beam(now), _attr_data = false;
        return;
    case kVgaDacMask: return in ? void(v = _dac_mask) : void(_dac_mask = v);
    case kVgaDacRead:
        if (!in) _dac_read = v, _dac_part = 0;
        else v = 0;
        return;
    case kVgaDacWrite:
        if (in) v = _dac_write;
        else _dac_write = v, _dac_part = 0;
        return;
    case kVgaDacData: {
        uint8_t& index = in ? _dac_read : _dac_write;
        uint8_t& part = _dac[index][_dac_part];
        if (in) v = part;
        else part = v & 0x3Fu;
        if (++_dac_part == 3) _dac_part = 0, ++index;
        return;
    }
    default: return;
    }
}

} // namespace vrtl
