// Mesa 21.3.9 intel_batch_decoder for the Sandy Bridge batch test
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include <stdio.h>
#include "common/intel_decoder.h"
#include "dev/intel_device_info.h"

unsigned dec_pci = 0x0116;
const void* dec_lookup(uint64_t addr, uint32_t* size);

static struct intel_batch_decode_bo get_bo(void* u, bool ppgtt, uint64_t addr) {
    struct intel_batch_decode_bo bo = {0, 0, NULL};
    uint32_t size = 0;
    const void* p = dec_lookup(addr, &size);
    (void)u, (void)ppgtt;
    if (p) bo.addr = addr, bo.size = size, bo.map = p;
    return bo;
}

void dec_batch(const uint32_t* batch, uint32_t bytes, uint64_t addr, FILE* fp) {
    struct intel_device_info devinfo;
    if (!intel_get_device_info_from_pci_id(dec_pci, &devinfo)) return;
    struct intel_batch_decode_ctx ctx;
    intel_batch_decode_ctx_init(&ctx, &devinfo, fp, INTEL_BATCH_DECODE_FULL | INTEL_BATCH_DECODE_OFFSETS | INTEL_BATCH_DECODE_FLOATS,
                                NULL, get_bo, NULL, NULL);
    ctx.engine = I915_ENGINE_CLASS_RENDER;
    intel_print_batch(&ctx, batch, bytes, addr, false);
    intel_batch_decode_ctx_finish(&ctx);
}
