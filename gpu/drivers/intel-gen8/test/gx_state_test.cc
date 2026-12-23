// Host test of the Gen8 to Gen11 state structure and media command packers against dwords worked out from the PRM tables
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/intel-gen8/gx_state.h"
#include <cstdio>

static unsigned errors;
#define CHECK(c) ((c) ? (void)0 : (void)(++errors, printf("%s:%d: %s\n", __FILE__, __LINE__, #c)))

using namespace fb::gen8::gx;

template <uint32_t G> static void surface(uint32_t* dw) {
    using R = RENDER_SURFACE_STATE<G>;
    R r;
    r.SurfaceType = R::SURFTYPE_2D, r.SurfaceFormat = 199, r.ASTCEnable = true; // R8G8B8A8_UNORM, ASTC only to see the bit
    r.SurfaceVerticalAlignment = R::VALIGN_4, r.SurfaceHorizontalAlignment = R::HALIGN_4, r.TileMode = R::YMAJOR;
    r.MOCS = 4, r.SurfaceQPitch = 64 >> 2, r.Width = 255, r.Height = 127, r.SurfacePitch = 1023;
    r.MIPCountLOD = 7, r.SurfaceMinLOD = 1, r.MipTailStartLOD = 15;
    r.ShaderChannelSelectRed = R::SCS_RED, r.ShaderChannelSelectGreen = R::SCS_GREEN;
    r.ShaderChannelSelectBlue = R::SCS_BLUE, r.ShaderChannelSelectAlpha = R::SCS_ALPHA, r.ResourceMinLOD = 0.5f;
    r.SurfaceBaseAddress = 0x123456000ull, r.EnableUnormPathInColorPipe = true;
    r.RedClearColor = G == 80 ? R::CC_ONE : 0x3f800000;
    r.pack(dw);
}

template <class S> static void fill_sampler(S& x) {
    x.MinModeFilter = x.MagModeFilter = S::MAPFILTER_LINEAR, x.MipModeFilter = S::MIPFILTER_LINEAR;
    x.LODPreClampMode = S::CLAMP_MODE_OGL, x.TextureLODBias = -1.5f, x.MinLOD = 1.25f, x.MaxLOD = 14.0f;
    x.ShadowFunction = S::PREFILTEROP_LEQUAL, x.BaseMipLevel = 1.0f, x.CoarseLODQualityMode = 3;
    x.TCXAddressControlMode = S::TCM_WRAP, x.TCYAddressControlMode = S::TCM_MIRROR;
    x.TCZAddressControlMode = S::TCM_CLAMP_BORDER, x.MaximumAnisotropy = S::RATIO161;
    x.BorderColorPointer = 0x1240, x.LODClampMagnificationMode = S::MIPFILTER;
    x.ReductionType = S::MINIMUM, x.ReductionTypeEnable = x.SRGBDECODE = true;
}

int main() {
    uint32_t dw[16];

    // RENDER_SURFACE_STATE: common layout and the generation differences
    surface<80>(dw);
    CHECK(dw[0] == 0x231D7000); // ASTC_Enable reserved on BDW
    CHECK(dw[1] == 0x04000010 && dw[2] == 0x007F00FF && dw[3] == 0x3FF && dw[4] == 0);
    CHECK(dw[5] == 0x17); // no Mip Tail Start LOD
    CHECK(dw[7] == (0x09770080u | 1u << 31) && dw[8] == 0x23456000 && dw[9] == 1);
    CHECK(dw[10] == 0 && dw[11] == 0 && dw[12] == 0 && dw[15] == 0);
    surface<90>(dw);
    CHECK(dw[0] == (0x231D7000u | 1u << 27) && dw[1] == 0x04000010 && dw[5] == 0xF17);
    CHECK(dw[7] == 0x09770080 && dw[12] == 0x3f800000);
    surface<110>(dw);
    CHECK(dw[1] == (0x04000010u | 1u << 31) && dw[5] == 0xF17 && dw[12] == 0x3f800000);
    {
        RENDER_SURFACE_STATE<110> r;
        r.AuxiliarySurfaceMode = r.AUX_CCS_E, r.AuxiliarySurfacePitch = 3, r.AuxiliarySurfaceQPitch = 8;
        r.AuxiliarySurfaceBaseAddress = 0x2'0000'3000ull, r.ClearValueAddressEnable = r.ClearColorConversionEnable = true;
        r.ClearColorAddress = 0x1234'5678'9AC0ull, r.QuiltWidth = 1;
        r.pack(dw);
        CHECK(dw[6] == (8u << 16 | 3u << 3 | 5));
        CHECK(dw[10] == (0x3000u | 1u << 10 | 1) && dw[11] == 2);
        CHECK(dw[12] == 0x56789AE0 && dw[13] == 0x1234 && dw[14] == 0);
    }
    {
        RENDER_SURFACE_STATE<90> r; // HiZ depth clear value in DW12
        r.AuxiliarySurfaceMode = r.AUX_HIZ, r.HierarchicalDepthClearValue = 1.0f, r.CubeFaceEnablePositiveZ = true;
        r.CubeFaceEnableNegativeX = r.SamplerL2OutofOrderModeDisable = true, r.XOffset = 3, r.YOffset = 1;
        r.pack(dw);
        CHECK(dw[0] == (1u << 9 | 1u << 5 | 1) && dw[5] == (3u << 25 | 1u << 21) && dw[6] == 3 && dw[12] == 0x3f800000);
    }

    // SAMPLER_STATE: S4.8 / U4.8 LODs, wrap modes, Base Mip Level on BDW and the reduction since SKL
    {
        SAMPLER_STATE<80> b;
        SAMPLER_STATE<90> s;
        SAMPLER_STATE<110> i;
        fill_sampler(b), fill_sampler(s), fill_sampler(i);
        b.pack(dw);
        CHECK(dw[0] == (0x10327D00u | 2u << 22) && dw[1] == 0x140E0008 && dw[2] == 0x1241 && dw[3] == 0x38000C);
        s.pack(dw);
        CHECK(dw[0] == (0x10327D00u | 3u << 22) && dw[1] == 0x140E0008 && dw[2] == 0x1241 && dw[3] == 0xB8020C);
        i.pack(dw);
        CHECK(dw[2] == (0x1241u | 1u << 1) && dw[3] == 0xB8020C);
    }
    {
        SAMPLER_BORDER_COLOR_STATE<90> c;
        c.BorderColorFloatRed = 1.0f, c.BorderColorFloatAlpha = -2.0f;
        c.pack(dw);
        CHECK(dw[0] == 0x3f800000 && dw[1] == 0 && dw[3] == 0xC0000000);
        SAMPLER_BORDER_COLOR_STATE<80> d;
        d.BorderColor8bitRed = 0x11, d.BorderColor8bitGreen = 0x22, d.BorderColor8bitBlue = 0x33, d.BorderColor8bitAlpha = 0x44;
        d.pack(dw);
        CHECK(dw[0] == 0x44332211);
    }

    // BLEND_STATE and BLEND_STATE_ENTRY
    {
        BLEND_STATE<90> h;
        h.AlphaToCoverageEnable = h.IndependentAlphaBlendEnable = true, h.AlphaTestFunction = 5, h.YDitherOffset = 2;
        h.pack(dw);
        CHECK(dw[0] == (1u << 31 | 1u << 30 | 5u << 24 | 2u << 19));
        BLEND_STATE_ENTRY<90> e;
        e.ColorBufferBlendEnable = true, e.SourceBlendFactor = 0x03, e.DestinationBlendFactor = 0x13;
        e.SourceAlphaBlendFactor = 0x01, e.DestinationAlphaBlendFactor = 0x11, e.AlphaBlendFunction = e.BLENDFUNCTION_MAX;
        e.WriteDisableAlpha = e.PreBlendColorClampEnable = e.PostBlendColorClampEnable = e.LogicOpEnable = true;
        e.ColorClampRange = e.COLORCLAMP_RTFORMAT, e.LogicOpFunction = 0xC;
        e.pack(dw);
        CHECK(dw[0] == 0x8E603188 && dw[1] == 0xE000000B);
    }

    // COLOR_CALC_STATE: stencil references on BDW only
    {
        COLOR_CALC_STATE<80> b;
        COLOR_CALC_STATE<90> s;
        b.StencilReferenceValue = s.StencilReferenceValue = 0x12, b.BackfaceStencilReferenceValue = s.BackfaceStencilReferenceValue = 0x34;
        b.BlendConstantColorRed = s.BlendConstantColorRed = 1.0f, b.AlphaReferenceValueAsUNORM8 = 0x180;
        b.pack(dw);
        CHECK(dw[0] == 0x12340000 && dw[1] == 0x80 && dw[2] == 0x3f800000);
        s.pack(dw);
        CHECK(dw[0] == 0 && dw[2] == 0x3f800000);
    }

    // viewports and scissor
    {
        SF_CLIP_VIEWPORT<110> v;
        v.ViewportMatrixElementm00 = 320.0f, v.ViewportMatrixElementm31 = -0.5f, v.XMinClipGuardband = -2.0f;
        v.YMaxViewPort = 479.0f;
        v.pack(dw);
        CHECK(dw[0] == 0x43A00000 && dw[4] == 0xBF000000 && dw[6] == 0 && dw[7] == 0 && dw[8] == 0xC0000000 &&
              dw[15] == 0x43EF8000);
        CC_VIEWPORT<80> c;
        c.MaximumDepth = 1.0f;
        c.pack(dw);
        CHECK(dw[0] == 0 && dw[1] == 0x3f800000);
        SCISSOR_RECT<90> sc;
        sc.ScissorRectangleYMin = 10, sc.ScissorRectangleXMin = 20, sc.ScissorRectangleYMax = 30, sc.ScissorRectangleXMax = 40;
        sc.pack(dw);
        CHECK(dw[0] == 0x000A0014 && dw[1] == 0x001E0028);
        BINDING_TABLE_STATE<80> bt;
        bt.SurfaceStatePointer = 0x12345;
        bt.pack(dw);
        CHECK(dw[0] == 0x12340);
    }

    // INTERFACE_DESCRIPTOR_DATA per generation
    {
        auto idd = [&](auto x) {
            x.KernelStartPointer = 0x1'0000'1040ull, x.SamplerStatePointer = 0x3e0, x.SamplerCount = 1;
            x.BindingTablePointer = 0x7fe0, x.BindingTableEntryCount = 5, x.ConstantURBEntryReadLength = 2;
            x.BarrierEnable = x.GlobalBarrierEnable = x.ThreadPreemptionDisable = true, x.SharedLocalMemorySize = 4;
            x.NumberofThreadsinGPGPUThreadGroup = 16, x.CrossThreadConstantDataReadLength = 3;
            x.pack(dw);
            return dw[0] == 0x1040 && dw[1] == 1 && dw[3] == 0x3E4 && dw[4] == 0x7FE5 && dw[5] == 0x20000 && dw[7] == 3;
        };
        CHECK(idd(INTERFACE_DESCRIPTOR_DATA<80>{}) && dw[2] == 0 && dw[6] == 0x240010);
        CHECK(idd(INTERFACE_DESCRIPTOR_DATA<90>{}) && dw[2] == 0 && dw[6] == (0x240010u | 1u << 15));
        CHECK(idd(INTERFACE_DESCRIPTOR_DATA<110>{}) && dw[2] == 1u << 20 && dw[6] == 0x240010);
    }

    // MEDIA_VFE_STATE per generation
    {
        auto vfe = [&](auto x) {
            x.ScratchSpaceBasePointer = 0x2'0000'0400ull, x.PerThreadScratchSpace = 3, x.MaximumNumberofThreads = 447;
            x.NumberofURBEntries = 2, x.URBEntryAllocationSize = 2, x.CURBEAllocationSize = 4;
            x.ResetGatewayTimer = x.BypassGatewayControl = x.ScoreboardEnable = true, x.ScoreboardMask = 3;
            x.ScoreboardDeltaX[0] = -1, x.ScoreboardDeltaY[1] = -1, x.ScoreboardDeltaX[5] = 1;
            x.MaximumNumberofDualSubslices = 3, x.DispatchLoadBalance = x.COLOR_LSB;
            x.pack(dw);
            return dw[0] == 0x70000007 && dw[1] == 0x403 && dw[2] == 2 && dw[5] == 0x00020004;
        };
        CHECK(vfe(MEDIA_VFE_STATE<80>{}) && dw[3] == 0x01BF02C0 && dw[4] == 0 && dw[6] == 0x80000003 && dw[7] == 0xF00F &&
              dw[8] == 0x100);
        CHECK(vfe(MEDIA_VFE_STATE<90>{}) && dw[3] == 0x01BF0280 && dw[6] == 0x80000003 && dw[7] == 0xF00F && dw[8] == 0x100);
        CHECK(vfe(MEDIA_VFE_STATE<110>{}) && dw[3] == 0x01BF0204 && dw[4] == 3 && dw[6] == 0 && dw[7] == 0 && dw[8] == 0);
    }

    // media loads, flush and the walker
    {
        MEDIA_CURBE_LOAD<90> c;
        c.CURBETotalDataLength = 0x40, c.CURBEDataStartAddress = 0x1000;
        c.pack(dw);
        CHECK(dw[0] == 0x70010002 && dw[1] == 0 && dw[2] == 0x40 && dw[3] == 0x1000);
        MEDIA_INTERFACE_DESCRIPTOR_LOAD<110> l;
        l.InterfaceDescriptorTotalLength = INTERFACE_DESCRIPTOR_DATA<110>::kLength * 4, l.InterfaceDescriptorDataStartAddress = 0x2040;
        l.pack(dw);
        CHECK(dw[0] == 0x70020002 && dw[2] == 32 && dw[3] == 0x2040);
        MEDIA_STATE_FLUSH<90> f;
        MEDIA_STATE_FLUSH<110> g;
        f.WatermarkRequired = g.WatermarkRequired = true, f.InterfaceDescriptorOffset = g.InterfaceDescriptorOffset = 1;
        f.pack(dw);
        CHECK(dw[0] == 0x70040000 && dw[1] == 0x41);
        g.pack(dw);
        CHECK(dw[1] == 1);
        GPGPU_WALKER<80> w;
        GPGPU_WALKER<90> x;
        w.PredicateEnable = x.PredicateEnable = true, w.IndirectDataStartAddress = x.IndirectDataStartAddress = 0x1234;
        w.SIMDSize = x.SIMDSize = x.SIMD16, w.ThreadWidthCounterMaximum = x.ThreadWidthCounterMaximum = 3;
        w.ThreadGroupIDZDimension = x.ThreadGroupIDZDimension = 7, w.BottomExecutionMask = x.BottomExecutionMask = ~0u;
        w.pack(dw);
        CHECK(dw[0] == 0x7105010D && dw[3] == 0x1234 && dw[4] == (1u << 30 | 3) && dw[12] == 7 && dw[14] == ~0u);
        x.pack(dw);
        CHECK(dw[0] == 0x7105010D && dw[3] == 0x1200);
    }
    printf("gx state: %s, %u errors\n", errors ? "FAIL" : "ok", errors);
    return errors != 0;
}
