// Message descriptors of Gfx9 to Xe2 against Mesa 27's gen descriptor encoders
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include <cstdio>
#include <map>
#include <string>
#include "gen.h" // Mesa
#include "dev/intel_device_info.h"
#undef GFX_VER
#include "eu_rand.h"
#include "drivers/intel-xe/eu/msg.h"

static int checks, fails, covered;
static void check(const eu::Gen& g, const char* name, const eu::Msg& m, uint32_t desc, uint32_t ex = 0, uint32_t extra = 0) {
    static std::map<std::string, int> seen;
    ++checks, ++covered;
    if (!m.err && m.desc == desc && m.ex_desc == ex && m.ex_extra == extra) return;
    ++fails;
    if (++seen[std::string(g.name) + name] > 3) return;
    printf("FAIL %s %s: ours %08x %08x %08x (%s) ref %08x %08x %08x\n", g.name, name, m.desc, m.ex_desc, m.ex_extra,
           m.err ? m.err : "-", desc, ex, extra);
}

int main() {
    // Xe-LPG (MTL-U, IP 12.70) and Xe-LPG+ (ARL-H, 12.74) are verx10 125 in Mesa, told apart by the IP version
    struct { uint32_t ver; int devid; uint32_t ip; } const devs[] = {{90, 0x1912, 0}, {110, 0x8a52, 0}, {120, 0x4905, 0},
                                                                     {125, 0x56a0, 0}, {125, 0x7d45, 1270}, {125, 0x7d51, 1274},
                                                                     {200, 0xe20b, 0}};
    for (const auto& dv : devs) {
        intel_device_info dev{};
        if (!intel_get_device_info_from_pci_id(dv.devid, &dev) || dev.verx10 != int(dv.ver)) return 1;
        const eu::Gen& g = *(dv.ip ? eu::gen_for_ip(dv.ip) : eu::gen_for(dv.ver));
        const bool xe2 = dv.ver >= 200;
        covered = 0;
        for (int n = 0; n < 20000; ++n) {
            eu::SamplerMsg s;
            s.op = eu::Sample(rnd(eu::kSamples)), s.bti = rnd(256), s.sampler = rnd(16), s.simd = (xe2 ? 16 : 8) << rnd(2);
            if (dv.ver >= 110) s.half_coords = coin(), s.half_return = coin();
            const unsigned hw[] = {0, 1, 2, 3, 4, 5, 6, 20, 24, 25, 7, 26, 28, 30, 31, 29, 8, 16, xe2 ? 40u : 17u, xe2 ? 48u : 18u, 9, 10, 11};
            gen_sampler_desc sd{};
            sd.bti = s.bti, sd.sampler_index = s.sampler, sd.msg_type = hw[int(s.op)], sd.return_hp = s.half_return;
            sd.simd_mode = (s.simd == (xe2 ? 16 : 8) ? 1 : 2) + (s.half_coords ? 4 : 0);
            check(g, "sampler", eu::sampler(s, g), gen_sampler_desc_encode(&dev, &sd));

            eu::RtMsg r;
            r.bti = rnd(256), r.last = coin(), r.coarse = dv.ver >= 110 && coin(), r.dual_source = coin();
            r.simd = r.dual_source ? (xe2 ? 16 : 8) : (xe2 ? 16 : 8) << rnd(2);
            r.group = coin() ? 16 : 0;
            if (dv.ver >= 110) r.index = rnd(8), r.null_rt = coin(), r.src0_alpha = coin();
            if (xe2) r.omask = coin(), r.depth = coin(), r.stencil = coin();
            gen_render_desc rd{};
            rd.bti = r.bti, rd.msg_type = GEN_DATAPORT_WRITE_MESSAGE_RENDER_TARGET_WRITE, rd.coarse_write = r.coarse;
            rd.msg_ctrl = (xe2 ? (r.dual_source ? GEN_XE2_RT_WRITE_SUBTYPE_SIMD16_DUALSRC : r.simd == 32 ? GEN_XE2_RT_WRITE_SUBTYPE_SIMD32 : GEN_XE2_RT_WRITE_SUBTYPE_SIMD16)
                               : (r.dual_source ? GEN_RT_WRITE_SUBTYPE_SIMD8_DUALSRC_LOW : r.simd == 16 ? GEN_RT_WRITE_SUBTYPE_SIMD16 : GEN_RT_WRITE_SUBTYPE_SIMD8)) |
                          (r.group ? 8 : 0) | (r.last ? 16 : 0);
            // extended descriptor fields as brw_lower_logical_sends.cpp places them
            const uint32_t ex = xe2 ? r.index << 21 | r.null_rt << 20 | r.src0_alpha << 15 | r.stencil << 14 | r.depth << 13 | r.omask << 12
                                    : r.index << 12 | r.null_rt << 20 | r.src0_alpha << 15;
            check(g, "rt write", eu::rt_write(r, g), gen_render_desc_encode(&dev, &rd), ex);

            if (!xe2) {
                gen_urb_desc ud{};
                ud.op = gen_urb_opcode(4 + rnd(5)), ud.global_offset = rnd(2048), ud.swizzle = coin(), ud.per_slot_offset = coin();
                check(g, "urb", eu::urb(eu::Urb(ud.op), ud.global_offset, ud.per_slot_offset, ud.swizzle, g), gen_urb_desc_encode(&dev, &ud));
                gen_hdc_desc hd{};
                const unsigned ch = 1 + rnd(4), simd = 8u << rnd(2);
                const bool w = coin();
                hd.bti = rnd(256), hd.msg_type = w ? GEN_DATAPORT_DC_PORT1_UNTYPED_SURFACE_WRITE : GEN_DATAPORT_DC_PORT1_UNTYPED_SURFACE_READ;
                hd.msg_ctrl = (0xf << ch & 0xf) | (simd == 16 ? GEN_HDC1_SURFACE_SIMD_MODE_SIMD16 : GEN_HDC1_SURFACE_SIMD_MODE_SIMD8) << 4;
                check(g, "untyped", eu::hdc_untyped(w, hd.bti, ch, simd, g), gen_hdc_desc_encode(&dev, &hd));
                hd.bti = GEN_BTI_STATELESS_NON_COHERENT, hd.msg_type = GEN_DATAPORT_DC_OWORD_BLOCK_READ;
                if (dv.ver >= 120) {
                    hd.msg_ctrl = GEN_GFX12_DATAPORT_OWORD_BLOCK_16_OWORDS;
                    check(g, "oword block", eu::hdc_oword_block(false, hd.bti, 16, true, g), gen_hdc_desc_encode(&dev, &hd));
                }
            }
            if (!g.has_lsc) {
                eu::LscMsg none;
                ++checks;
                if (!eu::lsc(none, g).err) ++fails;
                continue;
            }
            const uint8_t ops[] = {0, 2, 3, 4, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26};
            eu::LscMsg l;
            l.op = eu::Lsc(ops[rnd(sizeof ops)]);
            const bool b2d = l.op == eu::Lsc::kLoad2d || l.op == eu::Lsc::kStore2d;
            if (b2d && !xe2) continue;
            const bool cm = l.op == eu::Lsc::kLoadCmask || l.op == eu::Lsc::kStoreCmask;
            l.sfid = rnd(3) ? eu::kSfidUgm : coin() ? eu::kSfidSlm : eu::kSfidTgm;
            l.addr = b2d ? eu::LscAddr::kFlat : eu::LscAddr(rnd(4)), l.addr_bits = 16 << rnd(3), l.size = eu::LscSize(rnd(7));
            const unsigned vl[] = {1, 2, 3, 4, 8, 16, 32, 64};
            const unsigned vi = rnd(8);
            l.elems = cm ? 1 + rnd(15) : vl[vi], l.cache = rnd(xe2 ? 16 : 8);
            l.transpose = (l.op == eu::Lsc::kLoad || l.op == eu::Lsc::kStore || l.op == eu::Lsc::kLoad2d) && coin();
            l.vnni = l.op == eu::Lsc::kLoad2d && coin();
            gen_lsc_desc ld{};
            ld.op = lsc_opcode(l.op), ld.addr_type = lsc_addr_surface_type(l.addr), ld.cache_ctrl = l.cache, ld.data_size = lsc_data_size(l.size);
            ld.vnni = l.vnni, ld.transpose = l.transpose;
            if (!b2d) ld.addr_size = lsc_addr_size(l.addr_bits == 16 ? 1 : l.addr_bits == 32 ? 2 : 3);
            if (cm) ld.cmask = lsc_cmask(l.elems);
            else if (!b2d) ld.vect_size = (enum lsc_vect_size)vi;
            gen_lsc_ex_desc le{};
            le.addr_type = ld.addr_type;
            auto off = [&](int bits) { return xe2 ? int(rnd(1u << bits)) - (1 << (bits - 1)) : 0; };
            if (b2d) le.block2d.x_off = l.offset = off(10), le.block2d.y_off = l.offset_y = off(10);
            else if (l.addr == eu::LscAddr::kFlat) le.flat.base_offset = l.offset = off(20);
            else if (l.addr == eu::LscAddr::kBti) le.bti.index = l.surface = rnd(256), le.bti.base_offset = l.offset = off(12);
            else le.surface_state.surface_state_index = l.surface = rnd(1 << 26), le.surface_state.base_offset = l.offset = off(17);
            uint32_t extra = 0;
            const uint32_t lex = gen_lsc_ex_desc_encode(&dev, ld.op, &le, &extra);
            check(g, "lsc", eu::lsc(l, g), gen_lsc_desc_encode(&dev, &ld), lex, extra);
            gen_lsc_desc fd{};
            fd.op = LSC_OP_FENCE, fd.addr_size = LSC_ADDR_SIZE_A32;
            fd.fence.scope = lsc_fence_scope(rnd(7)), fd.fence.flush_type = lsc_flush_type(rnd(6));
            fd.fence.route_to_lsc = lsc_backup_fence_routing(rnd(2));
            check(g, "lsc fence", eu::lsc_fence(eu::kSfidUgm, eu::LscFenceScope(fd.fence.scope), eu::LscFlush(fd.fence.flush_type), fd.fence.route_to_lsc, g),
                  gen_lsc_desc_encode(&dev, &fd));
        }
        printf("%s: %d descriptors\n", g.name, covered);
    }
    printf("messages: %d checks, %d failures\n", checks, fails);
    return fails != 0;
}
