// C++ wrapper of Mesa's elk validator and disassembler for Gfx7.5 (host tests only)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "util/macros.h"
#include "dev/intel_device_info.h"
#include "elk_eu_defines.h"
#include "elk_reg_type.h"
#include "elk_reg.h"
#include "elk_inst.h"
#include "elk_isa_info.h"
#include "elk_eu.h"
extern "C" {
#include "elk_disasm.h"
#include "elk_disasm_info.h"
}
#include "util/ralloc.h"
#include "elkcheck.h"

static intel_device_info dev;
static elk_isa_info isa;

int elkcheck_init(int devid) {
    if (!intel_get_device_info_from_pci_id(devid, &dev)) return -1;
    elk_init_isa_info(&isa, &dev);
    return dev.verx10;
}

void elkcheck_disasm(const void* code, size_t bytes, char* out, size_t n) {
    FILE* f = fmemopen(out, n, "w");
    elk_disassemble(&isa, code, 0, int(bytes), nullptr, f);
    fclose(f);
}

int elkcheck_validate(const void* code, size_t bytes, char* err, size_t n) {
    bool ok = true;
    err[0] = 0;
    for (size_t at = 0; at < bytes; at += 16) {
        const elk_inst* i = reinterpret_cast<const elk_inst*>(static_cast<const char*>(code) + at);
        if (elk_validate_instruction(&isa, i, int(at), 16, nullptr)) continue;
        ok = false;
        void* mem = ralloc_context(nullptr);
        elk_disasm_info* d = elk_disasm_initialize(&isa, nullptr);
        elk_disasm_new_inst_group(d, unsigned(at)), elk_disasm_new_inst_group(d, unsigned(at) + 16);
        elk_validate_instruction(&isa, i, int(at), 16, d);
        size_t k = strlen(err);
        char t[512] = "";
        FILE* f = fmemopen(t, sizeof(t), "w");
        elk_disassemble_inst(f, &isa, i, false, int(at), nullptr);
        fclose(f);
        brw_foreach_list_typed(inst_group, g, link, &d->group_list)
            if (g->error) k += size_t(snprintf(err + k, k < n ? n - k : 0, "%zu: %s%s\n", at / 16, t, g->error)), k = k < n ? k : n - 1;
        ralloc_free(mem);
    }
    return ok;
}
