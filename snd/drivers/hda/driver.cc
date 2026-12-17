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

// Controller quirks by PCI id; the driver never writes TCSEL and always reads LPIB, as these controllers need
constexpr uint8_t kQuirkAtiSnoop = 1u << 0; // snoop enable in config byte 0x42 (ATI SB450 MISC_CNTR2)

struct HdaQuirk {
    uint16_t vendor, device;
    uint8_t flags;
};

constexpr HdaQuirk kHdaQuirks[] = {
    {0x1022, 0x780d, kQuirkAtiSnoop}, // AMD Hudson FCH (Kabini, Kaveri)
};

uint8_t hda_quirks(const abi::PciDevInfo& p) {
    for (const HdaQuirk& q : kHdaQuirks) {
        if (q.vendor == p.vendor && q.device == p.device) return q.flags;
    }
    return 0;
}

// ATI snoop: bits 0-2 of config byte 0x42 cleared, then bit 1 set, so DMA sees cached memory
void hda_ati_snoop(abi::IoRing& ring, const abi::PciDevInfo& p) {
    abi::PciCfgWrite w{0x02u << 16, 0x07u << 16};
    abi::Sqe q = usr::make_sqe(abi::OpCode::kDevMap, 0, reinterpret_cast<uintptr_t>(&w), sizeof(w), abi::kDevMapPciCfgWrite, 223);
    q.aux[0] = abi::pci_encode_bdf(p.bus, p.slot, p.func), q.aux[1] = 0x40u;
    (void)usr::ring_call(ring, q);
}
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
constexpr size_t   kHdaMaxWidgets  = 64u;
constexpr size_t   kHdaMaxOutputs  = 4u;

struct HdaDmaMem {
    uint32_t    corb[256];            // 0x0000..0x03FF (1024 B, 128-byte aligned)
    uint64_t    rirb[256];            // 0x0400..0x0BFF (2048 B, 128-byte aligned)
    HdaBdlEntry bdl[2];               // 0x0C00..0x0C1F (32 B, 128-byte aligned)
    uint8_t     pad[992];             // 0x0C20..0x0FFF
    uint8_t     pcm[kHdaPcmBufBytes]; // 0x1000..0x2FFF (8192 B PCM ring)
};
static_assert(sizeof(HdaDmaMem) <= 16384);

struct HdaAmpNode {
    uint8_t nid;
    uint8_t max_steps;
};

struct HdaDev {
    SndDev     base;
    uintptr_t  mmio = 0;
    uintptr_t  osd = 0;
    HdaDmaMem* dma = nullptr;
    uint32_t   dma_pa = 0;
    uint16_t   corb_mask = 0xFFu;
    uint16_t   rirb_mask = 0xFFu;
    uint16_t   corb_wp = 0;
    uint16_t   rirb_rp = 0;
    uint8_t    cad = 0;
    HdaAmpNode vol_nodes[kHdaMaxOutputs * 2u]{};
    uint8_t    vol_node_count = 0;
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

inline uint8_t  r8(uintptr_t b, uintptr_t o)  { return *reinterpret_cast<volatile uint8_t*>(b + o); }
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
    d->corb_wp = static_cast<uint16_t>((d->corb_wp + 1u) & d->corb_mask);
    d->dma->corb[d->corb_wp] = abi::cpu_to_le32(cmd);
    hda_mb();
    w16(d->mmio, kHdaCorbWp, d->corb_wp);

    for (uint32_t spin = 0; spin < 200000u; ++spin) {
        const uint16_t rwp = r16(d->mmio, kHdaRirbWp) & d->rirb_mask;
        if (rwp != d->rirb_rp) {
            d->rirb_rp = static_cast<uint16_t>((d->rirb_rp + 1u) & d->rirb_mask);
            const uint64_t entry = abi::le64_to_cpu(*reinterpret_cast<volatile uint64_t*>(&d->dma->rirb[d->rirb_rp]));
            w8(d->mmio, kHdaRirbSts, 0x05u); // Clear RINTFL | RIRBOIS
            if (out_resp) *out_resp = static_cast<uint32_t>(entry & 0xFFFFFFFFULL);
            return true;
        }
    }
    return false;
}

// Generic HDA 1.0a widget graph discovery (no vendor-specific quirk tables).
struct HdaWidget {
    uint8_t  nid = 0;
    uint8_t  wtype = 0xFFu;
    uint32_t wcaps = 0;
    uint32_t pcaps = 0;
    uint32_t pcfg = 0;
    uint32_t out_amp_caps = 0;
    uint32_t in_amp_caps = 0;
    uint8_t  conn_len = 0;
    uint8_t  conns[16]{};
};

void hda_unmute_node(HdaDev* d, uint8_t cad, const HdaWidget& w, int conn_idx, uint8_t vol_pct) {
    // Power on node if power control is supported.
    if ((w.wcaps & (1u << 10)) != 0u) {
        (void)hda_verb(d, cad, w.nid, 0x705u, 0u, nullptr);
    }
    // Output amplifier (bit 2 of wcaps)
    if ((w.wcaps & (1u << 2)) != 0u) {
        const uint32_t steps = (w.out_amp_caps >> 8) & 0x7Fu;
        const uint32_t gain = (steps > 0u) ? ((static_cast<uint32_t>(vol_pct) * steps) / 100u) : 0u;
        const uint32_t amp = 0xB000u | ((vol_pct == 0u) ? 0x80u : (gain & 0x7Fu)); // Output + Left + Right
        (void)hda_verb(d, cad, w.nid, 0x03u, amp, nullptr);
    }
    // Input amplifier (bit 1 of wcaps) for the active connection index
    if ((w.wcaps & (1u << 1)) != 0u && conn_idx >= 0 && conn_idx < 16) {
        const uint32_t steps = (w.in_amp_caps >> 8) & 0x7Fu;
        const uint32_t gain = (steps > 0u) ? ((static_cast<uint32_t>(vol_pct) * steps) / 100u) : 0u;
        const uint32_t amp = 0x7000u | (static_cast<uint32_t>(conn_idx) << 8) |
                             ((vol_pct == 0u) ? 0x80u : (gain & 0x7Fu)); // Input + Left + Right + Index
        (void)hda_verb(d, cad, w.nid, 0x03u, amp, nullptr);
    }
}

void hda_record_vol_node(HdaDev* d, uint8_t nid, uint8_t max_steps) {
    if (d->vol_node_count >= kHdaMaxOutputs * 2u) return;
    for (uint8_t i = 0; i < d->vol_node_count; ++i) {
        if (d->vol_nodes[i].nid == nid) return;
    }
    d->vol_nodes[d->vol_node_count++] = HdaAmpNode{nid, max_steps};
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

    // Power on AFG (D0) and query AFG default amp capabilities.
    (void)hda_verb(d, cad, afg_nid, 0x705u, 0u, nullptr);
    uint32_t afg_out_amp = 0, afg_in_amp = 0;
    (void)hda_verb(d, cad, afg_nid, 0xF00u, 0x12u, &afg_out_amp);
    (void)hda_verb(d, cad, afg_nid, 0xF00u, 0x0Du, &afg_in_amp);

    uint32_t wsub = 0;
    if (!hda_verb(d, cad, afg_nid, 0xF00u, 0x04u, &wsub)) return false;
    const uint8_t w_start = static_cast<uint8_t>((wsub >> 16) & 0xFFu);
    uint8_t w_cnt         = static_cast<uint8_t>(wsub & 0xFFu);
    if (w_cnt > kHdaMaxWidgets) w_cnt = static_cast<uint8_t>(kHdaMaxWidgets);

    static HdaWidget widgets[kHdaMaxWidgets];
    for (uint8_t i = 0; i < w_cnt; ++i) {
        HdaWidget& w = widgets[i];
        w = HdaWidget{};
        w.nid = static_cast<uint8_t>(w_start + i);
        if (!hda_verb(d, cad, w.nid, 0xF00u, 0x09u, &w.wcaps)) continue;
        w.wtype = static_cast<uint8_t>((w.wcaps >> 20) & 0x0Fu);

        if ((w.wcaps & (1u << 2)) != 0u) {
            if ((w.wcaps & (1u << 3)) != 0u) (void)hda_verb(d, cad, w.nid, 0xF00u, 0x12u, &w.out_amp_caps);
            else w.out_amp_caps = afg_out_amp;
        }
        if ((w.wcaps & (1u << 1)) != 0u) {
            if ((w.wcaps & (1u << 3)) != 0u) (void)hda_verb(d, cad, w.nid, 0xF00u, 0x0Du, &w.in_amp_caps);
            else w.in_amp_caps = afg_in_amp;
        }
        if ((w.wcaps & (1u << 8)) != 0u) { // ConnList present
            uint32_t clen = 0;
            if (hda_verb(d, cad, w.nid, 0xF00u, 0x0Eu, &clen)) {
                const bool long_form = (clen & 0x80u) != 0u;
                const uint8_t count = static_cast<uint8_t>(clen & 0x7Fu);
                uint8_t out_n = 0;
                const uint8_t step = long_form ? 2u : 4u;
                for (uint8_t off = 0; off < count && out_n < 16u; off = static_cast<uint8_t>(off + step)) {
                    uint32_t ent = 0;
                    if (!hda_verb(d, cad, w.nid, 0xF02u, off, &ent)) break;
                    for (uint8_t k = 0; k < step && off + k < count && out_n < 16u; ++k) {
                        const uint32_t raw = long_form ? ((ent >> (k * 16u)) & 0xFFFFu) : ((ent >> (k * 8u)) & 0xFFu);
                        const uint8_t cnid = static_cast<uint8_t>(raw & 0x7Fu);
                        if (cnid != 0u) w.conns[out_n++] = cnid;
                    }
                }
                w.conn_len = out_n;
            }
        }
        if (w.wtype == 0x4u) {
            (void)hda_verb(d, cad, w.nid, 0xF00u, 0x0Cu, &w.pcaps);
            (void)hda_verb(d, cad, w.nid, 0xF1Cu, 0u, &w.pcfg);
        }
    }

    auto find_w = [&](uint8_t nid) -> const HdaWidget* {
        for (uint8_t i = 0; i < w_cnt; ++i) {
            if (widgets[i].nid == nid) return &widgets[i];
        }
        return nullptr;
    };

    // Walk backwards from an output pin (depth <= 4) to find a reachable analog Audio Output DAC.
    auto route_pin = [&](const HdaWidget& pin) -> bool {
        struct Step { const HdaWidget* w; int conn_idx; };
        Step path[5]{};
        auto dfs = [&](auto&& self, const HdaWidget* cur, int depth) -> bool {
            if (!cur || depth >= 4) return false;
            for (uint8_t ci = 0; ci < cur->conn_len; ++ci) {
                const HdaWidget* src = find_w(cur->conns[ci]);
                if (!src) continue;
                bool cycle = false;
                for (int k = 0; k < depth; ++k) {
                    if (path[k].w == src) { cycle = true; break; }
                }
                if (cycle) continue;
                path[depth] = Step{cur, static_cast<int>(ci)};
                if (src->wtype == 0x0u && (src->wcaps & (1u << 9)) == 0u) { // Analog Audio Output DAC
                    path[depth + 1] = Step{src, -1};
                    // Configure DAC -> ... -> Pin along the discovered path.
                    (void)hda_verb(d, cad, src->nid, 0x705u, 0u, nullptr);
                    (void)hda_verb(d, cad, src->nid, 0x706u, 0x10u, nullptr); // Stream 1, Channel 0
                    (void)hda_verb(d, cad, src->nid, 0x02u, kHdaFmt48k16St, nullptr);
                    hda_unmute_node(d, cad, *src, -1, 100u);
                    if ((src->wcaps & (1u << 2)) != 0u) {
                        hda_record_vol_node(d, src->nid, static_cast<uint8_t>((src->out_amp_caps >> 8) & 0x7Fu));
                    }
                    for (int k = depth; k >= 0; --k) {
                        const HdaWidget* node = path[k].w;
                        const int cidx = path[k].conn_idx;
                        if (node->conn_len > 1u && node->wtype != 0x2u) {
                            (void)hda_verb(d, cad, node->nid, 0x701u, static_cast<uint32_t>(cidx), nullptr);
                        }
                        hda_unmute_node(d, cad, *node, cidx, 100u);
                        if ((node->wcaps & (1u << 2)) != 0u) {
                            hda_record_vol_node(d, node->nid, static_cast<uint8_t>((node->out_amp_caps >> 8) & 0x7Fu));
                        }
                    }
                    // Enable Pin output (+ HP amp if supported, + EAPD if supported).
                    uint32_t pctl = 0x40u; // OUT_EN
                    if ((pin.pcaps & (1u << 3)) != 0u) pctl |= 0x80u; // HP_EN
                    (void)hda_verb(d, cad, pin.nid, 0x707u, pctl, nullptr);
                    if ((pin.pcaps & (1u << 16)) != 0u) {
                        (void)hda_verb(d, cad, pin.nid, 0x70Cu, 0x02u, nullptr); // EAPD
                    }
                    return true;
                }
                if (src->wtype == 0x2u || src->wtype == 0x3u) { // Mixer or Selector
                    if (self(self, src, depth + 1)) return true;
                }
            }
            return false;
        };
        return dfs(dfs, &pin, 0);
    };

    d->cad = cad;
    d->vol_node_count = 0;

    // Pass 1: route all connected analog Line-Out (0), Speaker (1), and Headphone (2) pins.
    uint8_t routed = 0;
    for (uint8_t i = 0; i < w_cnt && routed < kHdaMaxOutputs; ++i) {
        const HdaWidget& w = widgets[i];
        if (w.wtype != 0x4u || (w.pcaps & (1u << 4)) == 0u) continue;
        const uint8_t port_conn = static_cast<uint8_t>((w.pcfg >> 30) & 3u);
        const uint8_t def_dev   = static_cast<uint8_t>((w.pcfg >> 20) & 0xFu);
        if (port_conn == 1u) continue; // Physically unconnected
        if (def_dev <= 2u && route_pin(w)) ++routed;
    }
    // Pass 2: if no standard Line/Speaker/HP pin routed, try any connected output pin.
    if (routed == 0u) {
        for (uint8_t i = 0; i < w_cnt && routed < kHdaMaxOutputs; ++i) {
            const HdaWidget& w = widgets[i];
            if (w.wtype != 0x4u || (w.pcaps & (1u << 4)) == 0u) continue;
            if (((w.pcfg >> 30) & 3u) == 1u) continue;
            if (route_pin(w)) ++routed;
        }
    }
    // Pass 3: fallback for minimal virtual codecs without connection lists (configure first DAC directly).
    if (routed == 0u) {
        for (uint8_t i = 0; i < w_cnt; ++i) {
            const HdaWidget& w = widgets[i];
            if (w.wtype == 0x0u) {
                (void)hda_verb(d, cad, w.nid, 0x705u, 0u, nullptr);
                (void)hda_verb(d, cad, w.nid, 0x706u, 0x10u, nullptr);
                (void)hda_verb(d, cad, w.nid, 0x02u, kHdaFmt48k16St, nullptr);
                hda_unmute_node(d, cad, w, -1, 100u);
                hda_record_vol_node(d, w.nid, static_cast<uint8_t>((w.out_amp_caps >> 8) & 0x7Fu));
                ++routed;
                break;
            }
        }
    }
    return routed > 0u;
}

bool hda_set_volume(SndDev* self, uint8_t vol) {
    auto* d = reinterpret_cast<HdaDev*>(self);
    if (vol > 100u) vol = 100u;
    d->base.volume = vol;
    for (uint8_t i = 0; i < d->vol_node_count; ++i) {
        const uint32_t steps = d->vol_nodes[i].max_steps;
        const uint32_t gain = (steps > 0u) ? ((static_cast<uint32_t>(vol) * steps) / 100u) : 0u;
        const uint32_t amp = 0xB000u | ((vol == 0u) ? 0x80u : (gain & 0x7Fu));
        (void)hda_verb(d, d->cad, d->vol_nodes[i].nid, 0x03u, amp, nullptr);
    }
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
    if (abi::pci_bar_va(pinfo, 0) == 0 || pinfo.cls != abi::kPciClassMultimedia || pinfo.sub != abi::kPciSubHda) {
        return nullptr;
    }

    HdaDev& d = g_hda;
    d = HdaDev{};
    d.mmio = abi::pci_bar_va(pinfo, 0);
    if (hda_quirks(pinfo) & kQuirkAtiSnoop) hda_ati_snoop(ring, pinfo);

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

    // Negotiate CORB/RIRB ring sizes from hardware capabilities (256 -> 16 -> 2).
    const uint8_t ccap = static_cast<uint8_t>(r8(d.mmio, kHdaCorbSize) >> 4);
    uint8_t csz = 0x02u; d.corb_mask = 0xFFu;
    if ((ccap & 0x04u) != 0u)      { csz = 0x02u; d.corb_mask = 0xFFu; }
    else if ((ccap & 0x02u) != 0u) { csz = 0x01u; d.corb_mask = 0x0Fu; }
    else                           { csz = 0x00u; d.corb_mask = 0x01u; }
    w8(d.mmio, kHdaCorbSize, csz);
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

    const uint8_t rcap = static_cast<uint8_t>(r8(d.mmio, kHdaRirbSize) >> 4);
    uint8_t rsz = 0x02u; d.rirb_mask = 0xFFu;
    if ((rcap & 0x04u) != 0u)      { rsz = 0x02u; d.rirb_mask = 0xFFu; }
    else if ((rcap & 0x02u) != 0u) { rsz = 0x01u; d.rirb_mask = 0x0Fu; }
    else                           { rsz = 0x00u; d.rirb_mask = 0x01u; }
    w8(d.mmio, kHdaRirbSize, rsz);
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

    d.base.name          = "hda";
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
