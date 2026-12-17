// SPIR-V of piglit's shader tests: krnl has no spirv-as, so a host program assembles the modules beforehand and
// piglit finds them by the hash of their text
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint64_t text_hash(const uint8_t *text, size_t size) { // FNV-1a
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < size; ++i) h = (h ^ text[i]) * 0x100000001b3ull;
    return h;
}

static void hash_name(char *to, size_t size, const char *dir, uint64_t h) {
    snprintf(to, size, "%s/spirv/%08x%08x.spv", dir, (unsigned)(h >> 32), (unsigned)h);
}

static uint8_t *read_file(const char *name, size_t *size) {
    FILE *f = fopen(name, "rb");
    if (!f) return NULL;
    uint8_t *data = NULL;
    size_t n = 0, got = 0, room = 0;
    do {
        n += got;
        if (n == room) {
            uint8_t *more = realloc(data, room = room ? 2 * room : 16384);
            if (!more) break;
            data = more;
        }
        got = fread(data + n, 1, room - n, f);
    } while (got);
    fclose(f);
    *size = n;
    return data;
}

#ifdef PIGLIT_SPIRV_HOST
#include "shader_runner_vs_passthrough_spv.h"

// Sections "[... shader spirv]" of the files named on the command line, without their comments as in assemble_spirv()
static int assemble(const char *dir, const uint8_t *text, size_t size) {
    char name[4096], cmd[8192];
    hash_name(name, sizeof(name), dir, text_hash(text, size));
    snprintf(cmd, sizeof(cmd), "spirv-as --target-env opengl4.5 -o '%s' -", name);
    FILE *p = popen(cmd, "w");
    return !p || fwrite(text, 1, size, p) != size || pclose(p);
}

int main(int argc, char **argv) {
    const char *pass = passthrough_vertex_shader_source_spv; // of "[vertex shader passthrough]"
    int modules = 1, bad = argc < 2 || assemble(argv[1], (const uint8_t *)pass, strlen(pass));
    for (int i = 2; i < argc; ++i) {
        size_t size, n = 0;
        uint8_t *data = read_file(argv[i], &size), *out = data ? malloc(size + 1) : NULL;
        bool in = false;
        for (size_t at = 0; out && at < size;) {
            const uint8_t *line = data + at, *nl = memchr(line, '\n', size - at);
            const size_t len = nl ? (size_t)(nl - line) + 1 : size - at;
            if (*line == '[') {
                if (in) bad += assemble(argv[1], out, n), ++modules;
                char head[64];
                snprintf(head, sizeof(head), "%.*s", (int)len, (const char *)line);
                in = strstr(head, " shader spirv]") != NULL, n = 0;
            } else if (in && *line != '#') {
                memcpy(out + n, line, len), n += len;
            }
            at += len;
        }
        if (in) bad += assemble(argv[1], out, n), ++modules;
        free(data), free(out);
    }
    printf("%d modules, %d failed\n", modules, bad);
    return bad != 0;
}
#else
#include "piglit-subprocess.h"

bool piglit_subprocess(char *const *arguments, size_t input_size, const uint8_t *input, size_t *output_size, uint8_t **output) {
    char name[256];
    hash_name(name, sizeof(name), SOURCE_DIR, text_hash(input, input_size));
    if (!strcmp(arguments[0], "spirv-as") && (*output = read_file(name, output_size))) return true;
    fprintf(stderr, "%s: no %s\n", arguments[0], name);
    return false;
}
#endif
