// Intel High Definition Audio (HDA) PCI controller driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/snd_drv.h"

// Native Intel High Definition Audio (HDA, PCI cls=04:03, BAR0 MMIO) Driver.
// Implements CORB/RIRB codec command ring, AFG/DAC/Pin widget discovery,
// and 48 kHz 16-bit stereo PCM playback via Output Stream 0 (OSD0) BDL DMA ring.

namespace snd {
namespace {

constexpr uintptr_t kHdaGcap      = 0x00;
constexpr uintptr_t kHdaGctl      = 0x08;
constexpr uintptr_t kHdaStatests  = 0x0E;
constexpr uintptr_t kHdaIntctl    = 0x20;
constexpr uintptr_t kHdaCorbLbase = 0x40;
constexpr uintptr_t kHdaCorbUbase = 0x44;
constexpr uintptr_t kHdaCorbWp    = 0x48;
constexpr uintptr_t kHdaCorbRp    = 0x4A;
constexpr uintptr_t kHdaCorbCtl   = 0x4C;
constexpr uintptr_t kHdaCorbSize  = 0x4E;
constexpr uintptr_t kHdaRirbLbase = 0x50;
constexpr uintptr_t kHdaRirbUbase = 0x54;
constexpr uintptr_t kHdaRirbWp    = 0x58;
constexpr uintptr_t kHdaRintCnt   = 0x5A;
constexpr uintptr_t kHdaRirbCtl   = 0x5C;
constexpr uintptr_t kHdaRirbSts   = 0x5D;
constexpr uintptr_t kHdaRirbSize  = 0x5E;

// Output Stream Descriptor offsets (relative to stream_base)
constexpr uintptr_t kSdCtl   = 0x00; // 24-bit (bytes 0..2), status at 0x03
constexpr uintptr_t kSdLpib  = 0x04;
constexpr uintptr_t kSdCbl   = 0x08;
constexpr uintptr_t kSdLvi   = 0x0C;
constexpr uintptr_t kSdFmt   = 0x12;
constexpr uintptr_t kSdBdpl  = 0x18;
constexpr uintptr_t kSdBdpu  = 0x1C;

// 48 kHz, 16-bit, 2 channels: BASE=0(48k), MULT=0, DIV=0, BITS=1(16-bit), CHAN=1(2ch)
constexpr uint16_t kHdaFmt48k16St = 0x0011u;

struct [[gnu::packed]] HdaBdlEntry {
    uint64_t addr;
    uint32_t length;
    uint32_t ioc;
};
static_assert(sizeof(HdaBdlEntry) == 16);

constexpr uint32_t kHdaPcmBufBytes = 8192u; // 2 x 4096 B ring (~42.6 ms @ 48 kHz S16 stereo)

struct HdaDmaMem {
    uint32_t    corb[256];            // 0x0000..0x03FF (1024 B, 128-byte aligned)
    uint64_t    rirb[256];            // 0x0400..0x0BFF (2048 B, 128-byte aligned)
    HdaBdlEntry bdl[2];               // 0x0C00..0x0C1F (32 B, 128-byte aligned)
    uint8_t     pad[992];             // 0x0C20..0x0FFF
    uint8_t     pcm[kHdaPcmBufBytes]; // 0x1000..0x2FFF (8192 B PCM ring)
};
static_assert(sizeof(HdaDmaMem) <= 16384);

struct HdaDev {
    SndDev     base;
    uintptr_t  mmio = 0;
    uintptr_t  osd = 0;
    HdaDmaMem* dma = nullptr;
    uint32_t   dma_pa = 0;
    uint16_t   corb_wp = 0;
    uint16_t   rirb_rp = 0;
    uint8_t    cad = 0;
    uint8_t    dac_nid = 0;
    uint8_t    pin_nid = 0;
    uint32_t   write_pos = 0;
    bool       running = false;
};

HdaDev g_hda{};

inline uintptr_t hda_dma_va() {
#if __SIZEOF_POINTER__ == 8 && !defined(__sparc__)
    return 0x00000010001E0000ULL;
#else
    return 0x101E0000U;
#endif
}

inline void hda_mb() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }

inline uint16_t r16(uintptr_t b, uintptr_t o) { return abi::le16_to_cpu(*reinterpret_cast<volatile uint16_t*>(b + o)); }
inline uint32_t r32(uintptr_t b, uintptr_t o) { return abi::le32_to_cpu(*reinterpret_cast<volatile uint32_t*>(b + o)); }
inline void w8(uintptr_t b, uintptr_t o, uint8_t v)   { *reinterpret_cast<volatile uint8_t*>(b + o) = v; hda_mb(); }
inline void w16(uintptr_t b, uintptr_t o, uint16_t v) { *reinterpret_cast<volatile uint16_t*>(b + o) = abi::cpu_to_le16(v); hda_mb(); }
inline void w32(uintptr_t b, uintptr_t o, uint32_t v) { *reinterpret_cast<volatile uint32_t*>(b + o) = abi::cpu_to_le32(v); hda_mb(); }

bool hda_verb(HdaDev* d, uint8_t cad, uint8_t nid, uint32_t verb, uint32_t param, uint32_t* out_resp) {
    const uint32_t cmd = (static_cast<uint32_t>(cad & 0x0Fu) << 28) |
                         (static_cast<uint32_t>(nid & 0x7Fu) << 20) |
                         ((verb <= 0x0Fu) ? ((verb << 16) | (param & 0xFFFFu))
                                          : ((verb << 8) | (param & 0xFFu)));
    d->corb_wp = static_cast<uint16_t>((d->corb_wp + 1u) & 0xFFu);
    d->dma->corb[d->corb_wp] = abi::cpu_to_le32(cmd);
    hda_mb();
    w16(d->mmio, kHdaCorbWp, d->corb_wp);

    for (uint32_t spin = 0; spin < 200000u; ++spin) {
        const uint16_t rwp = r16(d->mmio, kHdaRirbWp) & 0xFFu;
        if (rwp != d->rirb_rp) {
            d->rirb_rp = static_cast<uint16_t>((d->rirb_rp + 1u) & 0xFFu);
            const uint64_t entry = abi::le64_to_cpu(*reinterpret_cast<volatile uint64_t*>(&d->dma->rirb[d->rirb_rp]));
            w8(d->mmio, kHdaRirbSts, 0x05u); // Clear RINTFL | RIRBOIS
            if (out_resp) *out_resp = static_cast<uint32_t>(entry & 0xFFFFFFFFULL);
            return true;
        }
    }
    return false;
}

bool hda_setup_codec(HdaDev* d, uint8_t cad) {
    uint32_t sub = 0;
    if (!hda_verb(d, cad, 0u, 0xF00u, 0x04u, &sub)) return false;
    const uint8_t afg_start = static_cast<uint8_t>((sub >> 16) & 0xFFu);
    const uint8_t afg_cnt   = static_cast<uint8_t>(sub & 0xFFu);

    uint8_t afg_nid = 0;
    for (uint8_t i = 0; i < afg_cnt; ++i) {
        const uint8_t nid = static_cast<uint8_t>(afg_start + i);
        uint32_t ftype = 0;
        if (hda_verb(d, cad, nid, 0xF00u, 0x05u, &ftype) && (ftype & 0xFFu) == 0x01u) {
            afg_nid = nid;
            break;
        }
    }
    if (afg_nid == 0u) return false;

    // Power on AFG (D0)
    (void)hda_verb(d, cad, afg_nid, 0x705u, 0u, nullptr);

    uint32_t wsub = 0;
    if (!hda_verb(d, cad, afg_nid, 0xF00u, 0x04u, &wsub)) return false;
    const uint8_t w_start = static_cast<uint8_t>((wsub >> 16) & 0xFFu);
    const uint8_t w_cnt   = static_cast<uint8_t>(wsub & 0xFFu);

    uint8_t dac_nid = 0, pin_nid = 0;
    for (uint8_t i = 0; i < w_cnt; ++i) {
        const uint8_t nid = static_cast<uint8_t>(w_start + i);
        uint32_t caps = 0;
        if (!hda_verb(d, cad, nid, 0xF00u, 0x09u, &caps)) continue;
        const uint8_t wtype = static_cast<uint8_t>((caps >> 20) & 0x0Fu);
        if (wtype == 0x0u && dac_nid == 0u) {
            dac_nid = nid;
        } else if (wtype == 0x4u && pin_nid == 0u) {
            uint32_t pcaps = 0, cfg = 0;
            if (hda_verb(d, cad, nid, 0xF00u, 0x0Cu, &pcaps) && (pcaps & (1u << 4)) != 0u) {
                (void)hda_verb(d, cad, nid, 0xF1Cu, 0u, &cfg);
                if (((cfg >> 30) & 3u) != 1u) pin_nid = nid;
            }
        }
    }
    if (dac_nid == 0u) return false;

    d->cad     = cad;
    d->dac_nid = dac_nid;
    d->pin_nid = pin_nid;

    // Configure DAC: D0, Stream 1 / Channel 0, 48 kHz 16-bit stereo, unmute output amp
    (void)hda_verb(d, cad, dac_nid, 0x705u, 0u, nullptr);
    (void)hda_verb(d, cad, dac_nid, 0x706u, 0x10u, nullptr);
    (void)hda_verb(d, cad, dac_nid, 0x02u,  kHdaFmt48k16St, nullptr);
    (void)hda_verb(d, cad, dac_nid, 0x03u,  0xB07Fu, nullptr);

    if (pin_nid != 0u) {
        (void)hda_verb(d, cad, pin_nid, 0x705u, 0u, nullptr);
        (void)hda_verb(d, cad, pin_nid, 0x707u, 0xC0u, nullptr); // OUT_EN | HP_EN
        (void)hda_verb(d, cad, pin_nid, 0x70Cu, 0x02u, nullptr); // EAPD enable
        (void)hda_verb(d, cad, pin_nid, 0x03u,  0xB07Fu, nullptr);
    }
    return true;
}

bool hda_set_volume(SndDev* self, uint8_t vol) {
    auto* d = reinterpret_cast<HdaDev*>(self);
    if (vol > 100u) vol = 100u;
    d->base.volume = vol;
    const uint32_t gain = (static_cast<uint32_t>(vol) * 0x7Fu) / 100u;
    const uint32_t amp  = (vol == 0u) ? 0xB080u : (0xB000u | gain);
    if (d->dac_nid != 0u) (void)hda_verb(d, d->cad, d->dac_nid, 0x03u, amp, nullptr);
    if (d->pin_nid != 0u) (void)hda_verb(d, d->cad, d->pin_nid, 0x03u, amp, nullptr);
    return true;
}

int32_t hda_write_pcm(SndDev* self, abi::IoRing& ring, const void* pcm, size_t bytes) {
    auto* d = reinterpret_cast<HdaDev*>(self);
    if (!pcm || bytes == 0u) return 0;
    const size_t aligned = bytes & ~static_cast<size_t>(3u);
    if (aligned == 0u) return 0;

    const auto* src = static_cast<const int16_t*>(pcm);
    const size_t samples = aligned / 2u;
    const int32_t vol = static_cast<int32_t>(d->base.volume);

    // Start Output Stream 0 on first write (with PCM data prefilled)
    size_t idx = 0;
    while (idx < samples) {
        if (d->running) {
            // Wait if ring is within 256 bytes of LPIB
            for (uint32_t tries = 0; tries < 200u; ++tries) {
                const uint32_t lpib = r32(d->osd, kSdLpib) % kHdaPcmBufBytes;
                const uint32_t used = (d->write_pos + kHdaPcmBufBytes - lpib) % kHdaPcmBufBytes;
                if (used + 512u < kHdaPcmBufBytes) break;
                usr::ring_call(ring, usr::make_sqe(abi::OpCode::kYield, 0, 0, 0, 0, 220));
            }
        }
        const int32_t s = (static_cast<int32_t>(src[idx]) * vol) / 100;
        const uint16_t le = abi::cpu_to_le16(static_cast<uint16_t>(static_cast<int16_t>(s)));
        d->dma->pcm[d->write_pos]      = static_cast<uint8_t>(le & 0xFFu);
        d->dma->pcm[d->write_pos + 1u] = static_cast<uint8_t>((le >> 8) & 0xFFu);
        d->write_pos = (d->write_pos + 2u) % kHdaPcmBufBytes;
        ++idx;

        if (!d->running && (idx == samples || d->write_pos >= 1024u)) {
            hda_mb();
            w32(d->osd, kSdCtl, (1u << 20) | (1u << 1)); // STRM=1 | RUN=1
            d->running = true;
        }
    }
    hda_mb();
    d->base.frames_played += aligned / 4u;
    return static_cast<int32_t>(aligned);
}

} // namespace

SndDev* probe_hda_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    if (pinfo.mmio_va == 0 || pinfo.cls != abi::kPciClassMultimedia || pinfo.sub != abi::kPciSubHda) {
        return nullptr;
    }

    HdaDev& d = g_hda;
    d = HdaDev{};
    d.mmio = static_cast<uintptr_t>(pinfo.mmio_va);

    const uint16_t gcap = r16(d.mmio, kHdaGcap);
    const uint8_t iss = static_cast<uint8_t>((gcap >> 8) & 0x0Fu);
    const uint8_t oss = static_cast<uint8_t>((gcap >> 12) & 0x0Fu);
    if (oss == 0u) return nullptr;
    d.osd = d.mmio + 0x80u + static_cast<uintptr_t>(iss) * 0x20u;

    // Allocate 16 KiB contiguous <4 GiB DMA memory (CORB + RIRB + BDL + 8 KiB PCM ring)
    uint64_t pa = 0;
    const uintptr_t va = hda_dma_va();
    abi::Sqe sqe = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, va, 16384u, 0, 221);
    sqe.aux[0] = reinterpret_cast<uintptr_t>(&pa);
    if (usr::ring_call(ring, sqe) != 0 || pa == 0 || pa + 16384u > 0xFFFFFFFFULL) return nullptr;

    d.dma    = reinterpret_cast<HdaDmaMem*>(va);
    d.dma_pa = static_cast<uint32_t>(pa);
    auto* raw = reinterpret_cast<uint8_t*>(va);
    for (size_t i = 0; i < 16384u; ++i) raw[i] = 0u;

    // 1. Reset HDA controller (CRST 0 -> 1)
    w32(d.mmio, kHdaGctl, r32(d.mmio, kHdaGctl) & ~1u);
    for (uint32_t spin = 0; spin < 200000u; ++spin) {
        if ((r32(d.mmio, kHdaGctl) & 1u) == 0u) break;
    }
    w32(d.mmio, kHdaGctl, r32(d.mmio, kHdaGctl) | 1u);
    for (uint32_t spin = 0; spin < 200000u; ++spin) {
        if ((r32(d.mmio, kHdaGctl) & 1u) != 0u) break;
    }
    for (uint32_t i = 0; i < 8u; ++i) {
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kYield, 0, 0, 0, 0, 222));
    }

    const uint16_t statests = r16(d.mmio, kHdaStatests);
    if ((statests & 0x7FFFu) == 0u) return nullptr;

    // 2. Initialize CORB (256 entries) and RIRB (256 entries)
    w32(d.mmio, kHdaIntctl, 0u);
    w8(d.mmio, kHdaCorbCtl, 0u);
    w8(d.mmio, kHdaRirbCtl, 0u);

    const uint32_t corb_pa = d.dma_pa;
    const uint32_t rirb_pa = d.dma_pa + 0x0400u;
    const uint32_t bdl_pa  = d.dma_pa + 0x0C00u;
    const uint32_t pcm_pa  = d.dma_pa + 0x1000u;

    w8(d.mmio, kHdaCorbSize, 0x02u); // 256 entries
    w32(d.mmio, kHdaCorbLbase, corb_pa);
    w32(d.mmio, kHdaCorbUbase, 0u);
    w16(d.mmio, kHdaCorbWp, 0u);
    w16(d.mmio, kHdaCorbRp, 0x8000u); // Reset RP
    for (uint32_t spin = 0; spin < 50000u; ++spin) {
        if ((r16(d.mmio, kHdaCorbRp) & 0x8000u) != 0u) break;
    }
    w16(d.mmio, kHdaCorbRp, 0u);
    for (uint32_t spin = 0; spin < 50000u; ++spin) {
        if ((r16(d.mmio, kHdaCorbRp) & 0x8000u) == 0u) break;
    }

    w8(d.mmio, kHdaRirbSize, 0x02u); // 256 entries
    w32(d.mmio, kHdaRirbLbase, rirb_pa);
    w32(d.mmio, kHdaRirbUbase, 0u);
    w16(d.mmio, kHdaRirbWp, 0x8000u); // Reset WP
    w16(d.mmio, kHdaRintCnt, 0xFFu);
    w8(d.mmio, kHdaRirbSts, 0x05u);

    w8(d.mmio, kHdaCorbCtl, 0x02u); // RUN
    w8(d.mmio, kHdaRirbCtl, 0x02u); // RUN

    // 3. Discover and configure first responding HDA audio codec
    bool codec_ok = false;
    for (uint8_t cad = 0; cad < 15u; ++cad) {
        if ((statests & (1u << cad)) != 0u) {
            if (hda_setup_codec(&d, cad)) { codec_ok = true; break; }
        }
    }
    if (!codec_ok) return nullptr;

    // 4. Configure Output Stream 0 (OSD0) with 2 x 4096 B BDL ring (48 kHz 16-bit stereo)
    w32(d.osd, kSdCtl, 1u); // SRST = 1
    for (uint32_t spin = 0; spin < 100000u; ++spin) {
        if ((r32(d.osd, kSdCtl) & 1u) != 0u) break;
    }
    w32(d.osd, kSdCtl, 0u); // SRST = 0
    for (uint32_t spin = 0; spin < 100000u; ++spin) {
        if ((r32(d.osd, kSdCtl) & 1u) == 0u) break;
    }

    d.dma->bdl[0].addr   = abi::cpu_to_le64(pcm_pa);
    d.dma->bdl[0].length = abi::cpu_to_le32(4096u);
    d.dma->bdl[0].ioc    = 0u;
    d.dma->bdl[1].addr   = abi::cpu_to_le64(pcm_pa + 4096u);
    d.dma->bdl[1].length = abi::cpu_to_le32(4096u);
    d.dma->bdl[1].ioc    = 0u;
    hda_mb();

    w32(d.osd, kSdCbl,  kHdaPcmBufBytes);
    w16(d.osd, kSdLvi,  1u);
    w16(d.osd, kSdFmt,  kHdaFmt48k16St);
    w32(d.osd, kSdBdpl, bdl_pa);
    w32(d.osd, kSdBdpu, 0u);
    w32(d.osd, kSdCtl,  (1u << 20)); // Stream tag = 1 (paused until first PCM write)

    d.base.name          = "intel-hda";
    d.base.hw_present    = true;
    d.base.sample_rate   = 48000u;
    d.base.channels      = 2u;
    d.base.bits          = 16u;
    d.base.volume        = 100u;
    d.base.frames_played = 0u;
    d.base.write_pcm     = hda_write_pcm;
    d.base.set_volume    = hda_set_volume;
    return &d.base;
}

} // namespace snd
