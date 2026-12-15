#!/usr/bin/env bash
# Cross-compile upstream Mesa Piglit (libpiglitutil_gl, shader_runner, and GL tests) for krnl.
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
KRNL_ROOT="${KRNL_ROOT:-$(cd "$SCRIPT_DIR/.." && pwd)}"
PIGLIT_SRC="${PIGLIT_SRC:-/home/ai/src/krnl/piglit.git}"
PIGLIT_GEN="${PIGLIT_GEN:-/home/ai/src/krnl/objs/piglit-gen}"
ARCH="${ARCH:-x86_64}"
OUT_DIR="${OUT_DIR:-$KRNL_ROOT/build/$ARCH/piglit}"
OBJ_DIR="$OUT_DIR/obj"
BIN_DIR="$OUT_DIR/bin"

mkdir -p "$OBJ_DIR/util" "$OBJ_DIR/tests" "$BIN_DIR" "$OUT_DIR/gen"

# Generate config.h matching krnl libc capabilities
cat > "$OUT_DIR/gen/config.h" <<'EOF'
#define HAVE_ASPRINTF 1
#define HAVE_FFS 1
#define HAVE_STRCHRNUL 1
#define HAVE_SETRLIMIT 1
#define HAVE_STRNDUP 1
#define HAVE_HTOBE32 1
#define HAVE_HTOLE16 1
#define HAVE_HTOLE32 1
#define HAVE_HTOLE64 1
#define HAVE_FCNTL_H 1
#define HAVE_SYS_STAT_H 1
#define HAVE_SYS_TYPES_H 1
#define HAVE_SYS_TIME_H 1
#define HAVE_SYS_RESOURCE_H 1
#define HAVE_UNISTD_H 1
#define HAVE_ENDIAN_H 1
#define HAVE_LIBGEN_H 1
EOF

# Copy pre-generated dispatch/enum files if present, else generate via piglit-venv
if [[ ! -f "$PIGLIT_GEN/piglit-dispatch-gen.c" ]]; then
    VENV_PY="${PIGLIT_VENV:-/home/ai/src/krnl/objs/piglit-venv}/bin/python3"
    mkdir -p "$PIGLIT_GEN"
    "$VENV_PY" "$PIGLIT_SRC/tests/util/gen_dispatch.py" --out-dir "$PIGLIT_GEN" "$PIGLIT_SRC/registry/gl.xml"
fi

if [[ "$ARCH" == "x86_64" ]]; then
    TRIPLE="x86_64-unknown-none-elf"
    ARCH_FLAGS="-mno-red-zone -mcmodel=large"
    USER_LD="$KRNL_ROOT/user/user64.ld"
elif [[ "$ARCH" == "x86" ]]; then
    TRIPLE="i686-unknown-none-elf"
    ARCH_FLAGS="-march=i686 -mno-mmx -mno-sse -mno-sse2"
    USER_LD="$KRNL_ROOT/user/user32.ld"
else
    echo "Unsupported ARCH=$ARCH" >&2
    exit 1
fi

RES_INC="$(clang -print-resource-dir)/include"

COMMON_DEFS=(
    -DPIGLIT_USE_OPENGL
    -DPIGLIT_USE_GLUT
    -DPIGLIT_HAS_EGL
    -DPIGLIT_HAS_POSIX_CLOCK_MONOTONIC
    -DSOURCE_DIR="\"/piglit/\""
    -D_GNU_SOURCE
)

COMMON_INCS=(
    -I"$OUT_DIR/gen"
    -I"$PIGLIT_GEN"
    -I"$PIGLIT_SRC/tests/util"
    -I"$PIGLIT_SRC/src"
    -I"$PIGLIT_SRC/tests/shaders"
    -isystem "$KRNL_ROOT/include/libc"
    -isystem "$KRNL_ROOT/include"
    -isystem "$RES_INC"
)

CFLAGS=(
    --target="$TRIPLE" $ARCH_FLAGS
    -ffreestanding -fno-pic -fno-pie -nostdinc
    -std=gnu99 -O2 -ffunction-sections -fdata-sections
    -Wno-unused-parameter -Wno-unused-function -Wno-sign-compare
    -Wno-missing-field-initializers -Wno-deprecated-declarations
    "${COMMON_DEFS[@]}" "${COMMON_INCS[@]}"
)

CXXFLAGS=(
    --target="$TRIPLE" $ARCH_FLAGS
    -ffreestanding -fno-pic -fno-pie -nostdinc -nostdinc++
    -std=gnu++17 -O2 -fno-exceptions -fno-rtti -fno-threadsafe-statics
    -ffunction-sections -fdata-sections
    -Wno-unused-parameter -Wno-unused-function -Wno-sign-compare
    -isystem "$KRNL_ROOT/include/c++"
    "${COMMON_DEFS[@]}" "${COMMON_INCS[@]}"
)

LIBGL="$KRNL_ROOT/build/$ARCH/libGL.a"
LIBC="$KRNL_ROOT/build/$ARCH/libc.a"
LIBUSR="$KRNL_ROOT/build/$ARCH/libusr.a"
LIBCXX="$KRNL_ROOT/build/$ARCH/libcxx.a"

compile_c() {
    local src="$1"
    local obj="$2"
    if [[ ! -f "$obj" || "$src" -nt "$obj" ]]; then
        echo "CC  $(basename "$src")"
        clang "${CFLAGS[@]}" -c "$src" -o "$obj"
    fi
}

compile_cxx() {
    local src="$1"
    local obj="$2"
    if [[ ! -f "$obj" || "$src" -nt "$obj" ]]; then
        echo "CXX $(basename "$src")"
        clang++ "${CXXFLAGS[@]}" -c "$src" -o "$obj"
    fi
}

UTIL_C_SRCS=(
    "$PIGLIT_SRC/tests/util/piglit-log.c"
    "$PIGLIT_SRC/tests/util/piglit-util.c"
    "$PIGLIT_SRC/tests/util/piglit-subprocess.c"
    "$PIGLIT_SRC/tests/util/fdo-bitmap.c"
    "$PIGLIT_SRC/tests/util/minmax-test.c"
    "$PIGLIT_SRC/tests/util/piglit-dispatch.c"
    "$PIGLIT_SRC/tests/util/piglit-dispatch-init.c"
    "$PIGLIT_SRC/tests/util/piglit-matrix.c"
    "$PIGLIT_SRC/tests/util/piglit-util-gl.c"
    "$PIGLIT_SRC/tests/util/piglit-util-png.c"
    "$PIGLIT_SRC/tests/util/piglit-framework-gl.c"
    "$PIGLIT_SRC/tests/util/piglit-framework-gl/piglit_gl_framework.c"
    "$PIGLIT_SRC/tests/util/piglit-framework-gl/piglit_glut_framework.c"
    "$PIGLIT_SRC/tests/util/piglit-shader.c"
    "$PIGLIT_SRC/tests/util/piglit-shader-test.c"
    "$PIGLIT_SRC/tests/util/piglit_ktx.c"
    "$PIGLIT_SRC/tests/util/rgb9e5.c"
    "$PIGLIT_SRC/tests/util/r11g11b10f.c"
    "$PIGLIT_SRC/tests/util/sized-internalformats.c"
    "$PIGLIT_GEN/piglit-util-gl-enum-gen.c"
)

UTIL_OBJS=()
for s in "${UTIL_C_SRCS[@]}"; do
    base="$(basename "$s" .c)"
    obj="$OBJ_DIR/util/${base}.o"
    compile_c "$s" "$obj"
    UTIL_OBJS+=("$obj")
done

if [[ -f "$LIBCXX" && -d "$KRNL_ROOT/include/c++" ]]; then
    UTIL_CXX_SRCS=(
        "$PIGLIT_SRC/tests/util/piglit-vbo.cpp"
        "$PIGLIT_SRC/tests/util/piglit-fbo.cpp"
        "$PIGLIT_SRC/tests/util/piglit-test-pattern.cpp"
    )
    for s in "${UTIL_CXX_SRCS[@]}"; do
        base="$(basename "$s" .cpp)"
        obj="$OBJ_DIR/util/${base}.o"
        compile_cxx "$s" "$obj"
        UTIL_OBJS+=("$obj")
    done
fi

LIBPIGLIT="$OUT_DIR/libpiglitutil_gl.a"
llvm-ar rcs "$LIBPIGLIT" "${UTIL_OBJS[@]}"
echo "AR  $LIBPIGLIT"

link_test() {
    local name="$1"
    shift
    local objs=("$@")
    local libs=("$LIBPIGLIT" "$LIBGL")
    if [[ -f "$LIBCXX" ]]; then
        libs+=("$LIBCXX")
    fi
    libs+=("$LIBC" "$LIBUSR" "$LIBC")
    echo "LD  $name"
    ld.lld -T "$USER_LD" -z max-page-size=4096 --gc-sections -nostdlib \
        -o "$BIN_DIR/$name" "${objs[@]}" "${libs[@]}"
}

# Build selected GL 1.0 - 2.1 C tests
GL_C_TESTS=(
    "clear-accum:$PIGLIT_SRC/tests/general/clear-varray-2.0.c"
    "triangle-rasterization-overdraw:$PIGLIT_SRC/tests/general/linestipple.c"
    "gl-1.0-beginend-coverage:$PIGLIT_SRC/tests/spec/gl-1.0/beginend-coverage.c"
    "gl-1.0-blend-func:$PIGLIT_SRC/tests/spec/gl-1.0/blend.c"
    "gl-1.0-dlist-beginend:$PIGLIT_SRC/tests/spec/gl-1.0/dlist-beginend.c"
    "gl-1.0-edgeflag:$PIGLIT_SRC/tests/spec/gl-1.0/edgeflag.c"
    "gl-1.0-fpexceptions:$PIGLIT_SRC/tests/spec/gl-1.0/fpexceptions.c"
    "gl-1.0-front-invalidate-back:$PIGLIT_SRC/tests/spec/gl-1.0/front-invalidate-back.c"
    "gl-1.0-logicop:$PIGLIT_SRC/tests/spec/gl-1.0/logicop.c"
    "gl-1.0-ortho-pos:$PIGLIT_SRC/tests/spec/gl-1.0/ortho-pos.c"
    "gl-1.0-scissor-clear:$PIGLIT_SRC/tests/spec/gl-1.0/scissor-clear.c"
    "gl-1.0-scissor-copypixels:$PIGLIT_SRC/tests/spec/gl-1.0/scissor-copypixels.c"
    "gl-1.0-scissor-offscreen:$PIGLIT_SRC/tests/spec/gl-1.0/scissor-offscreen.c"
    "gl-1.0-simple-readbuffer:$PIGLIT_SRC/tests/spec/gl-1.0/simple-readbuffer.c"
    "gl-1.0-spot-light:$PIGLIT_SRC/tests/spec/gl-1.0/spot-light.c"
    "gl-2.0-vertex-program-two-side:$PIGLIT_SRC/tests/spec/gl-2.0/vertex-program-two-side.c"
)

for entry in "${GL_C_TESTS[@]}"; do
    name="${entry%%:*}"
    src="${entry#*:}"
    if [[ -f "$src" ]]; then
        obj="$OBJ_DIR/tests/${name}.o"
        compile_c "$src" "$obj"
        link_test "$name" "$obj"
    fi
done

# Build shader_runner (requires piglit-vbo.cpp from C++ util)
if [[ -f "$LIBCXX" && -d "$KRNL_ROOT/include/c++" ]]; then
    SR_OBJ="$OBJ_DIR/tests/shader_runner.o"
    PR_OBJ="$OBJ_DIR/tests/parser_utils.o"
    compile_c "$PIGLIT_SRC/tests/shaders/shader_runner.c" "$SR_OBJ"
    compile_c "$PIGLIT_SRC/tests/shaders/parser_utils.c" "$PR_OBJ"
    link_test "shader_runner" "$SR_OBJ" "$PR_OBJ"
fi

echo "Done! Binaries in $BIN_DIR"
