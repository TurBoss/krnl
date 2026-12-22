// SGI IMPACT geometry engine bring-up under the IRIX microcode: HQ and GE11 download, GFX_START, GE contexts
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Octane (XIO) sequence of the 3D command reference §3.3.2 (GFX_INITIALIZE to the first context switch [T]) and of
// the Linux driver's impact_ge.c; the Indigo2 (GIO) variant is not ported, its board is not reachable.

#include "drivers/sgi-impact/impact_ge.h"

namespace fb::impact {

namespace {

Ge g_ge;

constexpr uint32_t kSetPlain = 0, kSetRevB = 1, kSetRevBHq4 = 2;
constexpr const char* kSetName[] = {"", "_revB", "_revB_HQ4"};

// HQ4 registers of the bring-up beside regs.h (3D §3.3.2 [T])
constexpr uint32_t kWidgetCtl = 0x000020, kWidIntDestUpper = 0x000030, kWidIntDestLower = 0x000038;
constexpr uint32_t kHqIrqDest = 0x011060, kHqIrqAddr = 0x011068, kHqIrqVectors = 0x011070;
constexpr uint32_t kHq11030 = 0x011030, kHq11038 = 0x011038, kHq60008 = 0x060008;
constexpr uint32_t kFlow40078 = 0x040078, kFlow40088 = 0x040088;
constexpr uint32_t kGeAddrUcode = 0x00200000, kGeAddrRun = 0x40038;
constexpr uint32_t kHqBitSave = 1u << 19, kHqBitRestore = 1u << 28;
constexpr uint32_t kCtxSave = 0x4fc;

// MgrasInitDCBctrl [T]
struct RegVal {
    uint32_t off, v;
};
constexpr RegVal kDcbCtrl[] = {
    {0x61048, 0x1090}, {0x61008, 0x1088}, {0x61040, 0x210a}, {0x61028, 0x108c}, {0x61020, 0x108c}, {0x61018, 0x108c},
    {0x61030, 0x1084}, {0x61038, 0x318c}, {0x11088, 0x68f}, {0x60008, 2}, {0x61078, 0x14a58},
};

// gfxinit config_args: .u offsets of blockxy start/end, xfrsize, re_fillmode, crambackup, texmode1, emh_offset,
// em_screenres (3D §3.5 [S])
constexpr uint16_t kCfgOff[8] = {0x94, 0x98, 0x80, 0x180, 0x430, 0x100, 0x42c, 0x49c};

// MgrasCtxsw record words 2..15 (window state) and 18..39 (RSS registers the X role changed) [S mgras.o]
constexpr uint16_t kRecWinRegs[14] = {0x115, 0x14f, 0x17b, 0x14d, 0x14e, 0x14b, 0x14c, 0x149, 0x14a, 0x147, 0x148, 0x16d, 0x115, 0x16d};
constexpr uint16_t kRecXRegList[22] = {0x046, 0x047, 0x153, 0x110, 0x140, 0x141, 0x112, 0x161, 0x162, 0x163, 0x164,
                                    0x176, 0x177, 0x178, 0x160, 0x16f, 0x068, 0x069, 0x113, 0x114, 0x157, 0x156};

uint32_t be32(const uint8_t* p) { return uint32_t{p[0]} << 24 | uint32_t{p[1]} << 16 | uint32_t{p[2]} << 8 | p[3]; }

void delay_us(ImpactDev* d, uint32_t us) {
    const uint64_t end = now_us(d) + us;
    while (now_us(d) < end) {}
}

uint32_t set_of(const ImpactDev* d) {
    if (d->board_class >= 2) return kSetRevBHq4;
    if (d->ge_rev > 1 && !(d->num_ge == 2 && d->num_rss == 1)) return kSetRevB;
    return kSetPlain;
}

bool config(Ge& g, const GeFiles& f) {
    const uint8_t* u = f.u.data();
    g.ctx_base = be32(u + 0x380), g.ctx_size = be32(u + 0x384);
    if (!g.ctx_size || g.ctx_base >= 0xc000) return false;
    g.ctx_count = (0xc000 - g.ctx_base) / g.ctx_size;
    if (g.ctx_count < 3) return false; // idle, X and the 3D context
    g.cfg[0] = g.ctx_count, g.cfg[1] = g.ctx_base, g.cfg[2] = g.ctx_size, g.cfg[3] = 0xa2;
    for (uint32_t i = 0; i < 8; ++i) g.cfg[4 + i] = be32(u + kCfgOff[i]);
    const uint32_t end = g.ctx_base + g.ctx_size * g.ctx_count;
    g.eram_free = end > 0x10000 ? 0 : (0x10000 - end) & ~0xffu;
    if (!g.sym.resize(kSyms)) return false;
    for (uint32_t i = 0; i < kSyms; ++i) g.sym[i] = be32(u + kSymOff + 4 * i);
    g.idle.slot = 0, g.x.slot = 1, g.gl.slot = 2;
    return true;
}

void dcb_ctrl(ImpactDev* d) {
    for (const RegVal& r : kDcbCtrl) wr(d, r.off, r.v);
}

// MgrasSetHQ4IntrVectors: the HEART vectors of the four HQ interrupts (Linux impact_irq_words [S])
void irq_vectors(ImpactDev* d, const GeHost& h) {
    const uint32_t wid = h.heart_widget & 0xf;
    wr(d, kHqIrqVectors, h.vec[0] | uint32_t{h.vec[1]} << 8 | uint32_t{h.vec[2]} << 16);
    wr(d, kHqIrqDest, 0x20000000u | wid << 24);
    wr(d, kHqIrqAddr, h.intr_addr);
    wr(d, kWidIntDestUpper, wid << 16 | 0x100000u | uint32_t{h.vec[3]} << 24);
    wr(d, kWidIntDestLower, h.intr_addr);
}

uint32_t flow_token(const GeHost& h) { return (0x18u + h.cpu) << 3; }

// GFX_INITIALIZE (MgrasInitialize): MgrasReset, MgrasInitHQ, MgrasInitDMA, vectors, HEART flow control
bool initialize(ImpactDev* d, const GeHost& h) {
    const Chip& c = *d->chip;
    const uint32_t wctl = rd(d, kWidgetCtl); // MgrasFindBoardAddr's copy from before any reset [S]
    if (!h.link_reset(h.ctx)) return false;
    d->was_reset = true;
    wr(d, kWidgetCtl, wctl);
    dcb_ctrl(d);
    if (!dcb_wait(d, 8)) return false;
    wr(d, c.clockcfg, 0x40000000);
    wr(d, c.hq_cfg0, 0x108d);
    wr(d, c.hq_cfg1, kHqCfg1Run);

    wr(d, c.hq_cfg0, 0x108c | (d->num_ge & 3));
    wr(d, c.hq_cfg1, kHqCfg1Run);
    for (int i = 0; i < 6; ++i) wr(d, c.fifo_reg[i], i ? c.fifo_val[i] : d->cfifo_hw);
    wr(d, kHq60008, 2);
    d->cfifo = c.cfifo_vendor; // IRIX writes the user port at +0x120400 from GFX_INITIALIZE on [T]
    if (!wait_fifo(d, 2)) return false;
    fifo_pair(d, cmd(kHqPixelFormat, 0xe00));
    wr(d, c.intr_ack, 0xffffffff);
    wr(d, kHq11038, 0xffffffff);
    wr(d, kHq11030, 0x0011000f);
    wr(d, c.intr_disable, 0xffffffff);
    wr(d, kHq4FcDisable, 0xffffffff);

    if (!dma_reset(d)) return false;
    dcb_ctrl(d);
    irq_vectors(d, h);
    wr(d, kHq4FcEnable, 0);
    wr(d, c.intr_mask, 0x3008a200);
    h.flow_setup(h.ctx);
    wr(d, kHq4Flow40068, 0);
    wr(d, kFlow40078, 0x64);
    // the board's credit returns go to HEART's widget (IRIX on hardware 0x18c0 | cpu << 3, §11 [T hw])
    wr(d, kHq4Flow40070, 0x1000 | (h.heart_widget & 0xf) << 8 | flow_token(h));
    return !d->hung;
}

// GFX_DOWNLOAD hq3*.bin: 5120 words, read back and compared under 0xffffff [T]
bool load_hq(ImpactDev* d, const GeFiles& f) {
    const Chip& c = *d->chip;
    const uint32_t n = kHq3Bytes / 4;
    for (uint32_t i = 0; i < n; ++i) wr(d, c.hq_ucode + 4 * i, be32(f.hq.data() + 4 * i));
    uint32_t bad = 0;
    for (uint32_t i = 0; i < n; ++i) bad += ((rd(d, c.hq_ucode + 4 * i) ^ be32(f.hq.data() + 4 * i)) & 0xffffff) != 0;
    if (bad) ge_log(d, "HQ microcode verify mismatches", bad);
    return !bad;
}

bool ge11_w(ImpactDev* d, uint32_t off, uint32_t v) {
    wr(d, off, v);
    return poll(d, d->chip->dmabusy, 1, 0, 10000, "GE11 download");
}

// GFX_DOWNLOAD ge11*.bin (MgrasDownloadGE11Ucode with mgras_noverify, 3D §3.3.2 [T]): per GE the HQ config selects it,
// all words through the GE's ports, 0x40038 = 0xd0, then the start words. The companion is write-only: IRIX's value.
bool load_ge11(ImpactDev* d, const GeFiles& f) {
    const Chip& c = *d->chip;
    const uint32_t cfg0 = rd(d, c.hq_cfg0), words = kGe11Bytes / 4;
    // MgrasDownload's start operand: 0x493 from GE revision 3 (GE12), else 0x9b61 [S, T]
    const uint32_t x = d->ge_rev >= 3 ? 0x493 : 0x9b61;
    bool ok = true;
    for (uint32_t ge = 0; ge < (d->num_ge < 2 ? d->num_ge : 2) && ok; ++ge) {
        const uint32_t a = c.ge_ucode_addr + 8 * ge, dp = c.ge_ucode_data + 8 * ge;
        wr(d, c.hq_cfg0, ((cfg0 | 8) & ~0x30u) | (2 + ge) << 4);
        rd(d, c.hq_cfg0);
        wr(d, c.hq_cfg1, kHqCfg1Run | 0x40);
        delay_us(d, 25);
        ok = ge11_w(d, a, kGeAddrUcode);
        for (uint32_t i = 0; i < words && ok; ++i) ok = ge11_w(d, dp, be32(f.ge.data() + 4 * i));
        ok = ok && ge11_w(d, a, kGeAddrRun) && ge11_w(d, dp, 0xd0);
        ok = ok && ge11_w(d, a, kGeAddrUcode);
        for (uint32_t i = 0; i < 3 && ok; ++i) ok = ge11_w(d, dp, be32(f.ge.data() + 4 * i));
        constexpr uint32_t kRun[3][2] = {{0x40010, 0x100}, {0x40018, 0}, {0x40000, 1}};
        for (const auto& r : kRun) ok = ok && ge11_w(d, a, r[0]) && ge11_w(d, dp, r[0] == 0x40018 ? x : r[1]);
        if (!ok) ge_log(d, "GE11 download stalled on GE", ge);
    }
    wr(d, c.hq_cfg1, kHqCfg1Run);
    wr(d, c.hq_cfg0, cfg0);
    return ok;
}

bool hq_wait(ImpactDev* d, uint32_t bit, const char* what) {
    // MgrasCtxsw's itimeout of 100 ticks [S]
    return poll(d, d->chip->intr_status, bit, bit, 1000000, what);
}

// IRIX's flow move at the end of MgrasCtxsw (Linux impact_flow_handover [T])
void flow_handover(ImpactDev* d, const GeHost& h, Ge& g) {
    wr(d, kHq4Flow40068, 1);
    rd(d, 0);
    h.flow_detach(h.ctx);
    const uint32_t lvl = rd(d, d->chip->fifostatus) & 0xff;
    wr(d, kHq4Flow40080, 0);
    g.fc_credit = (0x80 - lvl) & 0x1fffffff;
    h.flow_attach(h.ctx, g.fc_credit);
    wr(d, kHq4Flow40070, (rd(d, kHq4Flow40070) & ~0xf8u) | flow_token(h));
    wr(d, kHq4Flow40068, 0);
}

// MgrasCtxsw on IP30 (3D §3.3.2, Linux impact_ge_switch_xio [T hw, S for the per-context values])
bool switch_xio(ImpactDev* d, Ge& g, GeCtx& in, const uint32_t* w) {
    const Chip& c = *d->chip;
    const GeHost& h = *d->ge_host;
    if (d->hung) return false;
    wr(d, c.intr_ack, 0x80);
    GeCtx cur;
    cur.cfg0 = rd(d, c.hq_cfg0), cur.en = rd(d, c.intr_mask), cur.r30 = rd(d, kHq11030), cur.r50 = rd(d, kHq4FcEnable);
    const bool from_idle = !g.cur || g.cur == &g.idle;
    if (g.cur) {
        g.cur->cfg0 = cur.cfg0, g.cur->en = cur.en, g.cur->r30 = cur.r30, g.cur->r50 = cur.r50;
        g.cur->saved = true;
    }
    // a context's first switch-in takes the idle context's values (MgrasStart's: the ones just written)
    const GeCtx& hv = in.saved ? in : g.idle.saved ? g.idle : cur;
    wr(d, c.hq_cfg0, cur.cfg0 & ~0x88u);
    bool ok = !from_idle || poll(d, c.dmabusy, 1u << 9, 0, 100000, "DMA bit 9");
    if (ok) {
        wr(d, kHq4FcDisable, 0xffffffef);
        wr(d, c.ctxsw_port, kCtxSave);
        ok = hq_wait(d, kHqBitSave, "GE context save");
    }
    if (ok) {
        wr(d, c.intr_ack, kHqBitSave);
        wr(d, c.hq_cfg1, kHqCfg1Run); // reads back without its upper bits [T]: always IRIX's value
        ok = wait_fifo(d, kCtxWords);
        for (uint32_t i = 0; i < kCtxWords && ok; ++i) fifo_w32(d, 0, w[i]);
        ok = ok && hq_wait(d, kHqBitRestore, "GE context restore");
        if (ok) wr(d, c.intr_ack, kHqBitRestore);
        flow_handover(d, h, g);
    }
    wr(d, c.intr_disable, 0xffffffff);
    wr(d, kFlow40088, 1);
    wr(d, c.intr_status, 0x80);
    rd(d, c.intr_status);
    wr(d, c.intr_ack, 0x70);
    wr(d, c.hq_cfg0, hv.cfg0);
    wr(d, c.intr_mask, hv.en);
    wr(d, kHq4FcEnable, (hv.r50 & ~0x1f8u) | (cur.r50 & 0x1e8u));
    wr(d, kHq11038, 0xffffffff);
    wr(d, kHq11030, hv.r30);
    if (&in == &g.idle && ok) fifo_w32(d, 0, kTokIdle);
    return ok && !d->hung;
}

// Linux impact_ge_switch_flag: the incoming context's slot, flag and record, the switch, the one-shot flag bits
bool switch_to(ImpactDev* d, Ge& g, GeCtx& in, bool start) {
    if (g.cur == &in) return true;
    uint32_t w[kCtxWords] = {};
    w[0] = g.ctx_base + in.slot * g.ctx_size;
    // the idle context's MgrasStart switch-in sends flag 0 [T]
    if (!start && &in != &g.idle && !in.started) in.flag |= kRecFirst;
    w[1] = start ? 0 : in.flag;
    for (uint32_t i = 0; i < kCtxRec; ++i) w[2 + i] = in.rec[i];
    if (!switch_xio(d, g, in, w)) return false;
    // MgrasCtxsw +0x264..0x2b8 [S]
    in.flag &= &in != &g.idle ? ~0xec000000u : ~0x08000000u;
    // MgrasAddTexSpace: texture base slot 0 for a new GL context (3D §5.3 step 1); X takes none [T]
    const bool first_gl = &in == &g.gl && !in.started;
    in.started = true;
    g.cur = &in;
    if (first_gl) {
        const uint32_t t[2] = {kGeTexBase, 0};
        if (!ge_stream(d, t, 2)) return false;
    }
    // the DMA tables are HQ context state: installed again into the incoming context
    for (Table& t : d->tbl) t.entries = 0, t.owner = 0;
    return true;
}

// MgrasPcxSwap +0x1060: the manager's first switch-in sends texmode1 [S, T xgl-rrm]
bool manager_texmode(ImpactDev* d, Ge& g) {
    if (g.texmode) return true;
    const uint32_t s[9] = {kGeRegList, 1, 4, kRawBlock | 16, kRssTexMode1, 0x40000, g.cfg[9], 0, kTokSync};
    g.texmode = ge_stream(d, s, 9);
    return g.texmode;
}

// The X role's values of the record registers, written by it before it switches out: the GL context's record then
// holds what the RSS has ([I]: Linux shadows every RSS write of the X role, the 2D code here sets its registers per
// operation)
bool x_canon(ImpactDev* d, Ge& g) {
    uint32_t* x = g.x_regs;
    for (uint32_t r : kRecWinRegs) x[r] = 0;
    for (uint32_t r : kRecXRegList) x[r] = 0;
    const uint32_t w1 = d->width - 1, h1 = d->height - 1;
    x[kRssXyWin] = h1 << 16, x[kRssWinMode] = 0x11, x[kRssDrbPointers] = d->drb_draw;
    x[kRssClipX] = w1, x[kRssClipY] = h1; // rectangle 0: the screen (impact_did_clip_words)
    x[kRssConfig] = 0xcac, x[kRssWinSizeX] = w1, x[kRssWinSizeY] = h1;
    x[kRssPp1FillMode] = kLoCopy << 26 | 0x2300 | buf_field(0);
    x[kRssColorMaskLsbsA] = x[kRssColorMaskLsbsB] = 0xffffff;
    x[kRssXfrMaskLo] = x[kRssXfrMaskHi] = 0xffffff;
    Cmds k(d);
    for (uint32_t r : kRecWinRegs) k.rss(r, x[r]);
    for (uint32_t r : kRecXRegList) k.rss(r, x[r]);
    return k.flush();
}

} // namespace

Ge* ge_of(ImpactDev* d) { return d->ge; }

bool ge_stream(ImpactDev* d, const uint32_t* w, uint32_t n) {
    uint64_t pairs[32];
    uint32_t i = 0;
    while (n - i >= 2) {
        uint32_t k = 0;
        for (; k < 32 && n - i >= 2; ++k, i += 2) pairs[k] = cmd(w[i], w[i + 1]);
        if (!fifo_write(d, pairs, k)) return false;
    }
    if (i < n) {
        if (!wait_fifo(d, 1)) return false;
        fifo_w32(d, d->chip->cfifo_tok, w[i]); // an odd tail as a 32-bit store, as Linux impact_fifo.c
    }
    return true;
}

void ge_flush(ImpactDev* d) { wr(d, d->chip->flags, kGeFlushBit); }

void ge_x_reg(ImpactDev* d, uint32_t reg, uint32_t v) {
    if (d->ge && reg < kRssRegs) d->ge->x_regs[reg] = v;
}

GeStart ge_bringup(ImpactDev* d) {
    d->ge = &g_ge;
    Ge& g = g_ge;
    g = Ge{};
    if (!d->num_ge) return ge_log(d, "no GE on the board: 2D only", 0), GeStart::kNone;
    if (!d->chip->xio) return ge_log(d, "GE bring-up of GIO boards not ported: 2D only", 0), GeStart::kNone;
    const GeHost* h = d->ge_host;
    if (!h || !h->link_reset || !h->flow_setup || !h->flow_attach || !h->flow_detach) {
        ge_log(d, "the GE needs HEART interrupt vectors, flow control and the Xbow link reset from the platform: 2D only", 0);
        return GeStart::kNone;
    }
    g.set = set_of(d);
    GeFiles f;
    if (!ge_files_load(d, kSetName[g.set], f)) return ge_log(d, "no IRIX microcode sgi/mgras/{hq3,ge11}<set>: 2D only", g.set), GeStart::kNone;
    if (f.hq.size() != kHq3Bytes || f.ge.size() != kGe11Bytes || f.u.size() < kUcodeUMin)
        return ge_log(d, "unexpected microcode sizes: 2D only", static_cast<uint32_t>(f.ge.size())), GeStart::kNone;
    if (!config(g, f)) return ge_log(d, "no usable GE context configuration in the .u: 2D only", g.ctx_count), GeStart::kNone;
    if (!d->ge_rev) ge_log(d, "GE revision unknown: start operand of the GE11", 0x9b61);

    // From here on the board is reset: a failure leaves no usable board
    if (!initialize(d, *h) || !load_hq(d, f) || !load_ge11(d, f)) return GeStart::kFailed;

    // GFX_START (MgrasStart, 3D §3.3.2 [T])
    const Chip& c = *d->chip;
    h->flow_attach(h->ctx, g.fc_credit);
    wr(d, kHq4Flow40070, (rd(d, kHq4Flow40070) & ~0xf8u) | flow_token(*h));
    wr(d, kHq4Flow40068, 0);
    d->flow_active = true;
    const uint32_t gs[4] = {kGeNumGe, d->num_ge, kGeNumRss, d->num_rss >> 1};
    if (!ge_stream(d, gs, 4)) return GeStart::kFailed;
    wr(d, c.hq_cfg0, ((0x108c | (d->num_ge & 3)) & ~8u) | 0x40000);
    if (!switch_to(d, g, g.idle, true)) return GeStart::kFailed;
    const uint32_t gs2[3] = {kGeNumGe, d->num_ge, kTokSync};
    if (!ge_stream(d, gs2, 3)) return GeStart::kFailed;

    // MgrasInitRasterBackend after the board reset, then 0x000a0704 {0}; 2 GEs: 0xf200 and 0x000a0704 again [T]
    if (!mode_boot_timing(d) || !display_init(d)) return GeStart::kFailed;
    const uint32_t tail[5] = {kGeDmaRun, 0, kTokSync, kGeDmaRun, 0};
    if (!ge_stream(d, tail, d->num_ge == 2 ? 5 : 2)) return GeStart::kFailed;
    g.idle.flag = 0x90000000; // MgrasStart +0x294..0x2b0 [S, T irixemu]
    g.texmode = false;
    g.up = true;
    tex_init(d);
    if (!ge_x_ctx(d) || !pool_table(d, false)) return g.up = false, GeStart::kFailed;
    ge_log(d, "GE microcode set loaded, GE contexts", g.ctx_count);
    return GeStart::kUp;
}

bool ge_x_ctx(ImpactDev* d) {
    Ge* g = d->ge;
    if (!g || !g->up || g->cur == &g->x) return true;
    if (g->cur == &g->gl) {
        // the GL context's window state for its next switch-in
        for (uint32_t i = 0; i < 14; ++i) g->x.rec[i] = g->x_regs[kRecWinRegs[i]];
        g->x.flag |= kRecWindow;
    }
    const bool from_gl = g->cur == &g->gl;
    if (!switch_to(d, *g, g->x, false) || !manager_texmode(d, *g)) return false;
    // the GL context's window and register lists changed the RSS: the X role's values again (MgrasThrowManagerRssShadow)
    if (from_gl && !x_canon(d, *g)) return false;
    g->x_role = true;
    return true;
}

bool ge_gl_ctx(ImpactDev* d) {
    Ge* g = d->ge;
    if (!g || !g->up) return false;
    if (g->cur == &g->gl) return true;
    if (g->cur == &g->x) {
        if (!x_canon(d, *g)) return false;
        for (uint32_t i = 0; i < 22; ++i) g->gl.rec[16 + i] = g->x_regs[kRecXRegList[i]];
        g->gl.flag |= kRecXRegs;
    }
    if (!switch_to(d, *g, g->gl, false)) return false;
    g->x_role = false;
    g->bank = ~0u, g->win_w = g->win_h = 0; // the window comes again after a switch
    return true;
}

// MgrasSetTiming's GE write of the screen height, per GE: 0xfd04 {2}, raw {height - 1, 0}, 0xfb08 {em_screenres, 1},
// 0xfa00 [T xgl-rrm]. IRIX sends it on the X server's mode set, never in the idle context (FIFO stall [T hw]).
bool ge_screenres(ImpactDev* d) {
    Ge* g = d->ge;
    if (!g || !g->up) return true;
    if (!ge_x_ctx(d)) return false;
    const uint32_t s[9] = {0x0000fd04, 2, kRawBlock | 8, d->height - 1, 0, 0x0000fb08, g->cfg[11], 1, 0x0000fa00};
    for (uint32_t i = 0; i < d->num_ge; ++i)
        if (!ge_stream(d, s, 9)) return false;
    return true;
}

} // namespace fb::impact
