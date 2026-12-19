// AMD DCN 3.2 display controller (scanout flips, EDID via DP AUX / DDC GPIO, modesetting).
// Register offsets verified against live DCN 3.2.1 (Navi 33) and dcn_3_2_0_offset.h (segment 2).
// SPDX-License-Identifier: GPL-2.0-only
#include "drivers/amd-rdna/rdna_dcn.h"
#include "drivers/amd-rdna/rdna_device.h"
#include "drivers/common/edid.h"

namespace fb::rdna {
namespace {

constexpr uint32_t kHubpStride = 0xdc;
constexpr uint32_t kDsclStride = 0x160;
constexpr uint32_t kOtgStride  = 0x80;

// HUBP0 / HUBPREQ0 offsets (segment 2)
constexpr uint32_t kHubpSurfCfg     = 0x05e5;
constexpr uint32_t kHubpTilingCfg   = 0x05e7;
constexpr uint32_t kHubpVpStart     = 0x05e9;
constexpr uint32_t kHubpVpDim       = 0x05ea;
constexpr uint32_t kHubpSurfPitch   = 0x0607;
constexpr uint32_t kHubpPriAddr     = 0x060a;
constexpr uint32_t kHubpPriAddrHi   = 0x060b;
constexpr uint32_t kHubpFlipCntl    = 0x061b;

// DSCL0 offsets (segment 2, verified on DCN 3.2.1)
constexpr uint32_t kDsclSclMode     = 0x0cfb;
constexpr uint32_t kDsclOtgHBlank   = 0x0d0f;
constexpr uint32_t kDsclOtgVBlank   = 0x0d10;
constexpr uint32_t kDsclRecoutStart = 0x0d11;
constexpr uint32_t kDsclRecoutSize  = 0x0d12;
constexpr uint32_t kDsclMpcSize     = 0x0d13;

// OTG0 offsets (segment 2, verified on DCN 3.2.1)
constexpr uint32_t kOtgHTotal       = 0x1b2a;
constexpr uint32_t kOtgHBlank       = 0x1b2b;
constexpr uint32_t kOtgHSyncA       = 0x1b2c;
constexpr uint32_t kOtgHSyncACntl   = 0x1b2d;
constexpr uint32_t kOtgVTotal       = 0x1b2f;
constexpr uint32_t kOtgVBlank       = 0x1b36;
constexpr uint32_t kOtgVSyncA       = 0x1b37;
constexpr uint32_t kOtgVSyncACntl   = 0x1b38;
constexpr uint32_t kOtgControl      = 0x1b41;
constexpr uint32_t kOtgFrameCount   = 0x1b4c;

// DP AUX0..4 offsets (segment 2, stride 0x1c)
constexpr uint32_t kDpAux0Base      = 0x1f50;
constexpr uint32_t kDpAuxStride     = 0x001c;
constexpr uint32_t kAuxOffControl   = 0;
constexpr uint32_t kAuxOffSwControl = 1;
constexpr uint32_t kAuxOffArbCntl   = 2;
constexpr uint32_t kAuxOffSwStatus  = 4;
constexpr uint32_t kAuxOffSwData    = 6;
constexpr uint32_t kNumAuxChannels  = 5;

// DC_GPIO_DDC1..6 offsets (segment 2, stride 4 dwords: MASK, A, EN, Y)
constexpr uint32_t kDcGpioDdc1Base  = 0x28d0;
constexpr uint32_t kDcGpioDdcStride = 4;
constexpr uint32_t kNumDdcPorts     = 6;
constexpr uint32_t kDdcClkBit       = 1u << 0;
constexpr uint32_t kDdcDataBit      = 1u << 8;

constexpr uint32_t kScanoutAlign    = 256u;
constexpr uint32_t kMaxModeW        = 4096u;
constexpr uint32_t kMaxModeH        = 2160u;

inline uint32_t hubp_reg(const DcnState& c, uint32_t off) { return c.base + c.pipe * kHubpStride + off; }
inline uint32_t dscl_reg(const DcnState& c, uint32_t off) { return c.base + c.pipe * kDsclStride + off; }
inline uint32_t otg_reg(const DcnState& c, uint32_t off)  { return c.base + c.pipe * kOtgStride + off; }

bool wait_vblank(const Device& d) {
    const uint32_t fc_reg = otg_reg(d.dcn, kOtgFrameCount);
    const uint32_t start = d.read(fc_reg);
    for (uint32_t i = 0; i < 5000; ++i) {
        if (d.read(fc_reg) != start) return true;
        d.delay(10);
    }
    return false;
}

// --- DP AUX channel (native & I2C-over-AUX) ---

bool aux_xfer(const Device& d, uint32_t ch, uint8_t cmd, uint32_t addr,
              const uint8_t* tx, uint8_t tx_len, uint8_t* rx, uint8_t rx_len, uint8_t& reply_cmd) {
    const uint32_t base = d.dcn.base + kDpAux0Base + ch * kDpAuxStride;
    const uint32_t ctl = base + kAuxOffControl;
    const uint32_t sw_ctl = base + kAuxOffSwControl;
    const uint32_t arb = base + kAuxOffArbCntl;
    const uint32_t sw_st = base + kAuxOffSwStatus;
    const uint32_t sw_dat = base + kAuxOffSwData;

    // Request SW ownership of AUX registers from DMCUB/firmware.
    d.write(arb, d.read(arb) | (1u << 8));
    if (!d.wait(arb, 1u << 16, 1u << 16, 5000)) {
        d.write(arb, d.read(arb) | (1u << 12));
        return false;
    }

    d.write(ctl, d.read(ctl) | 1u); // AUX_EN

    uint8_t hdr[4];
    hdr[0] = static_cast<uint8_t>((cmd << 4) | ((addr >> 16) & 0xfu));
    hdr[1] = static_cast<uint8_t>((addr >> 8) & 0xffu);
    hdr[2] = static_cast<uint8_t>(addr & 0xffu);
    const bool has_len = tx_len > 0 || rx_len > 0;
    const uint8_t payload_len = tx_len > 0 ? tx_len : rx_len;
    hdr[3] = has_len ? static_cast<uint8_t>(payload_len - 1u) : 0u;
    const uint32_t hdr_len = has_len ? 4u : 3u;

    // Write header + optional TX bytes into AUX SW FIFO with auto-increment.
    d.write(sw_dat, (uint32_t{hdr[0]} << 8) | 1u); // RW=0, AUTO_INC=1, INDEX=0
    for (uint32_t i = 1; i < hdr_len; ++i) d.write(sw_dat, uint32_t{hdr[i]} << 8);
    for (uint32_t i = 0; i < tx_len; ++i) d.write(sw_dat, uint32_t{tx[i]} << 8);

    // Trigger transaction and wait for completion.
    d.write(sw_ctl, 1u); // AUX_SW_GO
    const bool done = d.wait(sw_st, 1u, 1u, 10000);
    const uint32_t st = d.read(sw_st);
    const bool ok = done && !(st & 0x0eu); // no HPD_DISCON or RX_TIMEOUT

    if (ok) {
        const uint32_t count = (st >> 16) & 0xffu;
        d.write(sw_dat, (1u << 31) | 1u); // RW=1, AUTO_INC=1, INDEX=0
        reply_cmd = count > 0 ? static_cast<uint8_t>((d.read(sw_dat) >> 8) & 0xffu) : 0xffu;
        const uint32_t nread = count > 1 ? (count - 1u) : 0u;
        for (uint32_t i = 0; i < nread; ++i) {
            const uint8_t b = static_cast<uint8_t>((d.read(sw_dat) >> 8) & 0xffu);
            if (rx && i < rx_len) rx[i] = b;
        }
    }

    d.write(arb, d.read(arb) | (1u << 12)); // AUX_SW_DONE_USING_AUX_REG
    return ok;
}

bool aux_i2c_edid(const Device& d, uint32_t ch, gpu::Vec<uint8_t>& out) {
    out.clear();
    // Probe DPCD rev first (native AUX read 0x00000, 2 bytes) so we only query live DP sinks.
    uint8_t dpcd[2]{};
    uint8_t rep = 0xffu;
    if (!aux_xfer(d, ch, 0x9u, 0x00000u, nullptr, 0, dpcd, 2, rep) || (rep & 0x30u) != 0u || !dpcd[0])
        return false;

    for (uint32_t blk = 0, count = 1; blk < count && blk < 4; ++blk) {
        if (!out.resize((blk + 1u) * 128u)) return blk != 0;
        const uint8_t seg = static_cast<uint8_t>(blk / 2u);
        const uint8_t off = static_cast<uint8_t>((blk & 1u) * 128u);

        if (seg) {
            uint8_t s = seg;
            (void)aux_xfer(d, ch, 0x4u, 0x30u, &s, 1, nullptr, 0, rep);
        }
        bool off_ok = false;
        for (uint32_t t = 0; t < 4 && !off_ok; ++t) {
            if (aux_xfer(d, ch, 0x4u, kEdidI2cAddr, &off, 1, nullptr, 0, rep) && (rep & 0x30u) == 0u)
                off_ok = true;
            else
                d.delay(500);
        }
        if (!off_ok) { (void)out.resize(blk * 128u); return blk != 0; }

        bool blk_ok = true;
        for (uint32_t pos = 0; pos < 128u; pos += 16u) {
            const uint8_t cmd = (pos + 16u < 128u) ? 0x5u : 0x1u; // MOT=1 until last chunk
            bool chunk_ok = false;
            for (uint32_t t = 0; t < 6 && !chunk_ok; ++t) {
                if (aux_xfer(d, ch, cmd, kEdidI2cAddr, nullptr, 0, out.data() + blk * 128u + pos, 16u, rep) &&
                    (rep & 0x30u) == 0u) {
                    chunk_ok = true;
                } else {
                    d.delay(500);
                }
            }
            if (!chunk_ok) { blk_ok = false; break; }
        }
        if (!blk_ok) { (void)out.resize(blk * 128u); return blk != 0; }
        if (blk == 0) {
            static constexpr uint8_t kHdr[8] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0};
            for (uint32_t i = 0; i < 8; ++i)
                if (out[i] != kHdr[i]) { out.clear(); return false; }
            count = 1u + out[126];
        }
    }
    return !out.empty();
}

// --- DDC GPIO bit-bang (HDMI / DVI) ---

struct DcnDdcCtx {
    const Device* dev;
    uint32_t base_reg;
};

void dcn_ddc_set_lines(void* ctx, bool sda_hi, bool scl_hi) {
    const auto* c = static_cast<const DcnDdcCtx*>(ctx);
    uint32_t en = 0u;
    if (!scl_hi) en |= kDdcClkBit;
    if (!sda_hi) en |= kDdcDataBit;
    c->dev->write(c->base_reg + 2u, en);
    (void)c->dev->read(c->base_reg + 2u);
}

bool dcn_ddc_get_sda(void* ctx) {
    const auto* c = static_cast<const DcnDdcCtx*>(ctx);
    return (c->dev->read(c->base_reg + 3u) & kDdcDataBit) != 0u;
}

bool dcn_ddc_get_scl(void* ctx) {
    const auto* c = static_cast<const DcnDdcCtx*>(ctx);
    return (c->dev->read(c->base_reg + 3u) & kDdcClkBit) != 0u;
}

const i2c::BitBangOps kDcnDdcOps = {dcn_ddc_set_lines, dcn_ddc_get_sda, dcn_ddc_get_scl};

bool probe_edid(Device& d) {
    gpu::Vec<uint8_t> raw;

    // 1. Try DisplayPort AUX channels first.
    for (uint32_t ch = 0; ch < kNumAuxChannels; ++ch) {
        if (aux_i2c_edid(d, ch, raw) && modes::edid_parse(raw.data(), raw.size(), d.dcn.edid) && d.dcn.edid.valid) {
            d.dcn.edid_src = 1;
            d.dcn.edid_port = static_cast<uint8_t>(ch);
            return true;
        }
    }

    // 2. Fallback: DC_GPIO_DDC1..6 bit-bang for HDMI/DVI sinks.
    for (uint32_t port = 0; port < kNumDdcPorts; ++port) {
        const uint32_t base = d.dcn.base + kDcGpioDdc1Base + port * kDcGpioDdcStride;
        const uint32_t saved_mask = d.read(base);
        const uint32_t saved_en = d.read(base + 2u);
        if (saved_mask == UINT32_MAX) continue;

        d.write(base + 1u, 0u);
        d.write(base + 2u, 0u);
        d.write(base, kDdcClkBit | kDdcDataBit);

        DcnDdcCtx ctx{&d, base};
        i2c::BitBang ddc;
        edid_ddc_init(ddc, &kDcnDdcOps, &ctx, "dcn DDC");
        const bool ok = edid_read_all(ddc.ad, raw, 2);

        d.write(base + 2u, saved_en);
        d.write(base, saved_mask);

        if (ok && modes::edid_parse(raw.data(), raw.size(), d.dcn.edid) && d.dcn.edid.valid) {
            d.dcn.edid_src = 2;
            d.dcn.edid_port = static_cast<uint8_t>(port);
            return true;
        }
    }
    return false;
}

// --- Scanout & Modesetting ---

bool hw_set_scanout(FbDev* self, uint32_t vram_off, bool vsync) {
    auto& d = *reinterpret_cast<Device*>(self);
    if (!d.dcn.active) return false;
    if ((vram_off & (kScanoutAlign - 1u)) != 0u) return false;
    if (static_cast<uint64_t>(vram_off) + d.base.fb_bytes > d.base.vram_bytes) return false;

    if (d.wait_gfx) (void)d.wait_gfx(d);
    d.flush();

    const uint64_t mc = d.mc + d.dcn.fb_off + vram_off;
    const uint32_t flip_reg = hubp_reg(d.dcn, kHubpFlipCntl);

    uint32_t flip = d.read(flip_reg);
    if (vsync) flip &= ~1u;
    else       flip |= 1u;
    d.write(flip_reg, flip);

    d.write(hubp_reg(d.dcn, kHubpPriAddrHi), static_cast<uint32_t>(mc >> 32));
    d.write(hubp_reg(d.dcn, kHubpPriAddr), static_cast<uint32_t>(mc));

    ++d.dcn.flips;
    if (vsync) {
        if (!d.wait(flip_reg, 1u << 16, 0u, 50000)) (void)wait_vblank(d);
    }
    return true;
}

bool hw_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t bpp) {
    auto& d = *reinterpret_cast<Device*>(self);
    if (!d.dcn.active || bpp != 32u || !width || !height || width > kMaxModeW || height > kMaxModeH)
        return false;

    modes::ModeTiming m{};
    const modes::EdidInfo* edid = d.dcn.edid.valid ? &d.dcn.edid : nullptr;
    if (!modes::mode_pick(edid, width, height, d.dcn.max_clock, m) ||
        m.hdisplay != width || m.vdisplay != height) {
        return false;
    }

    if (d.apu && (m.hdisplay > d.dcn.boot_w || m.vdisplay > d.dcn.boot_h)) return false;

    const uint32_t pitch_px = (width + 63u) & ~63u;
    const uint32_t pitch_bytes = pitch_px * 4u;
    const size_t fb_bytes = static_cast<size_t>(pitch_bytes) * height;
    if (fb_bytes > d.base.vram_bytes) return false;

    if (d.wait_gfx) (void)d.wait_gfx(d);

    // Clear new front buffer to black before switching scanout geometry.
    auto* px = reinterpret_cast<volatile uint64_t*>(d.base.pixels);
    for (size_t i = 0, n = fb_bytes / 8u; i < n; ++i) px[i] = 0;
    d.flush();

    const uint32_t dim_reg = (uint32_t{m.vdisplay} << 16) | m.hdisplay;

    if (d.apu) {
        // Preserve boot OTG timing and pixel clock so HDMI/DP sinks never lose sync.
        const uint32_t ox = (d.dcn.boot_w - m.hdisplay) / 2u;
        const uint32_t oy = (d.dcn.boot_h - m.vdisplay) / 2u;
        const uint32_t mpc_reg = (d.dcn.boot_h << 16) | d.dcn.boot_w;
        d.write(dscl_reg(d.dcn, kDsclSclMode), 0u);
        d.write(dscl_reg(d.dcn, kDsclRecoutStart), (oy << 16) | ox);
        d.write(dscl_reg(d.dcn, kDsclRecoutSize), dim_reg);
        d.write(dscl_reg(d.dcn, kDsclMpcSize), mpc_reg);
    } else {
        const uint32_t h_blank_end   = m.htotal - m.hsync_start;
        const uint32_t h_blank_start = h_blank_end + m.hdisplay;
        const uint32_t v_blank_end   = m.vtotal - m.vsync_start;
        const uint32_t v_blank_start = v_blank_end + m.vdisplay;
        const uint32_t h_blank_reg   = (h_blank_end << 16) | (h_blank_start & 0xffffu);
        const uint32_t v_blank_reg   = (v_blank_end << 16) | (v_blank_start & 0xffffu);

        // 1. Program OTG timing generator.
        d.write(otg_reg(d.dcn, kOtgHTotal), m.htotal - 1u);
        d.write(otg_reg(d.dcn, kOtgHBlank), h_blank_reg);
        d.write(otg_reg(d.dcn, kOtgHSyncA), static_cast<uint32_t>(m.hsync_end - m.hsync_start) << 16);
        d.write(otg_reg(d.dcn, kOtgHSyncACntl), (m.flags & modes::kModePHSync) ? 0u : 1u);

        d.write(otg_reg(d.dcn, kOtgVTotal), m.vtotal - 1u);
        d.write(otg_reg(d.dcn, kOtgVBlank), v_blank_reg);
        d.write(otg_reg(d.dcn, kOtgVSyncA), static_cast<uint32_t>(m.vsync_end - m.vsync_start) << 16);
        d.write(otg_reg(d.dcn, kOtgVSyncACntl), (m.flags & modes::kModePVSync) ? 0u : 1u);

        // 2. Program DSCL to 1:1 bypass matching the new active geometry.
        d.write(dscl_reg(d.dcn, kDsclSclMode), 0u);
        d.write(dscl_reg(d.dcn, kDsclOtgHBlank), h_blank_reg);
        d.write(dscl_reg(d.dcn, kDsclOtgVBlank), v_blank_reg);
        d.write(dscl_reg(d.dcn, kDsclRecoutStart), 0u);
        d.write(dscl_reg(d.dcn, kDsclRecoutSize), dim_reg);
        d.write(dscl_reg(d.dcn, kDsclMpcSize), dim_reg);
    }

    // 3. Program HUBP primary surface (linear ARGB8888 at boot fb_off).
    const uint64_t mc = d.mc + d.dcn.fb_off;
    d.write(hubp_reg(d.dcn, kHubpSurfCfg), 0x8u);
    d.write(hubp_reg(d.dcn, kHubpTilingCfg), 0x80u);
    d.write(hubp_reg(d.dcn, kHubpVpStart), 0u);
    d.write(hubp_reg(d.dcn, kHubpVpDim), dim_reg);
    d.write(hubp_reg(d.dcn, kHubpSurfPitch), pitch_px - 1u);
    d.write(hubp_reg(d.dcn, kHubpPriAddrHi), static_cast<uint32_t>(mc >> 32));
    d.write(hubp_reg(d.dcn, kHubpPriAddr), static_cast<uint32_t>(mc));

    (void)wait_vblank(d);
    ++d.dcn.modesets;

    d.base.width    = m.hdisplay;
    d.base.height   = m.vdisplay;
    d.base.pitch    = pitch_bytes;
    d.base.bpp      = 32u;
    d.base.fb_bytes = fb_bytes;
    return true;
}

} // namespace

void dcn_init(Device& d, uint32_t boot_fb_off) {
    d.dcn = {};
    if (d.isa != Isa::kGfx11 && !d.apu) return;
    const uint32_t base = d.ip.base(kHwDmu, 2);
    if (!base) return;
    d.dcn.base = base;
    d.dcn.fb_off = boot_fb_off;

    for (uint32_t pipe = 0; pipe < 4; ++pipe) {
        if (d.read(base + pipe * kOtgStride + kOtgControl) & 1u) {
            d.dcn.pipe = pipe;
            d.dcn.active = true;
            break;
        }
    }
    if (!d.dcn.active && d.apu) {
        const uint32_t want_dim = d.base.width | (d.base.height << 16);
        for (uint32_t pipe = 0; pipe < 4; ++pipe) {
            const uint32_t dim = d.read(base + pipe * kHubpStride + kHubpVpDim);
            if (dim == want_dim) {
                d.dcn.pipe = pipe;
                d.dcn.active = true;
                break;
            }
        }
    }
    if (!d.dcn.active) return;

    // On APU (DCN 3.1.5), verify HUBP matches the boot framebuffer (or native MPC) before attaching flips/modeset.
    if (d.apu) {
        const uint32_t dim = d.read(hubp_reg(d.dcn, kHubpVpDim));
        const uint32_t mpc = d.read(dscl_reg(d.dcn, kDsclMpcSize));
        const uint32_t pitch = d.read(hubp_reg(d.dcn, kHubpSurfPitch)) & 0x3fffu;
        const bool match_boot = dim == (d.base.width | (d.base.height << 16)) &&
                                (pitch == d.base.pitch / 4u || pitch + 1u == d.base.pitch / 4u);
        const bool match_mpc = mpc && dim == mpc;
        if (!match_boot && !match_mpc) {
            d.dcn.active = false;
            return;
        }
    }

    if (probe_edid(d) && !d.dcn.edid.raw.empty()) {
        d.base.edid_data = d.dcn.edid.raw.data();
        d.base.edid_len  = d.dcn.edid.raw.size();
    }

    const uint32_t mpc = d.read(dscl_reg(d.dcn, kDsclMpcSize));
    const uint32_t mpc_w = mpc & 0xffffu, mpc_h = mpc >> 16;
    d.dcn.boot_w = (mpc_w >= d.base.width && mpc_w <= kMaxModeW) ? mpc_w : d.base.width;
    d.dcn.boot_h = (mpc_h >= d.base.height && mpc_h <= kMaxModeH) ? mpc_h : d.base.height;
    d.base.scanout_align  = kScanoutAlign;
    d.base.hw_set_scanout = hw_set_scanout;
    d.base.hw_set_mode    = hw_set_mode;
}

void dcn_status(const Device& d, gpu::Vec<char>& out) {
    auto text = [&](const char* s) { while (*s) (void)out.push(*s++); };
    auto hex = [&](const char* key, uint32_t value) {
        text(key);
        for (int n = 28; n >= 0; n -= 4) (void)out.push("0123456789abcdef"[value >> n & 15u]);
    };

    const uint32_t dcn = d.ip.base(kHwDmu, 2);
    if (!dcn) return;
    hex(" dcn_fb_base=", d.read(dcn + 0x475));
    hex(" dcn_fb_top=", d.read(dcn + 0x476));
    hex(" dcn_fb_offset=", d.read(dcn + 0x477));
    hex(" dcn_pipe=", d.dcn.pipe);
    hex(" dcn_flips=", d.dcn.flips);
    hex(" dcn_modesets=", d.dcn.modesets);
    hex(" dcn_edid=", (uint32_t{static_cast<uint8_t>(d.dcn.edid_src)} << 8) | d.dcn.edid_port);

    const uint32_t otg = otg_reg(d.dcn, 0);
    const uint32_t hubp = hubp_reg(d.dcn, 0);
    const uint32_t dscl = dscl_reg(d.dcn, 0);

    hex(" otg_cntl=", d.read(otg + kOtgControl));
    hex(" otg_h=", d.read(otg + kOtgHTotal));
    hex(" otg_hb=", d.read(otg + kOtgHBlank));
    hex(" otg_v=", d.read(otg + kOtgVTotal));
    hex(" otg_vb=", d.read(otg + kOtgVBlank));
    hex(" otg_fc=", d.read(otg + kOtgFrameCount));

    hex(" hubp_size=", d.read(hubp + kHubpVpDim));
    hex(" hubp_pitch=", d.read(hubp + kHubpSurfPitch));
    hex(" hubp_addr=", d.read(hubp + kHubpPriAddr));
    hex(" hubp_addr_hi=", d.read(hubp + kHubpPriAddrHi));
    hex(" hubp_flip=", d.read(hubp + kHubpFlipCntl));
    if (!d.dcn.active) {
        for (uint32_t p = 0; p < 4; ++p) hex(" hdim=", d.read(dcn + p * kHubpStride + kHubpVpDim));
    }

    hex(" dscl_mode=", d.read(dscl + kDsclSclMode));
    hex(" dscl_rc=", d.read(dscl + kDsclRecoutSize));
    hex(" dscl_mpc=", d.read(dscl + kDsclMpcSize));
}

} // namespace fb::rdna
