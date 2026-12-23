/*
 * brwdis: disassemble + validate a raw Gen12 EU binary via libbrwcheck.
 * Copyright (C) 2026 René Rebe <rene@exactco.de>
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Usage: brwdis [-d devid] [file]   (raw little-endian instruction bytes, stdin if no file)
 */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "brwcheck.h"

int main(int argc, char **argv)
{
   unsigned devid = 0x4905;
   const char *path = NULL;
   for (int i = 1; i < argc; i++) {
      if (!strcmp(argv[i], "-d") && i + 1 < argc)
         devid = strtoul(argv[++i], NULL, 0);
      else
         path = argv[i];
   }
   if (brwcheck_init(devid)) {
      fprintf(stderr, "brwcheck_init(0x%x) failed\n", devid);
      return 2;
   }

   FILE *f = path ? fopen(path, "rb") : stdin;
   if (!f) {
      perror(path);
      return 2;
   }
   size_t size = 0, cap = 4096;
   uint8_t *code = malloc(cap);
   for (size_t n; (n = fread(code + size, 1, cap - size, f)) > 0;) {
      size += n;
      if (size == cap)
         code = realloc(code, cap *= 2);
   }
   if (f != stdin)
      fclose(f);

   size_t tcap = 4096 + size * 512;
   char *text = malloc(tcap);
   for (size_t off = 0; off < size;) {
      int sz = brwcheck_disasm_one(code + off, size - off, text, tcap);
      if (sz <= 0)
         break;
      uint64_t q[2] = {0, 0};
      memcpy(q, code + off, sz);
      if (sz == 16)
         printf("%04zx: %016" PRIx64 " %016" PRIx64 "  %s", off, q[0], q[1], text);
      else
         printf("%04zx: %016" PRIx64 "                   %s", off, q[0], text);
      off += sz;
   }
   int valid = brwcheck_validate(code, size, text, tcap);
   printf("validate: %s\n%s", valid ? "valid" : "INVALID", text);
   free(text);
   free(code);
   return valid ? 0 : 1;
}
