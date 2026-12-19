// PowerVR SGX535 3D Frame Builder Implementation
// Ported 1:1 from xpsb_heap.c, xpsb_frame.c, and sgx_context.c of the open-source SGX535 driver.
// Completely bus-, display-, and OS-agnostic (freestanding C++20).
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/pvr-sgx/frame.h"

namespace pvr::sgx {
namespace {

constexpr uint32_t kPdsMulIr0Ds1  = 0x67800070u;
constexpr uint32_t kPdsAndIr1Ds10 = 0xCF820030u;
constexpr uint32_t kPdsAndIr1Ds12 = 0xCF820830u;
constexpr uint32_t kPdsTstzP0     = 0x87600000u;
constexpr uint32_t kPdsBra5       = 0x90000005u;
constexpr uint32_t kPdsBra14      = 0x90000014u;

constexpr uint32_t pds_movsa(uint32_t s1, uint32_t s2, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t dst) {
    return pds_enc(0u, kPdsTypeMovsa, kPdsCcAlways, s1, s2, a, b, c, d, dst);
}
constexpr uint32_t pds_movs_if0(uint32_t s1, uint32_t s2, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t dst) {
    return pds_enc(0u, kPdsTypeMovs, kPdsCcIf0, s1, s2, a, b, c, d, dst);
}

constexpr uint32_t kPdsProgHalt[] = { kPdsHalt };
constexpr uint32_t kPdsProgUse[] = {
    pds_movs(0u, 0u, kPdsS1L, kPdsS1H, kPdsS2L, kPdsS2L, kPdsPortDoutu),
    kPdsHalt
};
constexpr uint32_t kPdsProgTex[] = {
    pds_movs(0u, 0u, kPdsS1L, kPdsS1H, kPdsS2L, kPdsS2L, kPdsPortDoutu),
    pds_movs(1u, 0u, kPdsS2H, kPdsS1L, kPdsS1H, kPdsS1H, kPdsPortDouti),
    pds_movs(1u, 1u, kPdsS1L, kPdsS1H, kPdsS2L, kPdsS2H, kPdsPortDoutt),
    kPdsHalt
};
constexpr uint32_t kPdsProgConst[] = {
    pds_movs(0u, 24u, kPdsS1L, kPdsS1H, kPdsS1L, kPdsS1H, kPdsPortDoutd),
    pds_movs(1u, 1u, kPdsS1L, kPdsS1H, kPdsS2L, kPdsS2L, kPdsPortDoutu),
    kPdsHalt
};
constexpr uint32_t kPdsProgVtx[] = {
    kPdsMulIr0Ds1,
    pds_movsa(0u, 24u, kPdsS1L, kPdsS1H, kPdsS2L, kPdsS2L, kPdsPortDoutd),
    pds_movs_if0(2u, 0u, kPdsS1L, kPdsS1H, kPdsS2H, kPdsS2H, kPdsPortDoutu),
    kPdsHalt
};
constexpr uint32_t kPdsProgClearA[] = {
    kPdsAndIr1Ds10, kPdsTstzP0, kPdsBra5,
    pds_movs(0u, 0u, kPdsS1L, kPdsS1H, kPdsS2H, kPdsS2H, kPdsPortDoutu),
    kPdsHalt
};
constexpr uint32_t kPdsProgClearB[] = {
    kPdsAndIr1Ds12, kPdsTstzP0, kPdsBra14,
    pds_movs(1u, 1u, kPdsS1L, kPdsS1H, kPdsS2L, kPdsS2H, kPdsPortDoutd),
    0x170086E0u, 0xF7800B31u, 0xCF621031u, 0xC762C070u,
    0xF7800B32u, 0xCF641432u, 0xC764C070u, 0xF7811933u,
    0xCF661833u, 0xC766C070u,
    pds_movs(2u, 24u, kPdsS1L, kPdsS1H, kPdsS2L, kPdsS2L, kPdsPortDoutu),
    kPdsHalt
};

inline void copy_u32(uint32_t* dst, const uint32_t* src, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) dst[i] = src[i];
}

inline void zero_u32(uint32_t* dst, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) dst[i] = 0u;
}

inline uint32_t f32_bits(float v) {
    return __builtin_bit_cast(uint32_t, v);
}

inline uint32_t fix124(float v) {
    return static_cast<uint32_t>(static_cast<int32_t>(v * 16.0f) + 0x4000);
}

inline uint32_t pack_xy124(float x, float y) {
    return ((fix124(x) & 0xFFFFu) << 16) | (fix124(y) & 0xFFFFu);
}

inline uint32_t encode_doutu(UseRegs& use, uint32_t usse_off, uint32_t usse_size,
                             uint32_t dm, uint32_t bg_flags) {
    uint32_t reg = 0u, off = 0u;
    if (!use.grab(kUsseBaseVa + usse_off, usse_size, dm, reg, off)) {
        return bg_flags;
    }
    return bg_flags
         | (reg & 0xFu)
         | (((off >> 15) << 4) & 0x000000F0u)
         | (((off >> 4) << 8) & 0x0007FF00u);
}

inline uint32_t usse_state_copy_emit(uint32_t* slot, uint32_t n) {
    if (!slot || !n || n > kUsseStateCopyMax) return 0u;
    uint32_t at = 0u, from = 0u;
    while (from < n) {
        const uint32_t k = (n - from > 16u) ? 16u : (n - from);
        slot[at++] = 0xA0000000u | (from << 21) | (from << 7);
        slot[at++] = 0x28A10001u | ((k - 1u) << 12);
        from += k;
    }
    slot[at++] = 0xA0200000u | (n << 7);
    slot[at++] = 0xFB274000u;
    return at * 4u;
}

inline uint32_t usse_vtx_copy_emit(uint32_t* slot, uint32_t dwords) {
    if (!slot || !dwords || dwords > kUsseVtxCopyMax) return 0u;
    uint32_t at = 0u, from = 0u;
    while (from < dwords) {
        const uint32_t k = (dwords - from > 16u) ? 16u : (dwords - from);
        slot[at++] = 0xA0000000u | (from << 21) | (from << 7);
        slot[at++] = 0x28A10001u | ((k - 1u) << 12);
        from += k;
    }
    slot[at++] = 0xA0200000u;
    slot[at++] = 0xFB275000u;
    return at * 4u;
}

inline void usse_set_clear_color(uint32_t* u, uint32_t clear) {
    uint32_t* w = u + (0x0040u / 4u);
    // Avoid reading from WC usse_buf_: base w1 from kUsseBase[0x0040] is 0xFCA7F181 & ~0x0003F1F0 = 0xFCA40001.
    w[0] = clear & 0x001FFFFFu;
    w[1] = 0xFCA40001u | (((clear >> 21) & 0x1Fu) << 4) | (((clear >> 26) & 0x3Fu) << 12);
}

// Synthesize the base parameter heap (0x00000..0x0037F and 0x043E0..0x0453F) with live GPU VAs.
void synth_base_heap(uint32_t* h, const FrameConfig& cfg, UseRegs& use) {
    // Only zero the two active base heap ranges (avoid zeroing 16 KiB of dead space every frame).
    zero_u32(h, 0x0380u / 4u);
    zero_u32(h + (0x43E0u / 4u), (0x4540u - 0x43E0u) / 4u);

    const uint32_t w = cfg.width;
    const uint32_t hgt = cfg.height;
    const uint32_t sp = cfg.stride_px;
    const uint32_t fmt = cfg.target_fmt;

    // 1. Render target PBE / background / tile descriptors
    h[0x000] = (pbe_packmode(fmt) << 28) | ((sp - 1u) << 15);
    h[0x001] = (cfg.target_va >> 2) << 2;
    h[0x003] = ((hgt - 1u) << 12) | (sp - 1u);

    h[0x008] = encode_doutu(use, 0x020u, 0x08u, kUseDmPixel, 0x00000000u);
    h[0x00A] = kHeapBaseVa;
    h[0x00B] = 0x80000003u;
    h[0x00C] = encode_doutu(use, 0x000u, 0x10u, kUseDmPixel, 0x00200000u);

    h[0x010] = 0x00000008u;
    h[0x012] = 0x00000002u;
    h[0x013] = 0x10000000u;
    h[0x014] = 0x0007F800u; // Max rasterized extent X
    h[0x015] = 0x07F00000u; // Max rasterized extent Y
    h[0x016] = 0x08000000u;

    copy_u32(h + 0x018, kPdsProgClearA, sizeof(kPdsProgClearA) / 4u);
    copy_u32(h + 0x01D, kPdsProgClearB, sizeof(kPdsProgClearB) / 4u);

    // Clear background object PDS + USE (at heap+0x0C0 / +0x100)
    h[0x030] = encode_doutu(use, 0x040u, 0x08u, kUseDmPixel, 0x00000000u);
    h[0x038] = 0x00000020u;
    copy_u32(h + 0x03C, kPdsProgUse, sizeof(kPdsProgUse) / 4u);
    copy_u32(h + 0x040, kPdsProgHalt, sizeof(kPdsProgHalt) / 4u);

    // Load-back background object PDS + USE (at heap+0x120 / +0x160).
    // Load-back copies raw 32-bit pixels (MOV o0, pa0), so 32-bit RGBA targets must
    // use kFmt8888 here to preserve raw byte order without R<->B swizzling.
    h[0x048] = encode_doutu(use, 0x060u, 0x08u, kUseDmPixel, 0x00100000u);
    const uint32_t lb_fmt = (fmt == kFmtBgr8888) ? kFmt8888 : fmt;
    SurfaceDesc rt_s{};
    rt_s.w = w; rt_s.h = hgt; rt_s.stride = sp * 4u; rt_s.format = lb_fmt;
    rt_s.umode = kWrapClamp; rt_s.vmode = kWrapClamp;
    uint32_t lb_w0 = 0x001E0092u, lb_w1 = 0u;
    (void)tex_state_mode(lb_w0, lb_w1, rt_s, kTexCtlXpsb);
    h[0x04A] = lb_w0;
    h[0x04B] = surf_fmt_word(lb_fmt) | ((w - 1u) << 12) | (hgt - 1u);
    h[0x050] = 0x00000020u;
    h[0x051] = 0x0000F800u;
    h[0x052] = cfg.target_va;
    copy_u32(h + 0x054, kPdsProgTex, sizeof(kPdsProgTex) / 4u);
    copy_u32(h + 0x058, kPdsProgHalt, sizeof(kPdsProgHalt) / 4u);
    h[0x059] = 0x00002000u;
    h[0x05A] = (((w + 15u) / 16u) << 16) | ((hgt + 15u) / 16u);

    // Terminate state block at heap+0x180 (referenced by VDM terminator)
    h[0x060] = kHeapBaseVa + 0x164u;
    h[0x061] = dma_ctl(2u, 0u);
    h[0x062] = encode_doutu(use, 0x080u, 0x10u, kUseDmVertex, 0x00200000u);
    copy_u32(h + 0x06C, kPdsProgConst, sizeof(kPdsProgConst) / 4u);

    // 2. Setup Record 0 & Record 1 (required by SGX535 TA before user draws:
    //    Record 0 initializes MTE RGNCLIP=(0,0) + MTECTRL=pre-transformed and seeds Z/S;
    //    Record 1 completes depth/stencil setup. When depth is loaded/preserved, quads are
    //    collapsed to 0x0 so they emit MTE state without touching any depth pixels.)
    auto write_quad = [&](uint32_t dw, float qw, float qh, float qz) {
        static constexpr float kC[4][2] = { {0.0f, 0.0f}, {1.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f} };
        for (uint32_t v = 0; v < 4u; ++v) {
            h[dw + v * 4u + 0u] = f32_bits(kC[v][0] * qw);
            h[dw + v * 4u + 1u] = f32_bits(kC[v][1] * qh);
            h[dw + v * 4u + 2u] = f32_bits(qz);
            h[dw + v * 4u + 3u] = f32_bits(1.0f);
        }
    };
    auto write_quad_idx = [&](uint32_t dw) {
        h[dw + 0u] = 0x00010000u; // {0, 1}
        h[dw + 1u] = 0x00030002u; // {2, 3}
        h[dw + 2u] = 0x00010002u; // {2, 1}
    };

    const bool clear_z = cfg.clear_depth_en;
    const bool clear_s = cfg.clear_stencil_en;
    const float qw = static_cast<float>(w);
    const float qh = static_cast<float>(hgt);
    const float qz = cfg.clear_depth;

    // Record 0 geometry + vertex PDS + primary/secondary PDS + state block + state PDS
    write_quad(0x006Fu, qw, qh, qz);
    write_quad_idx(0x007Fu);
    h[0x088] = kHeapBaseVa + 0x01BCu;
    h[0x089] = dma_ctl(4u, 0u);
    h[0x08C] = encode_doutu(use, 0x0A0u, 0x10u, kUseDmVertex, 0x00200000u);
    h[0x090] = 0x00000010u;
    copy_u32(h + 0x094, kPdsProgVtx, sizeof(kPdsProgVtx) / 4u);
    h[0x098] = kPdsHalt;

    h[0x0A0] = encode_doutu(use, 0x0C0u, 0x08u, kUseDmPixel, 0x00000000u);
    h[0x0A8] = 0x00000020u;
    copy_u32(h + 0x0AC, kPdsProgUse, sizeof(kPdsProgUse) / 4u);
    h[0x0B0] = kPdsHalt;

    h[0x0B1] = 0x000054C5u; // ISP A + ISP C + PDS + RGNCLIP + OutSel + MTECTRL + TexSize
    // Bit 20 = DEPTH_WRITE_DISABLE: write clear_depth when clearing Z, preserve Z when loading/keeping Z.
    // Low byte [7:0] = stencil ref; ISP C writes clear_stencil (zpass=REPLACE, wmask=0xFF) when clear_s.
    h[0x0B2] = (clear_z ? 0x01E00100u : 0x01F00100u) | (clear_s ? static_cast<uint32_t>(cfg.clear_stencil) : 0u);
    h[0x0B3] = clear_s ? 0x0E02FFFFu : 0x0E000000u; // ISP C
    h[0x0B4] = pds_desc_word(kHeapBaseVa + 0x02C0u, 0u);
    h[0x0B5] = 0x00030000u;
    h[0x0B6] = pds_desc_word(kHeapBaseVa + 0x0280u, 12u);
    h[0x0B7] = 0x00000000u; // RGNCLIP 0
    h[0x0B8] = 0x00000000u; // RGNCLIP 1
    h[0x0B9] = 0x04001000u; // OutSel: 4 floats, WPRESENT
    h[0x0BA] = 0x00010000u; // MTECTRL: pre-transformed
    h[0x0BB] = 0x00000000u; // TexSize

    h[0x0C0] = kHeapBaseVa + 0x02C4u;
    h[0x0C1] = dma_ctl(11u, 0u);
    h[0x0C2] = encode_doutu(use, 0x0E0u, 0x10u, kUseDmVertex, 0x00200000u);
    copy_u32(h + 0x0CC, kPdsProgConst, sizeof(kPdsProgConst) / 4u);

    // Record 1 geometry + vertex PDS + state block + state PDS
    write_quad(0x10F9u, qw, qh, qz);
    write_quad(0x1109u, qw, qh, qz);
    write_quad_idx(0x1119u);
    h[0x1120] = kHeapBaseVa + 0x43E4u;
    h[0x1121] = dma_ctl(4u, 0u);
    h[0x1124] = encode_doutu(use, 0x160u, 0x10u, kUseDmVertex, 0x00200000u);
    h[0x1128] = 0x00000010u;
    copy_u32(h + 0x112C, kPdsProgVtx, sizeof(kPdsProgVtx) / 4u);
    h[0x1130] = kPdsHalt;

    h[0x1131] = 0x00000045u; // ISP A + ISP C + PDS
    h[0x1132] = 0x07F00100u;
    h[0x1133] = 0x02000000u;
    h[0x1134] = 0x00000000u;
    h[0x1135] = 0x00000000u;
    h[0x1136] = 0x00000000u;

    h[0x1138] = kHeapBaseVa + 0x44C4u;
    h[0x1139] = dma_ctl(6u, 0u);
    h[0x113A] = encode_doutu(use, 0x180u, 0x10u, kUseDmVertex, 0x00200000u);
    copy_u32(h + 0x1144, kPdsProgConst, sizeof(kPdsProgConst) / 4u);
}

void gen_rastgeom(uint32_t* b, uint32_t w, uint32_t h) {
    zero_u32(b, 0x120u / 4u);
    const float fw = static_cast<float>(w);
    const float fh = static_cast<float>(h);

    struct Rec { uint32_t at, vtx, h1, off0, offc; };
    static constexpr Rec kRecs[2] = {
        { 0x000u, 0x00Bu, 0x00030000u, 0x00100u, 0x000C0u }, // Record 0: clear
        { 0x014u, 0x01Fu, 0x00030001u, 0x00160u, 0x00120u }, // Record 1: loadback
    };

    for (uint32_t r = 0; r < 2u; ++r) {
        uint32_t* p = b + kRecs[r].at;
        p[0] = ((kHeapBaseVa + kRecs[r].off0) >> 4) & 0x00FFFFFFu;
        p[1] = kRecs[r].h1;
        p[2] = 0x0C000000u | (((kHeapBaseVa + kRecs[r].offc) >> 4) & 0x00FFFFFFu);
        b[kRecs[r].vtx - 2u] = 0x00000002u; // TSP size 2 (u,v)
        uint32_t* v = b + kRecs[r].vtx;
        v[0] = pack_xy124(0.0f, 0.0f); v[1] = 0x3F800000u;
        v[2] = pack_xy124(fw,   0.0f); v[3] = 0x3F800000u;
        v[4] = pack_xy124(0.0f, fh);   v[5] = 0x3F800000u;
        if (r == 1u) {
            uint32_t* t = b + kRecs[r].at + 3u;
            t[0] = f32_bits(0.0f); t[1] = f32_bits(0.0f);
            t[2] = f32_bits(1.0f); t[3] = f32_bits(0.0f);
            t[4] = f32_bits(0.0f); t[5] = f32_bits(1.0f);
        }
    }
}

// Build one per-draw 1 KiB slot in `heap_buf` at `slot_off` and emit its 7-dword VDM draw record.
bool build_draw_slot(uint32_t* heap_buf, uint32_t slot_off,
                     const FrameConfig& cfg, const FrameDrawDesc& d,
                     bool force_mte, bool force_isp_b, UseRegs& use, uint32_t* vdm_rec) {
    if (slot_off + kHeapDrawSlotBytes > kHeapBytes) return false;
    uint32_t* slot = heap_buf + (slot_off / 4u);
    zero_u32(slot, kHeapDrawSlotBytes / 4u);

    // Sub-layout within the 1 KiB draw slot (all offsets 16-byte aligned):
    //   +0x000..0x05F : MTE state block (up to 24 dwords)
    //   +0x060..0x09F : State DMA descriptor + DOUTU + copy PDS code (4 dwords)
    //   +0x100..0x1FF : Primary PDS program (data + code)
    //   +0x200..0x27F : Vertex-fetch PDS program (data + code)
    //   +0x280..0x3FF : Secondary PDS program + constant block
    const uint32_t state_off    = slot_off + 0x000u;
    const uint32_t state_pds_off = slot_off + 0x060u;
    const uint32_t pri_pds_off  = slot_off + 0x100u;
    const uint32_t vtx_pds_off  = slot_off + 0x200u;
    const uint32_t sec_pds_off  = slot_off + 0x280u;
    const uint32_t sec_const_off = slot_off + 0x2C0u;

    // 1. Secondary PDS program (if shader uses SA constants, else bare HALT)
    uint32_t sec_dwords = 0u;
    if (d.sa_consts && d.sa_dwords > 0u) {
        if (d.sa_dwords > 80u) return false;
        copy_u32(heap_buf + (sec_const_off / 4u), d.sa_consts, d.sa_dwords);
        if (pds_gen_sec_const(heap_buf + (sec_pds_off / 4u),
                              kHeapBaseVa + sec_const_off, d.sa_dwords, sec_dwords) == 0u) {
            return false;
        }
    } else {
        heap_buf[sec_pds_off / 4u] = kPdsHalt;
        sec_dwords = 0u;
    }

    // 2. Primary PDS program (iterated packed color in pa0 + 0..2 pre-iterated textures in pa1..pa2)
    // Always include at least 1 TAG texture issue (dummy unit 0 when ntex==0) for full SGX535 fillrate!
    const uint32_t ntex_issues = (d.ntex > 0u) ? d.ntex : 1u;
    PdsIssue issues[kMaxFragTexUnits]{};
    const uint32_t flat_corner = (d.raster_word >> 17) & 3u;

    SurfaceDesc dummy_s{};
    dummy_s.w = 32u; dummy_s.h = 32u; dummy_s.stride = 128u; dummy_s.format = kFmt8888;
    uint32_t dummy_w0 = 0u, dummy_w1 = 0u;
    (void)tex_state_mode(dummy_w0, dummy_w1, dummy_s, kTexCtlCapture);

    for (uint32_t t = 0; t < ntex_issues; ++t) {
        issues[t].texissue  = static_cast<uint8_t>(t); // 0-based TC0/TC1 matching Group 14 TexSize
        issues[t].texdim    = (t < d.ntex) ? 2u : 1u;  // TEXPROJ_RHW (1) for perspective-correct UVs, none for dummy
        issues[t].useissue  = (t == 0u) ? static_cast<uint8_t>(kDoutiColour0) : static_cast<uint8_t>(kDoutiNone);
        issues[t].usedim    = (t == 0u) ? 4u : 1u;
        issues[t].unpacked  = (t == 0u && d.color_unpacked_f32) ? 1u : 0u;
        issues[t].flatshade = (t == 0u) ? static_cast<uint8_t>(flat_corner) : 0u;
        if (t < d.ntex) {
            issues[t].ctl  = d.tex[t].ctl;
            issues[t].fmt  = d.tex[t].fmt;
            issues[t].addr = d.tex[t].gpu_va;
        } else {
            issues[t].ctl  = dummy_w0;
            issues[t].fmt  = dummy_w1;
            issues[t].addr = cfg.dummy_tex_va;
        }
    }

    uint32_t frag_use[3]{};
    frag_use[0] = encode_doutu(use, d.frag_usse_off, d.frag_usse_size, kUseDmPixel,
                               kDoutuIterDep | kDoutuTexDep);
    // EURASIA_PDS_DOUTU1_TEMPS [31:27] allocates per-pixel temporary registers (sgx_context.c:7273).
    // Without this, pixels in a SIMD task alias r0 and clobber each other during blend/colormask!
    frag_use[1] = (d.frag_ntemps & 0x1Fu) << 27;
    frag_use[2] = 0x00000020u | ((d.frag_ntemps >> 5) & 0x1Fu);

    uint32_t pri_data[kPdsMaxData]{};
    uint32_t pri_code[kPdsMaxCode]{};
    uint32_t pri_nd = 0u, pri_nc = 0u, pri_coff = 0u;
    if (!pds_gen_primary_issues(ntex_issues, issues, frag_use, pri_data, pri_nd, pri_code, pri_nc, pri_coff, 32u)) {
        return false;
    }
    if (pri_coff + pri_nc * 4u > 0x100u) return false;
    copy_u32(heap_buf + (pri_pds_off / 4u), pri_data, pri_nd);
    copy_u32(heap_buf + ((pri_pds_off + pri_coff) / 4u), pri_code, pri_nc);

    // 3. Build MTE per-draw state block at `state_off`
    // Matches xpsb_heap.c 0x4F41 (15 dwords) when raster_word == 0, adding Group 12
    // (MTECTRL with bit 16 = pre-transformed) only when culling/flatshade is active.
    const bool has_vis = (d.vis_reg >= 0 && d.vis_reg < static_cast<int8_t>(kIspVistestRegs));
    const bool has_b = ((d.isp_ff.a & kIspBpres) != 0u) || has_vis || force_isp_b;
    const bool has_c = (d.isp_ff.a & kIspCpres) != 0u;
    const bool has_2s = (d.isp_ff.a & kIsp2Sided) != 0u;
    const bool has_mte = d.hw_tcl || (d.raster_word != 0u) || force_mte;
    const uint32_t mte_ctrl = d.hw_tcl ? (d.raster_word & ~(1u << 16)) : (d.raster_word | (1u << 16));

    uint32_t mask = (1u << 0)  // ISP A
                  | (1u << 6)  // PDS state ptr (3 dwords)
                  | (1u << 8)  // Viewport (6 floats)
                  | (1u << 9)  // Wrap (1 dword)
                  | (1u << 10) // OutSel (1 dword)
                  | (1u << 11) // WClamp (1 dword)
                  | (1u << 14);// TexSize (1 dword)
    if (has_b) mask |= (1u << 1);
    if (has_c) mask |= (1u << 2);
    if (has_2s) mask |= (1u << 3) | (1u << 4) | (1u << 5);
    if (has_mte) mask |= (1u << 12);

    uint32_t sb[24]{};
    uint32_t sn = 0u;
    sb[sn++] = mask;

    // Group 0..5: ISP A/B/C (and optional back-face A/B/C)
    uint32_t isp_a = d.isp_ff.a;
    if (has_b) isp_a |= kIspBpres;
    if (d.blend_rmw) isp_a |= kIspBlend;
    sb[sn++] = isp_a;
    if (has_b) {
        uint32_t isp_b = (d.isp_ff.a & kIspBpres) ? d.isp_ff.b : kIspBDefault;
        if (has_vis) isp_b = (isp_b & ~kIspBVisRegMask) | kIspBVistest | static_cast<uint32_t>(d.vis_reg);
        sb[sn++] = isp_b;
    }
    if (has_c) sb[sn++] = d.isp_ff.c;
    if (has_2s) {
        uint32_t bf_a = d.blend_rmw ? (d.isp_bf.a | kIspBlend) : d.isp_bf.a;
        uint32_t bf_b = d.isp_bf.b;
        if (has_vis) {
            bf_a |= kIspBpres;
            bf_b = (bf_b & ~kIspBVisRegMask) | kIspBVistest | static_cast<uint32_t>(d.vis_reg);
        }
        sb[sn++] = bf_a;
        sb[sn++] = bf_b;
        sb[sn++] = d.isp_bf.c;
    }

    // Group 6: PDS state pointer triplet (sec, dms_ctl, pri)
    const uint32_t pix_regs = pds_issue_regs(ntex_issues, issues);
    sb[sn++] = pds_desc_word(kHeapBaseVa + sec_pds_off, sec_dwords);
    sb[sn++] = pds_dms_word(0x30030002u, pix_regs, d.frag_ntemps, d.sa_dwords);
    sb[sn++] = pds_desc_word(kHeapBaseVa + pri_pds_off, pri_nd);

    // Group 8: Viewport (centre + scale for HW T&L, identity for pre-transformed path)
    if (d.hw_tcl) {
        sb[sn++] = f32_bits(d.vp_trans[0]);
        sb[sn++] = f32_bits(d.vp_scale[0]);
        sb[sn++] = f32_bits(d.vp_trans[1]);
        sb[sn++] = f32_bits(d.vp_scale[1]);
        sb[sn++] = f32_bits(d.vp_trans[2]);
        sb[sn++] = f32_bits(d.vp_scale[2]);
    } else {
        sb[sn++] = f32_bits(0.0f);
        sb[sn++] = f32_bits(1.0f);
        sb[sn++] = f32_bits(0.0f);
        sb[sn++] = f32_bits(1.0f);
        sb[sn++] = f32_bits(0.0f);
        sb[sn++] = f32_bits(1.0f);
    }

    // Group 9: Wrap
    sb[sn++] = 0u;

    // Group 10: MTE Output Selects (record dwords in [30:24], WPRESENT bit 12, BASECOL bit 11)
    const uint32_t vtx_rec_floats = record_floats(d.vtx_floats);
    if (!vtx_rec_floats || vtx_rec_floats > kUsseVtxCopyMax) return false;
    sb[sn++] = ((vtx_rec_floats & 0x7Fu) << 24) | 0x00001800u;

    // Group 11: WClamp
    sb[sn++] = 0x358637BDu;

    // Group 12: MTE Control (cull / flatshade / pre-transformed)
    if (has_mte) sb[sn++] = mte_ctrl;

    // Group 14: TexSize (3 bits per coordinate set: 5 = UVT 3 floats)
    // We emit 3 floats per texcoord set (u, v, 1.0) matching xpsb_vtx_stride = 8 + 3*ntex.
    uint32_t texsize = 0x00000005u; // 1 set (or 1 dummy set)
    if (d.ntex == 2u) texsize = 0x0000002Du;
    else if (d.ntex == 3u) texsize = 0x0000016Du;
    else if (d.ntex >= 4u) texsize = 0x00000B6Du;
    sb[sn++] = texsize;

    copy_u32(heap_buf + (state_off / 4u), sb, sn);

    // State DMA descriptor + copy PDS program at `state_pds_off`
    uint32_t state_carried = sn;
    uint32_t state_dma = 0u;
    for (uint32_t m = sn; m <= 25u; ++m) {
        state_dma = dma_ctl(m, 0u);
        if (state_dma) { state_carried = m; break; }
    }
    if (!state_dma) return false;
    const uint32_t state_copy_off  = kUsseStateCopyOff + (sn - 1u) * kUsseStateCopySlot;
    const uint32_t state_copy_size = (sn > 16u) ? 24u : 16u;

    uint32_t* spds = heap_buf + (state_pds_off / 4u);
    spds[0]  = kHeapBaseVa + state_off;
    spds[1]  = state_dma;
    spds[2]  = encode_doutu(use, state_copy_off, state_copy_size, kUseDmVertex, 0x00200000u);
    copy_u32(spds + 12u, kPdsProgConst, sizeof(kPdsProgConst) / 4u);

    // 4. Vertex-fetch PDS program at `vtx_pds_off`
    const uint32_t vtx_in_rec = d.hw_tcl ? record_floats(d.vtx_in_floats) : vtx_rec_floats;
    if (!vtx_in_rec || (d.hw_tcl && vtx_in_rec > 32u)) return false;
    const uint32_t vtx_dma = dma_ctl(vtx_in_rec, 0u);
    if (!vtx_dma) return false;

    uint32_t* vpds = heap_buf + (vtx_pds_off / 4u);
    vpds[0]  = kVtxBaseVa + d.vtx_byte_off;
    vpds[1]  = vtx_dma;
    if (d.hw_tcl) {
        if (!d.vtx_usse_off || !d.vtx_usse_size || d.vtx_ntemps > 0x1FFu) return false;
        vpds[4] = encode_doutu(use, d.vtx_usse_off, d.vtx_usse_size, kUseDmVertex, 0x00200000u);
        vpds[5] = (d.vtx_ntemps & 0x1Fu) << 27;
        vpds[9] = (d.vtx_ntemps >> 5) & 0xFu;
    } else {
        const uint32_t vtx_copy_off  = kUsseVtxCopyOff + (vtx_rec_floats - 1u) * kUsseVtxCopySlot;
        const uint32_t vtx_copy_size = ((vtx_rec_floats + 15u) / 16u + 1u) * 8u;
        vpds[4] = encode_doutu(use, vtx_copy_off, vtx_copy_size, kUseDmVertex, 0x00200000u);
    }
    vpds[8]  = vtx_in_rec * 4u; // Input vertex stride in bytes
    copy_u32(vpds + 12u, kPdsProgVtx, sizeof(kPdsProgVtx) / 4u);

    // 5. Emit 7-dword VDM draw record
    const uint32_t state_regs   = (state_carried + 3u) / 4u;
    const uint32_t in_granules  = (vtx_in_rec + 3u) / 4u;
    const uint32_t out_granules = (vtx_rec_floats + 3u) / 4u;
    const uint32_t draw_kind    = 0x3u | (in_granules << 8) | (out_granules << 25);
    const uint32_t idx_word4    = flat_corner ? (((flat_corner - 1u) & 3u) << 25) : 0u;

    vdm_rec[0] = 0x40000000u | (((kHeapBaseVa + state_pds_off) >> 4) & 0x0FFFFFFFu);
    vdm_rec[1] = 0x0C02A200u | (state_regs & 0xFFu);
    vdm_rec[2] = 0x81400000u | ((d.prim_type & 0xFu) << 26) | (d.idx_count & 0x003FFFFFu);
    vdm_rec[3] = kVtxBaseVa + d.idx_byte_off;
    vdm_rec[4] = idx_word4;
    vdm_rec[5] = ((kHeapBaseVa + vtx_pds_off) >> 4) & 0x0FFFFFFFu;
    vdm_rec[6] = draw_kind;
    return true;
}

} // namespace

void frame_init_usse(uint32_t* usse_buf, uint32_t clear_argb) {
    struct Slot { uint32_t off; uint64_t insn[2]; };
    static constexpr Slot kSlots[] = {
        { 0x0000u, { 0xFB20000484208180ULL, 0xFB24004481200080ULL } }, // end-of-tile emitpix2
        { 0x0020u, { 0xF834800000000000ULL, 0ULL } },                  // nop.end
        { 0x0040u, { 0xFCA7F18100000000ULL, 0ULL } },                  // clear color (patched below)
        { 0x0060u, { 0x28851001A0000000ULL, 0ULL } },                  // loadback tex copy
        { 0x0080u, { 0x28A11001A0000000ULL, 0xFB274000A0200100ULL } }, // 2-dword state emit (terminate)
        { 0x00A0u, { 0x28A13001A0000000ULL, 0xFB275000A0200000ULL } }, // 4-dword vtx emit
        { 0x00C0u, { 0xFCA7F1810000FF00ULL, 0ULL } },                  // fallback clear
        { 0x00E0u, { 0x28A1A001A0000000ULL, 0xFB274000A0200580ULL } }, // 11-dword state emit
        { 0x0100u, { 0x81840005A0000080ULL, 0ULL } },                  // default fragment
        { 0x0140u, { 0x28A1A001A0000000ULL, 0xFB275000A0200000ULL } }, // 11-dword vtx emit
        { 0x0160u, { 0x28A13001A0000000ULL, 0xFB275000A0200000ULL } }, // 4-dword vtx emit
        { 0x0180u, { 0x28A15001A0000000ULL, 0xFB274000A0200300ULL } }, // 6-dword state emit
        { 0x01A0u, { 0x28A1E001A0000000ULL, 0xFB274000A0200780ULL } }, // 15-dword state emit
        { 0x2000u, { 0xFB20000484208180ULL, 0xFB24004481200080ULL } },
        { 0x2020u, { 0xF834800000000000ULL, 0ULL } },
        { 0x2040u, { 0x28851001A0000000ULL, 0ULL } },
    };

    zero_u32(usse_buf, kUsseFragPoolOff / 4u);
    for (uint32_t k = 1u; k <= kUsseStateCopyMax; ++k) {
        (void)usse_state_copy_emit(usse_buf + (kUsseStateCopyOff + (k - 1u) * kUsseStateCopySlot) / 4u, k);
    }
    for (uint32_t k = 1u; k <= kUsseVtxCopyMax; ++k) {
        (void)usse_vtx_copy_emit(usse_buf + (kUsseVtxCopyOff + (k - 1u) * kUsseVtxCopySlot) / 4u, k);
    }
    for (const auto& s : kSlots) {
        uint32_t* w = usse_buf + (s.off / 4u);
        w[0] = static_cast<uint32_t>(s.insn[0]);
        w[1] = static_cast<uint32_t>(s.insn[0] >> 32);
        w[2] = static_cast<uint32_t>(s.insn[1]);
        w[3] = static_cast<uint32_t>(s.insn[1] >> 32);
    }
    usse_set_clear_color(usse_buf, clear_argb);
}

uint32_t frame_upload_frag(uint32_t* usse_buf, uint32_t& cursor_off,
                           const uint64_t* insns, uint32_t ninsns, uint32_t& out_size) {
    if (!usse_buf || !insns || ninsns == 0u || !usse_program_has_end(insns, ninsns)) return 0u;
    const uint32_t bytes = ninsns * 8u;
    const uint32_t aligned = (cursor_off + 31u) & ~31u;
    if (aligned + bytes > kUsseFragPoolEnd) return 0u;
    uint32_t* dst = usse_buf + (aligned / 4u);
    for (uint32_t i = 0; i < ninsns; ++i) {
        dst[i * 2u]      = static_cast<uint32_t>(insns[i]);
        dst[i * 2u + 1u] = static_cast<uint32_t>(insns[i] >> 32);
    }
    out_size = bytes;
    cursor_off = aligned + ((bytes + 31u) & ~31u);
    return aligned;
}

uint32_t frame_upload_vert(uint32_t* usse_buf, uint32_t& cursor_off,
                           const uint64_t* insns, uint32_t ninsns, uint32_t& out_size) {
    if (!usse_buf || !insns || ninsns == 0u || !usse_program_has_end(insns, ninsns)) return 0u;
    const uint32_t bytes = ninsns * 8u;
    const uint32_t aligned = (cursor_off + 31u) & ~31u;
    if (aligned < kUsseVtxPoolOff || aligned + bytes > kUsseBytes) return 0u;
    uint32_t* dst = usse_buf + (aligned / 4u);
    for (uint32_t i = 0; i < ninsns; ++i) {
        dst[i * 2u]      = static_cast<uint32_t>(insns[i]);
        dst[i * 2u + 1u] = static_cast<uint32_t>(insns[i] >> 32);
    }
    out_size = bytes;
    cursor_off = aligned + ((bytes + 31u) & ~31u);
    return aligned;
}

bool frame_build(const FrameConfig& cfg,
                 const FrameDrawDesc* draws, uint32_t ndraws,
                 uint32_t* heap_buf, uint32_t* rastgeom_buf,
                 uint32_t* usse_buf, uint32_t* vtx_buf,
                 UseRegs& use_regs, FrameStreams& out_streams) {
    if (!cfg.width || !cfg.height || cfg.width > 2048u || cfg.height > 2048u) return false;
    if (ndraws > kMaxFrameDraws) return false;

    use_regs.reset();
    usse_set_clear_color(usse_buf, cfg.clear_color);

    // 1. Base parameter heap + rastgeom clear/loadback records
    synth_base_heap(heap_buf, cfg, use_regs);
    gen_rastgeom(rastgeom_buf, cfg.width, cfg.height);

    // 2. Setup VDM records 0 & 1 (required by SGX535 TA before user draws)
    //    Matches xpsb_draw_descs[0] and xpsb_draw_descs[1] word-for-word.
    uint32_t* r0 = vtx_buf + 0u;
    r0[0] = 0x40000000u | (((kHeapBaseVa + 0x0300u) >> 4) & 0x0FFFFFFFu);
    r0[1] = 0x0C02A203u;
    r0[2] = 0x81400006u;
    r0[3] = kHeapBaseVa + 0x01FCu;
    r0[4] = 0u;
    r0[5] = ((kHeapBaseVa + 0x0220u) >> 4) & 0x0FFFFFFFu;
    r0[6] = 0x02000103u;

    uint32_t* r1 = vtx_buf + 7u;
    r1[0] = 0x40000000u | (((kHeapBaseVa + 0x44E0u) >> 4) & 0x0FFFFFFFu);
    r1[1] = 0x0C02A202u;
    r1[2] = 0x81400006u;
    r1[3] = kHeapBaseVa + 0x4464u;
    r1[4] = 0u;
    r1[5] = ((kHeapBaseVa + 0x4480u) >> 4) & 0x0FFFFFFFu;
    r1[6] = 0x02000103u;

    // 3. Per-draw heap slots + VDM draw records at vtx_buf[14..]
    // HW doesn't have a default for colormask / vistest (ISP word B), so if any draw emits B, all draws must.
    bool any_isp_b = false;
    for (uint32_t i = 0; i < ndraws; ++i) {
        if ((draws[i].isp_ff.a & kIspBpres) != 0u || draws[i].vis_reg >= 0) { any_isp_b = true; break; }
    }
    bool dirty_mte = false;
    for (uint32_t i = 0; i < ndraws; ++i) {
        const uint32_t slot_off = kHeapDrawBaseOff + i * kHeapDrawSlotBytes;
        if (!build_draw_slot(heap_buf, slot_off, cfg, draws[i], dirty_mte, any_isp_b, use_regs, vtx_buf + (2u + i) * 7u)) {
            return false;
        }
        dirty_mte = draws[i].hw_tcl || (draws[i].raster_word != 0u);
    }

    // 4. VDM terminator record (points to heap+0x180 terminate state block)
    uint32_t* term = vtx_buf + (2u + ndraws) * 7u;
    term[0] = 0x60000000u | (((kHeapBaseVa + 0x180u) >> 4) & 0x0FFFFFFFu);
    term[1] = 0x0C02A201u;
    term[2] = 0xC0000000u;
    term[3] = 0u;

    const uint32_t msaa_axis = (cfg.samples == kMsaa4x) ? 2u : 1u;
    if (cfg.samples != kMsaa1x && cfg.samples != kMsaa4x) return false;
    const uint32_t msaa_pos = (msaa_axis > 1u) ? kMsaaPos4x : kMsaaPos1x;

    // 4. TA register stream (7 pairs = 14 dwords)
    const uint32_t ta_s[kTaStreamDwords] = {
        0x0204u, (msaa_axis > 1u) ? 0xC0000000u : 0x00000000u, // EUR_CR_TE_AA (2x in X, 2x in Y)
        0x0218u, 0x00400000u,
        0x023Cu, 0x00000082u,
        0x0240u, 0x358637BDu,
        0x0244u, 0x358637BDu,
        0x0250u, msaa_pos,                                     // EUR_CR_MTE_MULTISAMPLECTL
        0x0238u, kVtxBaseVa,
    };
    copy_u32(out_streams.ta, ta_s, kTaStreamDwords);

    // 5. TA-Raster register stream (26 pairs = 52 dwords)
    uint32_t tx0 = 0u, ty0 = 0u;
    uint32_t tx1 = ((cfg.width + 15u) >> 4) * msaa_axis - 1u;
    uint32_t ty1 = ((cfg.height + 15u) >> 4) * msaa_axis - 1u;
    if (cfg.scissor_en && cfg.sc_w > 0u && cfg.sc_h > 0u) {
        const uint32_t sx1 = (cfg.sc_x + cfg.sc_w > cfg.width) ? cfg.width : (cfg.sc_x + cfg.sc_w);
        const uint32_t sy1 = (cfg.sc_y + cfg.sc_h > cfg.height) ? cfg.height : (cfg.sc_y + cfg.sc_h);
        if (cfg.sc_x < sx1 && cfg.sc_y < sy1) {
            tx0 = (cfg.sc_x >> 4) * msaa_axis;
            ty0 = (cfg.sc_y >> 4) * msaa_axis;
            tx1 = (((sx1 - 1u) >> 4) + 1u) * msaa_axis - 1u;
            ty1 = (((sy1 - 1u) >> 4) + 1u) * msaa_axis - 1u;
        }
    }
    const uint32_t zls_tiles = ((cfg.width + 15u) >> 4) * msaa_axis - 1u;
    if (tx1 > 0xFFu || ty1 > 0xFFu || zls_tiles > 0xFFu) return false;

    const uint32_t zls_extent = (zls_tiles & 0xFFu) << 8;
    uint32_t zls_ctl = 0x00450000u | zls_extent; // Format: I24ZI8S load & store + STOREMASK (xpsb_frame.c:3451)
    if (cfg.store_depth) zls_ctl |= kZlsZstoreEn | kZlsForceZstore | kZlsSstoreEn;
    if (cfg.load_depth)  zls_ctl |= kZlsZloadEn | kZlsForceZload | kZlsSloadEn;

    const uint32_t bg_off = cfg.clear_color_en ? 0x00u : 0x50u;
    const uint32_t bg_obj = 0x02000000u | (((kRastgeomBaseVa + bg_off) >> 4) & 0x00FFFFFFu);
    uint32_t bg_ctl = cfg.clear_color_en ? 0x00000200u : 0x00000300u;
    if (cfg.load_depth) bg_ctl &= ~0x00000100u; // Mask plane off on depth-load pass (xpsb_frame.c:3731)
    bg_ctl |= static_cast<uint32_t>(cfg.clear_stencil); // EUR_CR_ISP_BGOBJ[7:0] = background stencil
    const uint32_t depth_rel = cfg.depth_va & 0x0FFFFFF0u;
    const uint32_t zls_base = cfg.depth_va & 0xF0000000u;
    const uint32_t pds_end_tile = ((kHeapBaseVa + 0x20u) >> 4) << 4;

    const uint32_t ras_s[kRasterStreamDwords] = {
        0x0400u, 0x00FFFF80u,
        0x0404u, 0x00000000u,
        0x040Cu, (tx0 << 16) | ty0,
        0x0410u, (tx1 << 16) | ty1,
        0x0414u, 0x00000100u,
        0x0418u, 0x00000001u,
        0x041Cu, 0x0DA24260u,
        0x0420u, 0x00000000u,
        0x0424u, 0x0000FBF4u,
        0x042Cu, (msaa_axis > 1u) ? 0x00000001u : 0x00000000u, // EUR_CR_3D_AA_MODE
        0x0480u, zls_ctl,
        0x0CB0u, zls_base,
        0x0484u, depth_rel,
        0x0488u, depth_rel,
        0x048Cu, depth_rel,
        0x0490u, depth_rel,
        0x0494u, 0x000000FFu,
        0x04C4u, bg_obj,
        0x04BCu, bg_ctl,
        0x04B8u, f32_bits(cfg.clear_depth),
        0x04C8u, msaa_pos,                                     // EUR_CR_ISP_MULTISAMPLECTL
        0x04DCu, 0x00000000u,
        0x0800u, 0x00000000u,
        0x0A5Cu, pds_end_tile,
        0x0A60u, 0x00000004u,
        0x0A64u, 0x00004FFFu,
    };
    copy_u32(out_streams.raster, ras_s, kRasterStreamDwords);

    // 6. OOM partial-render stream (3 pairs = 6 dwords, switches bg to loadback)
    const uint32_t oom_bg = 0x02000000u | (((kRastgeomBaseVa + 0x50u) >> 4) & 0x00FFFFFFu);
    const uint32_t oom_s[kOomStreamDwords] = {
        0x04C4u, oom_bg,
        0x04BCu, 0x00000300u,
        0x04B8u, f32_bits(cfg.clear_depth),
    };
    copy_u32(out_streams.oom, oom_s, kOomStreamDwords);

    return true;
}

} // namespace pvr::sgx
