// KYRO II scene description: the structures and flags of René Rebe's Linux KYRO UAPI (include/uapi/drm/kyro_drm.h), as the driver's own scene records
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace fb::kyro {

using u8 = uint8_t;
using u16 = uint16_t;
using u32 = uint32_t;
using u64 = uint64_t;
using s32 = int32_t;
using s64 = int64_t;

#define KYRO_ABI_VERSION 3
#define KYRO_MAX_TRIANGLES 512
#define KYRO_MAX_WIDTH 1024
#define KYRO_MAX_HEIGHT 768
#define KYRO_CAP_EXPERIMENTAL_RENDER (1u << 0)
#define KYRO_CAP_RENDER_STATE (1u << 1)
#define KYRO_CAP_MIPMAP (1u << 2)
#define KYRO_CAP_ANISOTROPY (1u << 3)
#define KYRO_CAP_RENDER_LOAD (1u << 4)
#define KYRO_CAP_MULTITEX (1u << 5)
#define KYRO_CAP_TEXENV_ADD (1u << 6)
#define KYRO_CAP_COMBINER (1u << 7)
#define KYRO_CAP_RENDER_BATCH (1u << 8)
#define KYRO_CAP_RENDER_INDEXED (1u << 9)
#define KYRO_CAP_RENDER_CHAIN (1u << 10)
#define KYRO_CAP_RENDER_STAGES (1u << 11)

/* All reserved fields must be zero. No userspace GPU addresses or commands. */
struct drm_kyro_info {
	u32 abi_version;
	u32 pci_revision;
	u32 caps;
	u32 max_triangles;
	u32 max_width;
	u32 max_height;
	/* KYRO_CAP_RENDER_CHAIN private render arena [arena_start, arena_end);
	 * arena_start 0 means the legacy 0x880000 base. */
	u32 arena_end;
	u32 arena_start;
};

/* Screen coordinates, unsigned 16.16, already clipped to the render extent.
 * No depth test, blending, textures or perspective interpolation in ABI 1.
 */
struct drm_kyro_vertex {
	u32 x;
	u32 y;
	u32 argb;
	u32 reserved;
};
struct drm_kyro_triangle {
	struct drm_kyro_vertex v[3];
};

/* Synchronous full-surface clear followed by Gouraud triangles in list order.
 * handle is a local shmem GEM object; format is XRGB8888, pitch in bytes.
 * The destination is untouched on error. triangles is a userspace pointer to
 * triangle_count records. The experimental path requires CAP_SYS_ADMIN;
 * it is not available through a render node.
 */
struct drm_kyro_render {
	u32 handle;
	u32 width;
	u32 height;
	u32 pitch;
	u32 clear_argb;
	u32 triangle_count;
	u64 triangles;
	u32 flags;
	u32 reserved;
};

/* Indexed submission.  Indices are 16-bit and reference a packed vertex
 * array.  The kernel validates every reference before constructing the
 * hardware scene; topology is deliberately limited to vendor list modes. */
#define KYRO_INDEXED_TRIANGLES 0u
#define KYRO_INDEXED_STRIP     1u
#define KYRO_INDEXED_FAN       2u
struct drm_kyro_render_indexed {
	u32 handle, width, height, pitch, clear_argb;
	u32 vertex_count, index_count, topology;
	u64 vertices; /* drm_kyro_vertex[] */
	u64 indices;  /* u16[] */
	u32 flags, reserved;
};

/* State submission, independently negotiated with KYRO_CAP_RENDER_STATE.
 * Existing ABI-1 ioctls and layouts remain unchanged. All enums are semantic;
 * no register words, GPU pointers or user-authored command streams are accepted.
 */
#define KYRO_STATE_DEPTH (1u << 0)
#define KYRO_STATE_DEPTH_WRITE (1u << 1)
#define KYRO_STATE_STENCIL (1u << 2)
#define KYRO_STATE_COLOR_DISABLE (1u << 3)
#define KYRO_STATE_TEXTURE (1u << 4)
/* Mipmap extensions require KYRO_CAP_MIPMAP. Exactly one filter bit may be
 * set. The texture pointer then contains packed level 0 through 1x1, each
 * axis halved independently. Userspace never supplies a twiddled layout.
 * Bias field 0..15 represents -1.75..+2.0 in quarter-level steps; 7 is zero.
 */
#define KYRO_STATE_MIP_NEAREST (1u << 5)
#define KYRO_STATE_MIP_LINEAR (1u << 6)
/* KYRO_CAP_ANISOTROPY: fixed hardware anisotropy, exposed as at most 2x. */
#define KYRO_STATE_ANISOTROPY (1u << 7)
#define KYRO_STATE_MIP_MASK (KYRO_STATE_MIP_NEAREST | KYRO_STATE_MIP_LINEAR)
#define KYRO_STATE_LOD_BIAS_SHIFT 8
#define KYRO_STATE_LOD_BIAS_MASK (15u << KYRO_STATE_LOD_BIAS_SHIFT)
/* KYRO_CAP_RENDER_LOAD: color/depth regions of handle become input as well
 * as output. Depth input/output is D28S4, with the same pitch as color.
 * Clear values are ignored for the loaded component. The caller synchronizes
 * CPU writers. Kernel failures leave both GEM regions unchanged.
 */
#define KYRO_STATE_LOAD_COLOR (1u << 12)
#define KYRO_STATE_LOAD_DEPTH (1u << 13)
/* GL_SEPARATE_SPECULAR_COLOR: one offset colour per vertex, added to the
 * fragment colour with saturation (notes 20.13.20).  The scene then carries a
 * drm_kyro_triangle_specular array beside its triangles. */
#define KYRO_STATE_SPECULAR (1u << 14)
/* Fog this scene's objects against the chain's latched fog colour. */
#define KYRO_STATE_FOG (1u << 15)
#define KYRO_STATE_FLAGS \
	(0xffu | KYRO_STATE_LOD_BIAS_MASK | KYRO_STATE_LOAD_COLOR | \
	 KYRO_STATE_LOAD_DEPTH | KYRO_STATE_SPECULAR | KYRO_STATE_FOG)
#define KYRO_MAX_TEXTURE_SIZE 512
/* Compare: NEVER, LESS, EQUAL, LEQUAL, GREATER, NOTEQUAL, GEQUAL, ALWAYS. */
#define KYRO_COMPARE_ALWAYS 7
/* Stencil ops: KEEP, ZERO, REPLACE, INCR, DECR, INVERT, INCR_WRAP, DECR_WRAP.
 * Stencil is FOUR bits. Applications needing eight bits must use software.
 * Blend: ZERO, ONE, OTHER_COLOR, INV_OTHER_COLOR, SRC_ALPHA, INV_SRC_ALPHA,
 * DST_ALPHA, INV_DST_ALPHA. Only ADD and the same RGB/alpha pair are native.
 * Texture wrap: 0 REPEAT, 1 MIRROR, 2 CLAMP_TO_EDGE. Code 3 is reserved; it
 * aliases REPEAT on KYRO II revision 0x0f and must not be submitted.
 */
#define KYRO_TEX_REPLACE 0
#define KYRO_TEX_MODULATE 1
#define KYRO_TEX_DECAL 2
/* ADD uses RGB sum and alpha product. Single-stage use requires
 * KYRO_CAP_TEXENV_ADD; secondary-stage use requires KYRO_CAP_MULTITEX.
 */
#define KYRO_TEX_ADD 3
struct drm_kyro_state {
	u32 flags;
	u32 depth_func;
	u32 alpha_func;
	u32 alpha_ref; /* unsigned eight-bit threshold */
	u32 blend_src;
	u32 blend_dst;
	u32 stencil_func;
	u32 stencil_fail;
	u32 stencil_zfail;
	u32 stencil_zpass;
	u32 stencil_ref;
	u32 stencil_compare_mask;
	u32 stencil_write_mask;
	u32 texture_env;
	u32 wrap_u;
	u32 wrap_v;
	u32 filter; /* 0 nearest, 1 bilinear within a level */
	u32 reserved;
};
struct drm_kyro_vertex_state {
	u32 x, y; /* unsigned 16.16 */
	u32 z, rhw; /* IEEE binary32: window depth [0,1], positive reciprocal W */
	u32 argb;
	u32 u, v; /* IEEE binary32, normalized texture coordinates */
};
struct drm_kyro_triangle_state {
	struct drm_kyro_vertex_state v[3];
};
/* Texel formats the ISP samples natively.  Zero stays ARGB8888 so that a
 * sender which left this field clear keeps its old meaning; the kernel maps
 * these to the texture word A nibbles (notes 47.2). */
#define KYRO_TEXFMT_ARGB8888 0u
#define KYRO_TEXFMT_RGB565 1u
#define KYRO_TEXFMT_ARGB1555 2u
#define KYRO_TEXFMT_ARGB4444 3u
/* Nibble 5 is one 8-bit channel and nibble 4 is two; the vendor's GL maps
 * LUMINANCE8/ALPHA8/INTENSITY8 to the first and LUMINANCE8_ALPHA8 to the
 * second, and the channel each one feeds is decided by the combine word, not
 * by the format.  There is no palette.  Only the twiddled layout is offered:
 * the linear stride unit below 32 bpp is unverified. */
#define KYRO_TEXFMT_L8 4u
#define KYRO_TEXFMT_L8A8 5u
/* Nibble 13 is DXT1: 4x4 blocks of 8 bytes, 4 bits per texel.  The format
 * nibble is the whole hardware signal - the vendor's "block format" bit is
 * software sizing state and reaches no register.  Width and height stay in
 * texels, so the ordinary 8..1024 power-of-two limits apply unchanged.
 * DXT3/DXT5 are not hardware formats and are re-encoded or expanded. */
#define KYRO_TEXFMT_DXT1 6u
#define KYRO_TEXFMT_COUNT 7u
/* krnl: a 16/32-bit format stored twiddled without a mip chain, as textures with levels keep every level */
#define KYRO_TEXFMT_TWIDDLED 0x80u
/* Word A nibble 7 is the vendor's XRGB8888 code, but on this board it does not
 * decode a 32-bit X8R8G8B8 texel: 0x004080c0 samples as 0xc00040.  Until that
 * layout is understood, X8 sources keep using ARGB8888 with opaque alpha. */

struct drm_kyro_render_state {
	u32 handle, width, height, pitch;
	u32 clear_argb, clear_depth; /* depth is IEEE binary32 in [0,1] */
	u32 clear_stencil, triangle_count;
	u64 triangles;
	u64 state; /* one drm_kyro_state, applies to the entire scene */
	u64 texture; /* packed rows in texture_format, copied before submission */
	u32 texture_width, texture_height;
	u32 depth_offset; /* optional D28S4 output in the same GEM, pitch as color */
	u32 texture_format; /* KYRO_TEXFMT_*, zero being ARGB8888 */
};

/* KYRO_CAP_MULTITEX adds exactly one second texture stage. Stage zero uses
 * render/state unchanged. Stage one consumes its own UV set and the previous
 * stage's result. Texture pointers contain packed ARGB8888 levels as above.
 */
struct drm_kyro_texture_stage {
	u64 texture;
	u32 width, height;
	u32 flags; /* only MIP_MASK, LOD_BIAS_MASK and ANISOTROPY */
	u32 texture_env; /* REPLACE, MODULATE or ADD */
	u32 wrap_u, wrap_v, filter;
	u32 texture_format; /* KYRO_TEXFMT_*, zero being ARGB8888 */
};
struct drm_kyro_triangle_specular {
	u32 argb[3]; /* offset colour per vertex; the alpha byte is ignored */
};
struct drm_kyro_triangle_uv {
	struct { u32 u, v; } v[3]; /* IEEE binary32 normalized coordinates */
};
struct drm_kyro_render_multitex {
	struct drm_kyro_render_state render;
	struct drm_kyro_texture_stage stage;
	u64 uv; /* triangle_count drm_kyro_triangle_uv records */
};

/* Three and four texture stages.  The direct path takes no UV-set map word:
 * UV set i feeds stage i, the state block is 1 + 3N DWORDs and the object
 * carries one UV DWORD per stage per vertex (notes 60.5).  Stage zero lives in
 * render, so stage[] holds stages 1..stage_count-1 and uv[] their coordinates.
 */
#define KYRO_MAX_STAGES 4u
struct drm_kyro_render_stages {
	struct drm_kyro_render_state render;
	u32 stage_count; /* 2..KYRO_MAX_STAGES */
	u32 pad;
	struct drm_kyro_texture_stage stage[KYRO_MAX_STAGES - 1];
	u64 uv[KYRO_MAX_STAGES - 1]; /* triangle_count drm_kyro_triangle_uv each */
};

/* KYRO_CAP_COMBINER exposes the complete, independently programmable RGB and
 * alpha sum-of-products unit without exposing a raw hardware word.  Each half
 * computes c0(S0)*c1(S1) + c2(S2)*c3(S3), optionally subtracts 0.5, then
 * applies the selected output mode.  complement bit N selects 1-SN.
 *
 * RGB S0/S2 accept selectors 0..7: PRIMARY, PREVIOUS, TEXTURE, CONSTANT,
 * followed by the same four sources with alpha replicated.  Other slots accept
 * selectors 0..3.  S1 maps those to PRIMARY, PREVIOUS, TEXTURE, ONE; RGB S3
 * maps them to CONSTANT, PREVIOUS, TEXTURE, ONE.  The kernel validates every
 * slot width and constructs the command word.  constant_argb is converted to
 * A6R5G5B5.
 */
#define KYRO_COMBINE_PRIMARY 0
#define KYRO_COMBINE_PREVIOUS 1
#define KYRO_COMBINE_TEXTURE 2
#define KYRO_COMBINE_CONSTANT 3
#define KYRO_COMBINE_REPLICATE_ALPHA 4
#define KYRO_COMBINE_X1 0
#define KYRO_COMBINE_X2 1
#define KYRO_COMBINE_X4 2
#define KYRO_COMBINE_INVERT 3
struct drm_kyro_combine_half {
	u8 source[4]; /* S0, S1, S2, S3 */
	u8 complement; /* bits 0..3 correspond to S0..S3 */
	u8 bias;
	u8 mode;
	u8 reserved;
};

struct drm_kyro_combiner {
	struct drm_kyro_combine_half rgb;
	struct drm_kyro_combine_half alpha;
};

/* stage_count is one or two.  For one stage, stage/uv in render must be zero.
 * For two stages, render has the same texture and UV meaning as MULTITEX.
 * The constant colour is shared by all stages, matching the object header.
 */
struct drm_kyro_render_combiner {
	struct drm_kyro_render_multitex render;
	struct drm_kyro_combiner combine[2];
	u32 constant_argb;
	u32 stage_count;
	u32 reserved[2];
};

/* Submit compatible untextured state scenes as one transaction.  KYRO II's
 * private color surfaces are ping-ponged between scenes and depth remains in
 * its private surface; only the first input and final output cross PCI.  This
 * is a scheduling ABI, not an additional graphics feature.  render supplies
 * the common target and state and must have zero triangle_count/triangles.
 */
#define KYRO_MAX_BATCH_SCENES 16
struct drm_kyro_batch_scene {
	u32 triangle_count;
	u32 reserved;
	u64 triangles;
};
struct drm_kyro_render_state_batch {
	struct drm_kyro_render_state render;
	u64 scenes; /* scene_count drm_kyro_batch_scene records */
	u32 scene_count;
	u32 flags;
	u32 reserved[2];
};

/* KYRO_CAP_RENDER_CHAIN submits heterogeneous scenes as one transaction.
 * Every scene carries its own state, texture stages and combiner.  Color
 * ping-pongs between the private surfaces and depth/stencil stays in private
 * VRAM, so only the initial input and the final output cross PCI.  Textures
 * are named by table index; each is copied and converted once per chain and
 * stays resident in the private pool while it has space.  Everything is copied
 * and validated before the hardware is touched; failure leaves the GEM object
 * unchanged.  Scene state must not carry LOAD bits: the chain header selects
 * whether color and depth are loaded from the GEM object or cleared.
 */
#define KYRO_CHAIN_MAX_SCENES 1024
#define KYRO_CHAIN_MAX_TEXTURES 1024
#define KYRO_CHAIN_MAX_TRIANGLES 65536
#define KYRO_CHAIN_MAX_TEXTURE_BYTES (32u << 20)
#define KYRO_CHAIN_TEXTURE_MIPMAP (1u << 0) /* complete chain, twiddled */
#define KYRO_CHAIN_SCENE_COMBINER (1u << 0)
/* Chain flags besides LOAD_COLOR/LOAD_DEPTH.  KEEP_DEPTH leaves the final
 * depth/stencil private to this handle instead of copying it to GEM.
 * RESIDENT_DEPTH continues from the depth kept by this handle's previous
 * chain, or loads it from GEM when none is kept.  The kernel preserves kept
 * depth across other clients' work; DRM_KYRO_DEPTH_SYNC returns it to GEM.
 */
/* Hardware scissor: the chain's objects are masked to scissor[] by class-11
 * mask objects, as the vendor's draw masks do (notes 18.19.1). */
#define KYRO_CHAIN_SCISSOR (1u << 18)
/* Hardware fog.  fog_table is 128 DWORDs for registers 0x400-0x5FC, each
 * holding two adjacent blend weights the hardware interpolates between, and
 * fog_scale is register 0x640.  The fog colour is not a register: it is
 * latched by a class-01 object emitted last in every tile (notes 3.3.2 and
 * the SendSpecialObject derivation).  Scenes opt in per object with
 * KYRO_STATE_FOG. */
#define KYRO_CHAIN_FOG (1u << 19)
#define KYRO_FOG_TABLE_DWORDS 128u
#define KYRO_CHAIN_KEEP_DEPTH (1u << 16)
#define KYRO_CHAIN_RESIDENT_DEPTH (1u << 17)
#define KYRO_CHAIN_FLAGS (KYRO_STATE_LOAD_COLOR | KYRO_STATE_LOAD_DEPTH | \
			  KYRO_CHAIN_KEEP_DEPTH | KYRO_CHAIN_RESIDENT_DEPTH | \
			  KYRO_CHAIN_SCISSOR | KYRO_CHAIN_FOG)
struct drm_kyro_chain_texture {
	u64 texture; /* packed rows in `format`, level 0 through 1x1 if MIPMAP */
	u32 width, height;
	u32 flags;
	u32 format; /* KYRO_TEXFMT_*; zero is ARGB1555, so senders must set it */
	/* Nonzero names immutable contents; the kernel keeps them in VRAM for
	 * later chains of the same file and then skips the upload. */
	u64 key;
};
struct drm_kyro_chain_scene {
	struct drm_kyro_state state;
	/* Stage one semantics as for MULTITEX; texture/width/height are zero. */
	struct drm_kyro_texture_stage stage;
	struct drm_kyro_combiner combine[2]; /* only with SCENE_COMBINER */
	u64 triangles; /* drm_kyro_triangle_state[triangle_count] */
	u64 uv; /* drm_kyro_triangle_uv[triangle_count] for two stages */
	u64 specular; /* drm_kyro_triangle_specular[triangle_count] with SPECULAR */
	u32 triangle_count;
	u32 stage_count; /* 0 untextured, 1 or 2 */
	u32 texture[2]; /* table index of each used stage */
	u32 constant_argb;
	u32 flags;
};
struct drm_kyro_render_chain {
	u32 handle, width, height, pitch;
	u32 clear_argb, clear_depth, clear_stencil;
	u32 flags; /* KYRO_CHAIN_FLAGS */
	u32 depth_offset; /* D28S4 in depth_handle; required when a scene uses it */
	u32 scene_count, texture_count;
	u32 depth_handle; /* object holding depth, 0 for handle; kept depth follows it */
	u64 scenes; /* drm_kyro_chain_scene[scene_count] */
	u64 textures; /* drm_kyro_chain_texture[texture_count] */
	u32 scissor[4]; /* x0, y0, x1, y1, exclusive, with KYRO_CHAIN_SCISSOR */
	u32 fog_argb;	  /* fog colour, RGB used, with KYRO_CHAIN_FOG */
	u32 fog_scale;  /* register 0x640: 65535/zmax, unbiased exponent */
	u64 fog_table;  /* 128 DWORDs for the fog LUT */
};

/* Copy depth kept by KYRO_CHAIN_KEEP_DEPTH into handle at depth_offset with
 * the given pitch, then release it.  Without kept depth GEM is already
 * current and nothing is copied.
 */
struct drm_kyro_depth_sync {
	u32 handle, pitch, depth_offset, reserved;
};

/* Vendor ComplexSceneMode bookkeeping.  This descriptor deliberately has no
 * kickoff or MMIO fields: the firmware-owned API table supplies those.  It
 * is reserved for a future guarded ioctl once the tail-link encoding is
 * validated on KYRO II hardware. */
#define KYRO_COMPLEX_SCENE_SET_COUNT 2
struct drm_kyro_complex_scene_set {
	u64 control;		/* control stream / ExBuffer GPU address */
	u64 vertex1;		/* VERTEX1 stream GPU address */
	u64 vertex2;		/* VERTEX2 stream GPU address */
	u64 tail_device;	/* final dword of the 32 KiB tail arena */
	u64 tail_cpu;		/* CPU mapping of that final dword */
	u32 control_dwords;
	u32 vertex1_dwords;
	u32 vertex2_words;
	u32 flags;
	u32 reserved[4];
};

/* Read-only complex-scene retirement query.  The status word is owned by the
 * firmware/TA and is not supplied by userspace.  Until the firmware service
 * table kickoff is wired up, the driver reports UNAVAILABLE rather than
 * fabricating a status from unrelated MMIO registers. */
#define KYRO_COMPLEX_QUERY_UNAVAILABLE (1u << 0)
#define KYRO_COMPLEX_QUERY_DONE        (1u << 1)
#define KYRO_COMPLEX_QUERY_OVERFLOW    (1u << 2)
#define KYRO_COMPLEX_QUERY_ERROR       (1u << 3)
struct drm_kyro_complex_status {
	u32 set;
	u32 flags;
	u32 status;
	u32 status_offset;
	u32 reserved[4];
};

} // namespace fb::kyro
