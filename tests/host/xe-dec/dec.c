// C glue around Mesa 21.3.9 intel_batch_decoder for the intel-xe host test: DG1 device info (Gfx12.5 on request), text output
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include <stdio.h>
#include <stdlib.h>
#include "common/intel_decoder.h"
#include "dev/intel_device_info.h"
#include "xe_dec.h"

static unsigned g_verx10 = 120;

// Mesa 21.3 knows no Gfx12.5 device; the genxml is chosen by verx10 alone, Gfx12.5 from a current Mesa (build-lib.sh)
static bool devinfo_get(struct intel_device_info* d) {
    if (!intel_get_device_info_from_pci_id(0x4905, d)) return false;
    d->verx10 = g_verx10;
    return true;
}

static const char* xml_path(void) { return g_verx10 == 125 ? XE_DEC_XML125 : NULL; }

struct glue {
    xe_dec_lookup fn;
    void* user;
};

static struct intel_batch_decode_bo get_bo(void* u, bool ppgtt, uint64_t addr) {
    struct glue* g = u;
    struct intel_batch_decode_bo bo = {0, 0, NULL};
    uint32_t size = 0;
    const void* p = g->fn(g->user, ppgtt, addr, &size);
    if (p) bo.addr = addr, bo.size = size, bo.map = p;
    return bo;
}

char* xe_dec_batch(const uint32_t* batch, uint32_t bytes, uint64_t addr, xe_dec_lookup fn, void* user) {
    struct intel_device_info devinfo;
    if (!devinfo_get(&devinfo)) return NULL;
    char* text = NULL;
    size_t len = 0;
    FILE* fp = open_memstream(&text, &len);
    if (!fp) return NULL;
    struct glue g = {fn, user};
    static struct intel_batch_decode_ctx ctx; // keeps the specification
    static unsigned ready;
    if (ready != g_verx10) {
        if (ready) intel_batch_decode_ctx_finish(&ctx);
        intel_batch_decode_ctx_init(&ctx, &devinfo, fp, INTEL_BATCH_DECODE_FULL | INTEL_BATCH_DECODE_OFFSETS |
                                INTEL_BATCH_DECODE_FLOATS, xml_path(), get_bo, NULL, &g);
    }
    ready = g_verx10, ctx.fp = fp, ctx.user_data = &g;
    ctx.engine = I915_ENGINE_CLASS_RENDER;
    intel_print_batch(&ctx, batch, bytes, addr, false);
    fclose(fp);
    return text;
}

char* xe_dec_struct(const char* name, const uint32_t* p) {
    static struct intel_spec* spec; // loading it takes far longer than printing
    static unsigned loaded;
    if (loaded != g_verx10) {
        struct intel_device_info devinfo;
        if (!devinfo_get(&devinfo)) return NULL;
        if (spec) intel_spec_destroy(spec);
        spec = xml_path() ? intel_spec_load_from_path(&devinfo, xml_path()) : intel_spec_load(&devinfo), loaded = g_verx10;
    }
    struct intel_group* g = spec ? intel_spec_find_struct(spec, name) : NULL;
    if (!g) return NULL;
    char* text = NULL;
    size_t len = 0;
    FILE* fp = open_memstream(&text, &len);
    if (fp) {
        intel_print_group(fp, g, 0, p, 0, false);
        fclose(fp);
    }
    return text;
}

void xe_dec_set_verx10(unsigned verx10) { g_verx10 = verx10; }
