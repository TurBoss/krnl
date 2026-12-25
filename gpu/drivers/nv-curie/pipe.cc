// NVIDIA GeForce FX (NV30, Rankine) to GeForce 7 (NV40, Curie): the 3D pipe of nv-common/nv40_pipe.h on channel 0
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nv-curie/curie_internal.h"

namespace fb::curie {

bool curie(const CurieDev* d) { return is_nv40(d); }
bool depth_bounds(const CurieDev* d) { return d->chipset >= 0x35; } // the NV35 class (0x0497) and NV4x
uint32_t obj_3d(const CurieDev*) { return kHandle + kObj3d; }
uint32_t dma_vram(const CurieDev*) { return kHandle + kObjDma3d; }
uint32_t dma_gart(const CurieDev*) { return kHandle + kObjDma3d; } // the pipe's memory is all video memory
uint32_t dma_sem(const CurieDev*) { return kHandle + kObjSem; }
volatile uint8_t* vram_cpu(CurieDev* d, uint32_t off) { return d->bar1 + off; }
void fp_arena(const CurieDev* d, uint32_t& off, uint32_t& bytes) { off = d->fp_off, bytes = kFpArenaBytes; }
bool query_area(const CurieDev* d, uint32_t& dma, uint32_t& off, uint32_t& bytes) {
    return dma = kHandle + kObjQuery, off = d->query_off, bytes = kQueryBytes, true;
}

void attach_3d(CurieDev* d) { nv40::PipeHooks<CurieDev>::attach(d->base); }

} // namespace fb::curie
