#!/bin/sh
# Builds and runs the host test of the V3D image layouts, with a Mesa cross-check when available
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
cd "$(dirname "$0")/../../../.." || exit 1
out=objs/bcm-v3d-tiling
mkdir -p $out
CXX=${CXX:-g++} CC=${CC:-gcc}
flags="-std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=undefined -Iinclude -Iuser -Igpu"

# Freestanding build check of the driver part.
$CXX -std=c++20 -O2 -ffreestanding -fno-exceptions -fno-rtti -Wall -Wextra -Werror -Iinclude -Iuser -Igpu \
    -c gpu/drivers/bcm-v3d/tiling.cc -o $out/tiling-freestanding.o || exit 1
if command -v clang++ >/dev/null; then
    for t in x86_64-unknown-none-elf aarch64-unknown-none-elf; do
        clang++ --target=$t -std=c++20 -O2 -ffreestanding -fno-exceptions -fno-rtti -nostdinc++ -Wall -Wextra -Werror \
            -Iinclude -Iuser -Igpu -c gpu/drivers/bcm-v3d/tiling.cc -o $out/tiling-$t.o || exit 1
    done
fi

# Mesa sources are only compiled as an external reference, never part of the tree.
mesa=${MESA_SRC:-$HOME/src/mesa}
xcheck="" xobjs=""
if [ -f "$mesa/src/broadcom/common/v3d_tiling.c" ] && [ -f "$mesa/src/broadcom/vulkan/v3dv_image.c" ] &&
   [ -f "$mesa/src/gallium/drivers/v3d/v3d_resource.c" ]; then
    m=objs/tiling-mesa
    mkdir -p $m/stub/util/format
    cat > $m/stub/prelude.h <<'EOF'
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>
#define DETECT_ARCH_AARCH64 0
#define DETECT_ARCH_ARM 0
#define ALWAYS_INLINE inline __attribute__((always_inline))
#define ATTRIBUTE_CONST __attribute__((const))
#define UNREACHABLE(m) __builtin_unreachable()
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define DIV_ROUND_UP(a, b) (((a) + (b) - 1) / (b))
#define UNUSED __attribute__((unused))
static inline uint32_t align(uint32_t v, uint32_t a) { return (v + a - 1) & ~(a - 1); }
static inline uint64_t align64(uint64_t v, uint64_t a) { return (v + a - 1) & ~(a - 1); }
static inline unsigned u_minify(unsigned v, unsigned l) { return v >> l ? v >> l : 1; }
static inline unsigned util_next_power_of_two(unsigned x) { return x <= 1 ? 1 : 1u << (32 - __builtin_clz(x - 1)); }
EOF
    echo 'struct pipe_box { int32_t x, width, y, height; int16_t z, depth; };' > $m/stub/util/box.h
    echo '#define mesa_logd(...) do { } while (0)' > $m/stub/util/log.h
    : > $m/stub/util/format/u_format.h
    grep -E '^#define (V3D_UIFCFG|V3D_PAGE_CACHE|V3D_UBLOCK|V3D_UIFBLOCK|PAGE_)' \
        "$mesa/src/broadcom/vulkan/v3dv_limits.h" > $m/stub/v3dv_limits.h
    grep -E '^#define (V3D_UIFCFG|V3D_PAGE_CACHE|V3D_UBLOCK|V3D_UIFBLOCK)' \
        "$mesa/src/gallium/drivers/v3d/v3d_screen.h" > $m/stub/v3d_screen.h
    awk '/^v3d_get_ub_pad\(/ { p = 1; print prev } p { print } p && /^v3d_setup_plane_slices\(/ { q = 1 }
         q && /^}/ { exit } { prev = $0 }' "$mesa/src/broadcom/vulkan/v3dv_image.c" > $m/v3dv_slices.inc
    awk '/^#define PAGE_UB_ROWS / { p = 1 } p { print } p && /^v3d_setup_slices\(/ { q = 1 }
         q && /^}/ { exit }' "$mesa/src/gallium/drivers/v3d/v3d_resource.c" > $m/v3d_slices.inc
    cat > $m/glue.h <<'EOF'
#include <stdint.h>
struct mesa_slice { uint32_t tiling, offset, stride, padded_height, size, ub_pad; };
struct mesa_layout { struct mesa_slice s[16]; uint64_t size; uint32_t layer_stride, alignment; };
/* type: 0 1D, 1 2D, 2 3D */
int mesa_vk_layout(int type, uint32_t w, uint32_t h, uint32_t d, uint32_t layers, uint32_t levels, uint32_t cpp,
                   uint32_t bw, uint32_t bh, int tiled, int msaa, struct mesa_layout *out);
int mesa_ga_layout(int type, uint32_t w, uint32_t h, uint32_t d, uint32_t layers, uint32_t levels, uint32_t cpp,
                   uint32_t bw, uint32_t bh, int tiled, int msaa, int shared, struct mesa_layout *out);
void mesa_tile_move(int load, void *gpu, uint32_t gpu_stride, void *cpu, uint32_t cpu_stride, int tiling, int cpp,
                    uint32_t image_h, int x, int y, int w, int h);
EOF
    cat > $m/vk_glue.c <<'EOF'
#include "broadcom/common/v3d_tiling.h"
#include "v3dv_limits.h"
#include "glue.h"
typedef struct { uint64_t offset, size, rowPitch, arrayPitch, depthPitch; } VkSubresourceLayout;
enum { VK_SAMPLE_COUNT_1_BIT = 1, VK_SAMPLE_COUNT_4_BIT = 4, VK_IMAGE_TYPE_1D = 0, VK_IMAGE_TYPE_2D, VK_IMAGE_TYPE_3D,
       VK_IMAGE_USAGE_TRANSFER_SRC_BIT = 1 };
struct v3d_resource_slice { uint32_t offset, stride, padded_height, width, height, size; uint8_t ub_pad;
                            enum v3d_tiling_mode tiling; uint32_t padded_height_of_output_image_in_uif_blocks; };
struct v3dv_device { int unused; };
struct v3dv_image {
    struct { struct { uint32_t width, height, depth; } extent; uint32_t format, samples, array_layers, mip_levels,
             image_type, usage; } vk;
    bool tiled;
    struct { uint32_t cpp, width, height; struct v3d_resource_slice slices[16]; uint64_t size;
             uint32_t cube_map_stride, alignment; } planes[1];
};
#define vk_format_get_blockwidth(f) ((f) >> 8)
#define vk_format_get_blockheight(f) ((f) & 0xff)
#include "v3dv_slices.inc"
int mesa_vk_layout(int type, uint32_t w, uint32_t h, uint32_t d, uint32_t layers, uint32_t levels, uint32_t cpp,
                   uint32_t bw, uint32_t bh, int tiled, int msaa, struct mesa_layout *out)
{
    static struct v3dv_image img;
    memset(&img, 0, sizeof(img));
    img.vk.extent.width = w, img.vk.extent.height = h, img.vk.extent.depth = d;
    img.vk.format = bw << 8 | bh, img.vk.samples = msaa ? 4 : 1;
    img.vk.array_layers = layers, img.vk.mip_levels = levels, img.vk.image_type = type;
    img.vk.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    img.tiled = tiled;
    img.planes[0].cpp = cpp, img.planes[0].width = w, img.planes[0].height = h;
    if (!v3d_setup_plane_slices(NULL, &img, 0, 0, NULL))
        return 0;
    for (uint32_t i = 0; i < levels; i++) {
        const struct v3d_resource_slice *s = &img.planes[0].slices[i];
        out->s[i] = (struct mesa_slice){ s->tiling, s->offset, s->stride, s->padded_height, s->size, s->ub_pad };
    }
    out->size = img.planes[0].size, out->layer_stride = img.planes[0].cube_map_stride;
    out->alignment = img.planes[0].alignment;
    return 1;
}
EOF
    cat > $m/ga_glue.c <<'EOF'
#include "broadcom/common/v3d_tiling.h"
#include "v3d_screen.h"
#include "util/box.h"
#include "glue.h"
enum { PIPE_TEXTURE_1D, PIPE_TEXTURE_2D, PIPE_TEXTURE_3D, PIPE_TEXTURE_1D_ARRAY, PIPE_TEXTURE_2D_ARRAY };
struct v3d_screen { int fd; };
struct pipe_resource { uint32_t width0, height0, depth0, array_size, last_level, nr_samples, target, format; };
struct v3d_resource_slice { uint32_t offset, stride, padded_height, size; uint8_t ub_pad; enum v3d_tiling_mode tiling; };
struct v3d_resource { struct pipe_resource base; struct v3d_resource_slice slices[16]; uint32_t cpp; bool tiled;
                      uint32_t size, cube_map_stride; };
#define util_format_get_blockwidth(f) ((f) >> 8)
#define util_format_get_blockheight(f) ((f) & 0xff)
#include "v3d_slices.inc"
int mesa_ga_layout(int type, uint32_t w, uint32_t h, uint32_t d, uint32_t layers, uint32_t levels, uint32_t cpp,
                   uint32_t bw, uint32_t bh, int tiled, int msaa, int shared, struct mesa_layout *out)
{
    static struct v3d_resource rsc;
    static struct v3d_screen screen;
    memset(&rsc, 0, sizeof(rsc));
    rsc.base.width0 = w, rsc.base.height0 = h, rsc.base.depth0 = d, rsc.base.array_size = layers;
    rsc.base.last_level = levels - 1, rsc.base.nr_samples = msaa ? 4 : 0, rsc.base.format = bw << 8 | bh;
    rsc.base.target = type == 0 ? (layers > 1 ? PIPE_TEXTURE_1D_ARRAY : PIPE_TEXTURE_1D)
                    : type == 2 ? PIPE_TEXTURE_3D : (layers > 1 ? PIPE_TEXTURE_2D_ARRAY : PIPE_TEXTURE_2D);
    rsc.cpp = cpp, rsc.tiled = tiled;
    v3d_setup_slices(&screen, &rsc, 0, shared);
    for (uint32_t i = 0; i < levels; i++) {
        const struct v3d_resource_slice *s = &rsc.slices[i];
        out->s[i] = (struct mesa_slice){ s->tiling, s->offset, s->stride, s->padded_height, s->size, s->ub_pad };
    }
    out->size = rsc.size, out->layer_stride = rsc.cube_map_stride, out->alignment = 4096;
    return 1;
}
void mesa_tile_move(int load, void *gpu, uint32_t gpu_stride, void *cpu, uint32_t cpu_stride, int tiling, int cpp,
                    uint32_t image_h, int x, int y, int w, int h)
{
    struct pipe_box box = { .x = x, .width = w, .y = y, .height = h, .z = 0, .depth = 1 };
    if (load)
        v3d_load_tiled_image(cpu, cpu_stride, gpu, gpu_stride, tiling, cpp, image_h, &box);
    else
        v3d_store_tiled_image(gpu, gpu_stride, cpu, cpu_stride, tiling, cpp, image_h, &box);
}
EOF
    cflags="-std=gnu11 -O1 -g -w -fsanitize=address,undefined -include $m/stub/prelude.h -I$m/stub -I$m -I$mesa/src"
    for f in "$mesa/src/broadcom/common/v3d_tiling.c" $m/vk_glue.c $m/ga_glue.c; do
        o=$m/$(basename "$f" .c).o
        $CC $cflags -c "$f" -o "$o" || exit 1
        xobjs="$xobjs $o"
    done
    xcheck="-DV3D_MESA_XCHECK -I$m"
else
    echo "Mesa sources not found in $mesa: cross-check skipped"
fi

$CXX $flags $xcheck gpu/drivers/bcm-v3d/tiling.cc gpu/drivers/bcm-v3d/test/tiling_test.cc $xobjs \
    -o $out/tiling_test || exit 1
exec $out/tiling_test "$@"
