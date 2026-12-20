// Synchronous CPU-side VLIW5 templates. The queue owns separate copies.
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "core/pipe.h"
#include "core/shader/ir.h"

namespace fb::juniper {

struct ShaderCache {
    struct Uniform {
        uint32_t offset;
        uint8_t slot, stage;
        bool neg, abs;
    };
    struct Entry {
        const gpu::shader::Module *vs = nullptr, *ps = nullptr;
        struct Stage {
            unsigned cf, at, gprs;
            bool kill;
        } stage[2];
        // Only counted_loop specializes control flow on a uniform. Other
        // constants are literals whose locations survive a value change.
        struct Guard { Uniform src; uint32_t bound; } guards[4];
        struct Patch { Uniform src; unsigned word; } patches[1024];
        unsigned nguards, npatches;
        bool reusable;
        uint32_t code[16384];

        void patch(Uniform src, unsigned word) {
            if (npatches == 1024) reusable = false;
            else patches[npatches++] = {src, word};
        }
        void guard(Uniform src, unsigned bound) {
            if (nguards == 4) reusable = false;
            else guards[nguards++] = {src, bound};
        }
        void upload(volatile uint32_t* dst, unsigned vcf, unsigned pcf) const {
            for (unsigned s = 0; s < 2; ++s) {
                const unsigned base = s * 2048;
                for (unsigned i = 0; i < (s ? pcf : vcf)*2; ++i) dst[base+i] = code[base+i];
                for (unsigned i = 512; i < stage[s].at*2; ++i) dst[base+i] = code[base+i];
            }
        }
    };
    Entry entries[16];
    uint32_t hits = 0, misses = 0, next = 0;

    // The server owns immutable modules. Remove keys before it can recycle
    // their addresses. In-flight GPU uploads contain no pointers into IR.
    void invalidate(const gpu::shader::Module* ir) {
        for (auto& e : entries)
            if (e.vs == ir || e.ps == ir) e.vs = e.ps = nullptr;
    }
    Entry& reserve() {
        ++misses;
        auto& e = entries[next++ % 16];
        e.vs = e.ps = nullptr;
        e.nguards = e.npatches = 0;
        e.reusable = true;
        return e;
    }
};

} // namespace fb::juniper
