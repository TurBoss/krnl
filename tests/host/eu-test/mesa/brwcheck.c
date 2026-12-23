/*
 * Host-side Gen12 EU decoder/validator built from Mesa 21.3.9 brw_disasm/brw_eu_validate.
 * Copyright (C) 2026 René Rebe <rene@exactco.de>
 * SPDX-License-Identifier: GPL-2.0-only
 */
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "brwcheck.h"
#include "brw_eu.h"
#include "brw_disasm_info.h"
#include "dev/intel_device_info.h"
#include "util/ralloc.h"

static struct intel_device_info devinfo;
static int initialized;

/*
 * Mesa's disassembler indexes name tables with raw field values without bounds
 * checks; invalid encodings can fault. Contain that instead of killing the caller.
 */
static sigjmp_buf fault_jmp;
static struct sigaction old_segv, old_bus;

static void fault_handler(int sig)
{
   siglongjmp(fault_jmp, sig);
}

static void guard_on(void)
{
   struct sigaction sa;
   memset(&sa, 0, sizeof(sa));
   sa.sa_handler = fault_handler;
   sigemptyset(&sa.sa_mask);
   sigaction(SIGSEGV, &sa, &old_segv);
   sigaction(SIGBUS, &sa, &old_bus);
}

static void guard_off(void)
{
   sigaction(SIGSEGV, &old_segv, NULL);
   sigaction(SIGBUS, &old_bus, NULL);
}

int brwcheck_init(unsigned devid)
{
   memset(&devinfo, 0, sizeof(devinfo));
   if (!intel_get_device_info_from_pci_id(devid, &devinfo))
      return -1;
   initialized = 1;
   return 0;
}

const void *brwcheck_devinfo(void)
{
   return initialized ? &devinfo : NULL;
}

/* Copy into an 8-byte aligned buffer and trim to whole instructions. */
static void *load(const void *code, size_t bytes, int *end, int *count)
{
   void *buf = malloc(bytes + 16);
   if (!buf)
      return NULL;
   memcpy(buf, code, bytes);
   memset((char *)buf + bytes, 0, 16);

   size_t off = 0;
   int n = 0;
   while (off + 8 <= bytes) {
      const brw_inst *insn = (const brw_inst *)((char *)buf + off);
      size_t sz = brw_inst_cmpt_control(&devinfo, insn) ? 8 : 16;
      if (off + sz > bytes)
         break;
      off += sz;
      n++;
   }
   *end = (int)off;
   *count = n;
   return buf;
}

static int inst_size(const void *buf, int off)
{
   return brw_inst_cmpt_control(&devinfo, (const brw_inst *)((const char *)buf + off)) ? 8 : 16;
}

static void copy_out(char *text, size_t len, char *out, size_t cap)
{
   if (out && cap) {
      size_t n = len < cap - 1 ? len : cap - 1;
      memcpy(out, text, n);
      out[n] = '\0';
   }
}

/* One instruction into f; returns 0 or the fault signal. */
static int disasm_guarded(FILE *f, const void *buf, int off, const struct brw_label *labels)
{
   const int sz = inst_size(buf, off);
   int sig;
   fflush(f);
   guard_on();
   if ((sig = sigsetjmp(fault_jmp, 1)) == 0)
      brw_disassemble(&devinfo, buf, off, off + sz, labels, f);
   guard_off();
   if (sig)
      fprintf(f, "\n*** brwcheck: Mesa disassembler fault (signal %d) at 0x%04x: invalid encoding\n",
              sig, off);
   return sig;
}

static const struct brw_label *labels_guarded(const void *buf, int end, void *mem_ctx)
{
   const struct brw_label *volatile labels = NULL;
   guard_on();
   if (sigsetjmp(fault_jmp, 1) == 0)
      labels = brw_label_assembly(&devinfo, buf, 0, end, mem_ctx);
   guard_off();
   return labels;
}

int brwcheck_disasm(const void *code, size_t bytes, char *out, size_t cap)
{
   int end, count;
   if (!initialized)
      return -1;
   void *buf = load(code, bytes, &end, &count);
   if (!buf)
      return -1;

   char *text = NULL;
   size_t len = 0;
   FILE *f = open_memstream(&text, &len);
   void *mem_ctx = ralloc_context(NULL);
   const struct brw_label *labels = labels_guarded(buf, end, mem_ctx);
   for (int off = 0; off < end; off += inst_size(buf, off))
      disasm_guarded(f, buf, off, labels);
   ralloc_free(mem_ctx);
   fclose(f);
   copy_out(text, len, out, cap);
   free(text);
   free(buf);
   return count;
}

int brwcheck_disasm_one(const void *code, size_t bytes, char *out, size_t cap)
{
   int end, count;
   if (!initialized)
      return -1;
   void *buf = load(code, bytes, &end, &count);
   if (!buf)
      return -1;

   int sz = 0;
   if (count) {
      brw_inst insn;
      sz = inst_size(buf, 0);
      if (sz == 8)
         brw_uncompact_instruction(&devinfo, &insn, (brw_compact_inst *)buf);
      else
         memcpy(&insn, buf, sizeof(insn));
      char *text = NULL;
      size_t len = 0;
      FILE *f = open_memstream(&text, &len);
      const int fault = disasm_guarded(f, buf, 0, NULL);
      fclose(f);
      while (len && text[len - 1] == '\n')
         text[--len] = '\0';

      /* Without labels Mesa prints no jump targets: append raw JIP/UIP (bytes, relative). */
      char jump[64] = "";
      const enum opcode op = brw_inst_opcode(&devinfo, &insn);
      if (!fault && brw_has_uip(&devinfo, op))
         snprintf(jump, sizeof(jump), " // JIP: %d UIP: %d",
                  brw_inst_jip(&devinfo, &insn), brw_inst_uip(&devinfo, &insn));
      else if (!fault && brw_has_jip(&devinfo, op))
         snprintf(jump, sizeof(jump), " // JIP: %d", brw_inst_jip(&devinfo, &insn));
      if (out && cap)
         snprintf(out, cap, "%s%s\n", text, jump);
      free(text);
   } else if (out && cap) {
      out[0] = '\0';
   }
   free(buf);
   return sz;
}

int brwcheck_validate(const void *code, size_t bytes, char *err, size_t cap)
{
   int end, count;
   if (!initialized)
      return -1;
   void *buf = load(code, bytes, &end, &count);
   if (!buf)
      return -1;

   struct disasm_info *disasm = disasm_initialize(&devinfo, NULL);
   disasm_new_inst_group(disasm, 0);
   disasm_new_inst_group(disasm, end);

   volatile bool valid = false;
   int sig;
   guard_on();
   if ((sig = sigsetjmp(fault_jmp, 1)) == 0)
      valid = brw_validate_instructions(&devinfo, buf, 0, end, disasm);
   guard_off();

   char *text = NULL;
   size_t len = 0;
   FILE *f = open_memstream(&text, &len);
   if (sig) {
      fprintf(f, "*** brwcheck: Mesa validator fault (signal %d): invalid encoding\n", sig);
   } else if (!valid) {
      const struct brw_label *labels = labels_guarded(buf, end, disasm);
      /* Same walk as dump_assembly(), but into the caller's buffer instead of stderr. */
      foreach_list_typed(struct inst_group, group, link, &disasm->group_list) {
         struct exec_node *next_node = exec_node_get_next(&group->link);
         if (exec_node_is_tail_sentinel(next_node))
            break;
         struct inst_group *next = exec_node_data(struct inst_group, next_node, link);
         for (int off = group->offset; off < next->offset; off += inst_size(buf, off))
            disasm_guarded(f, buf, off, labels);
         if (group->error)
            fputs(group->error, f);
      }
   }
   fclose(f);
   copy_out(text, len, err, cap);
   free(text);

   ralloc_free(disasm);
   free(buf);
   return valid ? 1 : 0;
}

int brwcheck_compact(const void *native16, void *out8)
{
   brw_inst src;
   brw_compact_inst dst;
   memcpy(&src, native16, sizeof(src));
   memset(&dst, 0, sizeof(dst));
   if (!brw_try_compact_instruction(&devinfo, &dst, &src))
      return 0;
   memcpy(out8, &dst, sizeof(dst));
   return 1;
}

void brwcheck_uncompact(const void *compact8, void *out16)
{
   brw_compact_inst src;
   brw_inst dst;
   memcpy(&src, compact8, sizeof(src));
   brw_uncompact_instruction(&devinfo, &dst, &src);
   memcpy(out16, &dst, sizeof(dst));
}
