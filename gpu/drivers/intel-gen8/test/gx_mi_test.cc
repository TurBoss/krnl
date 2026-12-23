// Host test of the MI, pointer, allocation and small 3D state packers against the BDW, SKL and ICL PRM layouts
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/intel-gen8/gx_mi.h"
#include <cstdio>

static unsigned errors;
#define CHECK(c) ((c) ? (void)0 : (void)(++errors, printf("%s:%d: %s\n", __FILE__, __LINE__, #c)))

using namespace fb::gen8::gx;

static uint32_t dw[64];
constexpr uint32_t kFill = 0xcdcdcdcd;

// Packs into a filled buffer; pack() must write kLength dwords and not one more.
template <class T> static void put(const T& c) {
    for (uint32_t& x : dw) x = kFill;
    c.pack(dw);
    CHECK(dw[T::kLength] == kFill);
}

template <uint32_t G> static void pipe_control() {
    PIPE_CONTROL<G> p;
    p.CommandStreamerStallEnable = true, p.PostSyncOperation = p.WriteImmediateData, p.DestinationAddressType = p.DAT_GGTT;
    p.FlushLLC = p.TileCacheFlushEnable = true;
    p.Address = 0xffff123456789abfull, p.ImmediateData = 0x1122334455667788ull;
    put(p);
    CHECK(dw[0] == 0x7a000004);
    CHECK(dw[1] == (G >= 110 ? 0x15104000u : G >= 90 ? 0x05104000u : 0x01104000u));
    CHECK(dw[2] == 0x56789abc && dw[3] == (G >= 110 ? 0xffff1234u : 0x1234u));
    CHECK(dw[4] == 0x55667788 && dw[5] == 0x11223344);
}

template <uint32_t G> static void state_base_address() {
    STATE_BASE_ADDRESS<G> s;
    s.SurfaceStateBaseAddress = 0x123456789ull, s.SurfaceStateMOCS = 2, s.SurfaceStateBaseAddressModifyEnable = true;
    s.StatelessDataPortAccessMOCS = 3;
    s.GeneralStateBufferSize = 0xfffff, s.GeneralStateBufferSizeModifyEnable = true;
    s.InstructionBufferSize = 1, s.InstructionBuffersizeModifyEnable = true;
    s.BindlessSurfaceStateSize = 5, s.BindlessSamplerStateBaseAddress = 0x7000, s.BindlessSamplerStateMOCS = 1;
    s.BindlessSamplerStateBaseAddressModifyEnable = true, s.BindlessSamplerStateBufferSize = 6;
    put(s);
    CHECK(STATE_BASE_ADDRESS<G>::kLength == (G >= 110 ? 22u : G >= 90 ? 19u : 16u));
    CHECK(dw[0] == 0x61010000 + STATE_BASE_ADDRESS<G>::kLength - 2);
    CHECK(dw[3] == 0x30000 && dw[4] == 0x23456021 && dw[5] == 1);
    CHECK(dw[12] == 0xfffff001 && dw[15] == 0x1001);
    if constexpr (G >= 90) CHECK(dw[18] == 0x5000);
    if constexpr (G >= 110) CHECK(dw[19] == 0x7011 && dw[20] == 0 && dw[21] == 0x6000);
}

template <uint32_t G> static void pipeline_select() {
    PIPELINE_SELECT<G> s;
    s.PipelineSelection = s.GPGPU, s.MaskBits = 0x13, s.MediaSamplerDOPClockGateEnable = s.RenderSliceCommonPowerGateEnable = true;
    put(s);
    CHECK(dw[0] == (G >= 110 ? 0x69041316u : G >= 90 ? 0x69041312u : 0x69040002u));
}

template <uint32_t G> static void mi_registers() {
    MI_LOAD_REGISTER_IMM<G> l;
    l.AddCSMMIOStartOffset = true, l.ByteWriteDisables = 0xf, l.RegisterOffset = 0x2603, l.DataDWord = 0xdeadbeef;
    put(l);
    CHECK(dw[0] == (G >= 110 ? 0x11080f01u : 0x11000f01u) && dw[1] == 0x2600 && dw[2] == 0xdeadbeef);

    MI_LOAD_REGISTER_MEM<G> m;
    m.UseGlobalGTT = true, m.RegisterAddress = 0x2400, m.MemoryAddress = 0x100001004ull;
    put(m);
    CHECK(dw[0] == 0x14c00002 && dw[1] == 0x2400 && dw[2] == 0x1004 && dw[3] == 1);

    MI_LOAD_REGISTER_REG<G> r;
    r.AddCSMMIOStartOffsetDestination = r.AddCSMMIOStartOffsetSource = true;
    r.SourceRegisterAddress = 0x2600, r.DestinationRegisterAddress = 0x2400;
    put(r);
    CHECK(dw[0] == (G >= 110 ? 0x150c0001u : 0x15000001u) && dw[1] == 0x2600 && dw[2] == 0x2400);

    MI_STORE_REGISTER_MEM<G> s;
    s.UseGlobalGTT = s.PredicateEnable = s.AddCSMMIOStartOffset = true, s.RegisterAddress = 0x2338, s.MemoryAddress = 0x8;
    put(s);
    CHECK(dw[0] == (G >= 110 ? 0x12680002u : 0x12600002u) && dw[1] == 0x2338 && dw[2] == 8 && dw[3] == 0);
}

template <uint32_t G> static void mi_memory() {
    MI_STORE_DATA_IMM<G> d;
    d.DWordLength = 3, d.StoreQword = d.CoreModeEnable = true, d.Address = 0xffff800000001000ull, d.DataDWord0 = 42;
    put(d);
    CHECK(dw[0] == 0x10200003 && dw[1] == 0x1001 && dw[2] == (G >= 110 ? 0xffff8000u : 0x8000u) && dw[3] == 42);

    MI_COPY_MEM_MEM<G> c;
    c.UseGlobalGTTSource = true, c.DestinationMemoryAddress = 0xff0000000004ull, c.SourceMemoryAddress = 0xb;
    put(c);
    CHECK(dw[0] == 0x17400003 && dw[1] == 4 && dw[2] == 0xff00 && dw[3] == 8 && dw[4] == 0);
}

template <uint32_t G> static void mi_math() {
    using ALU = MI_MATH_ALU_INSTRUCTION<G>;
    MI_MATH<G> m;
    m.DWordLength = 3;
    put(m);
    CHECK(dw[0] == 0x0d000003);
    ALU i;
    i.ALUOpcode = ALU::MI_ALU_LOAD, i.Operand1 = ALU::MI_ALU_SRCA, i.Operand2 = ALU::MI_ALU_REG0;
    put(i);
    CHECK(dw[0] == 0x08008000);
    i.ALUOpcode = ALU::MI_ALU_STOREINV, i.Operand1 = ALU::MI_ALU_REG15, i.Operand2 = ALU::MI_ALU_ACCU;
    put(i);
    CHECK(dw[0] == 0x58003c31);
    MI_PREDICATE<G> p;
    p.LoadOperation = p.LOAD_LOAD, p.CombineOperation = p.COMBINE_XOR, p.CompareOperation = p.COMPARE_SRCS_EQUAL;
    put(p);
    CHECK(dw[0] == 0x0600009a);
}

template <uint32_t G> static void primitive() {
    T3DPRIMITIVE<G> p;
    p.DWordLength = 8, p.POSHEnable = p.ExtendedParametersPresent = p.IndirectParameterEnable = p.PredicateEnable = true;
    p.VertexAccessType = p.RANDOM, p.PrimitiveTopologyType = 4, p.VertexCountPerInstance = 3, p.InstanceCount = 2;
    p.BaseVertexLocation = -1;
    put(p);
    CHECK(dw[0] == (G >= 110 ? 0x7b001d08u : 0x7b000508u));
    CHECK(dw[1] == 0x104 && dw[2] == 3 && dw[3] == 0 && dw[4] == 2 && dw[5] == 0 && dw[6] == 0xffffffff);
}

template <uint32_t G> static void pointers() {
    T3DSTATE_BINDING_TABLE_POINTERS_PS<G> bt;
    bt.PointertoPSBindingTable = 0x12345;
    put(bt);
    CHECK(dw[0] == 0x782a0000 && dw[1] == 0x2340);
    T3DSTATE_BINDING_TABLE_POINTERS_HS<G> bh;
    put(bh);
    CHECK(dw[0] == 0x78270000);
    T3DSTATE_SAMPLER_STATE_POINTERS_PS<G> sp;
    sp.PointertoPSSamplerState = 0x1234567f;
    put(sp);
    CHECK(dw[0] == 0x782f0000 && dw[1] == 0x12345660);
    T3DSTATE_SAMPLER_STATE_POINTERS_DS<G> sd;
    put(sd);
    CHECK(dw[0] == 0x782d0000);
    T3DSTATE_VIEWPORT_STATE_POINTERS_CC<G> cc;
    cc.CCViewportPointer = 0x1020;
    put(cc);
    CHECK(dw[0] == 0x78230000 && dw[1] == 0x1020);
    T3DSTATE_VIEWPORT_STATE_POINTERS_SF_CLIP<G> sf;
    sf.SFClipViewportPointer = 0x1260;
    put(sf);
    CHECK(dw[0] == 0x78210000 && dw[1] == 0x1240);
    T3DSTATE_SCISSOR_STATE_POINTERS<G> sc;
    sc.ScissorRectPointer = 0x2020;
    put(sc);
    CHECK(dw[0] == 0x780f0000 && dw[1] == 0x2020);
    T3DSTATE_BLEND_STATE_POINTERS<G> bp;
    bp.BlendStatePointer = 0x1000, bp.BlendStatePointerValid = true;
    put(bp);
    CHECK(dw[0] == 0x78240000 && dw[1] == 0x1001);
    T3DSTATE_CC_STATE_POINTERS<G> cp;
    cp.ColorCalcStatePointer = 0x1040, cp.ColorCalcStatePointerValid = true;
    put(cp);
    CHECK(dw[0] == 0x780e0000 && dw[1] == 0x1041);
}

template <uint32_t G> static void allocation() {
    T3DSTATE_PUSH_CONSTANT_ALLOC_PS<G> a;
    a.ConstantBufferOffset = 24, a.ConstantBufferSize = 8;
    put(a);
    CHECK(dw[0] == 0x79160000 && dw[1] == 0x180008);
    put(T3DSTATE_PUSH_CONSTANT_ALLOC_HS<G>{});
    CHECK(dw[0] == 0x79130000 && dw[1] == 0);
    T3DSTATE_URB_GS<G> u;
    u.GSURBStartingAddress = 5, u.GSURBEntryAllocationSize = 3, u.GSNumberofURBEntries = 64;
    put(u);
    CHECK(dw[0] == 0x78330000 && dw[1] == 0x0a030040);
    put(T3DSTATE_URB_VS<G>{});
    CHECK(dw[0] == 0x78300000);
    T3DSTATE_CONSTANT_PS<G> c;
    c.MOCS = 2, c.ConstantBody.ReadLength[0] = 1, c.ConstantBody.ReadLength[3] = 4;
    c.ConstantBody.Buffer[0] = 0x3f, c.ConstantBody.Buffer[3] = 0x100000040ull;
    put(c);
    CHECK(dw[0] == 0x78170209 && dw[1] == 1 && dw[2] == 0x40000 && dw[3] == 0x20 && dw[4] == 0);
    CHECK(dw[5] == 0 && dw[9] == 0x40 && dw[10] == 1);
    put(T3DSTATE_CONSTANT_HS<G>{});
    CHECK(dw[0] == 0x78190009);
    put(T3DSTATE_CONSTANT_DS<G>{});
    CHECK(dw[0] == 0x781a0009);
}

template <uint32_t G> static void small_3d() {
    T3DSTATE_DRAWING_RECTANGLE<G> r;
    r.CoreModeSelect = r.Core0Enabled, r.ClippedDrawingRectangleXMax = 639, r.ClippedDrawingRectangleYMax = 479;
    r.DrawingRectangleOriginX = -1, r.DrawingRectangleOriginY = 2;
    put(r);
    CHECK(dw[0] == 0x79004002 && dw[1] == 0 && dw[2] == 0x01df027f && dw[3] == 0x0002ffff);
    T3DSTATE_POLY_STIPPLE_OFFSET<G> o;
    o.PolygonStippleXOffset = 3, o.PolygonStippleYOffset = 5;
    put(o);
    CHECK(dw[0] == 0x79060000 && dw[1] == 0x305);
    T3DSTATE_POLY_STIPPLE_PATTERN<G> pp;
    pp.PatternRow[31] = 0xaaaa5555;
    put(pp);
    CHECK(dw[0] == 0x7907001f && dw[1] == 0 && dw[32] == 0xaaaa5555);
    T3DSTATE_LINE_STIPPLE<G> ls;
    ls.LineStipplePattern = 0xf0f0, ls.LineStippleRepeatCount = 3, ls.LineStippleInverseRepeatCount = 1.0f / 3.0f;
    ls.ModifyEnableCurrentRepeatCounterCurrentStippleIndex = true, ls.CurrentRepeatCounter = 2, ls.CurrentStippleIndex = 1;
    put(ls);
    CHECK(dw[0] == 0x79080001 && dw[1] == (0x80000000u | 2u << 21 | 1u << 16 | 0xf0f0) && dw[2] == 0x2aaa8003);
    ls.LineStippleInverseRepeatCount = 1.0f;
    put(ls);
    CHECK(dw[2] == 0x80000003);
    T3DSTATE_AA_LINE_PARAMETERS<G> aa;
    aa.AACoverageSlope = 0.5f, aa.AAPointCoverageBias = 1.0f, aa.AACoverageEndCapBias = 0.25f;
    put(aa);
    CHECK(dw[0] == 0x790a0001 && dw[1] == 0xff000080 && dw[2] == 0x00400000);
    T3DSTATE_SAMPLE_MASK<G> sm;
    sm.SampleMask = 0x1ffff;
    put(sm);
    CHECK(dw[0] == 0x78180000 && dw[1] == 0xffff);
    T3DSTATE_SAMPLE_PATTERN<G> sp;
    sp._1xSample0XOffset = sp._1xSample0YOffset = 0.5f, sp._2xSample1XOffset = 0.125f;
    sp._8xSample0XOffset = 0.25f, sp._8xSample0YOffset = 0.75f, sp._8xSample7XOffset = 0.0625f, sp._4xSample2YOffset = 0.5f;
    sp._16xSample15XOffset = 0.9375f, sp._16xSample0YOffset = 1.0f;
    put(sp);
    CHECK(dw[0] == 0x791c0007);
    CHECK(dw[1] == (G >= 90 ? 0xfu : 0u) && dw[4] == (G >= 90 ? 0xf0000000u : 0u));
    CHECK(dw[5] == 0x10000000 && dw[6] == 0x4c && dw[7] == 0x80000 && dw[8] == 0x00882000);
    T3DSTATE_MULTISAMPLE<G> ms;
    ms.PixelPositionOffsetEnable = true, ms.PixelLocation = ms.UL_CORNER, ms.NumberofMultisamples = 3;
    put(ms);
    CHECK(dw[0] == 0x780d0000 && dw[1] == 0x36);
    T3DSTATE_CLEAR_PARAMS<G> cl;
    cl.DepthClearValue = 1.0f, cl.DepthClearValueValid = true;
    put(cl);
    CHECK(dw[0] == 0x78040001 && dw[1] == 0x3f800000 && dw[2] == 1);
    T3DSTATE_WM_CHROMAKEY<G> ck;
    ck.ChromaKeyKillEnable = true;
    put(ck);
    CHECK(dw[0] == 0x784c0000 && dw[1] == 0x80000000);
}

template <uint32_t G> static void vertex_fetch() {
    T3DSTATE_VF_STATISTICS<G> st;
    st.StatisticsEnable = true;
    put(st);
    CHECK(dw[0] == 0x680b0001);
    T3DSTATE_INDEX_BUFFER<G> ib;
    ib.IndexFormat = ib.INDEX_DWORD, ib.MOCS = 2, ib.BufferStartingAddress = 0x100002000ull, ib.BufferSize = 0x300;
    put(ib);
    CHECK(dw[0] == 0x780a0003 && dw[1] == 0x202 && dw[2] == 0x2000 && dw[3] == 1 && dw[4] == 0x300);
    T3DSTATE_VF<G> vf;
    vf.VertexIDOffsetEnable = vf.SequentialDrawCutIndexEnable = vf.ComponentPackingEnable = vf.IndexedDrawCutIndexEnable = true;
    vf.CutIndex = 0xffff;
    put(vf);
    CHECK(dw[0] == (G >= 110 ? 0x780c0f00u : G >= 90 ? 0x780c0700u : 0x780c0100u) && dw[1] == 0xffff);
    T3DSTATE_VF_TOPOLOGY<G> t;
    t.PrimitiveTopologyType = 4;
    put(t);
    CHECK(dw[0] == 0x784b0000 && dw[1] == 4);
    T3DSTATE_VF_INSTANCING<G> vi;
    vi.InstancingEnable = true, vi.VertexElementIndex = 5, vi.InstanceDataStepRate = 2;
    put(vi);
    CHECK(dw[0] == 0x78490001 && dw[1] == 0x105 && dw[2] == 2);
    T3DSTATE_VF_SGVS<G> sg;
    sg.VertexIDEnable = true, sg.VertexIDComponentNumber = sg.COMP_2, sg.VertexIDElementOffset = 3;
    sg.InstanceIDEnable = true, sg.InstanceIDComponentNumber = sg.COMP_3, sg.InstanceIDElementOffset = 3;
    put(sg);
    CHECK(dw[0] == 0x784a0000 && dw[1] == 0xe003c003);
}

template <uint32_t G> static void gen() {
    pipe_control<G>(), state_base_address<G>(), pipeline_select<G>(), mi_registers<G>(), mi_memory<G>(), mi_math<G>();
    primitive<G>(), pointers<G>(), allocation<G>(), small_3d<G>(), vertex_fetch<G>();
}

int main() {
    gen<80>(), gen<90>(), gen<110>();
    printf("gx mi: %s, %u errors\n", errors ? "FAIL" : "ok", errors);
    return errors != 0;
}
