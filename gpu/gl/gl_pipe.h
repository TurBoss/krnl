// Pipe commands of the GL context, shared by the programmable and the fixed-function pipeline
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/shader/glsl.h"
#include "gl/gl_int.h"

namespace glint {

// Fixed-function state commands, one cache key each from kKeyFixed: the matrices, then the clip planes, lighting and
// lights, then texture environments and coordinate generation of the units of fixed_units()
struct FxKeys {
    static constexpr uint32_t kMatrix = 0;
    uint32_t clip, lighting, light, env, gen, fragment, point, count;
    explicit constexpr FxKeys(uint32_t units)
        : clip(kMatrix + static_cast<uint32_t>(abi::PipeMatrix::kTexture0) + units), lighting(clip + kMaxClipPlanes),
          light(lighting + 1), env(light + abi::kPipeFixedLights), gen(env + units), fragment(gen + units), point(fragment + 1),
          count(point + 1) {}
};

// Stages of the pipe with bindings of their own: the link stages and compute
constexpr uint32_t kBindStages = kGlStages + 1u;

// Command cache keys: global commands by opcode, per-slot ones in their own ranges
constexpr uint32_t kKeyVb = 0x20, kKeyAttr = kKeyVb + 16, kKeyTex = kKeyAttr + gpu::pipe::kMaxAttribs,
                   kKeySamp = kKeyTex + kBindStages * gpu::pipe::kMaxUnits, kKeyBlend1 = kKeySamp + kBindStages * gpu::pipe::kMaxUnits,
                   kKeyUbo = kKeyBlend1 + kMaxDrawBuffers - 1, kKeyViews = kKeyUbo + kBindStages * gpu::pipe::kMaxCbufs,
                   kKeySbuf = kKeyViews + 1, kKeyImage = kKeySbuf + kBindStages * gpu::pipe::kMaxStorageBufs,
                   kKeyTess = kKeyImage + kBindStages * gpu::pipe::kMaxImages, kKeyFixed = kKeyTess + 1;
inline uint32_t key_count(uint32_t units) { return kKeyFixed + FxKeys(units).count; }

inline uint32_t key_of(abi::GpuCmdOp op) { return static_cast<uint32_t>(op) - 0x0200u; }
inline void hdr(uint32_t* w, abi::GpuCmdOp op, uint32_t n) { w[0] = abi::gpu_cmd_hdr(op, static_cast<uint16_t>(n)); }
void push_words(const uint32_t* w, uint32_t n);
void push_draw(const uint32_t* w, uint32_t n);
void emit(uint32_t key, const uint32_t* w, uint32_t n); // unless it equals the last command sent under key
void drop_key(uint32_t key);                            // the next command under key is sent

// Texture of tw x th with one level, whose w x h image is texels with stride texels per row; 0 without memory
uint32_t image_tex(abi::PipeFmt fmt, uint32_t w, uint32_t h, const uint32_t* texels, uint32_t stride, uint32_t tw, uint32_t th);

bool stream_reserve(uint32_t bytes);                  // room for the next stream_put calls
uint32_t stream_put(const void* data, uint32_t n);    // offset in stream_handle()
uint32_t stream_handle();

uint32_t blend_factor(GLenum f);
uint32_t blend_eq(GLenum e);
uint32_t wrap(GLenum w);
uint32_t compare(GLenum f);
void emit_fragment_ops(bool raw = false);             // raw: scissor and colour masks only
void pix_depth_state();                               // depth writes without tests
void pix_stencil_state(uint32_t ref, uint32_t writemask);
void emit_unit_textures();                            // of the units fixed-function draws use

// Fixed-function hardware (gl_fixed.cc)
// Vertex attributes a draw reads (bits by location) for the units that sample a texture
uint32_t fixed_inputs(const GlContext& g, uint32_t units, uint32_t pvm);
// Sends the fixed-function state that changed. bases: base format of the texture of each of the fixed_units(), GL_NONE
// without one
void fixed_state(const GLenum* bases, uint32_t pvm);
bool fixed_draw_image(PixDraw kind, const uint32_t* texels, uint32_t w, uint32_t h, float x0, float y0, float x1, float y1,
                      const GLenum* bases);

#ifdef GL_STATE_VERIFY
void emit_verify(bool on); // emit compares instead of sending
#endif

} // namespace glint
