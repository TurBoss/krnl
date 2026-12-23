// Host test of the Gen8 to Gen11 3D pipeline packers against dwords worked out from the BDW, SKL and ICL PRM tables
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/intel-gen8/gx_3d.h"
#include <cstdio>

static unsigned errors;
#define CHECK(c) ((c) ? (void)0 : (void)(++errors, printf("%s:%d: %s\n", __FILE__, __LINE__, #c)))

using namespace fb::gen8::gx;

static constexpr uint32_t kFill = 0xdeadbeef;
static uint32_t dw[32];

// Packs into a filled buffer: all kLength dwords written, none behind them
template <class T> static void put(const T& c) {
    for (uint32_t& x : dw) x = kFill;
    c.pack(dw);
    for (uint32_t i = 0; i < T::kLength; ++i) CHECK(dw[i] != kFill);
    CHECK(dw[T::kLength] == kFill);
}

// Header of a default command: type 3, subtype, opcode, sub-opcode and length less the bias
template <class T> static void header(uint32_t sub, uint32_t op, uint32_t subop) {
    put(T{});
    CHECK(dw[0] == (3u << 29 | sub << 27 | op << 24 | subop << 16 | (T::kLength - T::kBias)));
}

template <uint32_t G> static void headers() {
    header<T3DSTATE_VS<G>>(3, 0, 0x10), header<T3DSTATE_HS<G>>(3, 0, 0x1b), header<T3DSTATE_DS<G>>(3, 0, 0x1d);
    header<T3DSTATE_GS<G>>(3, 0, 0x11), header<T3DSTATE_TE<G>>(3, 0, 0x1c), header<T3DSTATE_STREAMOUT<G>>(3, 0, 0x1e);
    header<T3DSTATE_SO_BUFFER<G>>(3, 1, 0x18), header<T3DSTATE_SO_DECL_LIST<G>>(3, 1, 0x17);
    header<T3DSTATE_SF<G>>(3, 0, 0x13), header<T3DSTATE_RASTER<G>>(3, 0, 0x50), header<T3DSTATE_SBE<G>>(3, 0, 0x1f);
    header<T3DSTATE_SBE_SWIZ<G>>(3, 0, 0x51), header<T3DSTATE_WM<G>>(3, 0, 0x14), header<T3DSTATE_PS<G>>(3, 0, 0x20);
    header<T3DSTATE_PS_EXTRA<G>>(3, 0, 0x4f), header<T3DSTATE_PS_BLEND<G>>(3, 0, 0x4d);
    header<T3DSTATE_WM_DEPTH_STENCIL<G>>(3, 0, 0x4e), header<T3DSTATE_WM_HZ_OP<G>>(3, 0, 0x52);
    header<T3DSTATE_DEPTH_BUFFER<G>>(3, 0, 0x05), header<T3DSTATE_HIER_DEPTH_BUFFER<G>>(3, 0, 0x07);
    header<T3DSTATE_STENCIL_BUFFER<G>>(3, 0, 0x06);
    put(T3DSTATE_VERTEX_BUFFERS<G>{}), CHECK(dw[0] == 0x78080003);
    put(T3DSTATE_VERTEX_ELEMENTS<G>{}), CHECK(dw[0] == 0x78090001);
}

template <uint32_t G> static void vs() {
    T3DSTATE_VS<G> x;
    x.KernelStartPointer = 0x12340, x.SamplerCount = 1, x.BindingTableEntryCount = 5;
    x.ScratchSpaceBasePointer = 0x100000400ull, x.PerThreadScratchSpace = 3;
    x.DispatchGRFStartRegisterForURBData = 6, x.VertexURBEntryReadLength = 2;
    x.MaximumNumberofThreads = 111, x.StatisticsEnable = x.SIMD8DispatchEnable = x.Enable = true;
    x.SIMD8SingleInstanceDispatchEnable = true, x.UserClipDistanceClipTestEnableBitmask = 0x0f;
    put(x);
    CHECK(dw[0] == 0x78100007 && dw[1] == 0x12340 && dw[2] == 0);
    CHECK(dw[3] == 0x08140000 && dw[4] == 0x403);
    CHECK(dw[5] == (G >= 110 ? 0u : 1u)); // ICL: 32-bit scratch pointer
    CHECK(dw[6] == 0x00601000 && dw[8] == 0xf00);
    CHECK(dw[7] == (G >= 110 ? 0x1bc00605u : 0x37800405u));
}

template <uint32_t G> static void hs() {
    T3DSTATE_HS<G> x;
    x.Enable = true, x.MaximumNumberofThreads = 15, x.InstanceCount = 3, x.KernelStartPointer = 0x40000;
    x.DispatchGRFStartRegisterForURBData = 25, x.DispatchGRFStartRegisterForURBData5 = 1;
    x.DispatchMode = x.DISPATCH_MODE_8_PATCH, x.IncludePrimitiveID = x.IncludeVertexHandles = true;
    x.VertexURBEntryReadLength = 3, x.VertexURBEntryReadOffset = 1;
    put(x);
    CHECK(dw[0] == 0x781b0007 && dw[2] == 0x80000f03 && dw[3] == 0x40000 && dw[4] == 0);
    CHECK(dw[7] == (G >= 110 ? 0x11cc1811u : G >= 90 ? 0x01cc1811u : 0x01c81810u));
}

template <uint32_t G> static void ds() {
    T3DSTATE_DS<G> x;
    x.Enable = x.ComputeWCoordinateEnable = x.AccessesUAV = true, x.MaximumNumberofThreads = 600;
    x.DispatchMode = x.DISPATCH_MODE_SIMD8_SINGLE_OR_DUAL_PATCH, x.SIMD8DispatchEnable = x.SingleDomainPointDispatch = true;
    x.DUALPATCHKernelStartPointer = 0x80;
    put(x);
    CHECK(dw[0] == (G >= 90 ? 0x781d0009u : 0x781d0007u));
    CHECK(dw[3] == (G >= 90 ? 0x4000u : 0x80004000u));
    CHECK(dw[7] == (G >= 110 ? 0x4b000015u : G >= 90 ? 0x0b000015u : 0x0b00000du)); // 9-bit thread count before ICL
    if constexpr (G >= 90) CHECK(dw[9] == 0x80 && dw[10] == 0);
}

template <uint32_t G> static void gs() {
    T3DSTATE_GS<G> x;
    x.MaximumNumberofThreads = 80, x.Enable = x.StatisticsEnable = true, x.DispatchMode = x.DISPATCH_MODE_SIMD8;
    x.ControlDataHeaderSize = 2, x.InstanceControl = 1, x.ReorderMode = x.TRAILING;
    x.ControlDataFormat = x.SID, x.StaticOutput = true, x.StaticOutputVertexCount = 4;
    x.OutputVertexSize = 3, x.OutputTopology = 5, x.VertexURBEntryReadLength = 2, x.IncludeVertexHandles = true;
    x.DispatchGRFStartRegisterForURBData = 2, x.DispatchGRFStartRegisterForURBData54 = 1;
    put(x);
    CHECK(dw[0] == 0x78110008);
    CHECK(dw[6] == (G >= 110 ? 0x218a1402u : 0x018a1402u));
    CHECK(dw[7] == (G >= 90 ? 0x00209c05u : 0x50209c05u)); // BDW: thread count in DW7
    CHECK(dw[8] == (G >= 90 ? 0xc0040050u : 0xc0040000u));
}

static void te_so() {
    T3DSTATE_TE<90> t;
    t.TEEnable = true, t.TEDomain = t.TRI, t.Partitioning = t.ODD_FRACTIONAL, t.OutputTopology = t.OUTPUT_TRI_CCW;
    t.MaximumTessellationFactorOdd = 63.0f, t.MaximumTessellationFactorNotOdd = 64.0f;
    put(t);
    CHECK(dw[1] == 0x1311 && dw[2] == 0x427c0000 && dw[3] == 0x42800000);

    T3DSTATE_STREAMOUT<80> so;
    so.SOFunctionEnable = so.RenderingDisable = so.SOStatisticsEnable = true, so.ReorderMode = so.TRAILING;
    so.Stream0VertexReadLength = so.Stream1VertexReadLength = so.Stream2VertexReadLength = so.Stream3VertexReadLength = 3;
    so.Stream3VertexReadOffset = true, so.Buffer0SurfacePitch = 16, so.Buffer1SurfacePitch = 32;
    put(so);
    CHECK(dw[1] == 0xc6000000 && dw[2] == 0x23030303 && dw[3] == 0x00200010 && dw[4] == 0);

    T3DSTATE_SO_DECL_LIST<90> l;
    l.DWordLength = 1 + 2 * 2;
    l.StreamtoBufferSelects0 = 1, l.StreamtoBufferSelects1 = 2, l.StreamtoBufferSelects2 = 4, l.StreamtoBufferSelects3 = 8;
    l.NumEntries0 = 2, l.NumEntries1 = 1, l.NumEntries3 = 3;
    put(l);
    CHECK(dw[0] == 0x79170005 && dw[1] == 0x8421 && dw[2] == 0x03000102);
    SO_DECL_ENTRY<90> e;
    e.Stream0Decl.OutputBufferSlot = 2, e.Stream0Decl.HoleFlag = true, e.Stream0Decl.RegisterIndex = 5, e.Stream0Decl.ComponentMask = 0xf;
    e.Stream3Decl.RegisterIndex = 1, e.Stream3Decl.ComponentMask = 3;
    put(e);
    CHECK(dw[0] == 0x285f && dw[1] == 0x00130000);
}

template <uint32_t G> static void so_buffer() {
    T3DSTATE_SO_BUFFER<G> x;
    x.SOBufferEnable = x.StreamOffsetWriteEnable = true, x.SOBufferIndex = 2, x.MOCS = 3;
    x.SurfaceBaseAddress = 0x1abcd12345678ull, x.SurfaceSize = 0xff, x.StreamOffset = 0xffffffff;
    x.StreamOutputBufferOffsetAddress = 0x1000;
    put(x);
    CHECK(dw[0] == 0x79180006 && dw[1] == 0xc0e00000 && dw[2] == 0x12345678);
    CHECK(dw[3] == (G >= 110 ? 0x1abcdu : 0xabcdu)); // 48-bit address before ICL
    CHECK(dw[4] == 0xff && dw[5] == 0x1000 && dw[6] == 0 && dw[7] == 0xffffffff);
}

template <uint32_t G> static void sf() {
    T3DSTATE_SF<G> x;
    x.LineWidth = G >= 90 ? 1000.0f : 2.5f, x.StatisticsEnable = x.ViewportTransformEnable = true;
    x.LineEndCapAntialiasingRegionWidth = x._10pixels, x.LastPixelEnable = true;
    x.TriangleStripListProvokingVertexSelect = 2, x.LineStripListProvokingVertexSelect = 1, x.TriangleFanProvokingVertexSelect = 1;
    x.AALineDistanceMode = x.AALINEDISTANCE_TRUE, x.PointWidthSource = x.State, x.PointWidth = 3.125f;
    put(x);
    CHECK(dw[0] == 0x78130002 && dw[3] == 0xca004819);
    if constexpr (G >= 90) CHECK(dw[1] == 0x1f400402 && dw[2] == 0x10000); // U11.7 in DW1
    else CHECK(dw[1] == 0x402 && dw[2] == 0x05010000);                     // U3.7 in DW2
}

template <uint32_t G> static void raster() {
    T3DSTATE_RASTER<G> x;
    x.CullMode = x.CULLMODE_BACK, x.FrontWinding = x.CounterClockwise;
    x.FrontFaceFillMode = x.FILL_MODE_WIREFRAME, x.BackFaceFillMode = x.FILL_MODE_POINT;
    x.GlobalDepthOffsetEnableSolid = x.ScissorRectangleEnable = true;
    x.ViewportZClipTestEnable = x.ViewportZNearClipTestEnable = x.ViewportZFarClipTestEnable = true;
    x.GlobalDepthOffsetConstant = 2.0f, x.GlobalDepthOffsetScale = -1.5f, x.GlobalDepthOffsetClamp = 0.25f;
    put(x);
    CHECK(dw[0] == 0x78500003);
    CHECK(dw[1] == (G >= 90 ? 0x04230233u : 0x00230233u));
    CHECK(dw[2] == 0x40000000 && dw[3] == 0xbfc00000 && dw[4] == 0x3e800000);
}

template <uint32_t G> static void sbe() {
    T3DSTATE_SBE<G> x;
    x.NumberofSFOutputAttributes = 4, x.AttributeSwizzleEnable = true, x.PointSpriteTextureCoordinateOrigin = x.LOWERLEFT;
    x.VertexURBEntryReadLength = 2, x.VertexURBEntryReadOffset = 1;
    x.ForceVertexURBEntryReadLength = x.ForceVertexURBEntryReadOffset = true;
    x.PrimitiveIDOverrideAttributeSelect = 3, x.PrimitiveIDOverrideComponentX = true;
    x.PointSpriteTextureCoordinateEnable = 5, x.ConstantInterpolationEnable = 0x80000001;
    x.AttributeActiveComponentFormat[0] = x.ACTIVE_COMPONENT_XYZW, x.AttributeActiveComponentFormat[15] = x.ACTIVE_COMPONENT_XYZ;
    x.AttributeActiveComponentFormat[16] = x.ACTIVE_COMPONENT_XY, x.AttributeActiveComponentFormat[31] = x.ACTIVE_COMPONENT_XYZW;
    put(x);
    CHECK(dw[0] == (G >= 90 ? 0x781f0004u : 0x781f0002u));
    CHECK(dw[1] == 0x31311023 && dw[2] == 5 && dw[3] == 0x80000001);
    if constexpr (G >= 90) CHECK(dw[4] == 0x80000003 && dw[5] == 0xc0000001);

    T3DSTATE_SBE_SWIZ<G> w;
    using A = SF_OUTPUT_ATTRIBUTE_DETAIL<G>;
    w.Attribute[0].ComponentOverrideX = w.Attribute[0].ComponentOverrideY = true;
    w.Attribute[0].ComponentOverrideZ = w.Attribute[0].ComponentOverrideW = true;
    w.Attribute[0].ConstantSource = A::CONST_0001_FLOAT;
    w.Attribute[1].SourceAttribute = 7, w.Attribute[1].SwizzleSelect = A::INPUTATTR_FACING;
    w.Attribute[15].SourceAttribute = 31;
    w.AttributeWrapShortestEnables[0] = 0xf, w.AttributeWrapShortestEnables[15] = 3;
    put(w);
    CHECK(dw[0] == 0x78510009 && dw[1] == 0x0047f200 && dw[2] == 0 && dw[8] == 0x001f0000);
    CHECK(dw[9] == 0xf && dw[10] == 0x30000000);
}

static void wm() {
    T3DSTATE_WM<110> x;
    x.StatisticsEnable = true, x.EarlyDepthStencilControl = x.EDSC_PREPS, x.ForceThreadDispatchEnable = x.ForceON;
    x.PositionZWInterpolationMode = x.INTERP_SAMPLE, x.BarycentricInterpolationMode = 0x3f;
    x.LineAntialiasingRegionWidth = x._10pixels, x.LineEndCapAntialiasingRegionWidth = x._40pixels;
    x.PolygonStippleEnable = true, x.PointRasterizationRule = x.RASTRULE_UPPER_RIGHT, x.ForceKillPixelEnable = x.ForceOff;
    put(x);
    CHECK(dw[0] == 0x78140000 && dw[1] == 0x8057fb55);
}

template <uint32_t G> static void ps() {
    T3DSTATE_PS<G> x;
    x.KernelStartPointer0 = 0x1000, x.KernelStartPointer1 = 0x2000, x.KernelStartPointer2 = 0x100000040ull;
    x.VectorMaskEnable = true, x.SamplerCount = 2, x.BindingTableEntryCount = 9, x.RoundingMode = x.RTZ;
    x.SinglePrecisionDenormalMode = x.Retained, x.ScratchSpaceBasePointer = 0x8000, x.PerThreadScratchSpace = 2;
    x.MaximumNumberofThreadsPerPSD = 63, x.PushConstantEnable = x.RenderTargetFastClearEnable = true;
    x._8PixelDispatchEnable = x._16PixelDispatchEnable = x._32PixelDispatchEnable = true;
    x.PositionXYOffsetSelect = x.POSOFFSET_SAMPLE, x.RenderTargetResolveEnable = true, x.RenderTargetResolveType = x.RESOLVE_FULL;
    x.DispatchGRFStartRegisterForConstantSetupData0 = 4, x.DispatchGRFStartRegisterForConstantSetupData1 = 10;
    x.DispatchGRFStartRegisterForConstantSetupData2 = 6;
    put(x);
    CHECK(dw[0] == 0x7820000a && dw[1] == 0x1000 && dw[2] == 0 && dw[3] == 0x5424c000);
    CHECK(dw[4] == 0x8002 && dw[5] == 0);
    CHECK(dw[6] == (G >= 90 ? 0x1f8009dfu : 0x1f80095fu)); // resolve type or enable
    CHECK(dw[7] == 0x00040a06 && dw[8] == 0x2000 && dw[9] == 0 && dw[10] == 0x40 && dw[11] == 1);
}

template <uint32_t G> static void ps_extra() {
    T3DSTATE_PS_EXTRA<G> x;
    x.PixelShaderValid = x.PixelShaderKillsPixel = x.AttributeEnable = x.PixelShaderHasUAV = true;
    x.PixelShaderComputedDepthMode = x.PSCDEPTH_ON, x.PixelShaderUsesInputCoverageMask = true;
    x.InputCoverageMaskState = x.ICMS_INNER_CONSERVATIVE, x.PixelShaderPullsBary = true;
    x.PixelShaderIsPerCoarsePixel = x.PixelShaderRequiresSubpixelSampleOffsets = true;
    put(x);
    CHECK(dw[0] == 0x784f0000);
    CHECK(dw[1] == (G >= 110 ? 0x1404011eu : G >= 90 ? 0x9400010eu : 0x94000106u));

    T3DSTATE_PS_BLEND<G> b;
    b.AlphaToCoverageEnable = b.HasWriteableRT = b.ColorBufferBlendEnable = b.IndependentAlphaBlendEnable = true;
    b.SourceAlphaBlendFactor = 0x13, b.DestinationAlphaBlendFactor = 0x11, b.SourceBlendFactor = 0x02, b.DestinationBlendFactor = 0x12;
    put(b);
    CHECK(dw[0] == 0x784d0000 && dw[1] == 0xf388a480);
}

template <uint32_t G> static void depth_stencil() {
    T3DSTATE_WM_DEPTH_STENCIL<G> x;
    x.StencilFailOp = 1, x.StencilPassDepthFailOp = 2, x.StencilPassDepthPassOp = 3, x.BackfaceStencilTestFunction = 4;
    x.BackfaceStencilFailOp = 5, x.BackfaceStencilPassDepthFailOp = 6, x.BackfaceStencilPassDepthPassOp = 7;
    x.StencilTestFunction = 1, x.DepthTestFunction = 2;
    x.DoubleSidedStencilEnable = x.StencilTestEnable = x.StencilBufferWriteEnable = x.DepthTestEnable = x.DepthBufferWriteEnable = true;
    x.StencilTestMask = 0xff, x.StencilWriteMask = 0x0f, x.BackfaceStencilTestMask = 0xf0, x.BackfaceStencilWriteMask = 0x01;
    x.StencilReferenceValue = 0x80, x.BackfaceStencilReferenceValue = 0x7f;
    put(x);
    CHECK(dw[0] == (G >= 90 ? 0x784e0002u : 0x784e0001u)); // reference values since SKL
    CHECK(dw[1] == 0x29cbb95f && dw[2] == 0xff0ff001);
    if constexpr (G >= 90) CHECK(dw[3] == 0x807f);

    T3DSTATE_WM_HZ_OP<G> h;
    h.DepthBufferClearEnable = h.FullSurfaceDepthandStencilClear = true, h.StencilClearValue = 0xab, h.NumberofMultisamples = 2;
    h.ClearRectangleYMin = 4, h.ClearRectangleXMin = 8, h.ClearRectangleYMax = 0x100, h.ClearRectangleXMax = 0x200, h.SampleMask = 0xffff;
    put(h);
    CHECK(dw[0] == 0x78520003 && dw[1] == 0x42ab4000 && dw[2] == 0x00040008 && dw[3] == 0x01000200 && dw[4] == 0xffff);
}

template <uint32_t G> static void depth_buffers() {
    T3DSTATE_DEPTH_BUFFER<G> d;
    d.SurfaceType = d.SURFTYPE_2D, d.DepthWriteEnable = d.StencilWriteEnable = d.HierarchicalDepthBufferEnable = true;
    d.SurfaceFormat = d.D16_UNORM, d.SurfacePitch = 0x1ff, d.CornerTexelMode = true, d.SurfaceBaseAddress = 0x123456000ull;
    d.Height = 0x2ff, d.Width = 0x3ff, d.LOD = 2, d.Depth = 5, d.MinimumArrayElement = 3, d.MOCS = 2;
    d.TiledResourceMode = d.TILEYS, d.MipTailStartLOD = 4, d.RenderTargetViewExtent = 5, d.SurfaceQPitch = 0x40;
    put(d);
    CHECK(dw[0] == 0x78050006 && dw[2] == 0x23456000 && dw[3] == 1);
    CHECK(dw[1] == (G >= 110 ? 0x38d401ffu : 0x385401ffu));
    CHECK(dw[4] == 0x0bfc3ff2 && dw[5] == 0x00a00c02 && dw[7] == 0x00a00040);
    CHECK(dw[6] == (G >= 90 ? 0x90000000u : 0u));

    T3DSTATE_HIER_DEPTH_BUFFER<G> h;
    h.MOCS = 2, h.SurfacePitch = 0x7f, h.CornerTexelMode = true, h.SurfaceBaseAddress = 0x40000, h.SurfaceQPitch = 0x80;
    put(h);
    CHECK(dw[0] == 0x78070003 && dw[1] == (G >= 110 ? 0x0440007fu : 0x0400007fu) && dw[2] == 0x40000 && dw[4] == 0x80);

    T3DSTATE_STENCIL_BUFFER<G> s;
    s.StencilBufferEnable = s.CornerTexelMode = true, s.MOCS = 2, s.SurfacePitch = 0x7f;
    put(s);
    CHECK(dw[0] == 0x78060003 && dw[1] == (G >= 110 ? 0x80a0007fu : 0x8080007fu));
}

static void vertex_fetch() {
    T3DSTATE_VERTEX_BUFFERS<80> vbs;
    vbs.DWordLength = VERTEX_BUFFER_STATE<80>::kLength * 2 + 1 - T3DSTATE_VERTEX_BUFFERS<80>::kBias;
    put(vbs);
    CHECK(dw[0] == 0x78080007);
    VERTEX_BUFFER_STATE<80> v;
    v.VertexBufferIndex = 31, v.MOCS = 2, v.AddressModifyEnable = true, v.BufferPitch = 16;
    v.BufferStartingAddress = 0x100001000ull, v.BufferSize = 0x100;
    put(v);
    CHECK(dw[0] == 0x7c024010 && dw[1] == 0x1000 && dw[2] == 1 && dw[3] == 0x100);

    T3DSTATE_VERTEX_ELEMENTS<110> ves;
    ves.DWordLength = VERTEX_ELEMENT_STATE<110>::kLength * 2 + 1 - T3DSTATE_VERTEX_ELEMENTS<110>::kBias;
    put(ves);
    CHECK(dw[0] == 0x78090003);
    using E = VERTEX_ELEMENT_STATE<110>;
    E e;
    e.VertexBufferIndex = 30, e.Valid = e.EdgeFlagEnable = true, e.SourceElementFormat = 323, e.SourceElementOffset = 12;
    e.Component0Control = E::VFCOMP_STORE_SRC, e.Component1Control = E::VFCOMP_STORE_0;
    e.Component2Control = E::VFCOMP_STORE_1_FP, e.Component3Control = E::VFCOMP_STORE_PID;
    put(e);
    CHECK(dw[0] == 0x7b43800c && dw[1] == 0x12370000);
}

template <uint32_t G> static void gen() {
    headers<G>(), vs<G>(), hs<G>(), ds<G>(), gs<G>(), so_buffer<G>(), sf<G>(), raster<G>(), sbe<G>();
    ps<G>(), ps_extra<G>(), depth_stencil<G>(), depth_buffers<G>();
}

int main() {
    gen<80>(), gen<90>(), gen<110>();
    te_so(), wm(), vertex_fetch();
    printf("gx 3d: %s, %u errors\n", errors ? "FAIL" : "ok", errors);
    return errors != 0;
}
