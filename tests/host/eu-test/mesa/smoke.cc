// Smoke test: Mesa 21.3.9 brw_eu_emit Gen12 program -> brwcheck disasm/validate, prints reference vectors
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "brwcheck.h"
#include "brw_eu.h"
#include "util/ralloc.h"

static const intel_device_info *devinfo;

static struct brw_reg grf(unsigned nr, brw_reg_type t = BRW_REGISTER_TYPE_F)
{
   return retype(brw_vec8_grf(nr, 0), t);
}

static struct brw_reg grf16(unsigned nr, brw_reg_type t = BRW_REGISTER_TYPE_F)
{
   return retype(brw_vec16_grf(nr, 0), t);
}

static void swsb(brw_codegen *p, tgl_swsb s)
{
   brw_set_default_swsb(p, s);
}

static tgl_swsb sbid(tgl_sbid_mode mode, unsigned id)
{
   return tgl_swsb_sbid(mode, id);
}

// One line per instruction: fold SEND's descriptor continuation line
static std::string trim(const char *s)
{
   std::string r;
   for (const char *c = s; *c; c++) {
      if (*c == '\n') {
         while (c[1] == ' ')
            c++;
         if (c[1])
            r += ' ';
      } else {
         r += *c;
      }
   }
   while (!r.empty() && (r.back() == '\n' || r.back() == ' '))
      r.pop_back();
   size_t b = r.find_first_not_of(' ');
   return b == std::string::npos ? std::string() : r.substr(b);
}

static void emit_program(brw_codegen *p)
{
   brw_set_default_exec_size(p, BRW_EXECUTE_8);
   brw_set_default_flag_reg(p, 0, 0);

   // Immediates of each type
   swsb(p, tgl_swsb_null());
   brw_MOV(p, grf(10), grf(2));
   brw_MOV(p, grf(11), brw_imm_f(1.5f));
   brw_MOV(p, grf(12, BRW_REGISTER_TYPE_D), brw_imm_d(-3));
   brw_MOV(p, grf(13, BRW_REGISTER_TYPE_UD), brw_imm_ud(0xdeadbeef));
   brw_MOV(p, grf(14, BRW_REGISTER_TYPE_W), brw_imm_w(-2));
   brw_MOV(p, grf(15, BRW_REGISTER_TYPE_UW), brw_imm_v(0x76543210));
   brw_MOV(p, grf(16), brw_imm_vf4(brw_float_to_vf(0.0f), brw_float_to_vf(0.5f),
                                   brw_float_to_vf(1.0f), brw_float_to_vf(2.0f)));

   // ALU with RegDist dependencies, source modifiers, saturate, scalar region
   swsb(p, tgl_swsb_regdist(6));
   brw_ADD(p, grf(17), grf(10), grf(11));
   swsb(p, tgl_swsb_regdist(6));
   brw_ADD(p, grf(18, BRW_REGISTER_TYPE_D), grf(12, BRW_REGISTER_TYPE_D), brw_imm_d(7));
   swsb(p, tgl_swsb_regdist(2));
   brw_set_default_saturate(p, true);
   brw_ADD(p, grf(19), negate(grf(17)), brw_abs(grf(10)));
   brw_set_default_saturate(p, false);
   swsb(p, tgl_swsb_regdist(1));
   brw_MUL(p, grf(27), grf(19), brw_vec1_grf(3, 2));
   swsb(p, tgl_swsb_regdist(4));
   brw_MAD(p, grf(20), grf(10), grf(11), grf(17));

   // Extended math: out-of-order, uses SBID tokens
   swsb(p, tgl_swsb_dst_dep(sbid(TGL_SBID_SET, 0), 1));
   gfx6_math(p, grf(21), BRW_MATH_FUNCTION_INV, grf(20), brw_null_reg());
   swsb(p, sbid(TGL_SBID_SET, 1));
   gfx6_math(p, grf(22), BRW_MATH_FUNCTION_POW, grf(10), grf(11));
   swsb(p, sbid(TGL_SBID_DST, 1));
   brw_SYNC(p, TGL_SYNC_NOP);

   // CMP + predicated SEL, SEL with conditional modifier (max)
   swsb(p, sbid(TGL_SBID_DST, 0));
   brw_CMP(p, retype(brw_null_reg(), BRW_REGISTER_TYPE_F), BRW_CONDITIONAL_L, grf(21), grf(22));
   swsb(p, tgl_swsb_regdist(1));
   brw_set_default_predicate_control(p, BRW_PREDICATE_NORMAL);
   brw_SEL(p, grf(23), grf(21), grf(22));
   brw_set_default_predicate_control(p, BRW_PREDICATE_NONE);
   swsb(p, tgl_swsb_null());
   brw_inst *sel = brw_SEL(p, grf(24), grf(10), brw_imm_f(0.0f));
   brw_inst_set_cond_modifier(devinfo, sel, BRW_CONDITIONAL_GE);

   // IF/ELSE/ENDIF
   brw_CMP(p, retype(brw_null_reg(), BRW_REGISTER_TYPE_F), BRW_CONDITIONAL_GE, grf(10), grf(11));
   swsb(p, tgl_swsb_regdist(1));
   brw_set_default_predicate_control(p, BRW_PREDICATE_NORMAL);
   brw_IF(p, BRW_EXECUTE_8);
   brw_set_default_predicate_control(p, BRW_PREDICATE_NONE);
   swsb(p, tgl_swsb_null());
   brw_MOV(p, grf(25), grf(10));
   brw_ELSE(p);
   brw_MOV(p, grf(25), grf(11));
   brw_ENDIF(p);

   // DO/WHILE loop
   brw_MOV(p, grf(26, BRW_REGISTER_TYPE_D), brw_imm_d(0));
   brw_DO(p, BRW_EXECUTE_8);
   swsb(p, tgl_swsb_regdist(1));
   brw_ADD(p, grf(26, BRW_REGISTER_TYPE_D), grf(26, BRW_REGISTER_TYPE_D), brw_imm_d(1));
   brw_CMP(p, retype(brw_null_reg(), BRW_REGISTER_TYPE_D), BRW_CONDITIONAL_L,
           grf(26, BRW_REGISTER_TYPE_D), brw_imm_d(16));
   brw_set_default_predicate_control(p, BRW_PREDICATE_NORMAL);
   brw_WHILE(p);
   brw_set_default_predicate_control(p, BRW_PREDICATE_NONE);

   // SEND: untyped surface read, immediate descriptor (BTI 5, mlen 1, rlen 1)
   const uint32_t desc = brw_message_desc(devinfo, 1, 1, false) |
                         brw_dp_untyped_surface_rw_desc(devinfo, 8, 1, false) | 5;
   swsb(p, sbid(TGL_SBID_SET, 2));
   brw_send_indirect_message(p, HSW_SFID_DATAPORT_DATA_CACHE_1, grf(30, BRW_REGISTER_TYPE_UD),
                             grf(40, BRW_REGISTER_TYPE_UD), brw_imm_ud(desc), 0, false);

   // SEND with register descriptor (OR into a0.0 emitted by brw_send_indirect_message)
   swsb(p, sbid(TGL_SBID_SET, 3));
   brw_send_indirect_message(p, HSW_SFID_DATAPORT_DATA_CACHE_1, grf(31, BRW_REGISTER_TYPE_UD),
                             grf(41, BRW_REGISTER_TYPE_UD),
                             retype(brw_vec1_grf(5, 0), BRW_REGISTER_TYPE_UD), desc, false);

   // SIMD16 compressed MOV waiting on send token
   swsb(p, sbid(TGL_SBID_DST, 2));
   brw_set_default_exec_size(p, BRW_EXECUTE_16);
   brw_MOV(p, grf16(50), grf(30));
   brw_set_default_exec_size(p, BRW_EXECUTE_8);
   swsb(p, sbid(TGL_SBID_SRC, 3));
   brw_MOV(p, grf(41, BRW_REGISTER_TYPE_UD), brw_imm_ud(0));

   // Thread terminate like fs_generator::generate_cs_terminate on Gfx12.0
   swsb(p, tgl_swsb_null());
   brw_set_default_mask_control(p, BRW_MASK_DISABLE);
   brw_MOV(p, grf(127, BRW_REGISTER_TYPE_UD), grf(0, BRW_REGISTER_TYPE_UD));
   swsb(p, tgl_swsb_regdist(1));
   brw_inst *eot = brw_next_insn(p, BRW_OPCODE_SEND);
   brw_set_dest(p, eot, retype(brw_null_reg(), BRW_REGISTER_TYPE_UW));
   brw_set_src0(p, eot, grf(127, BRW_REGISTER_TYPE_UW));
   brw_inst_set_sfid(devinfo, eot, BRW_SFID_THREAD_SPAWNER);
   brw_set_desc(p, eot, brw_message_desc(devinfo, 1, 0, false));
   brw_inst_set_ts_opcode(devinfo, eot, 0);
   brw_inst_set_eot(devinfo, eot, 1);
   brw_inst_set_mask_control(devinfo, eot, BRW_MASK_DISABLE);

   brw_set_uip_jip(p, 0);
}

static void dump(const char *title, const void *code, unsigned size)
{
   std::vector<char> text(1 << 20);
   printf("== %s: %u bytes\n", title, size);
   int n = brwcheck_disasm(code, size, text.data(), text.size());
   printf("-- brwcheck_disasm: %d instructions\n%s", n, text.data());

   printf("-- vectors: idx offset qword0 qword1 | disasm (compacted: one qword)\n");
   const uint8_t *b = (const uint8_t *)code;
   for (unsigned off = 0, i = 0; off < size; i++) {
      char one[1024];
      int sz = brwcheck_disasm_one(b + off, size - off, one, sizeof(one));
      if (sz <= 0)
         break;
      uint64_t q[2] = {0, 0};
      memcpy(q, b + off, sz);
      if (sz == 16)
         printf("VEC %3u 0x%04x 0x%016" PRIx64 " 0x%016" PRIx64 " | %s\n", i, off, q[0], q[1], trim(one).c_str());
      else
         printf("CVEC %3u 0x%04x 0x%016" PRIx64 " | %s\n", i, off, q[0], trim(one).c_str());
      off += sz;
   }

   int valid = brwcheck_validate(code, size, text.data(), text.size());
   printf("-- brwcheck_validate: %s\n%s", valid ? "valid" : "INVALID", text.data());
}

int main()
{
   if (brwcheck_init(0x4905) != 0) {
      fprintf(stderr, "brwcheck_init(0x4905) failed\n");
      return 1;
   }
   devinfo = (const intel_device_info *)brwcheck_devinfo();
   printf("device 0x4905: ver %d verx10 %d is_dg1 %d\n", devinfo->ver, devinfo->verx10, devinfo->is_dg1);

   void *mem_ctx = ralloc_context(NULL);
   int fails = 0;

   // Native program
   brw_codegen *p = rzalloc(mem_ctx, brw_codegen);
   brw_init_codegen(devinfo, p, mem_ctx);
   emit_program(p);
   unsigned size;
   const unsigned *prog = brw_get_program(p, &size);
   std::vector<uint8_t> native((const uint8_t *)prog, (const uint8_t *)prog + size);
   dump("native Gen12 program", native.data(), size);
   fails += !brwcheck_validate(native.data(), size, NULL, 0);

   // Compaction round trip through the C API
   unsigned compactable = 0, roundtrip = 0;
   for (unsigned off = 0; off < size; off += 16) {
      uint8_t c[8], u[16];
      if (!brwcheck_compact(native.data() + off, c))
         continue;
      compactable++;
      brwcheck_uncompact(c, u);
      roundtrip += !memcmp(u, native.data() + off, 16);
   }
   printf("-- brwcheck_compact: %u of %u compactable, %u exact round trips\n\n",
          compactable, size / 16, roundtrip);

   // Same program compacted by Mesa (brw_compact_instructions)
   brw_codegen *pc = rzalloc(mem_ctx, brw_codegen);
   brw_init_codegen(devinfo, pc, mem_ctx);
   emit_program(pc);
   brw_compact_instructions(pc, 0, NULL);
   const unsigned *cprog = brw_get_program(pc, &size);
   dump("compacted Gen12 program", cprog, size);
   fails += !brwcheck_validate(cprog, size, NULL, 0);
   printf("\n");

   // Negative check: region width 16 > exec size 8 must be rejected
   brw_codegen *pn = rzalloc(mem_ctx, brw_codegen);
   brw_init_codegen(devinfo, pn, mem_ctx);
   brw_ADD(pn, grf(1), grf(2), grf(3));
   brw_inst_set_src0_width(devinfo, &pn->store[0], BRW_WIDTH_16);
   brw_inst_set_src0_vstride(devinfo, &pn->store[0], BRW_VERTICAL_STRIDE_16);
   const unsigned *nprog = brw_get_program(pn, &size);
   dump("negative (width > exec size)", nprog, size);
   fails += brwcheck_validate(nprog, size, NULL, 0);

   ralloc_free(mem_ctx);
   printf("\nsmoke: %s\n", fails ? "FAIL" : "PASS");
   return fails ? 1 : 0;
}
