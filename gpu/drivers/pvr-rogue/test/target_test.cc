// Host checks for PowerVR Rogue target geometry and PBE state encodings
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/pvr-rogue/target.h"
#include <cassert>
#include <cstdio>

int main() {
    using namespace pvr::rogue;

    // Captured 16x16 fixture values match the vendor blobs.
    {
        const auto m = mtile_info(16, 16);
        assert(m.num_tiles_x == 1 && m.num_tiles_y == 1);
        assert(m.mtile_x1 == 2 && m.mtile_y1 == 2);
        assert(m.mtile_stride == 4);
        assert(m.te_screen == 0x00001001u);
        assert(m.te_mtile1 == 0x00080000u && m.te_mtile2 == 0x00080000u);
        assert(m.tpc_size == 0x80u);
        assert(m.rgn_header_size == 16u);
        assert(m.isp_mtile_size == 0x00020002u);
        assert(screen_pixel_max(16, 16) == 0x000f000fu);
        assert(pbe_word0(16, kPbeChan2, kPbeChan1, kPbeChan0, kPbeZero) ==
               0x0200001ca0a00000ULL);
        assert(pbe_word1(16, 16) == 0x0000000f0000000fULL);
        assert(pbe_state_word0(0x200000000ULL) == 0x80000000u);
        assert(pbe_state_word1(0x200000000ULL) == 0x00082000u);
        const auto t = ppp_terminate(16, 16);
        assert(t.word0 == 0 && t.word1 == 0);
        // Captured target memory order is B,G,R,alpha-zero.
        assert(pbe_word0_bgra8(16) == 0x0200001c60a00000ULL);
        assert(pbe_word0_rgba8(16) == 0x0200001c68800000ULL);
    }

    // Additional sizes derived from Mesa pvr_job_render.c formulas.
    {
        const auto m = mtile_info(64, 64);
        assert(m.mtile_x1 == 2 && m.mtile_y1 == 2);
        assert(m.te_screen == 0x00003003u);
        assert(m.tpc_size == 0x80u && m.rgn_header_size == 16u);
        assert(pbe_word0_bgra8(64) == 0x0200007c60a00000ULL);
        assert(pbe_word1(64, 64) == 0x0000003f0000003fULL);
        assert(ppp_terminate(64, 64).word0 == ((1u << 18u) | 1u));
    }
    {
        const auto m = mtile_info(129, 128);
        assert(m.mtile_x1 == 4 && m.mtile_y1 == 2);
        assert(m.mtile_stride == 8);
        assert(m.te_screen == 0x00007009u);
        assert(m.te_mtile1 == 0x00100000u && m.te_mtile2 == 0x00080000u);
        assert(m.tpc_size == 0x200u && m.rgn_header_size == 32u);
        assert(m.isp_mtile_size == 0x00040002u);
    }
    {
        const auto m = mtile_info(256, 256);
        assert(m.mtile_x1 == 4 && m.mtile_y1 == 4);
        assert(m.mtile_stride == 16 && m.te_screen == 0x0000f00fu);
        assert(m.tpc_size == 0x200u && m.rgn_header_size == 64u);
        assert(m.isp_mtile_size == 0x00040004u);
    }
    {
        const auto m = mtile_info(1024, 1024);
        assert(m.mtile_x1 == 16 && m.mtile_y1 == 16);
        assert(m.mtile_stride == 256 && m.te_screen == 0x0003f03fu);
        assert(m.tpc_size == 0x2000u && m.rgn_header_size == 1024u);
        assert(m.isp_mtile_size == 0x00100010u);
    }
    {
        const auto t = ppp_terminate(256, 256);
        assert(t.word0 == ((7u << 18u) | 7u));
        assert(t.word1 == 0u);
        const auto t2 = ppp_terminate(1280, 1024);
        assert(t2.word0 == ((39u << 18u) | 31u));
        assert(t2.word1 == 0u);
    }

    // Hardware scissor and region clip encodings.
    {
        assert(scissor_word0(660, 780) == ((660u << 16u) | 780u));
        assert(scissor_word1(220, 340) == ((220u << 16u) | 340u));
        assert(region_clip0(0, 1280) == 0x8000004fu);
        assert(region_clip1(0, 1024) == 0x0000003fu);
        assert(region_clip0(660, 120) == (0x80000000u | (41u << 16u) | 48u));
        assert(region_clip1(220, 120) == ((13u << 16u) | 21u));
    }

    // Depth/stencil register encodings and packed Z24S8 clear.
    {
        assert(kIspbStencilOff == 0x0e000000u);
        assert(ispb_word(7, 0, 0, 0, 0, 0) == kIspbStencilOff);
        // EQUAL compare, KEEP fail/zfail, REPLACE on zpass, full masks.
        assert(ispb_word(2, 0, 0, 2, 0xff, 0xff) == 0x0402ffffu);
        assert(ispb_word(0, 5, 6, 3, 0x0f, 0xf0) ==
               ((0u << 25u) | (5u << 22u) | (6u << 19u) | (3u << 16u) |
                (0x0fu << 8u) | 0xf0u));

        // ISPA: depth test off is ALWAYS/nowrite, ref goes into bits 0..7.
        assert(ispa_word(5, false, true, 0x3c) == 0x002e003cu);
        assert(ispa_word(1, true, true, 0x5a) == 0x0002005au);
        assert(ispa_word(1, true, false, 0) == ((1u << 17u) | (1u << 21u)));
        assert(ispa_word(7, true, true, 0xa5) == ((7u << 17u) | 0xa5u));

        // ZLSCTL for 64x64 Z24S8: packed stencil load/store bits 14/18.
        assert(zls_word(4, 4, 1, true) == 0x1a8cc01eu);
        assert(zls_word(4, 4, 1, false) == 0x1a88801eu);
        assert(zls_word(1, 1, 2, false) == 0x05088006u);

        // Packed Z24S8 clear preserves the opposite aspect.
        assert(z24s8_clear_word(0x5a123456u, true, 0xabcdefu, 0x33u, 0) == 0x5aabcdefu);
        assert(z24s8_clear_word(0x5a123456u, false, 0xabcdefu, 0x33u, 0xff) == 0x33123456u);
        assert(z24s8_clear_word(0x5a123456u, true, 0xabcdefu, 0x33u, 0xff) == 0x33abcdefu);
        assert(z24s8_clear_word(0x5a123456u, false, 0xabcdefu, 0x33u, 0x0f) == 0x53123456u);
        assert(z24s8_clear_word(0x5a123456u, true, 0xffabcdefu, 0x33u, 0) == 0x5aabcdefu);
    }

    // Texture descriptors (TEXSTATE image/sampler words) and PPP offsets.
    {
        // 16x16 RGBA8 / BGRA8 linear image words.
        assert(tex_image_word0(16, 16, kTexFmtU8U8U8U8, kTexSwizSrc0, kTexSwizSrc1,
                               kTexSwizSrc2, kTexSwizSrc3) == 0x000f003c60000a64ULL);
        assert(tex_image_word0(16, 16, kTexFmtU8U8U8U8, kTexSwizSrc2, kTexSwizSrc1,
                               kTexSwizSrc0, kTexSwizSrc3) == 0x000f003c60008864ULL);
        // 8x8 dimensions carry width-1/height-1 and an 8-pixel stride.
        assert(tex_image_word0(8, 8, kTexFmtU8U8U8U8, kTexSwizSrc0, kTexSwizSrc1,
                               kTexSwizSrc2, kTexSwizSrc3) == 0x0007001c60000a64ULL);
        assert(tex_image_word1(16, 0x100080000ULL, true) == 0x180040020000000fULL);
        assert(tex_image_word1(8, 0x200000000ULL, true) == 0x1800800000000007ULL);
        // 16-bit packed formats: R5G6B5 (no alpha), A4R4G4B4 and A1R5G5B5
        // (alpha MSB in word1), with stride in pixels.
        assert(tex_image_word0(16, 16, kTexFmtR5G6B5, kTexSwizSrc2, kTexSwizSrc1,
                               kTexSwizSrc0, kTexSwizOne) == 0x000f003c28008884ULL);
        assert(tex_image_word0(16, 16, kTexFmtA4R4G4B4, kTexSwizSrc2, kTexSwizSrc1,
                               kTexSwizSrc0, kTexSwizSrc3) == 0x000f003c10008864ULL);
        assert(tex_image_word0(16, 16, kTexFmtA1R5G5B5, kTexSwizSrc2, kTexSwizSrc1,
                               kTexSwizSrc0, kTexSwizSrc3) == 0x000f003c20008864ULL);
        assert(tex_image_word1(16, 0x100080000ULL, false) == 0x100040020000000fULL);
        // Mip chain: present bit 15 and accessible-level count in bits 60..63.
        assert(tex_image_word1(16, 0x100080000ULL, true, 3u, true) == 0x380040020000800fULL);

        // Sampler word 0: zero bias, default point/clamp fields.
        const uint64_t s0 = tex_sampler_word0(kTexSamplerZeroBias, 0, 0,
                                              kTexFilterPoint, kTexFilterPoint, 0,
                                              kTexWrapClampToEdge, kTexWrapClampToEdge);
        assert(s0 == 0x0000240000000fffULL);
        assert((s0 & 0x1fffu) == kTexSamplerZeroBias);
        assert(((s0 >> 13u) & 0x3ffu) == 0u && ((s0 >> 23u) & 0x3ffu) == 0u);
        assert(((s0 >> 36u) & 3u) == kTexFilterPoint &&
               ((s0 >> 38u) & 3u) == kTexFilterPoint);
        assert(((s0 >> 41u) & 7u) == kTexWrapClampToEdge &&
               ((s0 >> 44u) & 7u) == kTexWrapClampToEdge);
        assert((s0 >> 49u) == 0u); // no nncoords/border/compare
        const uint64_t s1 = tex_sampler_word0(kTexSamplerZeroBias, 0, 0,
                                              kTexFilterLinear, kTexFilterLinear, 0,
                                              kTexWrapRepeat, kTexWrapFlip);
        assert(s1 == 0x0000105000000fffULL);
        assert(((s1 >> 36u) & 3u) == kTexFilterLinear &&
               ((s1 >> 38u) & 3u) == kTexFilterLinear);
        assert(((s1 >> 41u) & 7u) == kTexWrapRepeat &&
               ((s1 >> 44u) & 7u) == kTexWrapFlip);
        // Mip clamp and filter fields: minlod bits 13..22, maxlod 23..32,
        // mipfilter bit 40; dadjust is signed 5.8 around 4095.
        const uint64_t s2 = tex_sampler_word0(4095u + 128u, 64u, 192u,
                                              kTexFilterPoint, kTexFilterLinear, 1u,
                                              kTexWrapClampToEdge, kTexWrapClampToEdge);
        assert((s2 & 0x1fffu) == 4223u);
        assert(((s2 >> 13u) & 0x3ffu) == 64u && ((s2 >> 23u) & 0x3ffu) == 192u);
        assert(((s2 >> 40u) & 1u) == 1u);
        assert(((s2 >> 38u) & 3u) == kTexFilterLinear);

        // PPP layout after ISPDBSC and PDS_TEXTUREDATABASE insertion.
        assert(kPppHeaderOff == 0x04u && kPppPdsTexUnicodeBaseOff == 0x24u);
        assert(kPppPdsSizeInfo1Off == 0x28u && kPppPdsSizeInfo2Off == 0x2cu);
        assert(kPppPdsVaryingBaseOff == 0x30u &&
               kPppPdsTextureDataBaseOff == 0x34u);
        assert(kPppRegionClip0Off == 0x38u && kPppRegionClip1Off == 0x3cu);
        assert(kPppOutputSelOff == 0x40u && kPppVarying0Off == 0x44u);
        assert(kPppTerminateHeaderOff == 0x58u && kPppTerminate0Off == 0x5cu &&
               kPppTerminate1Off == 0x60u && kPppBytes == 0x64u);
        assert(kPppMainUpdateWords == 21u);
        assert(kPppHeaderPresIspDbsc == (1u << 5u));
        assert(kPppHeaderPresPdsStatePtr2 == (1u << 8u));
        // Baseline header 0x007e04df plus both pres bits.
        assert((0x007e04dfu | kPppHeaderPresIspDbsc | kPppHeaderPresPdsStatePtr2) ==
               0x007e05ffu);
        assert((1u << kPppSizeInfoTextureStateShift) == 0x00010000u);
        assert((1u << kPppSizeInfo2UscSharedShift) == 0x00800000u);
    }

    // System BO arena GPU address used by the runtime.
    {
        const uint64_t va = 0x0000004000000000ULL;
        assert(pbe_state_word0(va) == 0u);
        assert(pbe_state_word1(va) == 0x00082010u);
        const uint64_t va2 = 0x00000040fff00000ULL;
        const uint64_t rebuilt = (uint64_t{pbe_state_word0(va2)} << 2u) |
                                 (uint64_t{pbe_state_word1(va2) & 0x3fu} << 34u);
        assert(rebuilt == (va2 & ~uint64_t{3}));
    }

    // Extended Rogue texture formats and sRGB gamma (Mesa csbgen rogue/texstate.xml).
    {
        static_assert(kTexFmtU8 == 0u && kTexFmtU8U8 == 7u && kTexFmtF16 == 11u);
        static_assert(kTexFmtF32 == 18u && kTexFmtF16F16F16F16 == 28u && kTexFmtF32F32F32F32 == 61u);
        const uint64_t srgb = tex_image_word0(64u, 32u, kTexFmtU8U8U8U8,
                                              kTexSwizSrc0, kTexSwizSrc1, kTexSwizSrc2, kTexSwizSrc3,
                                              0u, 0u, kTexGammaSrgb);
        assert(((srgb >> 3u) & 3u) == kTexGammaSrgb);
        assert(((srgb >> 27u) & 0x7fu) == kTexFmtU8U8U8U8);
        const uint64_t f16 = tex_image_word0(16u, 16u, kTexFmtF16F16F16F16,
                                             kTexSwizSrc0, kTexSwizSrc1, kTexSwizSrc2, kTexSwizSrc3);
        assert(((f16 >> 27u) & 0x7fu) == kTexFmtF16F16F16F16);
    }

    // 3D, Cube, and layered texture descriptors; anisotropy; depth bias;
    // occlusion queries; MRT PBE state; stream-out; and RTA terminate layer.
    {
        const uint64_t w0_3d = tex_image_word0_typed(
            kTexType3D, 32u, 16u, kTexFmtU8U8U8U8,
            kTexSwizSrc0, kTexSwizSrc1, kTexSwizSrc2, kTexSwizSrc3);
        assert((w0_3d & 7u) == kTexType3D);
        assert(((w0_3d >> 34u) & 0x3fffu) == 31u);
        assert(((w0_3d >> 48u) & 0x3fffu) == 15u);

        const uint64_t w0_cube = tex_image_word0_typed(
            kTexTypeCube, 64u, 64u, kTexFmtF16F16F16F16,
            kTexSwizSrc0, kTexSwizSrc1, kTexSwizSrc2, kTexSwizSrc3);
        assert((w0_cube & 7u) == kTexTypeCube);

        const uint64_t w1_3d = tex_image_word1_layered(0x200040000ULL, 8u, 4u, 1u, true, true, false);
        assert((w1_3d & 0xfu) == 4u);               // num_mip_levels
        assert(((w1_3d >> 4u) & 0x7ffu) == 7u);     // depth - 1
        assert(((w1_3d >> 15u) & 1u) == 1u);        // mipmaps_present
        assert(((w1_3d >> 16u) & 0x3fffffffffull) == (0x200040000ULL >> 2u));
        assert(((w1_3d >> 59u) & 1u) == 1u);        // alpha_msb
        assert(((w1_3d >> 60u) & 0xfu) == 1u);      // base_level

        // Sampler anisotropy and depth compare fields.
        const uint64_t sa = tex_sampler_word0(
            kTexSamplerZeroBias, 0u, 0u, kTexFilterLinear, kTexFilterLinear, 1u,
            kTexWrapRepeat, kTexWrapRepeat, kTexWrapClampToEdge, 0u, 3u,
            false, false, false, kTexAniso8x);
        assert(((sa >> 33u) & 7u) == kTexAniso8x);
        assert(((sa >> 56u) & 7u) == kTexWrapClampToEdge);
        assert(((sa >> 59u) & 7u) == 3u);

        // MRT PBE state word1: mrt_index bits 16..18, source_pos bits 14..15.
        const uint32_t m1 = pbe_state_word1_mrt(0x4000000000ULL, 2u, 2u, false);
        assert(((m1 >> 16u) & 7u) == 2u);
        assert(((m1 >> 14u) & 3u) == 2u);
        assert((m1 & 0x3fu) == 0x10u);

        // ISP depth-bias table entry, DBSC index, and occlusion query bits.
        const DepthBiasEntry db = depth_bias_entry(1.0f, 2.0f, 0.5f);
        assert(db.units == 0x3f800000u && db.factor == 0x40000000u && db.clamp == 0x3f000000u);
        assert(isp_dbsc_word(3u, 5u) == ((5u << 16u) | 3u));
        assert(isp_ocquery_bits(12u, true) == (kIspCtlVisTest | kIspCtlVisBool | 12u));
        assert(isp_ocquery_bits(7u, false) == (kIspCtlVisTest | 7u));

        // VCE stream-out descriptors.
        assert(stream_out_size_word(4u, 8u, 0u, 0u) == 0x00000804u);
        assert(stream_out_prog_word1(2u, 1u, true) == ((1u << 10u) | (2u << 4u) | 1u));
        assert(stream_out_prog_word2(0x12340u) == 0x12340u);

        // RTA terminate layer in word1 bits 0..10.
        const auto trta = ppp_terminate(64u, 64u, 0u, 0u, 5u);
        assert((trta.word1 & 0x7ffu) == 5u);

        // MSAA ISP_AA mode and PBE downsample bit.
        assert(isp_aa_mode(1u) == 0u && isp_aa_mode(2u) == 1u &&
               isp_aa_mode(4u) == 2u && isp_aa_mode(8u) == 3u);
        const uint64_t pbe_ms = pbe_word0(64u, kPbeChan0, kPbeChan1, kPbeChan2, kPbeChan3, 0u, true);
        assert(((pbe_ms >> 51u) & 1u) == 1u);

        // Compressed texture format IDs (BC1-7, ETC2/EAC, ASTC).
        static_assert(kTexFmtAstc4x4 == 0u && kTexFmtBc1 == 44u && kTexFmtBc7 == 53u);
        static_assert(kTexFmtEtc2Rgb == 68u && kTexFmtEtc2Rgba == 69u && kTexFmtEacRg11S == 74u);

        // Morton twiddle / detwiddle round-trip (rectangular 5x3 and square 8x8).
        uint32_t src_px[15]{};
        for (uint32_t i = 0; i < 15u; ++i) src_px[i] = 0x1000u + i;
        uint8_t tw[8u * 4u * 4u]{};
        uint32_t dst_px[15]{};
        assert(twiddled_2d_size(5u, 3u, 4u) == 8u * 4u * 4u);
        twiddle_2d_copy(tw, reinterpret_cast<const uint8_t*>(src_px), 5u, 3u, 5u * 4u, 4u);
        detwiddle_2d_copy(reinterpret_cast<uint8_t*>(dst_px), tw, 5u, 3u, 5u * 4u, 4u);
        for (uint32_t i = 0; i < 15u; ++i) assert(dst_px[i] == src_px[i]);
    }

    // Colour target layouts: whole pixels, pairs of pixels per row, at most 32768, 4-byte aligned 40-bit addresses;
    // the packmode in STATE_WORD1 bits 7..12
    {
        assert(target_layout_ok(RtFmt::kRgba8, 64, 0x8000u * 4u, 0x10000u));
        assert(!target_layout_ok(RtFmt::kRgba8, 64, 0x8002u * 4u, 0x10000u));
        assert(target_layout_ok(RtFmt::kB5G6R5, 64, 0x8000u * 2u, 0xfffffffffcull));
        assert(!target_layout_ok(RtFmt::kB5G6R5, 64, 130u, 0x10000u));
        assert(!target_layout_ok(RtFmt::kB5G6R5, 64, 129u, 0x10000u));
        assert(!target_layout_ok(RtFmt::kR8, 64, 62u, 0x10000u));
        assert(!target_layout_ok(RtFmt::kR8, 64, 0u, 0x10000u));
        assert(!target_layout_ok(RtFmt::kRgba8, 64, 256u, 0x10002u));
        assert(!target_layout_ok(RtFmt::kRgba8, 64, 256u, 0x10000000000ull));
        assert(pbe_state_word1(0x200000000ULL, kPbePackR5G6B5) == (0x00082000u | 0x14u << 7));
        assert(rt_format(RtFmt::kB5G5R5A1).packmode == kPbePackA1R5G5B5 && rt_format(RtFmt::kR8G8).bpp == 2u);
    }

    // Output formats of the new targets (Mesa pvr_arch_job_common.c:38-79): F16 source with norm for fixed point
    // wider than 8 bits and sRGB, raw F32 with norm clear
    {
        assert(pbe_state_word1(0x200000000ULL, kPbePackA2R10B10G10, false, true) == 0x00002700u);
        assert(pbe_state_word1(0x200000000ULL, kPbePackF16F16F16F16, false, false) == 0x00000500u);
        assert(pbe_state_word1(0x200000000ULL, kPbePackF32, true, false) == 0x00081b00u);
        assert(rt_format(RtFmt::kSrgba8).gamma && rt_format(RtFmt::kSrgba8).src == RtSrc::kF16 && rt_format(RtFmt::kSbgra8).gamma);
        assert(rt_format(RtFmt::kRgb10A2).src == RtSrc::kF16 && rt_format(RtFmt::kRgb10A2).norm && !rt_format(RtFmt::kRgb10A2).logic_ok);
        assert(rt_format(RtFmt::kR32F).src == RtSrc::kF32 && !rt_format(RtFmt::kR32F).norm && rt_format(RtFmt::kR32F).is_float);
        assert(rt_format(RtFmt::kRgba16F).bpp == 8u && rt_format(RtFmt::kR16F).bpp == 2u && rt_format(RtFmt::kRg16F).bpp == 4u);
        assert(rt_out_dwords(rt_format(RtFmt::kRgba16F)) == 2u && rt_out_dwords(rt_format(RtFmt::kRg16F)) == 1u);
        assert(rt_out_dwords(rt_format(RtFmt::kR16F)) == 1u && rt_out_dwords(rt_format(RtFmt::kR32F)) == 1u);
        assert(rt_out_dwords(rt_format(RtFmt::kSrgba8)) == 2u && rt_out_dwords(rt_format(RtFmt::kRgba8)) == 1u);
        // four output registers, first fit, two-register targets on even registers
        uint8_t r[4]{};
        const RtFmt a[] = {RtFmt::kRgba8, RtFmt::kRgba16F, RtFmt::kR8};
        assert(rt_out_regs(a, 3, r) && r[0] == 0u && r[1] == 2u && r[2] == 1u);
        const RtFmt b[] = {RtFmt::kRgba16F, RtFmt::kSrgba8};
        assert(rt_out_regs(b, 2, r) && r[0] == 0u && r[1] == 2u);
        const RtFmt c[] = {RtFmt::kRgba16F, RtFmt::kRgba8, RtFmt::kRgba16F};
        assert(!rt_out_regs(c, 3, r));
        const RtFmt d[] = {RtFmt::kR8, RtFmt::kRg16F, RtFmt::kR32F, RtFmt::kBgra8};
        assert(rt_out_regs(d, 4, r) && r[0] == 0u && r[1] == 1u && r[2] == 2u && r[3] == 3u);
        const RtFmt e[] = {RtFmt::kRgba8, RtFmt::kRgba8, RtFmt::kRgba8, RtFmt::kRgba16F};
        assert(!rt_out_regs(e, 4, r));
        // four pixel output registers per pixel for every target count (vendor capture 0x1ff9)
        assert(usc_pixel_output_ctrl() == 0x00001ff9u);
    }

    std::puts("pvr-rogue target geometry: ok");
    return 0;
}
