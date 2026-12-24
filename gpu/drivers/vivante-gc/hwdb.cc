// Vivante GC identification: chip registers, feature words and the hardware database
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/vivante-gc/hwdb.h"

namespace fb::viv {

namespace {

constexpr uint32_t field(uint32_t v, uint32_t shift, uint32_t bits) { return v >> shift & ((1u << bits) - 1u); }

// Model and revision fixups of Linux etnaviv_gpu.c:360-430
void fix_identity(const IdentRegs& r, Ident& id) {
    if ((r.identity >> 24) == 0x01) {
        id.model = 0x500, id.revision = field(r.identity, 12, 4);
        return;
    }
    id.model = r.model, id.revision = r.rev, id.customer_id = r.customer_id;
    id.product_id = r.product_id, id.eco_id = r.eco_id;
    // GC400 family members report other device ids
    if ((id.model & 0xff00) == 0x0400 && id.model != 0x420) id.model &= 0x0400;
    if (id.is(0x300, 0x2201) && r.date == 0x20080814 && r.time == 0x12051100) id.revision = 0x1051;
    // The GC2000+ of the i.MX6QP is a GC3000 with the upper half of the revision all ones
    if (id.is(0x2000, 0xffff5450)) id.model = 0x3000, id.revision &= 0xffff;
    if (id.is(0x1000, 0x5037) && r.date == 0x20120617) id.eco_id = 1;
    if (id.is(0x320, 0x5303) && r.date == 0x20140511) id.eco_id = 1;
}

// Linux etnaviv_gpu.c:210-358: the specs registers, with defaults where they read 0
void decode_specs(const IdentRegs& r, Ident& id) {
    uint32_t register_max = 0, thread_count = 0, instruction_count = 0;
    if (id.has(Feat::kMoreMinorFeatures)) {
        id.stream_count = field(r.specs[0], 0, 4);
        register_max = field(r.specs[0], 4, 4), thread_count = field(r.specs[0], 8, 4);
        id.vertex_cache_size = field(r.specs[0], 12, 5), id.shader_core_count = field(r.specs[0], 20, 5);
        id.pixel_pipes = field(r.specs[0], 25, 3), id.vertex_output_buffer_size = field(r.specs[0], 28, 4);
        id.buffer_size = field(r.specs[1], 0, 8), instruction_count = field(r.specs[1], 8, 8);
        id.num_constants = field(r.specs[1], 16, 16);
        id.varyings_count = field(r.specs[2], 4, 5);
        if (const uint32_t streams = field(r.specs[3], 12, 5)) id.stream_count = streams;
    }
    if (!id.stream_count) id.stream_count = id.model >= 0x1000 ? 4 : 1;
    id.register_max = register_max ? 1u << register_max : id.model == 0x400 ? 32 : 64;
    id.thread_count = thread_count ? 1u << thread_count
                      : id.model == 0x400 ? 64 : id.model == 0x500 || id.model == 0x530 ? 128 : 256;
    if (!id.vertex_cache_size) id.vertex_cache_size = 8;
    if (!id.shader_core_count) id.shader_core_count = id.model >= 0x1000 ? 2 : 1;
    if (!id.pixel_pipes) id.pixel_pipes = 1;
    if (id.vertex_output_buffer_size) id.vertex_output_buffer_size = 1u << id.vertex_output_buffer_size;
    else if (id.model == 0x400) id.vertex_output_buffer_size = id.revision < 0x4000 ? 512 : id.revision < 0x4200 ? 256 : 128;
    else id.vertex_output_buffer_size = 512;
    switch (instruction_count) {
    case 0: id.instruction_count = id.is(0x2000, 0x5108) || id.model == 0x880 ? 512 : 256; break;
    case 1: id.instruction_count = 1024; break;
    case 2: id.instruction_count = 2048; break;
    default: id.instruction_count = 256; break;
    }
    if (!id.num_constants) id.num_constants = 168;
    if (!id.varyings_count) id.varyings_count = id.has(Feat::kHalti0) ? 12 : 8;
    // Cores that spend two varyings on the position
    constexpr uint32_t kTwoForPosition[][2] = {{0x5000, 0x5434}, {0x4000, 0x5222}, {0x4000, 0x5245}, {0x4000, 0x5208},
                                               {0x3000, 0x5435}, {0x2200, 0x5244}, {0x2100, 0x5108}, {0x2000, 0x5108},
                                               {0x1500, 0x5246}, {0x880, 0x5107},  {0x880, 0x5106}};
    for (const auto& mr : kTwoForPosition)
        if (id.is(mr[0], mr[1])) --id.varyings_count;
}

} // namespace

const HwdbEntry* hwdb_find(const Ident& id) {
    auto fits = [](uint32_t want, uint32_t have) { return want == kAny || want == have; };
    for (const HwdbEntry& e : kHwdb)
        if (e.model == id.model && e.revision == id.revision && fits(e.product_id, id.product_id) &&
            fits(e.customer_id, id.customer_id) && fits(e.eco_id, id.eco_id))
            return &e;
    return nullptr;
}

bool decode_ident(const IdentRegs& r, Ident& id) {
    id = Ident{};
    fix_identity(r, id);
    if (!id.model) return false;
    if (const HwdbEntry* e = hwdb_find(id)) {
        id.stream_count = e->stream_count, id.register_max = e->register_max, id.thread_count = e->thread_count;
        id.shader_core_count = e->shader_core_count, id.nn_core_count = e->nn_core_count;
        id.vertex_cache_size = e->vertex_cache_size, id.vertex_output_buffer_size = e->vertex_output_buffer_size;
        id.pixel_pipes = e->pixel_pipes, id.instruction_count = e->instruction_count;
        id.num_constants = e->num_constants, id.buffer_size = e->buffer_size, id.varyings_count = e->varyings_count;
        for (uint32_t i = 0; i < kFeatWords; ++i) id.feat[i] = e->feat[i];
        id.from_hwdb = true;
        return true;
    }
    id.feat[0] = r.feature;
    for (uint32_t i = 0; i < 6; ++i) id.feat[1 + i] = r.minor[i];
    // Linux etnaviv_gpu.c:440-470: no fast clear on the GC700; the 2D bit missing on old cores
    if (id.model == 0x700) id.feat[0] &= ~1u;
    if ((id.model == 0x500 && id.revision <= 2) || id.model == 0x300) id.feat[0] |= 1u << 9;
    decode_specs(r, id);
    return true;
}

} // namespace fb::viv
