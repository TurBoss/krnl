// Audio hardware discovery and multi-card probe dispatcher
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/snd_drv.h"

namespace snd {
namespace {

uint16_t parse_hex_n(const char* s, int digs) {
    uint16_t v = 0;
    for (int i = 0; i < digs; ++i) {
        const char c = s[i];
        uint16_t d = 0;
        if (c >= '0' && c <= '9') d = static_cast<uint16_t>(c - '0');
        else if (c >= 'a' && c <= 'f') d = static_cast<uint16_t>(10 + c - 'a');
        else if (c >= 'A' && c <= 'F') d = static_cast<uint16_t>(10 + c - 'A');
        v = static_cast<uint16_t>((v << 4) | d);
    }
    return v;
}

bool match_cls(const char* ln, size_t ll, const char* tag) {
    for (size_t k = 17; k + 9 <= ll; ++k) {
        bool ok = true;
        for (size_t j = 0; j < 9; ++j) {
            if (ln[k + j] != tag[j]) { ok = false; break; }
        }
        if (ok) return true;
    }
    return false;
}

} // namespace

size_t probe_all_snd(abi::IoRing& ring, SndDev** out, size_t max_cards, uint32_t pid) {
    if (!out || max_cards == 0) return 0;
    const int32_t pfd = usr::p9_open(ring, "/dev/pci", abi::kOpenRead);
    if (pfd < 0) return 0;
    char pbuf[2048]{};
    const int32_t pn = usr::p9_read(ring, pfd, pbuf, sizeof(pbuf) - 1);
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(pfd), 0, 0, 0, 230));
    if (pn <= 0) return 0;
    pbuf[pn] = '\0';

    size_t found = 0;
    // Pass 0: Intel HDA (cls=04:03), Pass 1: Intel AC'97 (cls=04:01), Pass 2: USB Audio (cls=0c:03)
    for (int pass = 0; pass < 3 && found < max_cards; ++pass) {
        const char* want_cls = (pass == 0) ? "cls=04:03" : ((pass == 1) ? "cls=04:01" : "cls=0c:03");
        const char* p = pbuf;
        while (*p != '\0' && found < max_cards) {
            const char* ln = p;
            while (*p != '\0' && *p != '\n') ++p;
            const size_t ll = static_cast<size_t>(p - ln);
            if (*p == '\n') ++p;
            if (ll < 26 || ln[2] != ':' || ln[5] != '.' || ln[12] != ':') continue;
            if (!match_cls(ln, ll, want_cls)) continue;

            const uint8_t bus  = static_cast<uint8_t>(parse_hex_n(ln, 2));
            const uint8_t slot = static_cast<uint8_t>(parse_hex_n(ln + 3, 2));
            const uint8_t func = static_cast<uint8_t>(ln[6] - '0');
            abi::PciDevInfo pinfo{};
            abi::Sqe q = usr::make_sqe(abi::OpCode::kDevMap, 0,
                                       reinterpret_cast<uintptr_t>(&pinfo),
                                       sizeof(pinfo), 3, 231);
            q.aux[0] = abi::pci_encode_bdf(bus, slot, func);
            if (usr::ring_call(ring, q) == 0 && pinfo.present) {
                SndDev* d = (pass == 0) ? probe_hda_pci(ring, pinfo)
                          : ((pass == 1) ? probe_ac97_pci(ring, pinfo) : probe_usb_audio_pci(ring, pinfo, pid));
                if (d) {
                    bool dup = false;
                    for (size_t i = 0; i < found; ++i) {
                        if (out[i] == d) { dup = true; break; }
                    }
                    if (!dup) out[found++] = d;
                }
            }
        }
    }
    if (found < max_cards) {
        if (SndDev* sb = probe_sb16_isa(ring)) {
            out[found++] = sb;
        }
    }
    return found;
}

} // namespace snd
