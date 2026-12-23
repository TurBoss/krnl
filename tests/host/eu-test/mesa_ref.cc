// Mesa 21.3.9 brw_eu_emit as reference encoder for the krnl Gen12 encoder test
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <cstring>

#include "brwcheck.h"
#include "brw_eu.h"
#include "util/ralloc.h"
#include "ref.h"

static brw_codegen g_p;
static void* g_mem;

static brw_reg_type type_of(uint8_t t) {
    static const brw_reg_type k[] = {BRW_REGISTER_TYPE_UB, BRW_REGISTER_TYPE_B, BRW_REGISTER_TYPE_UW, BRW_REGISTER_TYPE_W,
                                     BRW_REGISTER_TYPE_UD, BRW_REGISTER_TYPE_D, BRW_REGISTER_TYPE_HF, BRW_REGISTER_TYPE_F,
                                     BRW_REGISTER_TYPE_UV, BRW_REGISTER_TYPE_V, BRW_REGISTER_TYPE_VF};
    return k[t];
}

static unsigned vs_code(unsigned v) { return v == 0 ? 0 : 1 + __builtin_ctz(v); }
static unsigned w_code(unsigned w) { return __builtin_ctz(w); }
static unsigned hs_code(unsigned h) { return h == 0 ? 0 : 1 + __builtin_ctz(h); }

static struct brw_reg reg_of(const RefReg& r) {
    struct brw_reg x;
    if (r.file == 3) {
        x = brw_imm_ud(r.imm);
        x.type = type_of(r.type);
        return x;
    }
    x = brw_reg(r.file == 1 ? BRW_GENERAL_REGISTER_FILE : BRW_ARCHITECTURE_REGISTER_FILE, r.nr, 0, r.neg, r.abs,
                type_of(r.type), vs_code(r.vstride), w_code(r.width), hs_code(r.hstride), BRW_SWIZZLE_XYZW,
                WRITEMASK_XYZW);
    x.subnr = r.subnr;
    if (r.indirect) {
        x.address_mode = BRW_ADDRESS_REGISTER_INDIRECT_REGISTER;
        x.subnr = r.addr_subnr;
        x.indirect_offset = r.addr_imm;
    }
    return x;
}

void ref_begin(void) {
    if (!g_mem) g_mem = ralloc_context(NULL);
    memset(&g_p, 0, sizeof(g_p));
    brw_init_codegen((const intel_device_info*)brwcheck_devinfo(), &g_p, g_mem);
    g_p.automatic_exec_sizes = false;
}

int ref_emit(const RefInst* i) {
    brw_codegen* p = &g_p;
    const intel_device_info* devinfo = p->devinfo;
    brw_set_default_exec_size(p, __builtin_ctz(i->exec));
    brw_set_default_group(p, i->group);
    brw_set_default_mask_control(p, i->nomask ? BRW_MASK_DISABLE : BRW_MASK_ENABLE);
    tgl_swsb sw = {};
    sw.regdist = i->swsb_regdist;
    sw.pipe = i->swsb_regdist && !i->swsb_mode ? TGL_PIPE_ALL : TGL_PIPE_NONE;
    sw.sbid = i->swsb_sbid;
    sw.mode = (tgl_sbid_mode)i->swsb_mode;
    brw_set_default_swsb(p, sw);
    brw_set_default_saturate(p, i->sat);
    brw_set_default_predicate_control(p, (brw_predicate)i->pred);
    brw_set_default_predicate_inverse(p, i->pred_inv);
    brw_set_default_flag_reg(p, i->flag / 2, i->flag % 2);
    brw_set_default_acc_write_control(p, i->acc_wr);
    const struct brw_reg d = reg_of(i->dst), a = reg_of(i->src[0]), b = reg_of(i->src[1]), c = reg_of(i->src[2]);
    brw_inst* x = nullptr;
    const unsigned op = i->op == 127 ? (unsigned)BRW_OPCODE_DO : (unsigned)brw_opcode_decode(devinfo, i->op);
    switch (op) {
    case BRW_OPCODE_MOV: x = brw_MOV(p, d, a); break;
    case BRW_OPCODE_NOT: x = brw_NOT(p, d, a); break;
    case BRW_OPCODE_FRC: x = brw_FRC(p, d, a); break;
    case BRW_OPCODE_RNDD: x = brw_RNDD(p, d, a); break;
    case BRW_OPCODE_RNDE: x = brw_RNDE(p, d, a); break;
    case BRW_OPCODE_RNDU: x = brw_RNDU(p, d, a); break;
    case BRW_OPCODE_RNDZ: x = brw_RNDZ(p, d, a); break;
    case BRW_OPCODE_LZD: x = brw_LZD(p, d, a); break;
    case BRW_OPCODE_FBH: x = brw_FBH(p, d, a); break;
    case BRW_OPCODE_FBL: x = brw_FBL(p, d, a); break;
    case BRW_OPCODE_CBIT: x = brw_CBIT(p, d, a); break;
    case BRW_OPCODE_BFREV: x = brw_BFREV(p, d, a); break;
    case BRW_OPCODE_SEL: x = brw_SEL(p, d, a, b); break;
    case BRW_OPCODE_AND: x = brw_AND(p, d, a, b); break;
    case BRW_OPCODE_OR: x = brw_OR(p, d, a, b); break;
    case BRW_OPCODE_XOR: x = brw_XOR(p, d, a, b); break;
    case BRW_OPCODE_SHR: x = brw_SHR(p, d, a, b); break;
    case BRW_OPCODE_SHL: x = brw_SHL(p, d, a, b); break;
    case BRW_OPCODE_ASR: x = brw_ASR(p, d, a, b); break;
    case BRW_OPCODE_ROL: x = brw_ROL(p, d, a, b); break;
    case BRW_OPCODE_ROR: x = brw_ROR(p, d, a, b); break;
    case BRW_OPCODE_ADD: x = brw_ADD(p, d, a, b); break;
    case BRW_OPCODE_MUL: x = brw_MUL(p, d, a, b); break;
    case BRW_OPCODE_AVG: x = brw_AVG(p, d, a, b); break;
    case BRW_OPCODE_MAC: x = brw_MAC(p, d, a, b); break;
    case BRW_OPCODE_MACH: x = brw_MACH(p, d, a, b); break;
    case BRW_OPCODE_ADDC: x = brw_ADDC(p, d, a, b); break;
    case BRW_OPCODE_SUBB: x = brw_SUBB(p, d, a, b); break;
    case BRW_OPCODE_BFI1: x = brw_BFI1(p, d, a, b); break;
    case BRW_OPCODE_CMP: brw_CMP(p, d, i->cmod, a, b); return 1;
    case BRW_OPCODE_MAD: x = brw_MAD(p, d, a, b, c); break;
    case BRW_OPCODE_CSEL: x = brw_CSEL(p, d, a, b, c); break;
    case BRW_OPCODE_BFE: x = brw_BFE(p, d, a, b, c); break;
    case BRW_OPCODE_BFI2: x = brw_BFI2(p, d, a, b, c); break;
    case BRW_OPCODE_MATH: gfx6_math(p, d, i->cmod, a, b); return 1;
    case BRW_OPCODE_SYNC: brw_SYNC(p, (tgl_sync_function)i->cmod); return 1;
    case BRW_OPCODE_NOP: brw_NOP(p); return 1;
    case BRW_OPCODE_SEND:
        if (i->ex_desc)
            brw_send_indirect_split_message(p, i->sfid, d, a, b, brw_imm_ud(0), i->desc, brw_imm_ud(0), i->ex_desc,
                                            i->eot);
        else
            brw_send_indirect_message(p, i->sfid, d, a, brw_imm_ud(i->desc), 0, i->eot);
        return 1;
    case BRW_OPCODE_IF: brw_IF(p, __builtin_ctz(i->exec)); return 1;
    case BRW_OPCODE_ELSE: brw_ELSE(p); return 1;
    case BRW_OPCODE_ENDIF: brw_ENDIF(p); return 1;
    case BRW_OPCODE_DO: brw_DO(p, __builtin_ctz(i->exec)); return 1;
    case BRW_OPCODE_WHILE: brw_WHILE(p); return 1;
    case BRW_OPCODE_BREAK: brw_BREAK(p); return 1;
    case BRW_OPCODE_CONTINUE: brw_CONT(p); return 1;
    default: return 0;
    }
    if (i->cmod) brw_inst_set_cond_modifier(devinfo, x, i->cmod);
    return 1;
}

size_t ref_end(void* out, size_t cap) {
    brw_set_uip_jip(&g_p, 0);
    size_t n = g_p.next_insn_offset;
    if (n > cap) n = cap;
    memcpy(out, g_p.store, n);
    return n;
}
