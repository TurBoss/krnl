// VirtIO-GPU VirGL internal state and programmable pipeline interface
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/pipe.h"
#include "core/shader/ir.h"
#include "core/vec.h"
#include "drivers/fb_drv.h"

namespace fb::virgl {

// VirtIO-GPU commands shared between driver.cc and virgl_pipe.cc
constexpr uint32_t kVgpuCmdResourceUnref      = 0x0102u;
constexpr uint32_t kVgpuCmdCtxAttachResource  = 0x0202u;
constexpr uint32_t kVgpuCmdCtxDetachResource  = 0x0203u;
constexpr uint32_t kVgpuCmdResourceCreate3d   = 0x0204u;
constexpr uint32_t kVgpuCmdTransferFromHost3d = 0x0206u;
constexpr uint32_t kVgpuCmdSubmit3d           = 0x0207u;
constexpr uint32_t kVgpuRespOkNoData          = 0x1100u;
constexpr uint32_t kVgpuResFlagY0Top          = 1u << 0;

// VirGL object types
constexpr uint32_t kObjTypeBlend          = 1u;
constexpr uint32_t kObjTypeRasterizer     = 2u;
constexpr uint32_t kObjTypeDsa            = 3u;
constexpr uint32_t kObjTypeShader         = 4u;
constexpr uint32_t kObjTypeVertexElements = 5u;
constexpr uint32_t kObjTypeSamplerView    = 6u;
constexpr uint32_t kObjTypeSamplerState   = 7u;
constexpr uint32_t kObjTypeSurface        = 8u;

// VirGL context commands
constexpr uint32_t kCcmdCreateObject        = 1u;
constexpr uint32_t kCcmdBindObject          = 2u;
constexpr uint32_t kCcmdDestroyObject       = 3u;
constexpr uint32_t kCcmdSetViewportState    = 4u;
constexpr uint32_t kCcmdSetFramebufferState = 5u;
constexpr uint32_t kCcmdSetVertexBuffers    = 6u;
constexpr uint32_t kCcmdClear               = 7u;
constexpr uint32_t kCcmdDrawVbo             = 8u;
constexpr uint32_t kCcmdResourceInlineWrite = 9u;
constexpr uint32_t kCcmdSetSamplerViews     = 10u;
constexpr uint32_t kCcmdSetIndexBuffer      = 11u;
constexpr uint32_t kCcmdSetConstantBuffer   = 12u;
constexpr uint32_t kCcmdSetStencilRef       = 13u;
constexpr uint32_t kCcmdSetBlendColor       = 14u;
constexpr uint32_t kCcmdSetScissorState     = 15u;
constexpr uint32_t kCcmdBlit                = 16u;
constexpr uint32_t kCcmdBindSamplerStates   = 18u;
constexpr uint32_t kCcmdBindShader          = 31u;

// VirGL resource bind flags
constexpr uint32_t kBindDepthStencil  = 1u << 0;
constexpr uint32_t kBindRenderTarget  = 1u << 1;
constexpr uint32_t kBindSamplerView   = 1u << 3;
constexpr uint32_t kBindVertexBuffer  = 1u << 4;
constexpr uint32_t kBindIndexBuffer   = 1u << 5;
constexpr uint32_t kBindDisplayTarget = 1u << 7;
constexpr uint32_t kBindScanout       = 1u << 18;

// Gallium pipe constants
constexpr uint32_t kPipeBuffer       = 0u;
constexpr uint32_t kPipeTexture1d    = 1u;
constexpr uint32_t kPipeTexture2d    = 2u;
constexpr uint32_t kPipeTexture3d    = 3u;
constexpr uint32_t kPipeTextureCube  = 4u;
constexpr uint32_t kPipeTextureRect  = 5u;
constexpr uint32_t kPipeShaderVertex = 0u;
constexpr uint32_t kPipeShaderFrag   = 1u;
constexpr uint32_t kPipeClearDepth   = 1u << 0;
constexpr uint32_t kPipeClearStencil = 1u << 1;
constexpr uint32_t kPipeClearColor0  = 1u << 2;

// Reserved resource & object ID ranges:
//   Resources: 1..15 fixed legacy (front=1, back=2, depth=3, vbo=4, cursor=5, blit_tmp=6),
//              1024+ unified dynamic allocator (legacy textures, pipe buffers/textures/RTs)
//   Objects:   1..63 fixed legacy, 1024..1087 fixed pipe state,
//              1088+ unified dynamic allocator (legacy sviews, pipe shaders/sviews/surfaces)
constexpr uint32_t kCtxId        = 1u;
constexpr uint32_t kResFront     = 1u;
constexpr uint32_t kResBack      = 2u;
constexpr uint32_t kResDepth     = 3u;
constexpr uint32_t kSurfFront    = 1u;
constexpr uint32_t kSurfBack     = 2u;
constexpr uint32_t kSurfDepth    = 3u;
constexpr uint32_t kPipeResBase  = 1024u;
constexpr uint32_t kPipeObjBase  = 1024u;
constexpr uint32_t kDynResStart  = kPipeResBase + 16u;
constexpr uint32_t kDynObjStart  = kPipeObjBase + 64u;

inline constexpr uint32_t cmd0(uint32_t cmd, uint32_t obj, uint32_t len) {
    return (cmd & 0xFFu) | ((obj & 0xFFu) << 8) | ((len & 0xFFFFu) << 16);
}

inline uint32_t f32_bits(float v) {
    union { float f; uint32_t u; } x;
    x.f = v;
    return x.u;
}

// Low-level VirGL transport helpers implemented in driver.cc
bool submit_cb(FbDev* dev);
void cb_reserve(FbDev* dev, uint32_t need);
void cb_push(FbDev* dev, uint32_t v);
void cb_push_bytes(FbDev* dev, const uint8_t* src, uint32_t bytes);
bool create_res_3d(FbDev* dev, uint32_t res_id, uint32_t target, uint32_t fmt,
                   uint32_t bind, uint32_t w, uint32_t h, uint32_t depth,
                   uint32_t array_size, uint32_t last_level, uint32_t flags);
void destroy_res_3d(FbDev* dev, uint32_t res_id);
void emit_create_shader_text(FbDev* dev, uint32_t handle, uint32_t type, const char* tgsi);
bool flush_legacy_for_pipe(FbDev* dev);
void mark_front_back_dirty(FbDev* dev, uint32_t vram_off);
void drop_legacy_texture(FbDev* dev, uint32_t vram_off);
uint32_t alloc_res_id(FbDev* dev);
uint32_t alloc_obj_id(FbDev* dev);
void emit_blit(FbDev* dev, uint32_t dst_res, uint32_t dst_level, uint32_t dst_fmt,
               uint32_t dx, uint32_t dy, uint32_t dz, uint32_t dw, uint32_t dh,
               uint32_t src_res, uint32_t src_level, uint32_t src_fmt,
               uint32_t sx, uint32_t sy, uint32_t sz, uint32_t sw, uint32_t sh,
               uint32_t mask, uint32_t filter);

// Compile gpu::shader::Module to NUL-terminated TGSI text in `out`.
bool compile_ir_to_tgsi(const gpu::shader::Module& m, gpu::Vec<char>& out);

// Attach programmable pipeline hooks to FbDev (called from probe_virtio_gpu_pci).
void attach_pipe_hooks(FbDev* dev);

} // namespace fb::virgl
