// KYRO II state encoder: texture layouts, ISP and TSP words, combiners, chain and merged scenes: René Rebe's kyro_state.h of the Linux KYRO driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/powervr-kyro/kyro_scene.h"

namespace fb::kyro {

#define KYRO_DEPTH_BASE 0xb80000u
#define KYRO_TEXTURE_BASE 0xe90000u
#define KYRO_STATE_DWORD 704u

/* §§47.5-47.6: level 0 first, axes floor at one, no level padding.
 * Call only after validating power-of-two dimensions <=512.
 */
/* Hardware word A nibble and texel size for each KYRO_TEXFMT_*. */
static inline u32 kyro_texfmt_nibble(u32 format)
{
	static const u8 nibble[KYRO_TEXFMT_COUNT] = { 6, 1, 0, 2, 5, 4, 13 };

	format &= ~KYRO_TEXFMT_TWIDDLED;
	return format < KYRO_TEXFMT_COUNT ? nibble[format] : 6;
}

/* The sampler never fetches a single-byte texture linearly: measured across
 * byte values and row pitches, a linear L8 surface returns a fixed colour
 * unrelated to its texels while the identical data twiddled samples correctly.
 * Word B's stride field is what selects linear, and a zero stride means
 * twiddled - the same encoding compressed blocks use - so L8 is always
 * twiddled and carries no stride. */
static inline int kyro_texfmt_twiddled(u32 format)
{
	return (format & KYRO_TEXFMT_TWIDDLED) || format == KYRO_TEXFMT_L8 || format == KYRO_TEXFMT_DXT1;
}

static inline u32 kyro_texfmt_bytes(u32 format)
{
	format &= ~KYRO_TEXFMT_TWIDDLED;
	if (format == KYRO_TEXFMT_ARGB8888)
		return 4;
	return format == KYRO_TEXFMT_L8 ? 1 : 2;
}

static inline u32 kyro_texture_texels(u32 w, u32 h, int mip)
{
	u32 count = 0;

	for (;;) {
		count += w * h;
		if (!mip || (w == 1 && h == 1))
			return count;
		if (w > 1)
			w >>= 1;
		if (h > 1)
			h >>= 1;
	}
}

/* DXT1 addresses 4x4 blocks of 8 bytes; every mip level below 4x4 still
 * occupies one whole block. */
static inline u32 kyro_texture_blocks(u32 w, u32 h, int mip)
{
	u32 count = 0, bw, bh;

	for (;;) {
		bw = w >> 2;
		bh = h >> 2;
		count += (bw ? bw : 1) * (bh ? bh : 1);
		if (!mip || (w == 1 && h == 1))
			return count;
		if (w > 1)
			w >>= 1;
		if (h > 1)
			h >>= 1;
	}
}

/* Bytes of caller-supplied texels for one texture, before twiddling. */
static inline u32 kyro_texture_source_bytes(u32 w, u32 h, int mip,
					      u32 format)
{
	if (format == KYRO_TEXFMT_DXT1)
		return kyro_texture_blocks(w, h, mip) * 8;
	return kyro_texture_texels(w, h, mip) * kyro_texfmt_bytes(format);
}

static inline u32 kyro_texture_upload_bytes_fmt(u32 w, u32 h, int mip,
						 u32 format)
{
	u32 texel = kyro_texfmt_bytes(format);

	if (format == KYRO_TEXFMT_DXT1)
		return kyro_texture_blocks(w, h, mip) * 8;
	if (mip)
		return (kyro_texture_texels(w, h, 1) * texel + 7) & ~7u;
	if (kyro_texfmt_twiddled(format))
		return (w * h * texel + 7) & ~7u;
	return ((w + 31) & ~31u) * h * texel;
}

static inline u32 kyro_texture_upload_bytes(u32 w, u32 h, int mip)
{
	return kyro_texture_upload_bytes_fmt(w, h, mip, KYRO_TEXFMT_ARGB8888);
}

/* Morton order, V bit first. After one axis ends, the other continues
 * contiguously. This also handles the non-square tail levels down to 1x1.
 */
static inline u32 kyro_twiddle_index(u32 x, u32 y, u32 w, u32 h)
{
	u32 index = 0, out = 0, bit;

	for (bit = 0; (1u << bit) < w || (1u << bit) < h; bit++) {
		if ((1u << bit) < h)
			index |= ((y >> bit) & 1) << out++;
		if ((1u << bit) < w)
			index |= ((x >> bit) & 1) << out++;
	}
	return index;
}

/* As kyro_texture_build(), for the single-byte format. */
static inline void kyro_texture_build8(u8 *dst, const u8 *src,
				       u32 w, u32 h, int mip)
{
	u32 x, y;

	for (;;) {
		/* Always twiddled: the sampler cannot fetch this format linearly. */
		for (y = 0; y < h; y++)
			for (x = 0; x < w; x++)
				dst[kyro_twiddle_index(x, y, w, h)] = src[y * w + x];
		if (!mip || (w == 1 && h == 1))
			return;
		dst += w * h;
		src += w * h;
		if (w > 1)
			w >>= 1;
		if (h > 1)
			h >>= 1;
	}
}

/* As kyro_texture_build(), for the 16-bit formats. */
static inline void kyro_texture_build16(u16 *dst, const u16 *src,
					u32 w, u32 h, int mip)
{
	u32 x, y, pitch;

	for (;;) {
		pitch = (w + 31) & ~31u;
		for (y = 0; y < h; y++)
			for (x = 0; x < w; x++)
				dst[mip ? kyro_twiddle_index(x, y, w, h) : y * pitch + x] =
					src[y * w + x];
		if (!mip || (w == 1 && h == 1))
			return;
		dst += w * h;
		src += w * h;
		if (w > 1)
			w >>= 1;
		if (h > 1)
			h >>= 1;
	}
}

/* dst is zeroed and has kyro_texture_upload_bytes() bytes. src has
 * kyro_texture_texels()*4 bytes, with tightly packed row-major levels.
 */
static inline void kyro_texture_build(u32 *dst, const u32 *src,
				      u32 w, u32 h, int mip)
{
	u32 x, y, pitch;

	for (;;) {
		pitch = (w + 31) & ~31u;
		for (y = 0; y < h; y++)
			for (x = 0; x < w; x++)
				dst[mip ? kyro_twiddle_index(x, y, w, h) : y * pitch + x] =
					src[y * w + x];
		if (!mip || (w == 1 && h == 1))
			return;
		dst += w * h;
		src += w * h;
		if (w > 1)
			w >>= 1;
		if (h > 1)
			h >>= 1;
	}
}

/* Morton order runs over the block grid for DXT1, with 8-byte elements.  A
 * non-zero stride does not make a compressed texture linear the way it does an
 * uncompressed one - measured, the sampler twiddles regardless - so the block
 * grid is always twiddled and word B carries no stride. */
static inline void kyro_texture_build_dxt1(u64 *dst, const u64 *src,
					   u32 w, u32 h, int mip)
{
	u32 x, y, bw, bh;

	for (;;) {
		bw = w >> 2 ? w >> 2 : 1;
		bh = h >> 2 ? h >> 2 : 1;
		for (y = 0; y < bh; y++)
			for (x = 0; x < bw; x++)
				dst[kyro_twiddle_index(x, y, bw, bh)] =
					src[y * bw + x];
		if (!mip || (w == 1 && h == 1))
			return;
		dst += bw * bh;
		src += bw * bh;
		if (w > 1)
			w >>= 1;
		if (h > 1)
			h >>= 1;
	}
}

/* Twiddle one texture of any supported format into its upload buffer. */
static inline void kyro_texture_build_fmt(void *dst, const void *src,
					  u32 w, u32 h, int mip, u32 format)
{
	if (format == KYRO_TEXFMT_DXT1) {
		kyro_texture_build_dxt1((u64 *)dst, (const u64 *)src, w, h, mip);
		return;
	}
	switch (kyro_texfmt_bytes(format)) {
	case 1:
		kyro_texture_build8((u8 *)dst, (const u8 *)src, w, h, mip);
		break;
	case 2:
		kyro_texture_build16((u16 *)dst, (const u16 *)src, w, h, mip);
		break;
	default:
		kyro_texture_build((u32 *)dst, (const u32 *)src, w, h, mip);
		break;
	}
}

struct kyro_render_layout {
	u32 target, depth, texture, texture2, background, end;
};

/* Private arena only: neither addresses nor arena offsets come from userspace.
 * Normal clear jobs retain their established layout. Load jobs pack the actual
 * surfaces, including a background snapshot, after the fixed RA/PB allocation.
 * Call after dimension/count validation, before copying any user memory.
 */
static inline int kyro_render_layout_extra(const struct drm_kyro_render_state *r,
				     const struct drm_kyro_state *s, u32 extra,
				     struct kyro_render_layout *l)
{
	u32 pitch = ((r->width + 31) & ~31u) * 4;
	u32 height = (r->height + 15) & ~15u;
	u32 tex_bytes = s->flags & KYRO_STATE_TEXTURE ?
		kyro_texture_upload_bytes_fmt(r->texture_width, r->texture_height,
					      s->flags & KYRO_STATE_MIP_MASK,
					      r->texture_format) : 0;
	u32 ds = s->flags & (KYRO_STATE_DEPTH | KYRO_STATE_STENCIL);

	*l = kyro_render_layout{};
	l->target = 0x880000;
	l->depth = KYRO_DEPTH_BASE;
	l->texture = KYRO_TEXTURE_BASE;
	if (!extra && !(s->flags & (KYRO_STATE_LOAD_COLOR | KYRO_STATE_LOAD_DEPTH))) {
		l->end = KYRO_TEXTURE_BASE + tex_bytes;
		return l->end <= 0x1000000;
	}
	l->end = l->target + pitch * height;
	l->depth = l->end;
	if (ds)
		l->end += pitch * (height + 16);
	l->texture = l->end;
	l->end = (l->end + tex_bytes + 127) & ~127u;
	l->texture2 = l->end;
	l->end = (l->end + extra + 127) & ~127u;
	l->background = l->end;
	if (s->flags & KYRO_STATE_LOAD_COLOR)
		l->end += pitch * height;
	return l->end <= 0x1000000;
}

static inline int kyro_render_layout(const struct drm_kyro_render_state *r,
				     const struct drm_kyro_state *s,
				     struct kyro_render_layout *l)
{
	return kyro_render_layout_extra(r, s, 0, l);
}

static inline u32 kyro_uv_half(u32 bits)
{
	u32 sign = (bits >> 16) & 0x8000;
	u32 m = (bits & 0x7fffff) | 0x800000;
	int e = (int)((bits >> 23) & 255) - 126;

	if (!(bits & 0x7fffffff) || e < -11)
		return sign;
	if (e > 15)
		return sign | 0x7fff;
	if (e >= 1)
		return sign | ((u32)e << 11) | ((m >> 12) & 0x7ff);
	return sign | (m >> (13 - e));
}

/* D28S4 codec: normal positive values follow libSGLMID7B 0x7eb0.
 * Normalize the vendor's explicit zero marker on readback; the vendor's
 * unpacker wraps its exponent and incorrectly returns a small positive value.
 */
static inline u32 kyro_depth_pack(u32 bits, u32 stencil)
{
	u32 exp = (bits >> 23) & 255;

	if (!(bits & 0x7fffffff))
		return 0x80800000u | stencil;
	if (bits >> 31)
		return 0x80000000u | stencil;
	return (((exp - 101) & 511) << 23) | ((bits >> 1) & 0x3ffff0) | stencil;
}

static inline u32 kyro_depth_unpack(u32 word)
{
	int exp = (int)(word >> 23);

	if (exp == 257 || exp == 511)
		return 0;
	if (exp & 256)
		exp -= 512;
	exp += 101;
	if (exp <= 0)
		return 0;
	if (exp >= 255)
		exp = 254;
	return ((u32)exp << 23) | ((word & 0x3ffff0) << 1) |
	       ((word & 0x400000) << 9);
}

/* layout selects the compact single-scene arena check; chains size their
 * own arena and pass 0. */
static inline int kyro_state_valid_layout(const struct drm_kyro_render_state *r,
					  const struct drm_kyro_state *s,
					  const struct drm_kyro_triangle_state *tri,
					  int layout_check)
{
	unsigned int i, j;
	u32 ds = s->flags & (KYRO_STATE_DEPTH | KYRO_STATE_STENCIL);
	struct kyro_render_layout layout;

	if (!r->width || r->width > KYRO_MAX_WIDTH || !r->height ||
	    r->height > KYRO_MAX_HEIGHT || r->pitch < r->width * 4 ||
	    r->pitch > KYRO_MAX_WIDTH * 4 || (r->pitch & 3) ||
	    r->texture_format >= KYRO_TEXFMT_COUNT ||
	    r->triangle_count > KYRO_MAX_TRIANGLES || r->clear_depth > 0x3f800000 ||
	    r->clear_stencil > 15 || (s->flags & ~KYRO_STATE_FLAGS) || s->reserved ||
	    s->depth_func > 7 || s->alpha_func > 7 || s->alpha_ref > 255 ||
	    s->blend_src > 7 || s->blend_dst > 7 || s->stencil_func > 7 ||
	    s->stencil_fail > 7 || s->stencil_zfail > 7 || s->stencil_zpass > 7 ||
	    s->stencil_ref > 15 || s->stencil_compare_mask > 15 ||
	    s->stencil_write_mask > 15 || s->texture_env > KYRO_TEX_ADD ||
	    s->wrap_u > 2 || s->wrap_v > 2 || s->filter > 1)
		return 0;
	if ((s->flags & KYRO_STATE_LOAD_DEPTH) && !ds)
		return 0;
	/* Bit 21 biases the trilinear LOD a whole level instead of filtering
	 * anisotropically, so the two cannot be combined (notes: measured). */
	if ((s->flags & KYRO_STATE_ANISOTROPY) &&
	    (!(s->flags & KYRO_STATE_TEXTURE) || !s->filter ||
	     (s->flags & KYRO_STATE_MIP_LINEAR)))
		return 0;
	if ((s->flags & KYRO_STATE_MIP_MASK) == KYRO_STATE_MIP_MASK ||
	    ((s->flags & KYRO_STATE_MIP_MASK) && !(s->flags & KYRO_STATE_TEXTURE)) ||
	    ((s->flags & KYRO_STATE_LOD_BIAS_MASK) && !(s->flags & KYRO_STATE_MIP_MASK)))
		return 0;
	if ((s->flags & KYRO_STATE_DEPTH_WRITE) && !(s->flags & KYRO_STATE_DEPTH))
		return 0;
	if ((s->flags & KYRO_STATE_STENCIL) && s->alpha_func != KYRO_COMPARE_ALWAYS)
		return 0;
	if (ds ? ((r->depth_offset & 3) || r->depth_offset < r->pitch * r->height) :
	    r->depth_offset != 0)
		return 0;
	if (s->flags & KYRO_STATE_TEXTURE) {
		if (!r->texture || r->texture_width < 8 || r->texture_height < 8 ||
		    r->texture_width > KYRO_MAX_TEXTURE_SIZE ||
		    r->texture_height > KYRO_MAX_TEXTURE_SIZE ||
		    (r->texture_width & (r->texture_width - 1)) ||
		    (r->texture_height & (r->texture_height - 1)))
			return 0;
	} else if (r->texture || r->texture_width || r->texture_height) {
		return 0;
	}
	if (layout_check && !kyro_render_layout(r, s, &layout))
		return 0;
	if (r->triangle_count && !tri)
		return 0;
	for (i = 0; i < r->triangle_count; i++) {
		for (j = 0; j < 3; j++) {
			const struct drm_kyro_vertex_state *v = &tri[i].v[j];

			if (v->x > (r->width << 16) || v->y > (r->height << 16) ||
			    v->z > 0x3f800000 || v->rhw < 0x33800000 || v->rhw > 0x47800000 ||
			    (v->u & 0x7fffffff) > 0x47000000 ||
			    (v->v & 0x7fffffff) > 0x47000000)
				return 0;
		}
	}
	return kyro_scene_storage_valid_vertices(r->width, r->height,
						 r->triangle_count, 20, tri,
						 sizeof(*tri), sizeof(tri->v[0]));
}

static inline int kyro_state_valid(const struct drm_kyro_render_state *r,
				    const struct drm_kyro_state *s,
				    const struct drm_kyro_triangle_state *tri)
{
	return kyro_state_valid_layout(r, s, tri, 1);
}

/* Fold boundary comparisons as the vendor material handler does. */
static inline u32 kyro_alpha_func(const struct drm_kyro_state *s)
{
	if (!s->alpha_func || (s->alpha_func == 1 && !s->alpha_ref) ||
	    (s->alpha_func == 4 && s->alpha_ref == 255))
		return 0;
	if (s->alpha_func == 7 || (s->alpha_func == 6 && !s->alpha_ref) ||
	    (s->alpha_func == 3 && s->alpha_ref == 255))
		return 7;
	return s->alpha_func;
}

static inline u32 kyro_isp_state(const struct drm_kyro_state *s)
{
	u32 cls = s->blend_src == 1 && !s->blend_dst ? 0 : 1;
	u32 word;

	if (kyro_alpha_func(s) != KYRO_COMPARE_ALWAYS)
		cls = 2;
	word = (cls << 30) | (1u << 26);
	word |= (s->flags & KYRO_STATE_DEPTH) ? s->depth_func << 27 : 7u << 27;
	if (!(s->flags & KYRO_STATE_DEPTH_WRITE))
		word |= 1u << 24;
	if (s->flags & KYRO_STATE_COLOR_DISABLE)
		word |= 1u << 25;
	if (s->flags & KYRO_STATE_STENCIL)
		word |= (s->stencil_func << 21) | (s->stencil_fail << 18) |
			(s->stencil_zfail << 15) | (s->stencil_zpass << 12) |
			(s->stencil_compare_mask << 8) | (s->stencil_write_mask << 4) |
			s->stencil_ref;
	else
		word |= 7u << 21;
	/* NEVER is a degenerate alpha test, not a punch-through comparison. */
	if (!kyro_alpha_func(s))
		word = (word & 0x3fffffffu) | 0x03000000;
	return word;
}

/* Restore tile color through an ordinary full-coverage textured background.
 * Its Z/stencil writes stay disabled so the independently loaded surface is
 * preserved. UVs use declared power-of-two dimensions and the actual pitch;
 * The 1:1 quad follows pmx2.o:0x4903-0x4a13 (vendor byte-copy test).
 * NPOT extent/stride generalization still requires the physical load tests.
 */
static inline void kyro_load_background(u32 *pb, const struct drm_kyro_render_state *r,
					u32 address)
{
	u32 wl = 3, hl = 3, i, dw = 22;
	u32 umax, vmax;

	while ((1u << wl) < r->width)
		wl++;
	while ((1u << hl) < r->height)
		hl++;
	umax = kyro_uv_half(kyro_fixed_float(r->width << (16 - wl)));
	vmax = kyro_uv_half(kyro_fixed_float(r->height << (16 - hl)));
	pb[0] = 0xe0000000;
	pb[1] = 0xa0060000 | ((wl - 3) << 25) | ((hl - 3) << 22);
	pb[2] = 0x0e000000 | (((r->width + 31) / 32) << 19) | (address >> 7);
	pb[3] = 0xd6087610;
	pb[4] = 0x22104000;
	pb[5] = 0x39e00000;
	/* Geometry at pb[6..21] was built by kyro_scene_build. */
	for (i = 0; i < 4; i++) {
		pb[dw++] = 0xffffffff;
		pb[dw++] = (i >= 2 ? umax << 16 : 0) | ((i & 1) ? 0 : vmax);
	}
}

/* Stage-zero state block of one request, with its texture at texture. */
static inline void kyro_state_words(const struct drm_kyro_render_state *r,
				    const struct drm_kyro_state *s, u32 texture,
				    u32 w[4])
{
	u32 i, ucode = 0, vcode = 0;

	w[0] = (kyro_alpha_func(s) << 29) | (s->alpha_ref << 21);
	w[1] = 0;
	w[2] = 0;
	w[3] = 0xc6086610;
	if (!(s->flags & KYRO_STATE_TEXTURE))
		return;
	for (i = r->texture_width; i > 8; i >>= 1)
		ucode++;
	for (i = r->texture_height; i > 8; i >>= 1)
		vcode++;
	w[1] = (s->wrap_u << 30) | (s->wrap_v << 28) | (ucode << 25) | (vcode << 22) |
		(kyro_texfmt_nibble(r->texture_format) << 16);
	if (s->flags & KYRO_STATE_ANISOTROPY)
		w[1] |= 1u << 21;
	w[2] = (s->filter << 31) | (texture >> 7);
	if (s->flags & KYRO_STATE_MIP_MASK)
		w[2] |= (s->flags & KYRO_STATE_MIP_LINEAR ? 1u << 30 : 1u << 29) |
			(((s->flags & KYRO_STATE_LOD_BIAS_MASK) >>
			  KYRO_STATE_LOD_BIAS_SHIFT) << 25);
	else
		w[2] |= 0x0e000000 | (kyro_texfmt_twiddled(r->texture_format) ? 0 :
				      ((r->texture_width + 31) / 32) << 19);
	/* Trilinear changes passes, not stages or vertex record length.
	 * MODULATE multiplies alpha as well as RGB (not the old harness's
	 * texture-alpha-only 0x86087610). §58: S0*TSP's S1 in both halves.
	 */
	w[3] = s->texture_env == KYRO_TEX_REPLACE ? 0xd6087610 :
		s->texture_env == KYRO_TEX_MODULATE ? 0x86084610 :
		s->texture_env == KYRO_TEX_DECAL ? 0xb1846610 : 0xd6004610;
}

/* One-stage object control word naming the state block at state_dw. */
static inline u32 kyro_state_control(const struct drm_kyro_state *s, u32 state_dw)
{
	u32 passes = s->flags & KYRO_STATE_TEXTURE ?
		(s->flags & KYRO_STATE_MIP_LINEAR ? 2 : 1) : 0;

	/* Control bits 25:24 are the fog mode; 10 disables it, and an object to
	 * be fogged clears them (notes 20.13.16). */
	return (s->blend_src << 29) | (s->blend_dst << 26) |
	       ((s->flags & KYRO_STATE_FOG) ? 0x00300000 : 0x02300000) |
	       ((s->flags & KYRO_STATE_SPECULAR) ? 1u << 22 : 0) |
	       (passes << 14) | state_dw;
}

/* One-stage object record: 20 DWORDs textured, 17 untextured. */
static inline void kyro_state_record(u32 *dw, u32 control, u32 isp,
				     const struct drm_kyro_triangle_state *t, int textured,
				     const struct drm_kyro_triangle_specular *spec)
{
	u32 j;

	*dw++ = control;
	*dw++ = isp;
	for (j = 0; j < 3; j++) {
		*dw++ = kyro_fixed_float(t->v[j].x);
		*dw++ = kyro_fixed_float(t->v[j].y);
		*dw++ = t->v[j].z;
		*dw++ = t->v[j].rhw;
	}
	/* The offset colour sits between the diffuse colour and the UVs; the
	 * other order renders incoherently (notes 20.13.20). */
	for (j = 0; j < 3; j++) {
		*dw++ = t->v[j].argb;
		if (spec)
			*dw++ = spec->argb[j];
		if (textured)
			*dw++ = (kyro_uv_half(t->v[j].u) << 16) | kyro_uv_half(t->v[j].v);
	}
}

// The legacy render record the tile-list builder takes
static inline struct drm_kyro_render kyro_lists_render(const struct drm_kyro_render_state *r)
{
	struct drm_kyro_render lr = {};

	lr.width = r->width;
	lr.height = r->height;
	lr.pitch = r->pitch;
	lr.triangle_count = r->triangle_count;
	return lr;
}

static inline void kyro_state_build(u32 *ra, u32 base,
				    const struct drm_kyro_render_state *r,
				    const struct drm_kyro_state *s,
				    const struct drm_kyro_triangle_state *tri)
{
	struct drm_kyro_triangle *legacy =
		(struct drm_kyro_triangle *)(ra + KYRO_SCENE_SCRATCH_DWORD);
	struct drm_kyro_render lr = {};
	u32 *pb = ra + KYRO_SCENE_PB_OFFSET / 4;
	u32 control = kyro_state_control(s, KYRO_STATE_DWORD), isp = kyro_isp_state(s);
	u32 i, j;
	struct kyro_render_layout layout;

	lr.width = r->width;
	lr.height = r->height;
	lr.pitch = r->pitch;
	lr.clear_argb = r->clear_argb;
	lr.triangle_count = r->triangle_count;

	kyro_render_layout(r, s, &layout);

	for (i = 0; i < r->triangle_count; i++)
		for (j = 0; j < 3; j++)
			legacy[i].v[j] = drm_kyro_vertex{tri[i].v[j].x, tri[i].v[j].y, tri[i].v[j].argb, 0};
	kyro_scene_build(ra, base, &lr, legacy);
	if (s->flags & KYRO_STATE_LOAD_COLOR)
		kyro_load_background(pb, r, layout.background);
	kyro_state_words(r, s, layout.texture, pb + KYRO_STATE_DWORD);
	for (i = 0; i < r->triangle_count; i++)
		kyro_state_record(pb + kyro_scene_object_dword(r->triangle_count, 20) + i * 20,
				  control, isp, &tri[i], !!(s->flags & KYRO_STATE_TEXTURE),
				  nullptr);
}
/* Two stages need 23 DWORDs per triangle, rounded to a 24-DWORD slot.
 * Their seven-DWORD state block stays in the eleven-bit state-address window;
 * large scenes place their object records above that window.
 */
#define KYRO_MULTITEX_STATE_DWORD 1024u

static inline int kyro_multitex_valid_layout(const struct drm_kyro_render_multitex *m,
					    const struct drm_kyro_state *s,
					    const struct drm_kyro_triangle_state *tri,
					    const struct drm_kyro_triangle_uv *uv,
					    int layout_check)
{
	const struct drm_kyro_texture_stage *t = &m->stage;
	struct drm_kyro_render_state r = m->render;
	struct drm_kyro_state ts = {};
	ts.alpha_func = 7;
	ts.blend_src = 1;
	struct kyro_render_layout layout;
	u32 i, j, bytes;

	if (!(s->flags & KYRO_STATE_TEXTURE) ||
	    !kyro_state_valid_layout(&r, s, tri, layout_check) ||
	    t->texture_format >= KYRO_TEXFMT_COUNT || (t->flags & ~(KYRO_STATE_MIP_MASK | KYRO_STATE_LOD_BIAS_MASK |
					KYRO_STATE_ANISOTROPY)) ||
	    (t->texture_env != KYRO_TEX_REPLACE && t->texture_env != KYRO_TEX_MODULATE &&
	     t->texture_env != KYRO_TEX_ADD) ||
	    (r.triangle_count ? !uv : m->uv != 0))
		return 0;
	ts.flags = KYRO_STATE_TEXTURE | t->flags;
	ts.wrap_u = t->wrap_u;
	ts.wrap_v = t->wrap_v;
	ts.filter = t->filter;
	r.texture = t->texture;
	r.texture_width = t->width;
	r.texture_height = t->height;
	r.depth_offset = 0;
	r.triangle_count = 0;
	if (!kyro_state_valid_layout(&r, &ts, nullptr, layout_check))
		return 0;
	bytes = kyro_texture_upload_bytes_fmt(t->width, t->height,
					      t->flags & KYRO_STATE_MIP_MASK,
					      t->texture_format);
	if (layout_check && !kyro_render_layout_extra(&m->render, s, bytes, &layout))
		return 0;
	for (i = 0; i < m->render.triangle_count; i++)
		for (j = 0; j < 3; j++)
			if ((uv[i].v[j].u & 0x7fffffff) > 0x47000000 ||
			    (uv[i].v[j].v & 0x7fffffff) > 0x47000000)
				return 0;
	return kyro_scene_storage_valid_vertices(m->render.width, m->render.height,
						 m->render.triangle_count, 24, tri,
						 sizeof(*tri), sizeof(tri->v[0]));
}

/* Two-stage state block: stage zero's words, then stage one's A, B and
 * combine words, with the textures at texture0 and texture1.
 */
/* One secondary stage's {texture A, texture B, combine} triple.  The state
 * block is 1 + 3N DWORDs, so stage i occupies w[1 + 3i] onwards (notes 60.5).
 * Vendor LUTs: RGB at 0x69848/0x69948, alpha at 0x69d98.  A secondary stage
 * uses PREVIOUS, not PRIMARY_COLOR.  ADD multiplies alpha.
 */
static inline void kyro_stage_words(const struct drm_kyro_texture_stage *t,
				    u32 texture, u32 w[3])
{
	u32 i, wl = 0, hl = 0;

	for (i = t->width; i > 8; i >>= 1)
		wl++;
	for (i = t->height; i > 8; i >>= 1)
		hl++;
	w[0] = (t->wrap_u << 30) | (t->wrap_v << 28) | (wl << 25) | (hl << 22) |
		(kyro_texfmt_nibble(t->texture_format) << 16);
	if (t->flags & KYRO_STATE_ANISOTROPY)
		w[0] |= 1u << 21;
	w[1] = (t->filter << 31) | (texture >> 7);
	if (t->flags & KYRO_STATE_MIP_MASK)
		w[1] |= (t->flags & KYRO_STATE_MIP_LINEAR ? 1u << 30 : 1u << 29) |
			(((t->flags & KYRO_STATE_LOD_BIAS_MASK) >>
			  KYRO_STATE_LOD_BIAS_SHIFT) << 25);
	else
		w[1] |= 0x0e000000 | (kyro_texfmt_twiddled(t->texture_format) ? 0 :
				      ((t->width + 31) / 32) << 19);
	w[2] = t->texture_env == KYRO_TEX_REPLACE ? 0xd6087610 :
		t->texture_env == KYRO_TEX_MODULATE ? 0x8e084e10 : 0xd6404e10;
}

static inline void kyro_multitex_words(const struct drm_kyro_render_multitex *m,
				       const struct drm_kyro_state *s, u32 texture0,
				       u32 texture1, u32 w[7])
{
	kyro_state_words(&m->render, s, texture0, w);
	kyro_stage_words(&m->stage, texture1, w + 4);
}

/* State block, control word and object record for two to four stages. */
static inline u32 kyro_stages_state_dwords(u32 stage_count)
{
	return 1 + 3 * stage_count;
}

static inline u32 kyro_stages_object_dwords(u32 stage_count)
{
	return 14 + 3 * (1 + stage_count);
}

static inline void kyro_stages_words(const struct drm_kyro_render_stages *st,
				     const struct drm_kyro_state *s,
				     const u32 *texture, u32 *w)
{
	u32 i;

	kyro_state_words(&st->render, s, texture[0], w);
	for (i = 1; i < st->stage_count; i++)
		kyro_stage_words(&st->stage[i - 1], texture[i], w + 1 + 3 * i);
}

/* Control bits 13:11 hold N - 1 and bits 18:14 the pass count, which is N
 * plus one for each stage asking for a linear mip filter. */
static inline u32 kyro_stages_control(const struct drm_kyro_render_stages *st,
					const struct drm_kyro_state *s, u32 state_dw)
{
	u32 passes = st->stage_count, i;

	passes += !!(s->flags & KYRO_STATE_MIP_LINEAR);
	for (i = 1; i < st->stage_count; i++)
		passes += !!(st->stage[i - 1].flags & KYRO_STATE_MIP_LINEAR);
	return (s->blend_src << 29) | (s->blend_dst << 26) | 0x02300000 |
	       ((st->stage_count - 1) << 11) | (passes << 14) | state_dw;
}

/* UV set i feeds stage i; the direct path carries no UV-set map word. */
static inline void kyro_stages_record(u32 *dw, u32 control, u32 isp,
				      const struct drm_kyro_triangle_state *t,
				      const struct drm_kyro_triangle_uv *const *uvset,
				      u32 index, u32 stage_count)
{
	u32 j, i;

	*dw++ = control;
	*dw++ = isp;
	for (j = 0; j < 3; j++) {
		*dw++ = kyro_fixed_float(t->v[j].x);
		*dw++ = kyro_fixed_float(t->v[j].y);
		*dw++ = t->v[j].z;
		*dw++ = t->v[j].rhw;
	}
	for (j = 0; j < 3; j++) {
		*dw++ = t->v[j].argb;
		*dw++ = (kyro_uv_half(t->v[j].u) << 16) | kyro_uv_half(t->v[j].v);
		for (i = 1; i < stage_count; i++)
			*dw++ = (kyro_uv_half(uvset[i - 1][index].v[j].u) << 16) |
				kyro_uv_half(uvset[i - 1][index].v[j].v);
	}
}

static inline u32 kyro_stages_object_stride(u32 stage_count)
{
	return (kyro_stages_object_dwords(stage_count) + 1) & ~1u;
}

/* Stage zero keeps layout.texture; the rest pack from layout.texture2 on,
 * each 128-byte aligned for the word B address field. */
static inline int kyro_stages_layout(const struct drm_kyro_render_stages *st,
				     const struct drm_kyro_state *s,
				     struct kyro_render_layout *l, u32 *addr)
{
	u32 bytes[KYRO_MAX_STAGES] = {0};
	u32 extra = 0, cursor, i;

	for (i = 1; i < st->stage_count; i++) {
		const struct drm_kyro_texture_stage *t = &st->stage[i - 1];

		bytes[i] = kyro_texture_upload_bytes_fmt(t->width, t->height,
							t->flags & KYRO_STATE_MIP_MASK,
							t->texture_format);
		extra = (extra + bytes[i] + 127) & ~127u;
	}
	if (!kyro_render_layout_extra(&st->render, s, extra, l))
		return 0;
	addr[0] = l->texture;
	cursor = l->texture2;
	for (i = 1; i < st->stage_count; i++) {
		addr[i] = cursor;
		cursor = (cursor + bytes[i] + 127) & ~127u;
	}
	return 1;
}

static inline int kyro_stages_valid(const struct drm_kyro_render_stages *st,
				    const struct drm_kyro_state *s,
				    const struct drm_kyro_triangle_state *tri,
				    const struct drm_kyro_triangle_uv *const *uvset,
				    int layout_check)
{
	struct drm_kyro_render_state r = st->render;
	struct kyro_render_layout layout;
	u32 addr[KYRO_MAX_STAGES];
	u32 i, j, n;

	if (st->stage_count < 2 || st->stage_count > KYRO_MAX_STAGES || st->pad ||
	    !(s->flags & KYRO_STATE_TEXTURE) ||
	    !kyro_state_valid_layout(&r, s, tri, layout_check))
		return 0;
	/* The object table only reserves a fixed base beyond 32 triangles for
	 * the one- and two-stage strides. */
	if (st->render.triangle_count > 32)
		return 0;
	for (i = 1; i < st->stage_count; i++) {
		const struct drm_kyro_texture_stage *t = &st->stage[i - 1];
		struct drm_kyro_state ts = {};
	ts.alpha_func = 7;
	ts.blend_src = 1;
		struct drm_kyro_render_state sr = st->render;

		if (t->texture_format >= KYRO_TEXFMT_COUNT ||
		    (t->flags & ~(KYRO_STATE_MIP_MASK | KYRO_STATE_LOD_BIAS_MASK |
				  KYRO_STATE_ANISOTROPY)) ||
		    (t->texture_env != KYRO_TEX_REPLACE &&
		     t->texture_env != KYRO_TEX_MODULATE &&
		     t->texture_env != KYRO_TEX_ADD) ||
		    (st->render.triangle_count ? !uvset[i - 1] : st->uv[i - 1] != 0))
			return 0;
		ts.flags = KYRO_STATE_TEXTURE | t->flags;
		ts.wrap_u = t->wrap_u;
		ts.wrap_v = t->wrap_v;
		ts.filter = t->filter;
		sr.texture = t->texture;
		sr.texture_width = t->width;
		sr.texture_height = t->height;
		sr.depth_offset = 0;
		sr.triangle_count = 0;
		if (!kyro_state_valid_layout(&sr, &ts, nullptr, layout_check))
			return 0;
		for (n = 0; n < st->render.triangle_count; n++)
			for (j = 0; j < 3; j++)
				if ((uvset[i - 1][n].v[j].u & 0x7fffffff) > 0x47000000 ||
				    (uvset[i - 1][n].v[j].v & 0x7fffffff) > 0x47000000)
					return 0;
	}
	for (i = st->stage_count; i < KYRO_MAX_STAGES; i++)
		if (st->uv[i - 1])
			return 0;
	if (layout_check && !kyro_stages_layout(st, s, &layout, addr))
		return 0;
	return kyro_scene_storage_valid_vertices(st->render.width, st->render.height,
			st->render.triangle_count,
			kyro_stages_object_stride(st->stage_count), tri,
			sizeof(*tri), sizeof(tri->v[0]));
}

static inline void kyro_stages_build(u32 *ra, u32 base,
				     const struct drm_kyro_render_stages *st,
				     const struct drm_kyro_state *s,
				     const struct drm_kyro_triangle_state *tri,
				     const struct drm_kyro_triangle_uv *const *uvset)
{
	const struct drm_kyro_render_state *r = &st->render;
	struct kyro_render_layout layout;
	u32 *pb = ra + KYRO_SCENE_PB_OFFSET / 4;
	u32 stride = kyro_stages_object_stride(st->stage_count);
	u32 addr[KYRO_MAX_STAGES], control, isp = kyro_isp_state(s), i;

	kyro_stages_layout(st, s, &layout, addr);
	control = kyro_stages_control(st, s, KYRO_MULTITEX_STATE_DWORD);
	kyro_state_build(ra, base, r, s, tri);
	if (s->flags & KYRO_STATE_LOAD_COLOR)
		kyro_load_background(pb, r, layout.background);
	kyro_stages_words(st, s, addr, pb + KYRO_MULTITEX_STATE_DWORD);
	for (i = 0; i < r->triangle_count; i++)
		kyro_stages_record(pb + kyro_scene_object_dword(r->triangle_count, stride) +
				   i * stride, control, isp, &tri[i], uvset, i,
				   st->stage_count);
	const struct drm_kyro_render lr = kyro_lists_render(r);

	kyro_scene_build_lists(ra, base, &lr, (const struct drm_kyro_triangle *)(ra + KYRO_SCENE_SCRATCH_DWORD), stride);
}

static inline u32 kyro_multitex_control(const struct drm_kyro_render_multitex *m,
					  const struct drm_kyro_state *s, u32 state_dw)
{
	u32 passes = 2 + !!(s->flags & KYRO_STATE_MIP_LINEAR) +
		!!(m->stage.flags & KYRO_STATE_MIP_LINEAR);

	return (s->blend_src << 29) | (s->blend_dst << 26) | 0x02300800 |
	       (passes << 14) | state_dw;
}

/* Two-stage object record, 23 DWORDs. */
static inline void kyro_multitex_record(u32 *dw, u32 control, u32 isp,
					const struct drm_kyro_triangle_state *t,
					const struct drm_kyro_triangle_uv *uv)
{
	u32 j;

	*dw++ = control;
	*dw++ = isp;
	for (j = 0; j < 3; j++) {
		*dw++ = kyro_fixed_float(t->v[j].x);
		*dw++ = kyro_fixed_float(t->v[j].y);
		*dw++ = t->v[j].z;
		*dw++ = t->v[j].rhw;
	}
	for (j = 0; j < 3; j++) {
		*dw++ = t->v[j].argb;
		*dw++ = (kyro_uv_half(t->v[j].u) << 16) | kyro_uv_half(t->v[j].v);
		*dw++ = (kyro_uv_half(uv->v[j].u) << 16) | kyro_uv_half(uv->v[j].v);
	}
}

static inline int kyro_multitex_valid(const struct drm_kyro_render_multitex *m,
				     const struct drm_kyro_state *s,
				     const struct drm_kyro_triangle_state *tri,
				     const struct drm_kyro_triangle_uv *uv)
{
	return kyro_multitex_valid_layout(m, s, tri, uv, 1);
}

static inline void kyro_multitex_build(u32 *ra, u32 base,
				      const struct drm_kyro_render_multitex *m,
				      const struct drm_kyro_state *s,
				      const struct drm_kyro_triangle_state *tri,
				      const struct drm_kyro_triangle_uv *uv)
{
	const struct drm_kyro_render_state *r = &m->render;
	const struct drm_kyro_texture_stage *t = &m->stage;
	struct kyro_render_layout layout;
	u32 *pb = ra + KYRO_SCENE_PB_OFFSET / 4;
	u32 bytes = kyro_texture_upload_bytes_fmt(t->width, t->height,
						    t->flags & KYRO_STATE_MIP_MASK,
						    t->texture_format);
	u32 control = kyro_multitex_control(m, s, KYRO_MULTITEX_STATE_DWORD);
	u32 isp = kyro_isp_state(s), i;

	kyro_render_layout_extra(r, s, bytes, &layout);
	kyro_state_build(ra, base, r, s, tri);
	if (s->flags & KYRO_STATE_LOAD_COLOR)
		kyro_load_background(pb, r, layout.background);
	kyro_multitex_words(m, s, layout.texture, layout.texture2,
			    pb + KYRO_MULTITEX_STATE_DWORD);
	for (i = 0; i < r->triangle_count; i++)
		kyro_multitex_record(pb + kyro_scene_object_dword(r->triangle_count, 24) +
				     i * 24, control, isp, &tri[i], &uv[i]);
	const struct drm_kyro_render lr = kyro_lists_render(r);

	kyro_scene_build_lists(ra, base, &lr, (const struct drm_kyro_triangle *)(ra + KYRO_SCENE_SCRATCH_DWORD), 24);
}

static inline int kyro_combine_half_valid(const struct drm_kyro_combine_half *h,
					  int rgb)
{
	if (h->source[0] > (rgb ? 7 : 3) || h->source[1] > 3 ||
	    h->source[2] > (rgb ? 7 : 3) || h->source[3] > 3 ||
	    h->complement > 15 || h->bias > 1 || h->mode > KYRO_COMBINE_INVERT ||
	    h->reserved)
		return 0;
	return 1;
}

static inline int kyro_combine_zero(const struct drm_kyro_combiner *c)
{
	unsigned int i;

	for (i = 0; i < 4; i++)
		if (c->rgb.source[i] || c->alpha.source[i])
			return 0;
	return !c->rgb.complement && !c->rgb.bias && !c->rgb.mode && !c->rgb.reserved &&
	       !c->alpha.complement && !c->alpha.bias && !c->alpha.mode && !c->alpha.reserved;
}

static inline int kyro_combiner_valid_layout(const struct drm_kyro_render_combiner *c,
					     const struct drm_kyro_state *s,
					     const struct drm_kyro_triangle_state *tri,
					     const struct drm_kyro_triangle_uv *uv,
					     int layout_check)
{
	const struct drm_kyro_render_multitex *m = &c->render;
	const struct drm_kyro_texture_stage *t = &m->stage;
	unsigned int i;

	if ((c->stage_count != 1 && c->stage_count != 2) || c->reserved[0] ||
	    c->reserved[1] || !(s->flags & KYRO_STATE_TEXTURE))
		return 0;
	if (c->stage_count == 1) {
		if (!kyro_state_valid_layout(&m->render, s, tri, layout_check) || m->uv ||
		    t->texture || t->width ||
		    t->height || t->flags || t->texture_env || t->wrap_u || t->wrap_v ||
		    t->filter || t->texture_format || !kyro_combine_zero(&c->combine[1]))
			return 0;
	} else if (!kyro_multitex_valid_layout(m, s, tri, uv, layout_check)) {
		return 0;
	}
	for (i = 0; i < c->stage_count; i++)
		if (!kyro_combine_half_valid(&c->combine[i].rgb, 1) ||
		    !kyro_combine_half_valid(&c->combine[i].alpha, 0))
			return 0;
	return 1;
}

static inline int kyro_combiner_valid(const struct drm_kyro_render_combiner *c,
				      const struct drm_kyro_state *s,
				      const struct drm_kyro_triangle_state *tri,
				      const struct drm_kyro_triangle_uv *uv)
{
	return kyro_combiner_valid_layout(c, s, tri, uv, 1);
}

static inline u32 kyro_combine_word(const struct drm_kyro_combiner *c)
{
	const struct drm_kyro_combine_half *r = &c->rgb;
	const struct drm_kyro_combine_half *a = &c->alpha;

	return ((u32)r->source[3] << 30) | ((u32)r->source[2] << 27) |
	       ((u32)r->source[1] << 25) | ((u32)r->source[0] << 22) |
	       ((u32)r->complement << 18) | ((u32)r->bias << 17) |
	       ((u32)r->mode << 15) | ((u32)a->source[3] << 13) |
	       ((u32)a->source[2] << 11) | ((u32)a->source[1] << 9) |
	       ((u32)a->source[0] << 7) | ((u32)a->complement << 3) |
	       ((u32)a->bias << 2) | a->mode;
}

static inline u32 kyro_constant_colour(u32 argb)
{
	return (((argb >> 26) & 0x3f) << 15) | (((argb >> 19) & 0x1f) << 10) |
	       (((argb >> 11) & 0x1f) << 5) | ((argb >> 3) & 0x1f);
}

/* Replace the combine words and constant colour of a state block. */
static inline void kyro_combiner_words(const struct drm_kyro_render_combiner *c,
				       u32 *state)
{
	state[0] = (state[0] & ~0x1fffffu) | kyro_constant_colour(c->constant_argb);
	state[3] = kyro_combine_word(&c->combine[0]);
	if (c->stage_count == 2)
		state[6] = kyro_combine_word(&c->combine[1]);
}

static inline void kyro_combiner_apply(u32 *ra,
				       const struct drm_kyro_render_combiner *c)
{
	kyro_combiner_words(c, ra + KYRO_SCENE_PB_OFFSET / 4 +
			    (c->stage_count == 2 ? KYRO_MULTITEX_STATE_DWORD :
			     KYRO_STATE_DWORD));
}

/* Relocate the private texture addresses of an already built scene. */
static inline void kyro_scene_set_texture_addresses(u32 *ra, int multitex,
						    u32 texture0, u32 texture1)
{
	u32 *state = ra + KYRO_SCENE_PB_OFFSET / 4 +
		(multitex ? KYRO_MULTITEX_STATE_DWORD : KYRO_STATE_DWORD);

	state[2] = (state[2] & ~0x7ffffu) | (texture0 >> 7);
	if (multitex)
		state[5] = (state[5] & ~0x7ffffu) | (texture1 >> 7);
}

/* Chain arena: two ping-pong color surfaces, optional D28S4 with the same
 * sixteen-row tail as single scenes, then a texture pool up to arena_end.
 */
struct kyro_chain_layout {
	u32 target, background, depth, pool, end;
};

static inline int kyro_chain_layout(u32 width, u32 height, int ds,
				    u32 arena_start, u32 arena_end,
				    struct kyro_chain_layout *l)
{
	u32 pitch = ((width + 31) & ~31u) * 4;
	u32 rows = (height + 15) & ~15u;

	l->target = arena_start ? arena_start : 0x880000;
	l->background = l->target + pitch * rows;
	l->depth = l->background + pitch * rows;
	l->pool = (l->depth + (ds ? pitch * (rows + 16) : 0) + 127) & ~127u;
	l->end = arena_end;
	return l->pool < l->end;
}

/* The offset-colour array is present exactly when the scene asks for it. */
static inline int kyro_chain_specular_valid(const struct drm_kyro_chain_scene *s)
{
	return !!(s->state.flags & KYRO_STATE_SPECULAR) == !!s->specular;
}

static inline int kyro_chain_texture_valid(const struct drm_kyro_chain_texture *t)
{
	return t->texture && !(t->flags & ~KYRO_CHAIN_TEXTURE_MIPMAP) &&
	       t->format < KYRO_TEXFMT_COUNT &&
	       t->width >= 8 && t->height >= 8 && t->width <= KYRO_MAX_TEXTURE_SIZE &&
	       t->height <= KYRO_MAX_TEXTURE_SIZE && !(t->width & (t->width - 1)) &&
	       !(t->height & (t->height - 1));
}

/* Pool footprint, 128-byte aligned for the texture address field. */
static inline u32 kyro_chain_texture_bytes(const struct drm_kyro_chain_texture *t)
{
	return (kyro_texture_upload_bytes_fmt(t->width, t->height,
					      t->flags & KYRO_CHAIN_TEXTURE_MIPMAP,
					      t->format) + 127) & ~127u;
}

/* Express one chain scene as the single-scene combiner request it replaces,
 * so the established validators and builders apply unchanged.  Indices must
 * already be below the table size.
 */
static inline void kyro_chain_scene_request(const struct drm_kyro_render_chain *c,
					    const struct drm_kyro_chain_scene *s,
					    const struct drm_kyro_chain_texture *tex,
					    struct drm_kyro_render_combiner *req,
					    struct drm_kyro_state *working)
{
	struct drm_kyro_render_state *r = &req->render.render;

	*req = drm_kyro_render_combiner{};
	*working = s->state;
	working->flags |= KYRO_STATE_LOAD_COLOR;
	r->handle = c->handle;
	r->width = c->width;
	r->height = c->height;
	r->pitch = c->pitch;
	r->clear_argb = c->clear_argb;
	r->clear_depth = c->clear_depth;
	r->clear_stencil = c->clear_stencil;
	r->triangle_count = s->triangle_count;
	r->triangles = s->triangles;
	if (s->state.flags & (KYRO_STATE_DEPTH | KYRO_STATE_STENCIL))
		r->depth_offset = c->depth_offset;
	if (s->stage_count) {
		r->texture = tex[s->texture[0]].texture;
		r->texture_width = tex[s->texture[0]].width;
		r->texture_height = tex[s->texture[0]].height;
		r->texture_format = tex[s->texture[0]].format;
	}
	if (s->stage_count == 2) {
		req->render.stage = s->stage;
		req->render.stage.texture = tex[s->texture[1]].texture;
		req->render.stage.width = tex[s->texture[1]].width;
		req->render.stage.height = tex[s->texture[1]].height;
		req->render.stage.texture_format = tex[s->texture[1]].format;
		req->render.uv = s->uv;
	}
	req->combine[0] = s->combine[0];
	req->combine[1] = s->combine[1];
	req->constant_argb = s->constant_argb;
	req->stage_count = s->stage_count == 2 ? 2 : 1;
}

static inline int kyro_chain_stage_zero(const struct drm_kyro_texture_stage *t)
{
	return !t->texture && !t->width && !t->height && !t->flags && !t->texture_env &&
	       !t->wrap_u && !t->wrap_v && !t->filter && !t->texture_format;
}

/* tri/uv are the caller's private copies of s->triangles/s->uv.  pool_bytes
 * is the chain texture pool, which must hold both stages of every scene.
 */
static inline int kyro_chain_scene_valid(const struct drm_kyro_render_chain *c,
					 const struct drm_kyro_chain_scene *s,
					 const struct drm_kyro_chain_texture *tex,
					 const struct drm_kyro_triangle_state *tri,
					 const struct drm_kyro_triangle_uv *uv,
					 u32 pool_bytes)
{
	struct drm_kyro_render_combiner req;
	struct drm_kyro_state working;
	u32 i, bytes = 0, mip;

	if ((s->flags & ~KYRO_CHAIN_SCENE_COMBINER) || s->stage_count > 2 ||
	    (s->state.flags & (KYRO_STATE_LOAD_COLOR | KYRO_STATE_LOAD_DEPTH)) ||
	    !s->triangle_count || s->triangle_count > KYRO_MAX_TRIANGLES || !s->triangles ||
	    !tri || (s->stage_count == 2) != !!uv || (s->stage_count == 2) != !!s->uv ||
	    !kyro_chain_specular_valid(s))
		return 0;
	for (i = 0; i < 2; i++) {
		if (i >= s->stage_count) {
			if (s->texture[i])
				return 0;
			continue;
		}
		if (s->texture[i] >= c->texture_count)
			return 0;
		mip = (i ? s->stage.flags : s->state.flags) & KYRO_STATE_MIP_MASK;
		if (!mip != !(tex[s->texture[i]].flags & KYRO_CHAIN_TEXTURE_MIPMAP))
			return 0;
		if (!i || s->texture[1] != s->texture[0])
			bytes += kyro_chain_texture_bytes(&tex[s->texture[i]]);
	}
	if (bytes > pool_bytes || (!s->stage_count && (s->state.flags & KYRO_STATE_TEXTURE)))
		return 0;
	if (s->stage_count == 2 ? s->stage.texture || s->stage.width || s->stage.height :
	    !kyro_chain_stage_zero(&s->stage))
		return 0;
	kyro_chain_scene_request(c, s, tex, &req, &working);
	/* The chain arena and pool were checked by the caller. */
	if (s->flags & KYRO_CHAIN_SCENE_COMBINER)
		return s->stage_count && kyro_combiner_valid_layout(&req, &working, tri, uv, 0);
	if (!kyro_combine_zero(&s->combine[0]) || !kyro_combine_zero(&s->combine[1]) ||
	    s->constant_argb)
		return 0;
	if (s->stage_count == 2)
		return kyro_multitex_valid_layout(&req.render, &working, tri, uv, 0);
	return kyro_state_valid_layout(&req.render.render, &working, tri, 0);
}

/* Full-target background object at pb[0..29].  It restores the color surface
 * at input, or fills the chain's clear color when input is 0.  clear_ds makes
 * it the depth/stencil clear, as the vendor does instead of a 0x610 load
 * (notes §43.5): compare ALWAYS at the clear depth, Z write, stencil REPLACE.
 */
static inline void kyro_chain_background(u32 *pb, const struct drm_kyro_render_chain *c,
					 u32 input, int clear_ds)
{
	struct drm_kyro_render_state r = {};
	u32 i;

	r.width = c->width;
	r.height = c->height;
	r.pitch = c->pitch;

	for (i = 0; i < 4; i++) {
		pb[6 + i * 4] = kyro_fixed_float(i >= 2 ? c->width << 16 : 0);
		pb[7 + i * 4] = kyro_fixed_float((i & 1) ? 0 : c->height << 16);
		pb[8 + i * 4] = clear_ds ? c->clear_depth : 0x3f000000;
		pb[9 + i * 4] = 0x3f800000;
	}
	if (input) {
		kyro_load_background(pb, &r, input);
	} else {
		pb[0] = 0xe0000000;
		pb[1] = pb[2] = 0;
		pb[3] = 0xc6080000;
		pb[4] = 0x22100000;
		pb[5] = 0x39e00000;
		for (i = 0; i < 4; i++) {
			pb[22 + i] = c->clear_argb;
			pb[26 + i] = 0;
		}
	}
	if (clear_ds)
		pb[5] = 0x38e92ff0 | (c->clear_stencil & 0xf);
}

/* Draw masks: the scissor is drawn, not configured.  **Incomplete**: the clear
 * half is confirmed on hardware — geometry outside the set rectangle keeps the
 * clear colour — but inside it a green quad samples 0x808000 rather than its own
 * colour, and that is not explained by the mask objects painting (giving them a
 * colour changes nothing) nor by the class-00 touch (dropping it changes
 * nothing).  Class 11 looks like more than a mask.  KYRO_CHAIN_SCISSOR is
 * therefore opt-in and no Mesa path sets it.  A class-11 object with
 * bits 23:21 = 000 clears the mask over its coverage and 001 sets it, and a
 * class-00 "touch" precedes each (notes 18.19.1).  Three objects at fixed slots
 * after the background therefore mask the whole chain to one rectangle: touch,
 * full-target clear, then a set over the rect.  z and 1/w are pinned as the
 * vendor pins them. */
#define KYRO_MASK_OBJECT_DWORDS 30u
#define KYRO_MASK_OBJECTS 3u

static inline void kyro_mask_object(u32 *pb, u32 isp, u32 x0, u32 y0,
				    u32 x1, u32 y1)
{
	u32 i;

	pb[0] = 0xe0000000;
	pb[1] = pb[2] = 0;
	pb[3] = 0xc6080000;
	pb[4] = 0x22100000;
	pb[5] = isp;
	for (i = 0; i < 4; i++) {
		pb[6 + i * 4] = kyro_fixed_float((i >= 2 ? x1 : x0) << 16);
		pb[7 + i * 4] = kyro_fixed_float(((i & 1) ? y0 : y1) << 16);
		pb[8 + i * 4] = 0x3dcccccd;	/* z = 0.1 */
		pb[9 + i * 4] = 0x3dcccccd;	/* 1/w = 0.1 */
	}
	for (i = 0; i < 4; i++) {
		pb[22 + i] = 0;
		pb[26 + i] = 0;
	}
}

/* The fog colour is latched by an object, not a register.  Its own state block
 * is {0xE0000000, 0, 0, 0}; the object is a three-vertex half-plane covering
 * every tile with z = 0 and 1/w = 1, each vertex carrying 0x80000000 | RGB, and
 * control 0x07100000 selects fog mode 11 with the suppressing ZERO/ONE blend.
 * Class 01 must follow the opaque objects, so it is listed last. */
#define KYRO_FOG_OBJECT_DWORDS 26u /* worst case: the four-vertex strip */

/* Variants of the colour-latch object.  The vendor emits a full-screen strip
 * of ISP class 01; class 01 is normally unreachable from a host-built list, and
 * SendSpecialObject also carries a class-11 arm (0xfbe00000).  Which of them
 * the silicon actually latches is a hardware question, so all four are
 * buildable and selected by the caller. */
#define KYRO_FOG_STRIP 1u	/* four vertices instead of three */
#define KYRO_FOG_CLASS11 2u	/* the 0xfbe00000 arm instead of 0x7be00000 */
#define KYRO_FOG_FIRST 4u	/* lead each tile list instead of trailing it */

static inline u32 kyro_fog_vertices(u32 variant)
{
	return (variant & KYRO_FOG_STRIP) ? 4u : 3u;
}

static inline u32 kyro_fog_object_dwords(u32 variant)
{
	return 6 + kyro_fog_vertices(variant) * 5;
}

static inline void kyro_fog_object(u32 *pb, u32 state_dw, u32 width,
				   u32 height, u32 argb, u32 variant)
{
	u32 colour = 0x80000000u | (argb & 0x00ffffffu), n, i;

	n = kyro_fog_vertices(variant);
	pb[0] = 0xe0000000;
	pb[1] = pb[2] = pb[3] = 0;
	pb[4] = 0x07100000 | (state_dw & 0x7ff);
	pb[5] = (variant & KYRO_FOG_CLASS11) ? 0xfbe00000 : 0x7be00000;
	for (i = 0; i < n; i++) {
		u32 right = (i == 1 || i == 3), bottom = (i >= 2);

		pb[6 + i * 4] = kyro_fixed_float(right ? (2 * width + 1) << 16 : 0);
		pb[7 + i * 4] = kyro_fixed_float(bottom ? (2 * height + 1) << 16 : 0);
		pb[8 + i * 4] = 0;		/* z = 0.0 */
		pb[9 + i * 4] = 0x3f800000;	/* 1/w = 1.0 */
	}
	for (i = 0; i < n; i++)
		pb[6 + n * 4 + i] = colour;
}

/* ra is the zeroed compact build range.  input is the preceding color
 * surface, 0 for the clear color; texture0/1 are the pool addresses of the
 * scene's stages.
 */
static inline void kyro_chain_scene_build(u32 *ra, u32 base,
					  const struct drm_kyro_render_chain *c,
					  const struct drm_kyro_chain_scene *s,
					  const struct drm_kyro_chain_texture *tex,
					  const struct drm_kyro_triangle_state *tri,
					  const struct drm_kyro_triangle_uv *uv,
					  u32 input, int clear_ds,
					  u32 texture0, u32 texture1)
{
	struct drm_kyro_render_combiner req;
	struct drm_kyro_state working;

	kyro_chain_scene_request(c, s, tex, &req, &working);
	if (s->stage_count == 2)
		kyro_multitex_build(ra, base, &req.render, &working, tri, uv);
	else
		kyro_state_build(ra, base, &req.render.render, &working, tri);
	if (s->flags & KYRO_CHAIN_SCENE_COMBINER)
		kyro_combiner_apply(ra, &req);
	kyro_chain_background(ra + KYRO_SCENE_PB_OFFSET / 4, c, input, clear_ds);
	if (s->stage_count)
		kyro_scene_set_texture_addresses(ra, s->stage_count == 2, texture0, texture1);
}

/* Tiles a triangle is binned into, exactly as kyro_scene_build_lists does:
 * [x0,x1] x [y0,y1] of 32x16 tiles.  Zero-area triangles are never listed,
 * because the ISP stops walking the region array at them.
 */
static inline int kyro_triangle_tiles(const struct drm_kyro_triangle_state *t,
				      u32 cols, u32 rows, u32 span[4])
{
	u32 minx = t->v[0].x, maxx = minx, miny = t->v[0].y, maxy = miny, j;
	s64 ax = (s64)t->v[1].x - t->v[0].x, ay = (s64)t->v[1].y - t->v[0].y;
	s64 bx = (s64)t->v[2].x - t->v[0].x, by = (s64)t->v[2].y - t->v[0].y;

	if (ax * by == ay * bx)
		return 0;
	for (j = 1; j < 3; j++) {
		if (t->v[j].x < minx) minx = t->v[j].x;
		if (t->v[j].x > maxx) maxx = t->v[j].x;
		if (t->v[j].y < miny) miny = t->v[j].y;
		if (t->v[j].y > maxy) maxy = t->v[j].y;
	}
	if (!maxx || !maxy)
		return 0;
	span[0] = minx >> 21;
	span[1] = (maxx - 1) >> 21;
	span[2] = miny >> 20;
	span[3] = (maxy - 1) >> 20;
	if (span[1] >= cols)
		span[1] = cols - 1;
	if (span[3] >= rows)
		span[3] = rows - 1;
	return span[0] <= span[1] && span[2] <= span[3];
}

/* Tiles the bounding box includes but the triangle cannot touch: a trivial
 * reject on the three edge functions.  Roughly half of a box's tiles hold no
 * fragment, and each listed tile still costs the ISP an object fetch and an
 * edge setup, plus four bytes of list traffic over a 167 MiB/s bus.  The test
 * only rejects a tile lying wholly outside an edge, so it never drops one the
 * rasteriser would have covered.  Every binning site must agree with it. */

/* Several chain scenes in one ISP scene.  An object's 11-bit state index is
 * relative to the object's own 2048-DWORD parameter window (§19.22), so each
 * window repeats the state block of every scene with records in it, and no
 * record straddles a window.  Each tile list holds the background and then
 * every covering object in submission order, 64-byte aligned.  The caller
 * guarantees GL ordering: per tile, no opaque object may follow a translucent
 * or punch-through one, because the ISP resolves the opaque set first.
 */
#define KYRO_MERGE_STATE_DWORD 32u
#define KYRO_MERGE_STATE_SLOT 8u
#define KYRO_MERGE_WINDOW 2048u

struct kyro_merge_item {
	const struct drm_kyro_chain_scene *scene;
	const struct drm_kyro_triangle_state *tri;
	const struct drm_kyro_triangle_uv *uv;
	const struct drm_kyro_triangle_specular *spec;
	u32 texture[2];
};

/* Two triangles sharing an edge in strip order are one four-vertex object:
 * list entry bit 29 selects a four-vertex block with strip semantics, so
 * (a,b,c) followed by (b,c,d) renders as v0..v3 and costs one object plus one
 * list entry per tile instead of two.  The background and the scissor masks
 * already use that entry form. */
static inline int kyro_vertex_same(const struct drm_kyro_vertex_state *a,
				   const struct drm_kyro_vertex_state *b)
{
	return a->x == b->x && a->y == b->y && a->z == b->z && a->rhw == b->rhw &&
	       a->argb == b->argb && a->u == b->u && a->v == b->v;
}

static inline int kyro_quad_pair(const struct drm_kyro_triangle_state *a,
				 const struct drm_kyro_triangle_state *b)
{
	return kyro_vertex_same(&a->v[1], &b->v[0]) &&
	       kyro_vertex_same(&a->v[2], &b->v[1]);
}

/* The four-vertex object carries ONE depth plane for both halves - measured:
 * a non-planar pair renders the right colours and the wrong depth.  Merge only
 * where that cannot be observed: the scene ignores depth entirely, or the quad
 * is screen-parallel so the single plane is the correct one for both. */
static inline int kyro_quad_depth_safe(const struct drm_kyro_chain_scene *s,
				       const struct drm_kyro_triangle_state *a,
				       const struct drm_kyro_triangle_state *b)
{
	if (!(s->state.flags & (KYRO_STATE_DEPTH | KYRO_STATE_DEPTH_WRITE)))
		return 1;
	return a->v[0].z == a->v[1].z && a->v[0].z == a->v[2].z &&
	       a->v[0].z == b->v[2].z &&
	       a->v[0].rhw == a->v[1].rhw && a->v[0].rhw == a->v[2].rhw &&
	       a->v[0].rhw == b->v[2].rhw;
}

static inline u32 kyro_quad_object_dwords(const struct drm_kyro_chain_scene *s)
{
	u32 per = 1 + (s->stage_count ? s->stage_count : 0);
	u32 dw = 2 + 16 + 4 * per;

	if (s->state.flags & KYRO_STATE_SPECULAR)
		dw += 4;
	return (dw + 1) & ~1u;
}

/* The quad's tiles are the union of both halves. */
static inline int kyro_quad_tiles(const struct drm_kyro_triangle_state *a,
				  const struct drm_kyro_triangle_state *b,
				  u32 cols, u32 rows, u32 span[4])
{
	u32 other[4];

	if (!kyro_triangle_tiles(a, cols, rows, span))
		return 0;
	if (!kyro_triangle_tiles(b, cols, rows, other))
		return 1;
	if (other[0] < span[0])
		span[0] = other[0];
	if (other[1] > span[1])
		span[1] = other[1];
	if (other[2] < span[2])
		span[2] = other[2];
	if (other[3] > span[3])
		span[3] = other[3];
	return 1;
}

/* Four-vertex record: v0..v2 from the first triangle, v3 from the second. */
static inline void kyro_quad_record(u32 *dw, u32 control, u32 isp,
				    const struct drm_kyro_triangle_state *a,
				    const struct drm_kyro_triangle_state *b,
				    const struct drm_kyro_triangle_uv *uva,
				    const struct drm_kyro_triangle_uv *uvb,
				    u32 stage_count,
				    const struct drm_kyro_triangle_specular *sa,
				    const struct drm_kyro_triangle_specular *sb)
{
	const struct drm_kyro_vertex_state *v[4] = {
		&a->v[0], &a->v[1], &a->v[2], &b->v[2]
	};
	u32 j;

	*dw++ = control;
	*dw++ = isp;
	for (j = 0; j < 4; j++) {
		*dw++ = kyro_fixed_float(v[j]->x);
		*dw++ = kyro_fixed_float(v[j]->y);
		*dw++ = v[j]->z;
		*dw++ = v[j]->rhw;
	}
	for (j = 0; j < 4; j++) {
		*dw++ = v[j]->argb;
		if (sa)
			*dw++ = j < 3 ? sa->argb[j] : (sb ? sb->argb[2] : 0);
		if (stage_count)
			*dw++ = (kyro_uv_half(v[j]->u) << 16) | kyro_uv_half(v[j]->v);
		if (stage_count == 2) {
			const struct drm_kyro_triangle_uv *u = j < 3 ? uva : uvb;
			u32 k = j < 3 ? j : 2;

			*dw++ = (kyro_uv_half(u->v[k].u) << 16) | kyro_uv_half(u->v[k].v);
		}
	}
}

static inline u32 kyro_merge_object_dwords(const struct drm_kyro_chain_scene *s)
{
	u32 dw = s->stage_count == 2 ? 24 : 20;

	/* One offset colour per vertex, rounded to the same slot granularity. */
	return (s->state.flags & KYRO_STATE_SPECULAR) ? dw + 4 : dw;
}

/* Start a scene's state block at *cursor, leaving room for one record in the
 * same window.  Returns the state address. */
static inline u32 kyro_merge_state(u32 *cursor, u32 stride)
{
	u32 window = *cursor / KYRO_MERGE_WINDOW;

	if ((*cursor + KYRO_MERGE_STATE_SLOT + stride - 1) / KYRO_MERGE_WINDOW != window)
		*cursor = (window + 1) * KYRO_MERGE_WINDOW;
	*cursor += KYRO_MERGE_STATE_SLOT;
	return *cursor - KYRO_MERGE_STATE_SLOT;
}

/* Place one record after *cursor.  When it would leave the state block's
 * window, continue in the next window behind a repeated state block, whose
 * address replaces *state and is returned through *copy. */
static inline u32 kyro_merge_record(u32 *cursor, u32 *state, u32 stride, int *copy)
{
	u32 window = *state / KYRO_MERGE_WINDOW;

	*copy = (*cursor + stride - 1) / KYRO_MERGE_WINDOW != window;
	if (*copy) {
		*cursor = (window + 1) * KYRO_MERGE_WINDOW;
		*state = *cursor;
		*cursor += KYRO_MERGE_STATE_SLOT;
	}
	*cursor += stride;
	return *cursor - stride;
}

/* First DWORD after the states and records of one more scene. */
static inline u32 kyro_merge_place(u32 cursor, u32 stride, u32 count)
{
	u32 state = kyro_merge_state(&cursor, stride), i;
	int copy;

	for (i = 0; i < count; i++)
		kyro_merge_record(&cursor, &state, stride, &copy);
	return cursor;
}

/* Granularity of one tile's object list.  The vendor keeps 64-byte blocks
 * (notes §19.20), but the region array addresses a list by DWORD, and with
 * 1536 tiles the padding is over a third of the list bytes, which are the
 * larger half of what every frame writes over the bus. */
#define KYRO_LIST_ALIGN 4u

static inline u32 kyro_list_round(u32 dwords)
{
	return (dwords + KYRO_LIST_ALIGN - 1) & ~(KYRO_LIST_ALIGN - 1);
}

/* PB DWORDs used with objects ending at object_end and per-tile counts. */
static inline u64 kyro_merge_pb_dwords(u32 object_end, const u32 *counts,
					 u32 tiles)
{
	u64 dw = kyro_list_round(object_end);
	u32 t;

	for (t = 0; t < tiles; t++)
		dw += kyro_list_round(counts[t] + 2);
	return dw;
}

/* Parameter memory for merged scenes: the compact single-scene window, or
 * 2 MiB once the chain arena lives above 16 MiB and frees the space below. */
#define KYRO_MERGE_PB_DWORDS_HIGH (0x200000u / 4)
#define KYRO_MERGE_SCENE_BYTES (KYRO_SCENE_PB_OFFSET + KYRO_MERGE_PB_DWORDS_HIGH * 4)

/* The ISP resolves a tile's opaque set before its translucent and
 * punch-through objects.  With demote, an opaque triangle listed after a
 * non-opaque object in any of its tiles is emitted as class 01 with its own
 * ONE/ZERO blend, as the vendor's gbForceAllTrans does, so every tile keeps
 * submission order and no ISP scene split is needed.
 *
 * Demotion is skipped where resolving the opaque object first cannot change
 * the result.  The opaque object O must write depth and colour with LESS,
 * LEQUAL or EQUAL and no stencil.  Every earlier non-opaque object X in its
 * tiles must use such a test without stencil, and either
 *  - lie strictly behind O, so X fails wherever O is visible, or
 *  - be a demoted ONE/ZERO depth writer whose depth range is disjoint from
 *    O's; the later of the two then replaces the other exactly as in order.
 * Ranges are vertex z bounds, compared with a margin above the D28S4 precision.
 */
#define KYRO_MERGE_NONOPAQUE 0x80000000u
#define KYRO_MERGE_UNSAFE 0x40000000u
#define KYRO_MERGE_COUNT 0x3fffffffu
#define KYRO_MERGE_SCRATCH 4u
#define KYRO_MERGE_Z_MARGIN 256u

static inline int kyro_merge_lowering(const struct drm_kyro_state *s)
{
	return (s->flags & KYRO_STATE_DEPTH) && !(s->flags & KYRO_STATE_STENCIL) &&
	       s->depth_func >= 1 && s->depth_func <= 3;
}

/* Positive float z bits order like the values; validation rejects others. */
static inline void kyro_merge_z(const struct drm_kyro_triangle_state *t, u32 z[2])
{
	u32 j;

	z[0] = z[1] = t->v[0].z;
	for (j = 1; j < 3; j++) {
		if (t->v[j].z < z[0])
			z[0] = t->v[j].z;
		if (t->v[j].z > z[1])
			z[1] = t->v[j].z;
	}
}

/* Whether opaque O with depth range oz may stay opaque in tile t. */
static inline int kyro_merge_keep(const u32 *counts, u32 tiles, u32 t,
				  const u32 oz[2])
{
	const u32 *tmin = counts + tiles, *dmin = tmin + tiles, *dmax = dmin + tiles;
	u64 top = (u64)oz[1] + KYRO_MERGE_Z_MARGIN;

	if (!(counts[t] & KYRO_MERGE_NONOPAQUE))
		return 1;
	return !(counts[t] & KYRO_MERGE_UNSAFE) && top < tmin[t] &&
	       (dmin[t] > dmax[t] || top < dmin[t] ||
		oz[0] > (u64)dmax[t] + KYRO_MERGE_Z_MARGIN);
}

/* Record a non-opaque entry in tile t; demoted tells a ONE/ZERO object. */
static inline void kyro_merge_note(u32 *counts, u32 tiles, u32 t,
				   const struct drm_kyro_state *s, int demoted,
				   const u32 z[2])
{
	u32 *tmin = counts + tiles, *dmin = tmin + tiles, *dmax = dmin + tiles;

	counts[t] |= KYRO_MERGE_NONOPAQUE;
	if (!kyro_merge_lowering(s)) {
		counts[t] |= KYRO_MERGE_UNSAFE;
	} else if (demoted && (s->flags & KYRO_STATE_DEPTH_WRITE)) {
		if (z[0] < dmin[t])
			dmin[t] = z[0];
		if (z[1] > dmax[t])
			dmax[t] = z[1];
	} else if (s->flags & KYRO_STATE_DEPTH_WRITE) {
		counts[t] |= KYRO_MERGE_UNSAFE;
	} else if (z[0] < tmin[t]) {
		tmin[t] = z[0];
	}
}

/* ra is the build buffer with room for pb_dwords after KYRO_SCENE_PB_OFFSET;
 * counts is KYRO_MERGE_SCRATCH u32 of scratch per tile.  Returns the PB
 * DWORDs used, or 0 when the scene does not fit.
 */
/* Walk one scene's records exactly as the emission pass will, so the sizing
 * pass and the emission pass place every object at the same address. */
static inline u32 kyro_merge_place_scene(u32 cursor,
					   const struct kyro_merge_item *item,
					   int quads)
{
	const struct drm_kyro_chain_scene *s = item->scene;
	u32 stride = kyro_merge_object_dwords(s);
	u32 stride4 = kyro_quad_object_dwords(s);
	u32 state = kyro_merge_state(&cursor, stride4 > stride ? stride4 : stride);
	u32 j;
	int copy;

	for (j = 0; j < s->triangle_count; j++) {
		int pair = quads && j + 1 < s->triangle_count &&
			   kyro_quad_pair(&item->tri[j], &item->tri[j + 1]) &&
			   kyro_quad_depth_safe(s, &item->tri[j], &item->tri[j + 1]);

		kyro_merge_record(&cursor, &state, pair ? stride4 : stride, &copy);
		j += pair;
	}
	return cursor;
}

static inline u32 kyro_merged_build(u32 *ra, u32 base,
				      const struct drm_kyro_render_chain *c,
				      const struct drm_kyro_chain_texture *table,
				      const struct kyro_merge_item *items, u32 n,
				      u32 input, int clear_ds, u32 *counts,
				      u32 pb_dwords, int demote, u32 fog_variant,
				      int quads)
{
	u32 *pb = ra + KYRO_SCENE_PB_OFFSET / 4;
	u32 cols = (c->width + 31) / 32, rows = (c->height + 15) / 16, tiles = cols * rows;
	u32 i, j, k, t, x, y, span[4], list, cursor = KYRO_MERGE_STATE_DWORD;
	u32 state_words[7];
	u64 used;
	struct drm_kyro_render_combiner req;
	struct drm_kyro_state working;
	int copy, keepable;

	u32 masks = (c->flags & KYRO_CHAIN_SCISSOR) ? KYRO_MASK_OBJECTS : 0;
	u32 mask_first = 0, mask_x0 = 0, mask_y0 = 0, mask_x1 = 0, mask_y1 = 0;
	u32 fog = (c->flags & KYRO_CHAIN_FOG) ? 1 : 0, fog_first = 0;

	if (!n)
		return 0;
	for (t = 0; t < tiles; t++)
		counts[t] = 0;
	if (masks) {
		/* The mask objects sit in their own slots before the scenes, so
		 * every tile lists them first and the scissor applies to the
		 * whole chain. */
		mask_x0 = c->scissor[0];
		mask_y0 = c->scissor[1];
		mask_x1 = c->scissor[2];
		mask_y1 = c->scissor[3];
		mask_first = cursor;
		cursor += masks * KYRO_MASK_OBJECT_DWORDS;
		if (cursor > pb_dwords)
			return 0;
		if (cursor > pb_dwords)
			return 0;
		for (t = 0; t < tiles; t++)
			counts[t] = masks;
	}
	if (fog) {
		fog_first = cursor;
		cursor += KYRO_FOG_OBJECT_DWORDS;
		if (cursor > pb_dwords)
			return 0;
		/* One more entry per tile, appended after the geometry. */
		for (t = 0; t < tiles; t++)
			counts[t]++;
	}
	for (i = 0; i < n; i++) {
		cursor = kyro_merge_place_scene(cursor, &items[i], quads);
		if (cursor > pb_dwords)
			return 0;
		for (j = 0; j < items[i].scene->triangle_count; j++) {
			int pair = quads && j + 1 < items[i].scene->triangle_count &&
				   kyro_quad_pair(&items[i].tri[j], &items[i].tri[j + 1]) &&
				   kyro_quad_depth_safe(items[i].scene, &items[i].tri[j],
							&items[i].tri[j + 1]);
			int listed = pair ?
				kyro_quad_tiles(&items[i].tri[j], &items[i].tri[j + 1],
						cols, rows, span) :
				kyro_triangle_tiles(&items[i].tri[j], cols, rows, span);

			if (listed)
				for (y = span[2]; y <= span[3]; y++)
					for (x = span[0]; x <= span[1]; x++)
						counts[y * cols + x]++;
			j += pair;
		}
	}
	used = kyro_merge_pb_dwords(cursor, counts, tiles);
	if (used > pb_dwords)
		return 0;
	for (i = 0; i < used; i++)
		pb[i] = 0;

	kyro_chain_background(pb, c, input, clear_ds);
	if (fog)
		kyro_fog_object(pb + fog_first, fog_first, c->width, c->height,
				c->fog_argb, fog_variant);
	if (masks) {
		/* touch, clear the mask everywhere, then set it over the rect */
		kyro_mask_object(pb + mask_first, 0x3be00000, 0, 0, c->width, c->height);
		kyro_mask_object(pb + mask_first + KYRO_MASK_OBJECT_DWORDS, 0xfb000000,
				 0, 0, c->width, c->height);
		kyro_mask_object(pb + mask_first + 2 * KYRO_MASK_OBJECT_DWORDS, 0xfb200000,
				 mask_x0, mask_y0, mask_x1, mask_y1);
	}

	/* Region array and aligned list slots; counts then become cursors. */
	list = kyro_list_round((u32)cursor);
	for (y = 0, t = 0; y < rows; y++) {
		for (x = 0; x < cols; x++, t++) {
			ra[t * 2] = (y << 6) | x;
			ra[t * 2 + 1] = (base + KYRO_SCENE_PB_OFFSET) / 4 + list;
			pb[list] = 0x60600004;
			/* As the background: bit 29 marks the four-vertex strip and
			 * the offset names the control word after the state block. */
			for (i = 0; i < masks; i++)
				pb[list + 1 + i] = 0x60600000 |
					(mask_first + i * KYRO_MASK_OBJECT_DWORDS + 4);

			pb[list + 1 + counts[t]] = 0xf0000000;
			list += kyro_list_round(counts[t] + 2);
			counts[t] = masks;
			counts[tiles + t] = counts[2 * tiles + t] = ~0u;
			counts[3 * tiles + t] = 0;
		}
	}
	ra[(tiles - 1) * 2] |= 0x80000000;

	cursor = KYRO_MERGE_STATE_DWORD + masks * KYRO_MASK_OBJECT_DWORDS +
		 fog * KYRO_FOG_OBJECT_DWORDS;
	for (i = 0; i < n; i++) {
		const struct drm_kyro_chain_scene *s = items[i].scene;
		u32 control, isp, words, stride = kyro_merge_object_dwords(s), state, object;

		kyro_chain_scene_request(c, s, table, &req, &working);
		if (s->stage_count == 2) {
			kyro_multitex_words(&req.render, &working, items[i].texture[0],
					    items[i].texture[1], state_words);
			control = kyro_multitex_control(&req.render, &working, 0);
			words = 7;
		} else {
			kyro_state_words(&req.render.render, &working, items[i].texture[0],
					 state_words);
			control = kyro_state_control(&working, 0);
			words = 4;
		}
		if (s->flags & KYRO_CHAIN_SCENE_COMBINER)
			kyro_combiner_words(&req, state_words);
		isp = kyro_isp_state(&working);
		keepable = !(isp >> 30) && kyro_merge_lowering(&s->state) &&
			   (s->state.flags & KYRO_STATE_DEPTH_WRITE) &&
			   !(s->state.flags & KYRO_STATE_COLOR_DISABLE);
		u32 stride4 = kyro_quad_object_dwords(s);

		state = kyro_merge_state(&cursor, stride4 > stride ? stride4 : stride);
		for (k = 0; k < words; k++)
			pb[state + k] = state_words[k];
		for (j = 0; j < s->triangle_count; j++) {
			int pair = quads && j + 1 < s->triangle_count &&
				   kyro_quad_pair(&items[i].tri[j], &items[i].tri[j + 1]) &&
				   kyro_quad_depth_safe(s, &items[i].tri[j],
							&items[i].tri[j + 1]);
			int listed = pair ?
				kyro_quad_tiles(&items[i].tri[j], &items[i].tri[j + 1],
						cols, rows, span) :
				kyro_triangle_tiles(&items[i].tri[j], cols, rows, span);
			u32 object_isp = isp, z[2];

			kyro_merge_z(&items[i].tri[j], z);
			for (y = span[2]; listed && demote && !(isp >> 30) && y <= span[3]; y++)
				for (x = span[0]; x <= span[1]; x++)
					if (keepable ? !kyro_merge_keep(counts, tiles, y * cols + x, z) :
					    (counts[y * cols + x] & KYRO_MERGE_NONOPAQUE))
						object_isp = (isp & 0x3fffffffu) | 0x40000000u;
			object = kyro_merge_record(&cursor, &state,
						   pair ? stride4 : stride, &copy);
			if (copy)
				for (k = 0; k < words; k++)
					pb[state + k] = state_words[k];
			if (pair)
				kyro_quad_record(pb + object, control | (state & 0x7ff),
						 object_isp, &items[i].tri[j],
						 &items[i].tri[j + 1],
						 items[i].uv ? &items[i].uv[j] : 0,
						 items[i].uv ? &items[i].uv[j + 1] : 0,
						 s->stage_count,
						 items[i].spec ? &items[i].spec[j] : 0,
						 items[i].spec ? &items[i].spec[j + 1] : 0);
			else if (s->stage_count == 2)
				kyro_multitex_record(pb + object, control | (state & 0x7ff),
						     object_isp, &items[i].tri[j], &items[i].uv[j]);
			else
				kyro_state_record(pb + object, control | (state & 0x7ff),
						  object_isp, &items[i].tri[j], s->stage_count,
						  items[i].spec ? &items[i].spec[j] : nullptr);
			if (!listed)
				continue;
			for (y = span[2]; y <= span[3]; y++) {
				for (x = span[0]; x <= span[1]; x++) {
					t = y * cols + x;
					list = ra[t * 2 + 1] - (base + KYRO_SCENE_PB_OFFSET) / 4;
					pb[list + 1 + (counts[t] & KYRO_MERGE_COUNT)] =
						(pair ? 0x60600000 : 0x40400000) | object;
					counts[t]++;
					if (object_isp >> 30)
						kyro_merge_note(counts, tiles, t, &s->state,
								object_isp != isp, z);
				}
			}
			j += pair;
		}
	}
	/* The fog colour is class 01, so it follows every opaque object: it takes
	 * the slot each tile's cursor reached, just before the terminator.  With
	 * KYRO_FOG_FIRST it instead leads the tile, in case the latch has to be
	 * walked before the geometry it colours. */
	if (fog)
		for (t = 0; t < tiles; t++) {
			u32 lt = ra[t * 2 + 1] - (base + KYRO_SCENE_PB_OFFSET) / 4;
			u32 n = counts[t] & KYRO_MERGE_COUNT, i;
			u32 entry = ((fog_variant & KYRO_FOG_STRIP) ? 0x60600000 :
									0x40400000) |
				      (fog_first + 4);

			if (fog_variant & KYRO_FOG_FIRST) {
				for (i = n; i >= 1; i--)
					pb[lt + 1 + i] = pb[lt + i];
				pb[lt + 1] = entry;
			} else {
				pb[lt + 1 + n] = entry;
			}
		}
	return (u32)used;
}

} // namespace fb::kyro
