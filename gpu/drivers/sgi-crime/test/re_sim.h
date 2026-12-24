// Host model of the SGI O2 CRIME rendering engine: a port of crimesim (o2-crm tests/crimesim/re_sim.c), whose
// rasterization and fragment arithmetic follow the crmre reference validated on silicon and report streams that hang
// or misdraw on the real RE as errors. The colour, linear and texture TLBs translate through callbacks here; X mode
// rectangles also take the traversal directions, polygon stipple and 8-bit CI buffers (xf86-video-crime).
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>

namespace emu::crimesim {

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"

struct Sim {
	uint32_t reg[0x2000 / 4] = {};	/* RE + 0x2000 .. 0x3fff, 64-bit registers high word first */
	std::function<uint8_t *(unsigned tlb, unsigned tx, unsigned ty)> tile; /* fb TLB A, B, C tile, null: invalid */
	std::function<uint8_t *(unsigned lin, unsigned page)> lin;	/* linear TLB A, B 4 KiB page */
	std::function<uint8_t *(unsigned slot)> tex;			/* texture TLB 64 KiB tile */
	std::function<void(const std::string &)> error;
	unsigned long errors = 0, warnings = 0, prims = 0, pixels = 0, outside = 0, lin_pixels = 0;
	unsigned aa_cov = 0;		/* antialiased line fragment coverage, 0..256 */
};

inline void sim_error(Sim *re, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
inline void sim_error(Sim *re, const char *fmt, ...)
{
	char buf[256];
	va_list ap;

	re->errors++;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (re->error)
		re->error(buf);
}

#define RE_PP		0x2000
#define RE_MTE		0x3000
#define RE_START	0x800

#define PP_BUFMODE_DST	0x008
#define PP_CLIPMODE	0x010
#define PP_DRAWMODE	0x018
#define PP_SCISSOR	0x048
#define PP_WINOFS_DST	0x058
#define PP_PRIMITIVE	0x060
#define PP_VERTEX_X0	0x070
#define PP_VERTEX_GL0	0x080
#define PP_FGCOLOR	0x0d0
#define PP_SHADE_RS	0x0e0
#define PP_TEX_MODE	0x110
#define PP_TEX_FORMAT	0x118
#define PP_TEX_SQS	0x120
#define PP_TEX_TQS	0x128
#define PP_TEX_QS	0x130
#define PP_TEX_FLAGS	0x134
#define PP_TEX_DSQDX	0x138
#define PP_TEX_DQDX	0x158
#define PP_TEX_ENV	0x168
#define PP_FOG_COLOR	0x170
#define PP_FOG_FS	0x178
#define PP_ALPHATEST	0x198
#define PP_BLEND_CONST	0x1a0
#define PP_BLEND_FUNC	0x1a8
#define PP_LOGICOP	0x1b0
#define PP_COLORMASK	0x1b8
#define PP_DEPTH_FUNC	0x1c0
#define PP_DEPTH_ZS	0x1c8
#define PP_STENCIL_MODE	0x1e0
#define PP_STENCIL_MASK	0x1e8
#define PP_NULL		0x1f0

#define MTE_MODE	0x00
#define MTE_BYTEMASK	0x08
#define MTE_FGVALUE	0x18
#define MTE_DST0	0x30
#define MTE_DST1	0x38
#define MTE_DSTYSTEP	0x48

#define DM_GL		(1U << 22)
#define DM_POLYSTIPPLE	(1U << 18)
#define DM_OPAQUESTIPPLE	(1U << 17)
#define DM_LINESTIPPLE	(1U << 19)
#define DM_AALINE	(1U << 12)
#define PP_STIPPLE_MODE		0x0c0
#define PP_STIPPLE_PATTERN	0x0c4
#define DM_SCISSOR	(1U << 20)
#define DM_SHADE	(1U << 16)
#define DM_TEXTURE	(1U << 15)
#define DM_FOG		(1U << 14)
#define DM_ALPHATEST	(1U << 11)
#define DM_BLEND	(1U << 10)
#define DM_LOGICOP	(1U << 9)
#define DM_DITHER	(1U << 8)
#define DM_COLORMASK	(1U << 7)
#define DM_DEPTHTEST	(1U << 2)
#define DM_DEPTHMASK	(1U << 1)
#define DM_STENCIL	(1U << 0)

inline uint32_t pp32(const Sim *re, unsigned off)
{
	return re->reg[(RE_PP - 0x2000 + off) / 4];
}

inline uint64_t pp64(const Sim *re, unsigned off)
{
	return (uint64_t)pp32(re, off) << 32 | pp32(re, off + 4);
}

inline uint32_t mte32(const Sim *re, unsigned off)
{
	return re->reg[(RE_MTE - 0x2000 + off) / 4];
}

/* 16 x 16 tile TLB space; anything not backed by the bound object is the scratch tile */
inline uint8_t *fb_addr(Sim *re, unsigned tlb, int x, int y, unsigned cpp)
{
	unsigned xb, tx, ty;
	uint8_t *t;

	if (x < 0 || y < 0 || x * cpp >= 16 * 512 || y >= 16 * 128) {
		re->warnings++;
		return NULL;
	}
	xb = x * cpp;
	tx = xb / 512;
	ty = y / 128;
	t = re->tile ? re->tile(tlb, tx, ty) : NULL;
	if (!t) {
		re->outside++;
		return NULL;
	}
	return t + ((y % 128) * 512 | xb % 512);
}

/* colour buffers are R, G, B, A in memory, TLB C holds a native S8Z24 word */
/* BufMode buffer types 4 and 5: linear TLB A and B, translation by L bits 16:12 only */
inline uint8_t *lin_addr(Sim *re, unsigned type, uint32_t l)
{
	uint8_t *p = re->lin ? re->lin(type - 4, (l >> 12) & 31) : NULL;

	if (!p) {
		sim_error(re, "linear TLB %c address %#x not mapped", 'A' + type - 4, l);
		return NULL;
	}
	return p + (l & 0xfff);
}

inline uint32_t word_get(unsigned tlb, const uint8_t *p)
{
	uint32_t v;

	if (tlb == 2) {
		memcpy(&v, p, 4);
		return v;
	}
	return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
}

inline void word_put(unsigned tlb, uint8_t *p, uint32_t v)
{
	if (tlb == 2) {
		memcpy(p, &v, 4);
		return;
	}
	p[0] = v >> 24;
	p[1] = v >> 16;
	p[2] = v >> 8;
	p[3] = v;
}

/*
 * Colour buffers by BufMode pixDepth: 32 bpp RGBA bytes, 16 bpp A1_RGB5 and
 * 8 bpp RG3_B2 words (crmre cbuf: stored truncated, dither off), the small
 * ones as native words like Mesa's packed formats. Reads expand by bit
 * replication (crime-submittest CRIME_PROBE_SMALL: blend, logic op and
 * colour mask exact for every word).
 */
/* bytes a pixel takes in memory: the word (bufDepth), shared by two pixels with doublePix */
inline unsigned cbuf_bytes(uint32_t bufmode)
{
	unsigned d = (bufmode >> 8) & 3;

	return d == 2 ? 4 : d == 1 ? 2 : 1;
}

/* pixel size by pixDepth */
inline unsigned cbuf_pix_bytes(uint32_t bufmode)
{
	unsigned d = (bufmode >> 2) & 3;

	return d == 2 ? 4 : d == 1 ? 2 : 1;
}

/*
 * doublePix (crmre cbuf: 0x226/0x227 16-bit pixels in a 32-bit word,
 * 0x112/0x113 8-bit in a 16-bit word): sel 0 is the low half, sel 1 the
 * high half of the native word, the other half untouched.
 */
inline uint32_t cbuf_raw_get(uint32_t bufmode, const uint8_t *p)
{
	unsigned pb = cbuf_pix_bytes(bufmode), shift = (bufmode & 1) * 8 * pb;
	uint32_t w32;
	uint16_t w16;

	if (!(bufmode & 2))
		return pb == 2 ? (memcpy(&w16, p, 2), w16) : p[0];
	if (pb == 2) {
		memcpy(&w32, p, 4);
		return (w32 >> shift) & 0xffff;
	}
	memcpy(&w16, p, 2);
	return (w16 >> shift) & 0xff;
}

inline void cbuf_raw_put(uint32_t bufmode, uint8_t *p, uint32_t v)
{
	unsigned pb = cbuf_pix_bytes(bufmode), shift = (bufmode & 1) * 8 * pb;
	uint32_t w32;
	uint16_t w16;

	if (!(bufmode & 2)) {
		if (pb == 2) {
			w16 = v;
			memcpy(p, &w16, 2);
		} else {
			p[0] = v;
		}
	} else if (pb == 2) {
		memcpy(&w32, p, 4);
		w32 = (w32 & ~(0xffffU << shift)) | v << shift;
		memcpy(p, &w32, 4);
	} else {
		memcpy(&w16, p, 2);
		w16 = (w16 & ~(0xff << shift)) | v << shift;
		memcpy(p, &w16, 2);
	}
}

inline uint32_t cbuf_get(unsigned tlb, uint32_t bufmode, const uint8_t *p)
{
	uint32_t v, r, g, b;

	switch (cbuf_pix_bytes(bufmode)) {
	case 4:
		return word_get(tlb, p);
	case 2:
		v = cbuf_raw_get(bufmode, p);
		r = (v >> 10) & 31;
		g = (v >> 5) & 31;
		b = v & 31;
		return (r << 3 | r >> 2) << 24 | (g << 3 | g >> 2) << 16 | (b << 3 | b >> 2) << 8 |
		       (v & 0x8000 ? 0xff : 0);
	default:
		v = cbuf_raw_get(bufmode, p);
		r = v >> 5;
		g = (v >> 2) & 7;
		b = v & 3;
		return (r << 5 | r << 2 | r >> 1) << 24 | (g << 5 | g << 2 | g >> 1) << 16 |
		       (b * 0x55) << 8 | 0xff;
	}
}

inline void cbuf_put(unsigned tlb, uint32_t bufmode, uint8_t *p, uint32_t c)
{
	switch (cbuf_pix_bytes(bufmode)) {
	case 4:
		word_put(tlb, p, c);
		break;
	case 2:
		cbuf_raw_put(bufmode, p, (c & 0x80) << 8 | ((c >> 24) & 0xf8) << 7 |
					 ((c >> 16) & 0xf8) << 2 | ((c >> 8) & 0xff) >> 3);
		break;
	default:
		cbuf_raw_put(bufmode, p, ((c >> 24) & 0xe0) | ((c >> 16) & 0xe0) >> 3 |
					 ((c >> 8) & 0xff) >> 6);
	}
}

/*
 * Dither on 16/8 bpp (crime-submittest CRIME_PROBE_DITHER): a 4x4 ordered
 * matrix in memory coordinates on the full range field value,
 * floor(v * N / 255 + D / 16); approximate, 97% of the O2's thresholds
 * match, the rest are one step apart. The alpha bit is not dithered.
 */
inline unsigned dither_field(uint32_t v, unsigned n, unsigned d)
{
	unsigned N = (1U << n) - 1, q = (v * N * 16 + d * 255) / (255 * 16);

	return q > N ? N : q;
}

inline void cbuf_put_dither(uint32_t bufmode, uint8_t *p, uint32_t c, int x, int y)
{
	static const uint8_t mat[4][4] = {
		{ 1, 9, 5, 13 }, { 11, 3, 15, 7 }, { 4, 12, 0, 8 }, { 14, 6, 10, 2 }
	};
	unsigned d = mat[y & 3][x & 3];

	if (cbuf_pix_bytes(bufmode) == 2)
		cbuf_raw_put(bufmode, p, (c & 0x80) << 8 | dither_field(c >> 24, 5, d) << 10 |
					 dither_field((c >> 16) & 0xff, 5, d) << 5 |
					 dither_field((c >> 8) & 0xff, 5, d));
	else
		cbuf_raw_put(bufmode, p, dither_field(c >> 24, 3, d) << 5 |
					 dither_field((c >> 16) & 0xff, 3, d) << 2 |
					 dither_field((c >> 8) & 0xff, 2, d));
}

inline int compare(unsigned func, uint32_t a, uint32_t b)
{
	switch (func & 7) {
	case 0: return 0;
	case 1: return a < b;
	case 2: return a == b;
	case 3: return a <= b;
	case 4: return a > b;
	case 5: return a != b;
	case 6: return a >= b;
	default: return 1;
	}
}

inline uint32_t stencil_op(unsigned op, uint32_t s, uint32_t ref)
{
	switch (op) {
	case 1: return 0;
	case 2: return ref;
	case 3: return s < 255 ? s + 1 : 255;
	case 4: return s > 0 ? s - 1 : 0;
	case 5: return ~s & 0xff;
	default: return s;
	}
}

inline uint32_t logic_op(unsigned op, uint32_t s, uint32_t d)
{
	switch (op & 15) {
	case 0: return 0;
	case 1: return s & d;
	case 2: return s & ~d;
	case 3: return s;
	case 4: return ~s & d;
	case 5: return d;
	case 6: return s ^ d;
	case 7: return s | d;
	case 8: return ~(s | d);
	case 9: return ~(s ^ d);
	case 10: return ~d;
	case 11: return s | ~d;
	case 12: return ~s;
	case 13: return ~s | d;
	case 14: return ~(s & d);
	default: return ~0U;
	}
}

inline int ch(uint32_t c, unsigned i)
{
	return (c >> (24 - 8 * i)) & 0xff;
}

inline double factor(unsigned sel, int is_src, unsigned i, uint32_t s, uint32_t d, uint32_t k)
{
	double sa = ch(s, 3) / 255.0, da = ch(d, 3) / 255.0;

	switch (sel) {
	case 0: return 0;
	case 1: return 1;
	case 2: return (is_src ? ch(d, i) : ch(s, i)) / 255.0;
	case 3: return 1 - (is_src ? ch(d, i) : ch(s, i)) / 255.0;
	case 4: return sa;
	case 5: return 1 - sa;
	case 6: return da;
	case 7: return 1 - da;
	case 8: return ch(k, i) / 255.0;
	case 9: return 1 - ch(k, i) / 255.0;
	case 10: return ch(k, 3) / 255.0;
	case 11: return 1 - ch(k, 3) / 255.0;
	default: return i == 3 ? 1 : (sa < 1 - da ? sa : 1 - da);
	}
}

inline uint32_t blend(uint32_t func, uint32_t s, uint32_t d, uint32_t k)
{
	unsigned eq = (func >> 8) & 15, sf = (func >> 4) & 15, df = func & 15, i;
	uint32_t out = 0;

	for (i = 0; i < 4; i++) {
		double cs = ch(s, i), cd = ch(d, i), r;

		switch (eq) {
		case 1: r = cs < cd ? cs : cd; break;
		case 2: r = cs > cd ? cs : cd; break;
		case 3: r = cs * factor(sf, 1, i, s, d, k) - cd * factor(df, 0, i, s, d, k); break;
		case 4: r = cd * factor(df, 0, i, s, d, k) - cs * factor(sf, 1, i, s, d, k); break;
		default: r = cs * factor(sf, 1, i, s, d, k) + cd * factor(df, 0, i, s, d, k); break;
		}
		r = r < 0 ? 0 : r > 255 ? 255 : r + 0.5;
		out |= (uint32_t)r << (24 - 8 * i);
	}
	return out;
}

inline uint32_t fog(uint32_t c, uint32_t fogc, int f)
{
	uint32_t out = c & 0xff;
	unsigned i;

	f = f < 0 ? 0 : f > 255 ? 255 : f;
	for (i = 0; i < 3; i++) {
		double r = (ch(c, i) * f + ch(fogc, i) * (255 - f)) / 255.0 + 0.5;

		out |= (uint32_t)r << (24 - 8 * i);
	}
	return out;
}

inline int clamp8(int64_t v)
{
	v >>= 12;
	return v < 0 ? 0 : v > 255 ? 255 : (int)v;
}

struct tri {
	int64_t x[3], y[3];
	unsigned edge;
	int x0, y0;
};

inline int64_t edge_fn(const struct tri *t, unsigned a, unsigned b, int64_t px, int64_t py)
{
	return (t->x[b] - t->x[a]) * (py - t->y[a]) - (t->y[b] - t->y[a]) * (px - t->x[a]);
}

inline int tri_covers(const struct tri *t, int px, int py)
{
	static const unsigned cw[2][3][2] = {
		{ { 0, 1 }, { 1, 2 }, { 2, 0 } },
		{ { 0, 2 }, { 2, 1 }, { 1, 0 } },
	};
	int64_t X = (int64_t)px << 6, Y = (int64_t)py << 6;
	unsigned o = edge_fn(t, 0, 1, t->x[2], t->y[2]) < 0, i;

	for (i = 0; i < 3; i++) {
		unsigned a = cw[o][i][0], b = cw[o][i][1];
		int64_t e = edge_fn(t, a, b, X, Y);
		int64_t dx = t->x[b] - t->x[a], dy = t->y[b] - t->y[a];

		if (e > 0 || (e == 0 && ((dy == 0 && dx > 0) || dy < 0)))
			continue;
		return 0;
	}
	return 1;
}

/* edge code the RE needs for the sorted vertices (crmre tri_setup) */
inline unsigned expected_edge(const struct tri *t)
{
	int ltr = edge_fn(t, 0, 2, t->x[1], t->y[1]) < 0;
	int down = ltr ? t->x[2] >= t->x[0] : t->x[2] <= t->x[0];

	return (down ? 2 : 0) | (ltr ? 0 : 1);
}

inline int64_t plane32(const Sim *re, unsigned s, unsigned dx, unsigned dy,
		       const struct tri *t, int x, int y)
{
	return (int64_t)(int32_t)pp32(re, s) + (int64_t)(int32_t)pp32(re, dx) * (x - t->x0) +
	       (int64_t)(int32_t)pp32(re, dy) * (y - t->y0);
}

/*
 * Texturing after crmre's texture and mip tests: S'W, T'W and W planes
 * divided per pixel (texture at S' in [1, 2)), linear-mantissa LOD,
 * bilinear weights in 1/16, IRIX level slots and texel layouts.
 */
inline unsigned tex_offset(unsigned xb, unsigned y, int subtiled)
{
	if (!subtiled)
		return y << 9 | xb;
	return ((y & 0x4c) << 9) + ((y & 0x30) << 5) + ((y & 3) << 3) + ((xb & 0x180) << 6) +
	       ((xb & 0x78) << 2) + (xb & 7);
}

inline void tex_level_addr(unsigned k, unsigned u, unsigned v, unsigned bpp, int subtiled,
			   unsigned *slot, unsigned *off)
{
	static const unsigned base[4] = { 0, 64, 80, 88 };
	static const unsigned small_off[7] = { 0x0, 0x8000, 0xc000, 0xe000, 0xf000, 0xf800, 0xfc00 };
	unsigned xb = u * (bpp / 8);

	if (k <= 3) {
		*slot = base[k] + (v >> 7) * (k ? 4 : 8) + (xb >> 9);
		*off = tex_offset(xb & 511, v & 127, subtiled);
		return;
	}
	*slot = (k == 4 || k == 6) ? 92 : 93;
	*off = small_off[k - 4] + tex_offset(xb, v, subtiled);
}

/* texel channels 0..255; base format tells which ones the texture has */
struct texel {
	double c[4];
};

enum { BASE_RGB, BASE_RGBA, BASE_ALPHA, BASE_LUM, BASE_LA, BASE_INT };

inline unsigned rep5(unsigned v)
{
	return v << 3 | v >> 2;
}

inline int tex_base(unsigned type)
{
	switch (type) {
	case 1: return BASE_RGB;
	case 2: case 4: return BASE_RGBA;
	case 5: return BASE_ALPHA;
	case 6: return BASE_INT;
	case 7: return BASE_LUM;
	case 8: return BASE_LA;
	}
	return -1;
}

inline void fetch(Sim *re, uint32_t mode, unsigned k, int u, int v, struct texel *tx)
{
	unsigned type = (mode >> 20) & 15, bpp = ((mode >> 18) & 3) == 2 ? 32 : 16, slot, off;
	const uint8_t *p;

	tex_level_addr(k, u, v, bpp, (mode >> 24) & 1, &slot, &off);
	p = slot < 112 && re->tex ? re->tex(slot) : NULL;
	if (!p) {
		sim_error(re, "texel (%d,%d) of level %u in unbound slot %u", u, v, k, slot);
		memset(tx, 0, sizeof(*tx));
		return;
	}
	p += off;
	if (bpp == 32) {
		tx->c[0] = p[0];
		tx->c[1] = p[1];
		tx->c[2] = p[2];
		tx->c[3] = type == 1 ? 255 : p[3];
		return;
	}
	unsigned h = p[0] << 8 | p[1];

	switch (type) {
	case 1:
	case 2:
		tx->c[0] = rep5(h >> 10 & 31);
		tx->c[1] = rep5(h >> 5 & 31);
		tx->c[2] = rep5(h & 31);
		tx->c[3] = type == 1 || (h & 0x8000) ? 255 : 0;
		break;
	case 4:
		tx->c[0] = (h >> 12) * 17;
		tx->c[1] = (h >> 8 & 15) * 17;
		tx->c[2] = (h >> 4 & 15) * 17;
		tx->c[3] = (h & 15) * 17;
		break;
	case 5:
		tx->c[0] = tx->c[1] = tx->c[2] = 0;
		tx->c[3] = h & 0xff;
		break;
	case 6:
		tx->c[0] = tx->c[1] = tx->c[2] = tx->c[3] = h >> 8;
		break;
	case 7:
		tx->c[0] = tx->c[1] = tx->c[2] = h >> 8;
		tx->c[3] = 255;
		break;
	default:
		tx->c[0] = tx->c[1] = tx->c[2] = h >> 8;
		tx->c[3] = h & 0xff;
	}
}

inline int wrap(unsigned mode_wrap, int i, int n)
{
	if (mode_wrap == 1)
		return ((i % n) + n) % n;
	return i < 0 ? 0 : i >= n ? n - 1 : i;
}

inline void sample_level(Sim *re, uint32_t mode, unsigned k, int lw, int lh,
			 double s, double t, int linear, struct texel *out)
{
	unsigned ws = (mode >> 4) & 3, wt = (mode >> 2) & 3, i;
	int w = 1 << lw, h = 1 << lh;

	if (!linear) {
		fetch(re, mode, k, wrap(ws, (int)floor(s * w), w), wrap(wt, (int)floor(t * h), h), out);
		return;
	}
	double u = s * w - 0.5, v = t * h - 0.5;
	int u0 = (int)floor(u), v0 = (int)floor(v);
	double fu = floor((u - u0) * 16) / 16, fv = floor((v - v0) * 16) / 16;
	struct texel q[4];

	fetch(re, mode, k, wrap(ws, u0, w), wrap(wt, v0, h), &q[0]);
	fetch(re, mode, k, wrap(ws, u0 + 1, w), wrap(wt, v0, h), &q[1]);
	fetch(re, mode, k, wrap(ws, u0, w), wrap(wt, v0 + 1, h), &q[2]);
	fetch(re, mode, k, wrap(ws, u0 + 1, w), wrap(wt, v0 + 1, h), &q[3]);
	for (i = 0; i < 4; i++)
		out->c[i] = (q[0].c[i] * (1 - fu) + q[1].c[i] * fu) * (1 - fv) +
			    (q[2].c[i] * (1 - fu) + q[3].c[i] * fu) * fv;
}

inline void tex_coord(const Sim *re, const struct tri *t, int x, int y, double *s,
		      double *tc)
{
	uint32_t flags = pp32(re, PP_TEX_FLAGS);
	double ss = flags & 1 ? 0x1p39 : 0x1p43, ts = flags & 2 ? 0x1p39 : 0x1p43;
	int dx = x - t->x0, dy = y - t->y0;
	double sw = ((double)(int64_t)pp64(re, PP_TEX_SQS) - 0x800 +
		     (double)(int64_t)pp64(re, PP_TEX_DSQDX) * dx +
		     (double)(int64_t)pp64(re, PP_TEX_DSQDX + 8) * dy) / ss;
	double tw = ((double)(int64_t)pp64(re, PP_TEX_TQS) - 0x800 +
		     (double)(int64_t)pp64(re, PP_TEX_DSQDX + 16) * dx +
		     (double)(int64_t)pp64(re, PP_TEX_DSQDX + 24) * dy) / ts;
	double w = ((double)(int32_t)pp32(re, PP_TEX_QS) - 0x800 +
		    (double)(int32_t)pp32(re, PP_TEX_DQDX) * dx +
		    (double)(int32_t)pp32(re, PP_TEX_DQDX + 4) * dy) / 0x1p29;

	if (w <= 0)
		w = 0x1p-17;
	*s = sw / w - 1;
	*tc = tw / w - 1;
}

inline int mul8(double a, double b)
{
	return (int)((a * b + 127) / 255);
}

inline uint32_t texture(Sim *re, const struct tri *t, int x, int y, uint32_t c)
{
	uint32_t mode = pp32(re, PP_TEX_MODE), env = pp32(re, PP_TEX_ENV);
	uint64_t fmt = pp64(re, PP_TEX_FORMAT);
	int lw = (fmt >> 36) & 15, lh = (fmt >> 32) & 15, k0 = (mode >> 14) & 15;
	int maxl = (lw > lh ? lw : lh), base = tex_base((mode >> 20) & 15);
	unsigned minf = (mode >> 7) & 7, mag = (mode >> 6) & 1, i;
	double s, tc, s1, t1, s2, t2, rho, lambda, f[4], e[4];
	struct texel tx, tx2;
	int m_e, lev;
	uint32_t out = 0;

	if (base < 0) {
		sim_error(re, "texel type %u not modelled", (mode >> 20) & 15);
		return c;
	}
	tex_coord(re, t, x, y, &s, &tc);
	tex_coord(re, t, x + 1, y, &s1, &t1);
	tex_coord(re, t, x, y + 1, &s2, &t2);
	rho = fmax(hypot((s1 - s) * (1 << lw), (t1 - tc) * (1 << lh)),
		   hypot((s2 - s) * (1 << lw), (t2 - tc) * (1 << lh)));
	/* exponent + (mantissa - 1) */
	lambda = rho > 0 ? (frexp(rho, &m_e) * 2 - 1) + (m_e - 1) : -1;

	if (lambda <= 0 || minf <= 1) {
		sample_level(re, mode, k0, lw, lh, s, tc, lambda <= 0 ? mag : minf, &tx);
	} else if (minf <= 3) {
		lev = lambda <= 0.5 ? 0 : (int)ceil(lambda + 0.5) - 1;
		lev = lev > maxl ? maxl : lev;
		sample_level(re, mode, k0 + lev, lw - lev > 0 ? lw - lev : 0,
			     lh - lev > 0 ? lh - lev : 0, s, tc, minf == 3, &tx);
	} else {
		int d1 = (int)floor(lambda);
		double fr = floor((lambda - d1) * 16) / 16;

		if (d1 >= maxl) {
			d1 = maxl;
			fr = 0;
		}
		sample_level(re, mode, k0 + d1, lw - d1 > 0 ? lw - d1 : 0, lh - d1 > 0 ? lh - d1 : 0,
			     s, tc, minf == 5, &tx);
		if (fr > 0) {
			int d2 = d1 + 1;

			sample_level(re, mode, k0 + d2, lw - d2 > 0 ? lw - d2 : 0,
				     lh - d2 > 0 ? lh - d2 : 0, s, tc, minf == 5, &tx2);
			for (i = 0; i < 4; i++)
				tx.c[i] = tx.c[i] * (1 - fr) + tx2.c[i] * fr;
		}
	}

	for (i = 0; i < 4; i++) {
		f[i] = (c >> (24 - 8 * i)) & 0xff;
		e[i] = (env >> (24 - 8 * i)) & 0xff;
		tx.c[i] = floor(tx.c[i] + 0.5);
	}
	/* GL 1.1 texture environment by base format */
	switch (mode & 3) {
	case 3: /* REPLACE */
		if (base != BASE_ALPHA)
			for (i = 0; i < 3; i++)
				f[i] = tx.c[i];
		if (base == BASE_RGBA || base == BASE_ALPHA || base == BASE_LA || base == BASE_INT)
			f[3] = tx.c[3];
		break;
	case 1: /* DECAL */
		if (base == BASE_RGB)
			for (i = 0; i < 3; i++)
				f[i] = tx.c[i];
		else if (base == BASE_RGBA)
			for (i = 0; i < 3; i++)
				f[i] = mul8(f[i], 255 - tx.c[3]) + mul8(tx.c[i], tx.c[3]);
		break;
	case 2: /* BLEND */
		if (base != BASE_ALPHA)
			for (i = 0; i < 3; i++)
				f[i] = mul8(f[i], 255 - tx.c[i]) + mul8(e[i], tx.c[i]);
		if (base == BASE_INT)
			f[3] = mul8(f[3], 255 - tx.c[3]) + mul8(e[3], tx.c[3]);
		else if (base != BASE_RGB && base != BASE_LUM)
			f[3] = mul8(f[3], tx.c[3]);
		break;
	default: /* MODULATE */
		if (base != BASE_ALPHA)
			for (i = 0; i < 3; i++)
				f[i] = mul8(f[i], tx.c[i]);
		if (base != BASE_RGB && base != BASE_LUM)
			f[3] = mul8(f[3], tx.c[3]);
	}
	for (i = 0; i < 4; i++) {
		int v = (int)f[i];

		out |= (uint32_t)(v < 0 ? 0 : v > 255 ? 255 : v) << (24 - 8 * i);
	}
	return out;
}

inline void fragment(Sim *re, const struct tri *t, int x, int y)
{
	uint32_t dm = pp32(re, PP_DRAWMODE), c, d, zs = 0, s = 0, zb = 0, zf = 0;
	uint32_t winofs = pp32(re, PP_WINOFS_DST), bufmode = pp32(re, PP_BUFMODE_DST);
	int fx = x + (int16_t)(winofs >> 16), fy = y + (int16_t)winofs;
	unsigned dst = (bufmode >> 10) & 7, i;
	uint8_t *cp, *zp = NULL;
	int zpass = 1;

	if (dm & DM_SCISSOR) {
		uint64_t sc = pp64(re, PP_SCISSOR);

		if (x < (int)(sc >> 48 & 0xffff) || y < (int)(sc >> 32 & 0xffff) ||
		    x >= (int)(sc >> 16 & 0xffff) || y >= (int)(sc & 0xffff))
			return;
	}
	cp = fb_addr(re, dst, fx, fy, cbuf_bytes(bufmode));
	if (!cp)
		return;
	re->pixels++;
	d = cbuf_get(dst, bufmode, cp);

	if (dm & DM_SHADE) {
		static const unsigned dx[4] = { 0x10, 0x14, 0x20, 0x24 };
		static const unsigned dy[4] = { 0x18, 0x1c, 0x28, 0x2c };

		for (c = 0, i = 0; i < 4; i++)
			c |= (uint32_t)clamp8(plane32(re, PP_SHADE_RS + 4 * i, PP_SHADE_RS + dx[i],
						      PP_SHADE_RS + dy[i], t, x, y)) << (24 - 8 * i);
	} else {
		c = pp32(re, PP_FGCOLOR);
	}
	if (dm & DM_TEXTURE)
		c = texture(re, t, x, y, c);
	/* antialiased lines scale alpha by coverage */
	if (dm & DM_AALINE)
		c = (c & 0xffffff00) | ((c & 0xff) * re->aa_cov) >> 8;
	if (dm & DM_FOG)
		c = fog(c, pp32(re, PP_FOG_COLOR),
			clamp8(plane32(re, PP_FOG_FS, PP_FOG_FS + 8, PP_FOG_FS + 16, t, x, y)));
	if ((dm & DM_ALPHATEST) &&
	    !compare(pp32(re, PP_ALPHATEST) >> 8, c & 0xff, pp32(re, PP_ALPHATEST) & 0xff))
		return;
	if (dm & (DM_DEPTHTEST | DM_STENCIL)) {
		zp = fb_addr(re, 2, fx, fy, 4);
		if (zp) {
			zs = word_get(2, zp);
			s = zs >> 24;
			zb = zs & 0xffffff;
		}
	}
	if (dm & DM_DEPTHTEST) {
		int64_t z = (int64_t)pp64(re, PP_DEPTH_ZS) +
			    (int64_t)pp64(re, PP_DEPTH_ZS + 8) * (x - t->x0) +
			    (int64_t)pp64(re, PP_DEPTH_ZS + 16) * (y - t->y0);

		zf = (uint32_t)(z >> 12) & 0xffffff;
		zpass = compare(pp32(re, PP_DEPTH_FUNC) >> 25, zf, zb);
	}
	if (dm & DM_STENCIL) {
		uint32_t mode = pp32(re, PP_STENCIL_MODE), wmask = pp32(re, PP_STENCIL_MASK);
		uint32_t ref = mode >> 24, mask = (mode >> 16) & 0xff, ns;
		int spass = compare(mode >> 12, ref & mask, s & mask);
		unsigned op = spass ? (zpass ? mode & 15 : (mode >> 4) & 15) : (mode >> 8) & 15;

		ns = stencil_op(op, s, ref);
		s = (s & ~wmask) | (ns & wmask & 0xff);
		zs = (zs & 0xffffff) | s << 24;
		if (zp)
			word_put(2, zp, zs);
		if (!spass)
			return;
	}
	if (!zpass)
		return;
	if ((dm & DM_DEPTHTEST) && (dm & DM_DEPTHMASK) && zp)
		word_put(2, zp, (zs & 0xff000000) | zf);
	if (dm & DM_BLEND)
		c = blend(pp32(re, PP_BLEND_FUNC), c, d, pp32(re, PP_BLEND_CONST));
	if (dm & DM_LOGICOP)
		c = logic_op(pp32(re, PP_LOGICOP), c, d);
	if (dm & DM_COLORMASK)
		c = (c & pp32(re, PP_COLORMASK)) | (d & ~pp32(re, PP_COLORMASK));
	if (cbuf_pix_bytes(bufmode) != 4 && (dm & DM_DITHER))
		cbuf_put_dither(bufmode, cp, c, x, y);
	else
		cbuf_put(dst, bufmode, cp, c);
}

inline void triangle(Sim *re)
{
	uint32_t prim = pp32(re, PP_PRIMITIVE);
	int64_t xmin, xmax, ymin, ymax;
	struct tri t;
	unsigned i, k;
	int x, y;

	if (!(pp32(re, PP_DRAWMODE) & DM_GL))
		sim_error(re, "triangle without GL DrawMode");
	if (pp32(re, PP_CLIPMODE))
		sim_error(re, "screen masks and clip IDs are not modelled");
	t.edge = (prim >> 16) & 3;
	for (i = 0; i < 3; i++) {
		uint64_t v = pp64(re, PP_VERTEX_GL0 + 8 * i);

		t.x[i] = (int32_t)(v >> 32);
		t.y[i] = (int32_t)v;
	}
	if (t.y[0] > t.y[1] || t.y[1] > t.y[2]) {
		sim_error(re, "unsorted triangle vertices y %lld %lld %lld: the RE hangs",
			  (long long)t.y[0], (long long)t.y[1], (long long)t.y[2]);
		return;
	}
	/* found with crime-replay on a Quake 3 batch: zero area plus texturing locks up */
	if (edge_fn(&t, 0, 2, t.x[1], t.y[1]) == 0 && (pp32(re, PP_DRAWMODE) & DM_TEXTURE)) {
		sim_error(re, "zero area textured triangle: the RE hangs");
		return;
	}
	if (t.edge != expected_edge(&t))
		sim_error(re, "edge code %u, the sorted vertices need %u", t.edge, expected_edge(&t));
	k = (t.edge & 2) ? 0 : 2;
	t.x0 = (int)(t.x[k] >> 6);
	t.y0 = (int)(t.y[k] >> 6);

	xmin = xmax = t.x[0];
	ymin = t.y[0];
	ymax = t.y[2];
	for (i = 1; i < 3; i++) {
		xmin = t.x[i] < xmin ? t.x[i] : xmin;
		xmax = t.x[i] > xmax ? t.x[i] : xmax;
	}
	for (y = (int)(ymin >> 6); y <= (int)(ymax >> 6) + 1; y++)
		for (x = (int)(xmin >> 6); x <= (int)(xmax >> 6) + 1; x++)
			if (tri_covers(&t, x, y))
				fragment(re, &t, x, y);
	re->prims++;
}

/*
 * GL line (IRIX ColorOptLine/SmoothRGBLine): DDA along the major axis from
 * the first rasterized pixel round(start), end pixel excluded; smooth
 * colour starts at Rs.. with the major axis gradients.
 */
/*
 * Antialiased line, approximate: per major axis sample from GL0 to GL1 two
 * pixels share the coverage by the ideal minor position, the end cells
 * scaled by Antialias.cov; colour through the fragment pipeline with the
 * shade planes from the start sample. The O2 (crime-submittest
 * CRIME_PROBE_AALINE) shows one pixel of coverage per step over two pixels.
 */
inline void aa_line(Sim *re)
{
	uint64_t a = pp64(re, PP_VERTEX_GL0), b = pp64(re, PP_VERTEX_GL0 + 8);
	double x0 = (int32_t)(a >> 32) / 64.0, y0 = (int32_t)a / 64.0;
	double x1 = (int32_t)(b >> 32) / 64.0, y1 = (int32_t)b / 64.0;
	uint32_t cov = pp32(re, 0x194);
	bool xmaj = fabs(y1 - y0) <= fabs(x1 - x0);
	double d0 = xmaj ? x0 : y0, d1 = xmaj ? x1 : y1, m0 = xmaj ? y0 : x0, m1 = xmaj ? y1 : x1;
	int start = (int)floor(d0 + 0.5), end = (int)floor(d1 + 0.5), step = end >= start ? 1 : -1;
	int i, n = abs(end - start);
	struct tri t = { .x0 = (int)floor(x0 + 0.5), .y0 = (int)floor(y0 + 0.5) };

	for (i = 0; i <= n; i++) {
		int maj = start + i * step;
		double minor = d1 != d0 ? m0 + (maj - d0) * (m1 - m0) / (d1 - d0) : m0;
		int lo = (int)floor(minor);
		double f = minor - lo;
		unsigned endc = i == 0 ? (cov >> 8) & 127 : i == n ? cov & 127 : 64;
		int k;

		for (k = 0; k < 2; k++) {
			double w = k ? f : 1 - f;

			re->aa_cov = (unsigned)lround(w * endc * 4);
			if (re->aa_cov)
				fragment(re, &t, xmaj ? maj : lo + k, xmaj ? lo + k : maj);
		}
	}
	re->prims++;
}

inline void line(Sim *re)
{
	uint64_t a = pp64(re, PP_VERTEX_GL0), b = pp64(re, PP_VERTEX_GL0 + 8);
	double x0 = (int32_t)(a >> 32) / 64.0, y0 = (int32_t)a / 64.0;
	double x1 = (int32_t)(b >> 32) / 64.0, y1 = (int32_t)b / 64.0;
	uint32_t dm = pp32(re, PP_DRAWMODE), prim = pp32(re, PP_PRIMITIVE);
	bool xmaj = fabs(y1 - y0) <= fabs(x1 - x0);
	double d0 = xmaj ? x0 : y0, d1 = xmaj ? x1 : y1, slope;
	int start = (int)floor(d0 + 0.5), end = (int)floor(d1 + 0.5), step = end >= start ? 1 : -1;
	uint32_t bufmode = pp32(re, PP_BUFMODE_DST);
	unsigned dst = (bufmode >> 10) & 7, k;
	int i, n = abs(end - start);

	if (((prim >> 5) & 0x7ff) != 1 || !(prim & (1U << 18)))
		sim_error(re, "line primitive %#x: only width 1 without the last pixel modelled", prim);
	if (dm & (DM_DEPTHTEST | DM_STENCIL | DM_FOG | DM_TEXTURE | DM_ALPHATEST | DM_BLEND))
		sim_error(re, "line with DrawMode %#x not modelled", dm);
	/* line stipple: crmre stipple, MSB first from the index, repeat in mode bits 7:0 */
	if ((dm & DM_LINESTIPPLE) && (n >= 127 || ((pp32(re, PP_STIPPLE_MODE) >> 24) & 31)))
		sim_error(re, "stippled line of %d pixels or start index not validated", n);
	slope = d1 != d0 ? ((xmaj ? y1 - y0 : x1 - x0) / (d1 - d0)) : 0;
	for (i = 0; i < n; i++) {
		int maj = start + i * step;
		double minor = (xmaj ? y0 : x0) + (maj - d0) * slope;
		int x = xmaj ? maj : (int)floor(minor + 0.5), y = xmaj ? (int)floor(minor + 0.5) : maj;
		uint8_t *p = fb_addr(re, dst, x, y, cbuf_bytes(bufmode));
		uint32_t c = pp32(re, PP_FGCOLOR), d, mode = pp32(re, PP_STIPPLE_MODE);

		if (dm & DM_LINESTIPPLE) {
			unsigned bit = (((mode >> 24) & 31) + i / ((mode & 0xff) + 1)) %
				       (((mode >> 16) & 31) + 1);

			if (!(pp32(re, PP_STIPPLE_PATTERN) >> (31 - bit) & 1))
				continue;
		}
		if (!p)
			continue;
		if (dm & DM_SHADE) {
			static const unsigned gx[4] = { 0x10, 0x14, 0x20, 0x24 };
			static const unsigned gy[4] = { 0x18, 0x1c, 0x28, 0x2c };

			for (c = 0, k = 0; k < 4; k++)
				c |= (uint32_t)clamp8((int64_t)(int32_t)pp32(re, PP_SHADE_RS + 4 * k) +
						      (int64_t)(int32_t)pp32(re, PP_SHADE_RS +
								(xmaj ? gx[k] : gy[k])) * i)
				     << (24 - 8 * k);
		}
		d = cbuf_get(dst, bufmode, p);
		if (dm & DM_LOGICOP)
			c = logic_op(pp32(re, PP_LOGICOP), c, d);
		if (dm & DM_COLORMASK)
			c = (c & pp32(re, PP_COLORMASK)) | (d & ~pp32(re, PP_COLORMASK));
		if (cbuf_pix_bytes(bufmode) != 4 && (dm & DM_DITHER))
			cbuf_put_dither(bufmode, p, c, x, y);
		else
			cbuf_put(dst, bufmode, p, c);
		re->pixels++;
	}
	re->prims++;
}

/*
 * GL rectangle span (IRIX __glCrmDumpStippledFlatSpan): GL0 = x0, y and
 * GL1 = x1 (inclusive), y in 13.6, all fragment state applies, planes from
 * the span start. With polygon stipple, Stipple.pattern masks the pixels
 * MSB first from Stipple.mode's index (INFERRED, analysis/aa-stipple.md 2.2).
 */
inline void grect(Sim *re)
{
	uint64_t a = pp64(re, PP_VERTEX_GL0), b = pp64(re, PP_VERTEX_GL0 + 8);
	uint32_t dm = pp32(re, PP_DRAWMODE), mode = pp32(re, PP_STIPPLE_MODE);
	uint32_t pattern = pp32(re, PP_STIPPLE_PATTERN);
	unsigned index = (mode >> 24) & 31, period = ((mode >> 16) & 31) + 1;
	struct tri t = { .edge = 0 };
	int x0 = (int32_t)(a >> 32) >> 6, y = (int32_t)a >> 6, x1 = (int32_t)(b >> 32) >> 6, x;

	if ((int32_t)a & 63 || (int32_t)(a >> 32) & 63 || (int32_t)(b >> 32) & 63 ||
	    (int32_t)b != (int32_t)a)
		sim_error(re, "GL rectangle with fractional or uneven span not modelled");
	if (dm & (DM_SHADE | DM_TEXTURE | DM_FOG))
		sim_error(re, "GL rectangle with DrawMode %#x not modelled", dm);
	t.x0 = x0;
	t.y0 = y;
	for (x = x0; x <= x1; x++) {
		unsigned bit = (index + (unsigned)(x - x0)) % period;

		if ((dm & DM_POLYSTIPPLE) && !(pattern >> (31 - bit) & 1))
			continue;
		fragment(re, &t, x, y);
	}
	re->prims++;
}

/*
 * BufMode.src 0x15f4: 16-bit Cb Y0 Cr Y1 pairs on 4 byte boundaries, IRIX's
 * CPU replica of the BT.601 conversion (the O2 within 4), alpha 0xef.
 */
inline uint32_t ycrcb_get(Sim *re, unsigned src, uint32_t a)
{
	uint8_t *p = lin_addr(re, src, a & ~3U);
	int cb, yy, cr, r, g, b;

	if (!p)
		return 0;
	cb = p[0] - 128;
	yy = p[1 + (a & 2)] - 16;
	cr = p[2] - 128;
	r = (1192 * yy + 1634 * cr + 512) >> 10;
	g = (1192 * yy - 832 * cr - 401 * cb + 512) >> 10;
	b = (1192 * yy + 2066 * cb + 512) >> 10;
	r = r < 0 ? 0 : r > 255 ? 255 : r;
	g = g < 0 ? 0 : g > 255 ? 255 : g;
	b = b < 0 ? 0 : b > 255 ? 255 : b;
	return (uint32_t)r << 24 | (uint32_t)g << 16 | (uint32_t)b << 8 | 0xef;
}

/*
 * X mode rectangle: start corner x0 << 16 | y0, the opposite corner x1 << 16 | y1, both inclusive, framebuffer
 * coordinates, traversed by Primitive bits 17:16 (bit 16 right to left, bit 17 from the top; IRIX crmCopyRect);
 * solid, or with pixel transfer enabled a copy from the BufMode.src buffer starting at XFER_ADDR_SRC (32 bit only).
 * A linear source steps by XStep bytes per pixel and YStep from a row's last pixel to the next row (crmDrawImage);
 * a linear destination (crmReadImage) takes contiguous pixels with LinStride after a row's last one. Linear words
 * keep the memory byte order, so identity transfers are byte copies. Polygon stipple (xf86-video-crime colour
 * expansion, crime-xstip pixel-exact): Stipple.pattern bit (index + x - x0) % period, MSB first, picks fgColor,
 * clear bits bgColor with opaque stipple or nothing. BufMode 0 (8-bit CI): the low byte of the colour, raw bytes.
 */
inline void xrect(Sim *re)
{
	uint64_t v = pp64(re, PP_VERTEX_X0);
	uint32_t dm = pp32(re, PP_DRAWMODE), fg = pp32(re, PP_FGCOLOR), bg = pp32(re, 0x0d8);
	uint32_t bufmode = pp32(re, PP_BUFMODE_DST), prim = pp32(re, PP_PRIMITIVE);
	unsigned dst = (bufmode >> 10) & 7, src = (pp32(re, 0x000) >> 10) & 7;
	uint32_t xa = pp32(re, 0x0a0), xstep = pp32(re, 0x0a8), ystep = pp32(re, 0x0ac);
	uint32_t la = pp32(re, 0x0b0), lstride = pp32(re, 0x0b4);
	uint32_t smode = pp32(re, PP_STIPPLE_MODE), pattern = pp32(re, PP_STIPPLE_PATTERN);
	unsigned index = (smode >> 24) & 31, period = ((smode >> 16) & 31) + 1;
	bool xfer = dm & (1U << 21), ycrcb = pp32(re, 0x000) == 0x15f4, ci8 = (bufmode & 0x3ff) == 0;
	int x0 = (v >> 48) & 0xffff, y0 = (v >> 32) & 0xffff, x1 = (v >> 16) & 0xffff, y1 = v & 0xffff;
	int sx = prim & (1U << 16) ? -1 : 1, sy = prim & (1U << 17) ? 1 : -1;
	unsigned cpp = ci8 ? 1 : 4;
	int x, y, i, j, w, h;

	if (dm & DM_GL)
		sim_error(re, "rectangle with GL DrawMode not modelled");
	if (src == 3 || src > 5 || dst == 3 || dst > 5 || (src >= 4 && dst >= 4) ||
	    (dst >= 4 && !xfer)) {
		sim_error(re, "rectangle BufMode src type %u dst type %u not modelled", src, dst);
		return;
	}
	if (!ci8 && (bufmode & 0x3ff) != 0x228 && dst < 4) {
		sim_error(re, "X mode rectangle on BufMode %#x not modelled", bufmode);
		return;
	}
	if ((x1 - x0) * sx < 0 || (y1 - y0) * sy < 0) {
		sim_error(re, "rectangle corners %d,%d %d,%d against the traversal %#x", x0, y0, x1, y1, prim);
		return;
	}
	if ((sx < 0 || sy < 0) && (!xfer || src >= 4 || dst >= 4))
		sim_error(re, "reverse traversal of a fill or pixel DMA not modelled");
	if ((ci8 && ((xfer && ((pp32(re, 0x000) & 0x3ff) != 0)) || (dm & DM_POLYSTIPPLE && xfer))) ||
	    ((dm & DM_POLYSTIPPLE) && xfer))
		sim_error(re, "8-bit or stippled transfer not modelled");
	if ((src >= 4 && xstep != (ycrcb ? 2U : 4U)) || (dst >= 4 && (xstep != 1 || ystep != 1)))
		sim_error(re, "pixel transfer steps %u/%u not modelled", xstep, ystep);
	w = (x1 - x0) * sx + 1;
	h = (y1 - y0) * sy + 1;
	for (j = 0; j < h; j++)
		for (i = 0; i < w; i++) {
			uint8_t *p;
			uint32_t c = fg, d;

			x = x0 + i * sx;
			y = y0 + j * sy;
			if (dst >= 4) {
				uint8_t *sp = fb_addr(re, src, (int)(xa >> 16) + (x - x0),
						      (int)(xa & 0xffff) + (y - y0), 4);

				p = lin_addr(re, dst, la + (uint32_t)(y - y0) * ((x1 - x0) * 4 + lstride) +
						      (uint32_t)(x - x0) * 4);
				if (p && sp)
					word_put(0, p, word_get(src, sp));
				re->pixels++;
				re->lin_pixels++;
				continue;
			}
			if (dm & DM_POLYSTIPPLE) {
				unsigned bit = (index + (unsigned)i) % period;

				if (!(pattern >> (31 - bit) & 1)) {
					if (!(dm & DM_OPAQUESTIPPLE))
						continue;
					c = bg;
				}
			}
			p = fb_addr(re, dst, x, y, cpp);
			if (!p)
				continue;
			if (xfer && src >= 4) {
				uint32_t sa = xa + (uint32_t)(y - y0) * ((x1 - x0) * xstep + ystep) +
					      (uint32_t)(x - x0) * xstep;
				uint8_t *sp = lin_addr(re, src, sa);

				if (!sp)
					continue;
				c = ycrcb ? ycrcb_get(re, src, sa) : word_get(0, sp);
				re->lin_pixels++;
			} else if (xfer) {
				uint8_t *sp = fb_addr(re, src, (int)(xa >> 16) + (x - x0),
						      (int)(xa & 0xffff) + (y - y0), cpp);

				if (!sp)
					continue;
				c = ci8 ? sp[0] : word_get(src, sp);
			}
			d = ci8 ? p[0] : word_get(dst, p);
			if (dm & DM_LOGICOP)
				c = logic_op(pp32(re, PP_LOGICOP), c, d);
			if (dm & DM_COLORMASK)
				c = (c & pp32(re, PP_COLORMASK)) | (d & ~pp32(re, PP_COLORMASK));
			if (ci8)
				p[0] = (uint8_t)c;
			else
				word_put(dst, p, c);
			re->pixels++;
		}
	re->prims++;
}

/* MTE clear: byte columns x << 16 | y, inclusive end, 32 bit words only */
inline void mte_exec(Sim *re)
{
	uint32_t mode = mte32(re, MTE_MODE), d0 = mte32(re, MTE_DST0), d1 = mte32(re, MTE_DST1);
	uint32_t fill = mte32(re, MTE_FGVALUE), mask = mte32(re, MTE_BYTEMASK);
	unsigned op = (mode >> 11) & 7, dst = (mode >> 2) & 7;
	unsigned xs = d0 >> 16, ys = d0 & 0xffff, xe = d1 >> 16, ye = d1 & 0xffff, x, y;

	/* copy: whole 32-bit words, source and destination of the same 64 byte phase */
	if (op == 1 && dst <= 2 && ((mode >> 5) & 7) <= 2) {
		unsigned src = (mode >> 5) & 7;
		uint32_t s0 = mte32(re, 0x20), s1 = mte32(re, 0x28);
		int ys = (int32_t)mte32(re, 0x40);
		unsigned sx0 = s0 >> 16, sy0 = s0 & 0xffff, sy1 = s1 & 0xffff, rows, r;
		unsigned ys_start = d0 & 0xffff;

		if (sx0 % 64 != xs % 64 || mask != 0xffffffffU || xs % 4 || (xe + 1) % 4 ||
		    (ys != 1 && ys != -1) || (int32_t)mte32(re, MTE_DSTYSTEP) != ys ||
		    (s1 >> 16) - sx0 != xe - xs) {
			sim_error(re, "MTE copy mode %#x columns %u/%u ystep %d not modelled", mode, sx0,
				  xs, ys);
			return;
		}
		rows = (ys > 0 ? sy1 - sy0 : sy0 - sy1) + 1;
		/* rows in step order like the engine, raw words: overlap in that direction is safe */
		for (r = 0; r < rows; r++)
			for (x = xs / 4; x <= xe / 4; x++) {
				uint8_t *sp = fb_addr(re, src, sx0 / 4 + x - xs / 4, (int)sy0 + ys * (int)r, 4);
				uint8_t *dp = fb_addr(re, dst, x, (int)ys_start + ys * (int)r, 4);

				if (sp && dp)
					memmove(dp, sp, 4);
			}
		re->prims++;
		return;
	}
	if (op || dst > 2) {
		sim_error(re, "MTE mode %#x not modelled", mode);
		return;
	}
	if (mte32(re, MTE_DSTYSTEP) != 1)
		sim_error(re, "MTE dstYstep %u not modelled", mte32(re, MTE_DSTYSTEP));
	if (((mode >> 8) & 3) != 2 && dst == 0) {
		unsigned bytes = ((mode >> 8) & 3) ? 2 : 1;

		/* 16/8 bpp colour: whole pixels with every byte written */
		if (mask != 0xffffffffU || xs % bytes || (xe + 1) % bytes || xs / 512 != xe / 512) {
			sim_error(re, "MTE %u byte pixel clear %u..%u mask %08x not modelled", bytes, xs,
				  xe, mask);
			return;
		}
		for (y = ys; y <= ye; y++)
			for (x = xs / bytes; x <= xe / bytes; x++) {
				uint8_t *p = fb_addr(re, dst, x, y, bytes);
				uint16_t v = fill >> 16;

				if (p && bytes == 2)
					memcpy(p, &v, 2);
				else if (p)
					p[0] = fill >> 24;
			}
		re->prims++;
		return;
	}
	if (xs % 4 || (xe + 1) % 4 || xs / 512 != xe / 512) {
		sim_error(re, "MTE byte columns %u..%u not word aligned within one tile", xs, xe);
		return;
	}
	/* one bit per byte, nibble bit 3 = bits 31:24; only periodic masks are proven */
	if (mask != (mask & 0xf) * 0x11111111U) {
		sim_error(re, "MTE byteMask %08x is not periodic", mask);
		return;
	}
	mask = (mask & 8 ? 0xff000000U : 0) | (mask & 4 ? 0xff0000U : 0) |
	       (mask & 2 ? 0xff00U : 0) | (mask & 1 ? 0xffU : 0);
	for (y = ys; y <= ye; y++)
		for (x = xs / 4; x <= xe / 4; x++) {
			uint8_t *p = fb_addr(re, dst, x, y, 4);

			if (p)
				word_put(dst, p, (word_get(dst, p) & ~mask) | (fill & mask));
		}
	re->prims++;
}

inline void sim_write(Sim *re, uint32_t off, uint64_t value, bool is64)
{
	bool start = off & RE_START;
	uint32_t reg = off & ~RE_START;

	if (is64) {
		re->reg[(reg - 0x2000) / 4] = value >> 32;
		re->reg[(reg - 0x2000) / 4 + 1] = (uint32_t)value;
	} else {
		re->reg[(reg - 0x2000) / 4] = (uint32_t)value;
	}
	if (!start)
		return;
	if (reg >= RE_MTE) {
		mte_exec(re);
		return;
	}
	switch (pp32(re, PP_PRIMITIVE) >> 24) {
	case 0x01:
		if (pp32(re, PP_DRAWMODE) & DM_AALINE)
			aa_line(re);
		else
			line(re);
		break;
	case 0x02:
		triangle(re);
		break;
	case 0x03:
		if (pp32(re, PP_DRAWMODE) & DM_GL)
			grect(re);
		else
			xrect(re);
		break;
	default:
		sim_error(re, "primitive %#x not modelled", pp32(re, PP_PRIMITIVE));
	}
}

#pragma GCC diagnostic pop

} // namespace emu::crimesim
