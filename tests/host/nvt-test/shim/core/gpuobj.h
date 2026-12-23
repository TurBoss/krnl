/* Host stand-ins for the nvkm types used by nouveau ctxnv50.c (reference build for nvt_test) */
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <stdbool.h>
typedef uint32_t u32;
typedef uint64_t u64;
enum nvkm_ram_type { NVKM_RAM_TYPE_UNKNOWN, NVKM_RAM_TYPE_GDDR5 = 9 };
struct nvkm_ram { enum nvkm_ram_type type; };
struct nvkm_fb { struct nvkm_ram *ram; };
struct nvkm_device { int chipset; struct nvkm_fb *fb; u32 units; u32 *prog; u32 prog_len; };
struct nvkm_gpuobj { u32 *data; u32 words; };
#define BUG_ON(x) do { if (x) abort(); } while (0)
#define GFP_KERNEL 0
#define kmalloc(n, f) malloc(n)
#define kfree(p) free(p)
static inline u32 nvkm_rd32(struct nvkm_device *d, u32 reg) { return reg == 0x1540 ? d->units : 0; }
static inline void nvkm_wr32(struct nvkm_device *d, u32 reg, u32 v) { if (reg == 0x400328) d->prog[d->prog_len++] = v; }
static inline void nvkm_wo32(struct nvkm_gpuobj *o, u32 off, u32 v) { if (off / 4 >= o->words) abort(); o->data[off / 4] = v; }
#define ENOMEM 12
