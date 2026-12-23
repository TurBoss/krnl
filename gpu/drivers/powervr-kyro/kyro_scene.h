// KYRO II firmware-free ISP scene layout, region array and tile lists: René Rebe's kyro_scene.h of the Linux KYRO driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/powervr-kyro/kyro_uapi.h"

namespace fb::kyro {


#define KYRO_SCENE_RA_OFFSET 0
#define KYRO_SCENE_PB_OFFSET 0x10000u
#define KYRO_SCENE_LIST_DWORD 2048u
#define KYRO_SCENE_LIST_STRIDE 48u
#define KYRO_SCENE_STATE_OBJECT_DWORD 720u
#define KYRO_SCENE_MULTITEX_OBJECT_DWORD 1056u
#define KYRO_SCENE_LARGE_LIST_DWORD KYRO_SCENE_LIST_DWORD
#define KYRO_SCENE_MAX_TRIANGLES 66u
#define KYRO_SCENE_BYTES 0x80000u
#define KYRO_SCENE_SCRATCH_DWORD 4096u
#define KYRO_SCENE_PB_DWORDS ((KYRO_SCENE_BYTES - KYRO_SCENE_PB_OFFSET) / 4)
#define KYRO_INDEX_REGION_BYTES 0x16000u
#define KYRO_INDEXED_PACKET_DWORDS 6u
#define KYRO_INDEXED_OPCODE 0x10000008u
#define KYRO_INDEXED_POINTER_MASK 0x00ffffffu
#define KYRO_INDEXED_HW_TRIANGLES 0x8u
#define KYRO_INDEXED_HW_STRIP 0xau
#define KYRO_INDEXED_HW_FAN 0xbu
#define KYRO_TA_VERTEX_BASE_BYTES KYRO_INDEX_REGION_BYTES
#define KYRO_TA_VERTEX_BASE_WORDS (KYRO_TA_VERTEX_BASE_BYTES / 4u)
#define KYRO_TA_VERTEX_DWORDS 5u
#define KYRO_TA_VERTEX_PREFIX_DWORDS 0x80u
#define KYRO_TA_INDEX_PREFIX_ENTRIES 0u
#define KYRO_TA_INDEX_PREFIX_BYTES (KYRO_TA_INDEX_PREFIX_ENTRIES * 2u)
#define KYRO_TA_VERTEX1_BASE_FLAGS 0x05000000u
#define KYRO_TA_BACKGROUND_VERTEX1_FLAGS 0x05000000u
#define KYRO_TA_PRIMITIVE_FLAGS 0x00002780u
#define KYRO_TA_BACKGROUND_VERTICES 3u
#define KYRO_TA_BACKGROUND_VERTEX_DWORDS 5u
/* The vendor's minimum frame is 21 DWORDs: five-DWORD core state, five-DWORD
 * non-indexed geometry, ten-DWORD combined indexed record, terminator. */
#define KYRO_TA_INDEXED_CONTROL_DWORDS 21u

static inline int kyro_index_region_valid(u32 byte_offset, u32 index_count)
{
	u32 bytes;

	/* dprimit advances the allocator by index_count + 2.  The trailing two
	 * entries are hardware prefetch padding and must remain inside the region. */
	if (!index_count || index_count > (~0u / 2u) - 2u || (byte_offset & 1u))
		return 0;
	bytes = (index_count + 2u) * 2u;
	return byte_offset <= KYRO_INDEX_REGION_BYTES &&
	       bytes <= KYRO_INDEX_REGION_BYTES - byte_offset;
}

static inline int kyro_indexed_hw_topology(u32 topology, u32 *hardware)
{
	if (!hardware)
		return 0;
	switch (topology) {
	case KYRO_INDEXED_TRIANGLES:
		*hardware = KYRO_INDEXED_HW_TRIANGLES;
		return 1;
	case KYRO_INDEXED_STRIP:
		*hardware = KYRO_INDEXED_HW_STRIP;
		return 1;
	case KYRO_INDEXED_FAN:
		*hardware = KYRO_INDEXED_HW_FAN;
		return 1;
	default:
		return 0;
	}
}

/* Encode the six-DWORD dprimit block recovered from libSGLMID7B.so.  The two
 * pointer words describe views of the vertex stream; callers must supply each
 * address and descriptor byte exactly.  primitive_flags is confined below the
 * topology nibble.  Topology 9 is intentionally unreachable: it is the
 * vendor's Direct3D-style four-word triangle record, not a GL topology.
 */
static inline int kyro_indexed_packet_encode(u32 out[6], u32 vertex1,
		u32 vertex1_flags, u32 vertex2, u32 vertex2_flags,
		u32 primitive_flags, u32 topology, u32 index_count,
		u32 index_byte_offset)
{
	u32 hardware;

	if (!out || vertex1 > KYRO_INDEXED_POINTER_MASK ||
	    vertex2 > KYRO_INDEXED_POINTER_MASK ||
	    (vertex1_flags & KYRO_INDEXED_POINTER_MASK) ||
	    (vertex2_flags & KYRO_INDEXED_POINTER_MASK) ||
	    (primitive_flags & 0xf0000000u) ||
	    !kyro_indexed_hw_topology(topology, &hardware) ||
	    !kyro_index_region_valid(index_byte_offset, index_count))
		return 0;
	out[0] = KYRO_INDEXED_OPCODE;
	out[1] = vertex1 | vertex1_flags;
	out[2] = vertex2 | vertex2_flags;
	out[3] = (hardware << 28) | primitive_flags | 0x1000u;
	out[4] = index_count;
	out[5] = index_byte_offset;
	return 1;
}

/* Preserve the physically verified compact ABI-1 layout for small scenes.
 * Larger scenes keep object records below DWORD 2048: one-stage records start
 * at 720, while two-stage records start after their state at 1056. Fixed-stride,
 * 64-byte-aligned tile lists retain the physically verified DWORD-2048 base.
 * An object's state index is relative to its own 2048-DWORD window (notes
 * §19.22), so records past DWORD 2048 would miss this layout's single state
 * block; merged scenes in kyro_state.h repeat state blocks per window instead.
 */
static inline u32 kyro_scene_object_dword(u32 count, u32 object_dwords)
{
	if (count <= 32)
		return 32;
	return object_dwords == 24 ? KYRO_SCENE_MULTITEX_OBJECT_DWORD :
		KYRO_SCENE_STATE_OBJECT_DWORD;
}

static inline u32 kyro_scene_list_start(u32 count, u32 object_dwords)
{
	(void)object_dwords;
	if (count <= 32)
		return KYRO_SCENE_LIST_DWORD;
	return KYRO_SCENE_LARGE_LIST_DWORD;
}

static inline u32 kyro_scene_list_stride(u32 count)
{
	return count <= 32 ? KYRO_SCENE_LIST_STRIDE : (count + 17) & ~15u;
}

/* RA occupies its fixed 64 KiB window.  In PB, the tile-list array is always
 * the last GPU-visible data.  Upload through the end of its final fixed-size
 * slot rather than copying the unused tail of the 512 KiB build buffer. */
static inline u32 kyro_scene_upload_bytes(u32 width, u32 height,
					    u32 count, u32 object_dwords)
{
	u32 tiles = ((width + 31) / 32) * ((height + 15) / 16);
	u32 words = kyro_scene_list_start(count, object_dwords) +
		      tiles * kyro_scene_list_stride(count);

	return KYRO_SCENE_PB_OFFSET + words * 4;
}

static inline u32 kyro_scene_ra_upload_bytes(u32 width, u32 height)
{
	return ((width + 31) / 32) * ((height + 15) / 16) * 2 * 4;
}

static inline u32 kyro_scene_pb_upload_bytes(u32 width, u32 height,
					       u32 count, u32 object_dwords)
{
	return kyro_scene_upload_bytes(width, height, count, object_dwords) -
	       KYRO_SCENE_PB_OFFSET;
}

static inline const u32 *kyro_scene_vertex(const void *tri, u32 i, u32 j,
					      u32 triangle_bytes, u32 vertex_bytes)
{
	return (const u32 *)((const char *)tri + i * triangle_bytes +
			       j * vertex_bytes);
}

static inline int kyro_scene_storage_valid_vertices(u32 width, u32 height,
						    u32 count, u32 object_dwords,
						    const void *tri, u32 triangle_bytes,
						    u32 vertex_bytes)
{
	u32 cols = (width + 31) / 32, rows = (height + 15) / 16;
	u64 words;

	(void)triangle_bytes;
	(void)vertex_bytes;
	if (count && !tri)
		return 0;
	if (count > 32 &&
	    (u64)kyro_scene_object_dword(count, object_dwords) +
	    (u64)count * object_dwords > KYRO_SCENE_LARGE_LIST_DWORD)
		return 0;
	words = (u64)kyro_scene_list_start(count, object_dwords) +
		(u64)cols * rows * kyro_scene_list_stride(count);
	return words <= KYRO_SCENE_PB_DWORDS;
}

static inline int kyro_scene_storage_valid(u32 width, u32 height,
					   u32 count, u32 object_dwords,
					   const struct drm_kyro_triangle *tri)
{
	return kyro_scene_storage_valid_vertices(width, height, count, object_dwords,
						 tri, sizeof(*tri), sizeof(tri->v[0]));
}

static inline u32 kyro_fixed_float(u32 fixed)
{
	u32 v = fixed, bit = 0, significand;

	if (!fixed)
		return 0;
	while (v >>= 1)
		bit++;
	significand = bit > 23 ? fixed >> (bit - 23) : fixed << (23 - bit);
	return ((bit + 127 - 16) << 23) | (significand & 0x7fffff);
}

/* Build the untextured TA input consumed before the existing ISP render pass.
 * The first object is a full-target background, required because an empty tile
 * can stop the ISP walk.  User vertices follow it in the ALUT vertex window;
 * indices and their two-entry prefetch pad occupy the window below 0x16000.
 */
static inline int kyro_indexed_input_build(u32 control[KYRO_TA_INDEXED_CONTROL_DWORDS],
		void *arena, u32 arena_bytes,
		const struct drm_kyro_render_indexed *r,
		const struct drm_kyro_vertex *vertices, const u16 *indices)
{
	u16 *index = (u16 *)arena + KYRO_TA_INDEX_PREFIX_ENTRIES;
	u32 *vertex = (u32 *)((char *)arena + KYRO_TA_VERTEX_BASE_BYTES) +
		KYRO_TA_VERTEX_PREFIX_DWORDS;
	u32 background_word = KYRO_TA_VERTEX_BASE_WORDS +
		KYRO_TA_VERTEX_PREFIX_DWORDS;
	u32 user_word = background_word +
		KYRO_TA_BACKGROUND_VERTICES * KYRO_TA_BACKGROUND_VERTEX_DWORDS;
	u32 needed, i;

	if (!control || !arena || !r || !vertices || !indices ||
	    !kyro_index_region_valid(KYRO_TA_INDEX_PREFIX_BYTES, r->index_count) ||
	    r->vertex_count > (~0u / (KYRO_TA_VERTEX_DWORDS * 4u)) -
			      KYRO_TA_BACKGROUND_VERTICES)
		return 0;
	needed = KYRO_TA_VERTEX_BASE_BYTES +
		KYRO_TA_VERTEX_PREFIX_DWORDS * 4u +
		(KYRO_TA_BACKGROUND_VERTICES *
		 KYRO_TA_BACKGROUND_VERTEX_DWORDS +
		 r->vertex_count * KYRO_TA_VERTEX_DWORDS) * 4u;
	if (needed > arena_bytes)
		return 0;

	for (i = 0; i < r->index_count; i++)
		index[i] = indices[i];
	index[r->index_count] = 0;
	index[r->index_count + 1] = 0;

	/* SetDefaultBackgroundVB extends the doubled clear triangle by one pixel
	 * so edge sample positions cover the complete tile grid. */
	vertex[0] = 0;
	vertex[1] = 0;
	vertex[2] = 0x3f800000u;
	vertex[3] = 0x3f800000u;
	vertex[4] = 0xff000000u;
	vertex[5] = kyro_fixed_float(((r->width << 1) + 1) << 16);
	vertex[6] = 0;
	vertex[7] = 0x3f800000u;
	vertex[8] = 0x3f800000u;
	vertex[9] = 0xff000000u;
	vertex[10] = 0;
	vertex[11] = kyro_fixed_float(((r->height << 1) + 1) << 16);
	vertex[12] = 0x3f800000u;
	vertex[13] = 0x3f800000u;
	vertex[14] = r->clear_argb | 0xff000000u;
	vertex += KYRO_TA_BACKGROUND_VERTICES *
		KYRO_TA_BACKGROUND_VERTEX_DWORDS;
	for (i = 0; i < r->vertex_count; i++) {
		vertex[i * 5] = kyro_fixed_float(vertices[i].x);
		vertex[i * 5 + 1] = kyro_fixed_float(vertices[i].y);
		vertex[i * 5 + 2] = 0x3f000000u;
		vertex[i * 5 + 3] = 0x3f800000u;
		vertex[i * 5 + 4] = vertices[i].argb | 0xff000000u;
	}

	/* SetDefaultBackgroundVB validates the four core-state groups first, then
	 * calls the non-indexed VB path.  That produces distinct 0x07 and 0x08
	 * records.  For the five-dword explicit-Z format, pointer A carries the
	 * 0x05 descriptor and pointer B repeats the same address without flags. */
	control[0] = 0x10000007u;
	control[1] = 0x22100000u;
	/* SetDefaultBackgroundVB ORs the live format/depth field 0x00092000
	 * into the immutable 0x38e00ff0 template before submitting it. */
	control[2] = 0x38e92ff0u;
	control[3] = 0xe0000000u;
	control[4] = 0;
	/* A non-indexed geometry group carries vertex count and no index byte
	 * offset, so the background record is five DWORDs; only the indexed form
	 * that follows it is six. */
	control[5] = KYRO_INDEXED_OPCODE;
	/* Record length lives in pointer A; pointer B carries an offset only when
	 * a UV/TSP field is present, so an untextured background leaves it bare
	 * (notes 504-517).  dprimtS advances the pair by the vertex size, but that
	 * is the textured path. */
	control[6] = KYRO_TA_BACKGROUND_VERTEX1_FLAGS | background_word;
	control[7] = background_word;
	/* The vendor's non-indexed builder emits (type << 28) | 0x80 | 0x1000 for
	 * the first geometry record; 0x80 is missing here while the indexed record
	 * already carries it inside KYRO_TA_PRIMITIVE_FLAGS.  Verified by executing
	 * libSGLMID7B.so:0xca9c under qemu (Tools/kyro-vendor-control-audit). */
	control[8] = 0x20001080u;
	control[9] = KYRO_TA_BACKGROUND_VERTICES;

	/* The vendor VB builder combines the indexed geometry group with the
	 * four core-state groups, producing one ten-dword 0x0f record. */
	control[10] = 0x1000000fu;
	control[11] = 0x22300000u;
	control[12] = 0x39e00000u;
	control[13] = 0xe0000000u;
	control[14] = 0;
	if (!kyro_indexed_packet_encode(control + 14, user_word,
					KYRO_TA_VERTEX1_BASE_FLAGS,
					user_word, 0,
					KYRO_TA_PRIMITIVE_FLAGS, r->topology,
					r->index_count, KYRO_TA_INDEX_PREFIX_BYTES))
		return 0;
	/* The combined 0x0f opcode already carries the indexed geometry bit. */
	control[14] = 0;
	control[20] = 0xf0000000u;
	return 1;
}

static inline int kyro_indexed_valid(const struct drm_kyro_render_indexed *r,
				     const struct drm_kyro_vertex *vertices)
{
	u32 primitives, i;

	if (!r || !r->width || r->width > KYRO_MAX_WIDTH ||
	    !r->height || r->height > KYRO_MAX_HEIGHT ||
	    r->pitch < r->width * 4u || r->pitch > KYRO_MAX_WIDTH * 4u ||
	    (r->pitch & 3u) || r->flags || r->reserved ||
	    !r->vertex_count || r->vertex_count > KYRO_MAX_TRIANGLES * 3u ||
	    !r->index_count || !r->vertices || !r->indices ||
	    r->topology > KYRO_INDEXED_FAN ||
	    !kyro_index_region_valid(KYRO_TA_INDEX_PREFIX_BYTES,
				     r->index_count) || !vertices)
		return 0;
	if (r->topology == KYRO_INDEXED_TRIANGLES) {
		if (r->index_count % 3u)
			return 0;
		primitives = r->index_count / 3u;
	} else {
		if (r->index_count < 3u)
			return 0;
		primitives = r->index_count - 2u;
	}
	if (!primitives || primitives > KYRO_MAX_TRIANGLES)
		return 0;
	for (i = 0; i < r->vertex_count; i++)
		if (vertices[i].reserved || vertices[i].x > (r->width << 16) ||
		    vertices[i].y > (r->height << 16))
			return 0;
	return 1;
}

static inline int kyro_scene_valid(const struct drm_kyro_render *r,
				   const struct drm_kyro_triangle *tri)
{
	unsigned int i, j;

	if (!r->width || r->width > KYRO_MAX_WIDTH ||
	    !r->height || r->height > KYRO_MAX_HEIGHT ||
	    r->triangle_count > KYRO_MAX_TRIANGLES || r->flags || r->reserved ||
	    r->pitch < r->width * 4 || r->pitch > KYRO_MAX_WIDTH * 4 || (r->pitch & 3))
		return 0;
	if (r->triangle_count && !tri)
		return 0;
	for (i = 0; i < r->triangle_count; i++)
		for (j = 0; j < 3; j++)
			if (tri[i].v[j].reserved || tri[i].v[j].x > (r->width << 16) ||
			    tri[i].v[j].y > (r->height << 16))
				return 0;
	return kyro_scene_storage_valid(r->width, r->height, r->triangle_count,
					20, tri);
}

/* destination must be zeroed KYRO_SCENE_BYTES, scene_base 1 KiB aligned.
 * The kernel passes its fixed private allocation; callers never choose it.
 * This builder targets little-endian x86, the only enabled kernel platform.
 */
static inline void kyro_scene_build_lists_vertices(u32 *ra, u32 scene_base,
						   const struct drm_kyro_render *r,
						   const void *tri,
						   u32 triangle_bytes,
						   u32 vertex_bytes,
						   u32 object_dwords)
{
	u32 *pb = ra + KYRO_SCENE_PB_OFFSET / 4;
	u32 object = kyro_scene_object_dword(r->triangle_count, object_dwords);
	u32 list_start = kyro_scene_list_start(r->triangle_count, object_dwords);
	u32 list_stride = kyro_scene_list_stride(r->triangle_count);
	u32 cols = (r->width + 31) / 32, rows = (r->height + 15) / 16;
	u32 i, j, x, y, t = 0;

	for (y = 0; y < rows; y++) {
		for (x = 0; x < cols; x++, t++) {
			u32 list = list_start + t * list_stride;
			u32 n = 0;

			pb[list + n++] = 0x60600004;
			for (i = 0; i < r->triangle_count; i++) {
				const u32 *v0 = kyro_scene_vertex(tri, i, 0, triangle_bytes,
							       vertex_bytes);
				u32 minx = v0[0], maxx = minx;
				u32 miny = v0[1], maxy = miny;
				s64 ax, ay, bx, by;

				for (j = 1; j < 3; j++) {
					const u32 *v = kyro_scene_vertex(tri, i, j,
								      triangle_bytes,
								      vertex_bytes);
					u32 vx = v[0], vy = v[1];
					if (vx < minx) minx = vx;
					if (vx > maxx) maxx = vx;
					if (vy < miny) miny = vy;
					if (vy > maxy) maxy = vy;
				}
				{
					const u32 *v1 = kyro_scene_vertex(tri, i, 1,
								       triangle_bytes,
								       vertex_bytes);
					const u32 *v2 = kyro_scene_vertex(tri, i, 2,
								       triangle_bytes,
								       vertex_bytes);
					ax = (s64)v1[0] - v0[0];
					ay = (s64)v1[1] - v0[1];
					bx = (s64)v2[0] - v0[0];
					by = (s64)v2[1] - v0[1];
				}
				if (ax * by == ay * bx)
					continue;
				if (minx < ((x + 1) * 32 << 16) && maxx > (x * 32 << 16) &&
				    miny < ((y + 1) * 16 << 16) && maxy > (y * 16 << 16))
					pb[list + n++] = 0x40400000 |
						(object + i * object_dwords);
			}
			pb[list + n] = 0xf0000000;
			ra[t * 2] = (y << 6) | x;
			ra[t * 2 + 1] = (scene_base + KYRO_SCENE_PB_OFFSET) / 4 + list;
		}
	}
	ra[(t - 1) * 2] |= 0x80000000;
}

static inline void kyro_scene_build_lists(u32 *ra, u32 scene_base,
					  const struct drm_kyro_render *r,
					  const struct drm_kyro_triangle *tri,
					  u32 object_dwords)
{
	kyro_scene_build_lists_vertices(ra, scene_base, r, tri, sizeof(*tri),
					 sizeof(tri->v[0]), object_dwords);
}

static inline void kyro_scene_build(u32 *ra, u32 scene_base,
				    const struct drm_kyro_render *r,
				    const struct drm_kyro_triangle *tri)
{
	u32 *pb = ra + KYRO_SCENE_PB_OFFSET / 4;
	u32 object = kyro_scene_object_dword(r->triangle_count, 20);
	u32 dw = object, i, j;
	/* State is alpha ALWAYS, no textures. Full-coverage background quad
	 * comes first in every tile. No tile list may be empty (§36).
	 */
	pb[0] = 0xe0000000;
	pb[3] = 0xc6080000; /* untextured diffuse, notes §20.11 */
	pb[4] = 0x22100000;
	pb[5] = 0x39e00000;
	for (i = 0; i < 4; i++) {
		pb[6 + i * 4] = kyro_fixed_float(i >= 2 ? r->width << 16 : 0);
		pb[7 + i * 4] = kyro_fixed_float((i & 1) ? 0 : r->height << 16);
		pb[8 + i * 4] = 0x3f000000;
		pb[9 + i * 4] = 0x3f800000;
		pb[22 + i] = r->clear_argb | 0xff000000;
	}
	for (i = 0; i < r->triangle_count; i++) {
		pb[dw++] = 0x22300000; /* ONE/ZERO, Gouraud, zero texture passes */
		pb[dw++] = 0x39e00000; /* ALWAYS, no Z write, opaque */
		for (j = 0; j < 3; j++) {
			pb[dw++] = kyro_fixed_float(tri[i].v[j].x);
			pb[dw++] = kyro_fixed_float(tri[i].v[j].y);
			pb[dw++] = 0x3f000000;
			pb[dw++] = 0x3f800000;
		}
		for (j = 0; j < 3; j++)
			pb[dw++] = tri[i].v[j].argb | 0xff000000;
		dw = (dw + 3) & ~3u;
	}
	kyro_scene_build_lists(ra, scene_base, r, tri, 20);
}

} // namespace fb::kyro
