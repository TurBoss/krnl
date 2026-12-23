// Message descriptors of Gfx6 compared with the ones of elk (part of elk_test.cc)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

static void check_msg(const eu::Gen& g, const char* name, const eu::Msg& m, unsigned sfid, uint32_t desc) {
    ++checks;
    const uint64_t a[2] = {m.desc, m.sfid}, b[2] = {desc, sfid};
    if (m.err || m.sfid != sfid || m.desc != desc || m.ex_desc) report(g, name, m.err ? m.err : "message", a, b);
}
static void refused(const eu::Gen& g, const char* name, const eu::Msg& m) {
    ++checks;
    const uint64_t z[2] = {};
    if (!m.err) report(g, name, "accepted", z, z);
}

static void gfx6_messages(const elk_isa_info* isa, const eu::Gen& g) {
    const intel_device_info* d = isa->devinfo;
    const int before = checks;
    const unsigned rc = GFX6_SFID_DATAPORT_RENDER_CACHE;
    struct { eu::Sample op; int hw; } const st[] = {
        {eu::Sample::kSample, GFX5_SAMPLER_MESSAGE_SAMPLE}, {eu::Sample::kCompare, GFX5_SAMPLER_MESSAGE_SAMPLE_COMPARE},
        {eu::Sample::kBias, GFX5_SAMPLER_MESSAGE_SAMPLE_BIAS}, {eu::Sample::kBiasCompare, GFX5_SAMPLER_MESSAGE_SAMPLE_BIAS_COMPARE},
        {eu::Sample::kLod, GFX5_SAMPLER_MESSAGE_SAMPLE_LOD}, {eu::Sample::kLodCompare, GFX5_SAMPLER_MESSAGE_SAMPLE_LOD_COMPARE},
        {eu::Sample::kDerivs, GFX5_SAMPLER_MESSAGE_SAMPLE_DERIVS}, {eu::Sample::kLd, GFX5_SAMPLER_MESSAGE_SAMPLE_LD},
        {eu::Sample::kResinfo, GFX5_SAMPLER_MESSAGE_SAMPLE_RESINFO}, {eu::Sample::kQueryLod, GFX5_SAMPLER_MESSAGE_LOD},
        {eu::Sample::kGather4, GFX7_SAMPLER_MESSAGE_SAMPLE_GATHER4}, {eu::Sample::kSampleInfo, GFX6_SAMPLER_MESSAGE_SAMPLE_SAMPLEINFO},
        {eu::Sample::kDerivCompare, -1}, {eu::Sample::kLd2dms, -1}, {eu::Sample::kLd2dmsW, -1}, {eu::Sample::kLdMcs, -1},
        {eu::Sample::kGather4C, -1}, {eu::Sample::kGather4Po, -1}, {eu::Sample::kGather4PoC, -1}, {eu::Sample::kLz, -1}, {eu::Sample::kLdLz, -1}};
    for (const auto& s : st)
        for (unsigned simd : {8u, 16u})
            for (unsigned k = 0; k < 16; ++k) {
                eu::SamplerMsg m;
                m.op = s.op, m.simd = uint8_t(simd), m.bti = uint8_t(13 * k), m.sampler = uint8_t(k);
                if (s.hw < 0) refused(g, "sampler", eu::sampler(m, g));
                else check_msg(g, "sampler", eu::sampler(m, g), ELK_SFID_SAMPLER, elk_sampler_desc(d, 13 * k, k, s.hw, simd == 8 ? ELK_SAMPLER_SIMD_MODE_SIMD8 : ELK_SAMPLER_SIMD_MODE_SIMD16, 0));
            }
    for (unsigned b : {0u, 37u, 255u}) {
        for (unsigned simd : {8u, 16u}) {
            check_msg(g, "dword scattered write", eu::hdc_dword_scattered(true, b, simd, g), rc, elk_dp_write_desc(d, b, simd == 8 ? ELK_DATAPORT_DWORD_SCATTERED_BLOCK_8DWORDS : ELK_DATAPORT_DWORD_SCATTERED_BLOCK_16DWORDS, GFX6_DATAPORT_WRITE_MESSAGE_DWORD_SCATTERED_WRITE, 0));
            check_msg(g, "dword scattered read", eu::hdc_dword_scattered(false, b, simd, g), rc, elk_dp_read_desc(d, b, simd == 8 ? ELK_DATAPORT_DWORD_SCATTERED_BLOCK_8DWORDS : ELK_DATAPORT_DWORD_SCATTERED_BLOCK_16DWORDS, GFX6_DATAPORT_READ_MESSAGE_DWORD_SCATTERED_READ, 0));
        }
        for (unsigned ow : {2u, 4u, 8u}) {
            const unsigned n = ELK_DATAPORT_OWORD_BLOCK_DWORDS(ow * 4);
            check_msg(g, "oword read", eu::hdc_oword_block(false, b, ow, true, g), rc, elk_dp_read_desc(d, b, n, ELK_DATAPORT_READ_MESSAGE_OWORD_BLOCK_READ, 0));
            check_msg(g, "oword unaligned read", eu::hdc_oword_block(false, b, ow, false, g), rc, elk_dp_read_desc(d, b, n, GFX6_DATAPORT_READ_MESSAGE_OWORD_UNALIGN_BLOCK_READ, 0));
            check_msg(g, "oword write", eu::hdc_oword_block(true, b, ow, true, g), rc, elk_dp_write_desc(d, b, n, GFX6_DATAPORT_WRITE_MESSAGE_OWORD_BLOCK_WRITE, 0));
        }
    }
    for (unsigned rt = 0; rt < 8; ++rt)
        for (unsigned mode = 0; mode < 5; ++mode)
            for (int last = 0; last < 2; ++last) {
                const unsigned ctl[] = {ELK_DATAPORT_RENDER_TARGET_WRITE_SIMD16_SINGLE_SOURCE, ELK_DATAPORT_RENDER_TARGET_WRITE_SIMD16_SINGLE_SOURCE_REPLICATED,
                                        ELK_DATAPORT_RENDER_TARGET_WRITE_SIMD8_DUAL_SOURCE_SUBSPAN01, ELK_DATAPORT_RENDER_TARGET_WRITE_SIMD8_DUAL_SOURCE_SUBSPAN23,
                                        ELK_DATAPORT_RENDER_TARGET_WRITE_SIMD8_SINGLE_SOURCE_SUBSPAN01};
                eu::RtMsg m;
                m.bti = m.index = uint8_t(rt), m.header = true, m.last = last, m.simd = mode < 2 ? 16 : 8;
                m.replicated = mode == 1, m.dual_source = mode == 2 || mode == 3, m.group = mode == 3 ? 8 : 0;
                check_msg(g, "rt write", eu::rt_write(m, g), rc, elk_fb_write_desc(d, rt, ctl[mode], last, false));
                m.depth = true;
                if (m.simd == 16) refused(g, "rt depth", eu::rt_write(m, g));
            }
    void* mem = ralloc_context(nullptr);
    for (unsigned off = 0; off < 64; ++off)
        for (int done = 0; done < 2; ++done) {
            static elk_codegen p;
            p = elk_codegen{};
            elk_init_codegen(isa, &p, mem);
            elk_urb_WRITE(&p, elk_null_reg(), 1, elk_vec8_grf(0, 0), done ? ELK_URB_WRITE_COMPLETE : ELK_URB_WRITE_NO_FLAGS, 3, 0, off, ELK_URB_SWIZZLE_INTERLEAVE);
            const elk_inst* i = &p.store[p.nr_insn - 1];
            eu::UrbVec4Msg u;
            u.offset = off, u.complete = done;
            check_msg(g, "urb", eu::urb_vec4(u, g), elk_inst_sfid(d, i), elk_inst_send_desc(d, i) & ~(0x3ffu << 19));
        }
    // geometry threads, as elk emits them
    auto last = [&](auto&& build, const char* name, const eu::Msg& m) {
        static elk_codegen p;
        p = elk_codegen{};
        elk_init_codegen(isa, &p, mem);
        build(&p);
        const elk_inst* i = &p.store[p.nr_insn - 1];
        check_msg(g, name, m, elk_inst_sfid(d, i), elk_inst_send_desc(d, i) & ~(0x3ffu << 19));
    };
    const struct elk_reg hdr = elk_message_reg(1), dst = elk_vec8_grf(9, 0);
    for (unsigned off = 0; off < 64; ++off)
        for (int next = 0; next < 2; ++next)
            last([&](elk_codegen* p) { elk_urb_WRITE(p, next ? dst : elk_null_reg(), 1, hdr, next ? ELK_URB_WRITE_ALLOCATE_COMPLETE : ELK_URB_WRITE_NO_FLAGS, 4, next, off, ELK_URB_SWIZZLE_NONE); },
                 "urb vertex", eu::urb_vertex(off, next, g));
    last([&](elk_codegen* p) { elk_urb_WRITE(p, elk_null_reg(), 1, hdr, elk_urb_write_flags(ELK_URB_WRITE_EOT | ELK_URB_WRITE_COMPLETE | ELK_URB_WRITE_UNUSED), 1, 0, 0, ELK_URB_SWIZZLE_NONE); },
         "urb release", eu::urb_release(g));
    last([&](elk_codegen* p) { elk_ff_sync(p, dst, 0, hdr, true, 1, false); }, "ff_sync", eu::ff_sync(g));
    for (unsigned b = 0; b < 256; ++b)
        for (int commit = 0; commit < 2; ++commit)
            last([&](elk_codegen* p) { elk_svb_write(p, commit ? dst : elk_null_reg(), 1, hdr, b, commit); }, "svb write", eu::svb_write(b, commit, g));
    refused(g, "urb vertex", eu::urb_vertex(64, false, g));
    eu::UrbVec4Msg u;
    u.oword = true;
    refused(g, "urb oword", eu::urb_vec4(u, g)), u.oword = false, u.read = true;
    refused(g, "urb read", eu::urb_vec4(u, g)), u.read = false, u.offset = 64;
    refused(g, "urb offset", eu::urb_vec4(u, g));
    ralloc_free(mem);
    printf("  %d messages\n", checks - before);
}
