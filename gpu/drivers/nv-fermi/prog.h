// NVIDIA GF100 programmable shader objects in the shared code segment
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "accel.h"
#include "cg/sm20_cg.h"

namespace fb::nvf {

// Driver object behind the opaque gpu::pipe::Shader handle.
struct Program {
    uint32_t stage = 0;       // 0 vertex, 1 fragment, 2 compute (gpu::pipe stage index)
    uint64_t off = 0, bytes = 0; // SPH + code in the code segment, relative to CODE_ADDRESS
    uint8_t gprs = 0;
    uint32_t local_bytes = 0; // per-thread local memory the TLS area must cover
    uint32_t cbuf_mask = 0;   // IR constant buffer bindings read
    uint32_t tex_mask = 0;    // hardware texture units read
    uint8_t unit_src[16] = {}; // pipe sampler unit bound to hardware unit u (units from 16 up take free ones)
    uint32_t input_mask = 0;  // VS: generic attribute locations read
    uint8_t clip_mask = 0;    // VS: clip distances written
    uint32_t out_words[8] = {}; // VS: output words written (Sm20Program::out_words)
    bool writes_depth = false, kills = false, early_z = false;
    bool dual_source = false; // FP: delivers the second colour of dual source blending
    uint32_t shared_bytes = 0; // CP: s[] per block
    uint32_t sbuf_mask = 0;    // storage buffer bindings accessed
    bool barriers = false;     // CP: BAR.SYNC
    bool stores = false;       // storage buffer or image stores and atomics
    uint32_t img_units = 0;    // IR image units accessed (image k: the k-th unit)
    // With images: compiled per bound image keys, variants of a shell without code; a failed compile stays
    // as its key's variant without code
    bool img_shell = false, img_failed = false;
    Sm20Image img_key[32]; // per IR image unit
    Program* img_variants = nullptr; // shell: the first variant
    Program* img_next = nullptr;     // variant: the next one of its shell
    // Cube maps filtered seamlessly in the shader (shader::lower_gather_lodq seam units), for draws whose cube
    // samplers disagree: hardware unit u in seam_mask reads the faces of IR unit seam_src[u] as a 2D array, the
    // parameters (pipe::lodq_params) come from IR constant buffer lodq_cb - 1 for IR units [0, lodq_units)
    Program* seam_variant = nullptr;
    bool seam_failed = false;
    uint32_t seam_mask = 0, seam_shadow = 0, lodq_cb = 0, lodq_units = 0;
    uint8_t seam_src[16] = {};
};

inline Program* prog(gpu::pipe::Shader* s) { return reinterpret_cast<Program*>(s); }
inline gpu::pipe::Shader* handle(Program* p) { return reinterpret_cast<gpu::pipe::Shader*>(p); }

Program* program_create(Device& d, const gpu::shader::Module& ir);
// The compute program of a shell for these image keys (32 entries), compiled on first use; nullptr: refused
Program* program_variant(Device& d, Program& shell, const gpu::shader::Module& ir, const Sm20Image* key);
// p with seamless cube filtering in the shader, compiled on first use from p's IR; nullptr: refused
Program* program_seam(Device& d, Program& p, const gpu::shader::Module& ir);
void program_destroy(Device& d, Program* p);
void pipe_forget(Device& d, const Program* p); // drop cached bindings before the object is freed

} // namespace fb::nvf
