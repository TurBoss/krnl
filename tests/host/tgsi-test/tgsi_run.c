// Host test shim: runs TGSI text on Mesa's tgsi_exec for comparison with the IR interpreter
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "tgsi/tgsi_exec.h"
#include "tgsi/tgsi_text.h"
#include "util/u_cpu_detect.h"
#include "c11/threads.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

// CPU feature detection is not needed by the interpreter paths used here.
struct _util_cpu_caps_state_t _util_cpu_caps_state;
void _util_cpu_detect_once(void) { _util_cpu_caps_state.detect_done = 1; }
void call_once(once_flag* flag, void (*func)(void)) { (void)flag; func(); }

// Echo sampler: returns its canonical arguments so tests can verify the operand layout.
// Shadow targets fold everything into one value (the frontend only reads .x of a comparison).
static int shadow_unit[PIPE_MAX_SHADER_SAMPLER_VIEWS];

static void echo_samples(struct tgsi_sampler* smp, const unsigned sview, const unsigned sampler, const float s[4], const float t[4],
                         const float r[4], const float c0[4], const float c1[4], float derivs[3][2][4], const int8_t offset[3],
                         enum tgsi_sampler_control control, float rgba[4][4]) {
    (void)smp, (void)sampler, (void)offset;
    for (int l = 0; l < 4; ++l) {
        const float dx = control == TGSI_SAMPLER_DERIVS_EXPLICIT ? derivs[0][0][l] : 0.0f;
        const float dy = control == TGSI_SAMPLER_DERIVS_EXPLICIT ? derivs[0][1][l] : 0.0f;
        const float lod = control == TGSI_SAMPLER_DERIVS_EXPLICIT ? 0.0f : c1[l];
        if (sview < PIPE_MAX_SHADER_SAMPLER_VIEWS && shadow_unit[sview]) {
            const float v = s[l] + 4 * t[l] + 16 * r[l] + 64 * c0[l] + 256 * lod + 1024 * (float)control;
            rgba[0][l] = rgba[1][l] = rgba[2][l] = rgba[3][l] = v;
        } else {
            rgba[0][l] = s[l], rgba[1][l] = t[l], rgba[2][l] = r[l] + 64 * (float)sview;
            rgba[3][l] = c0[l] + 16 * lod + 256 * (float)control + 4096 * dx + 65536 * dy;
        }
    }
}

static void echo_dims(struct tgsi_sampler* smp, const unsigned sview, int level, int dims[4]) {
    (void)smp, (void)sview;
    dims[0] = level + 10, dims[1] = level + 20, dims[2] = level + 30, dims[3] = 7;
}

static void echo_texel(struct tgsi_sampler* smp, const unsigned sview, const int i[4], const int j[4], const int k[4], const int lod[4],
                       const int8_t offset[3], float rgba[4][4]) {
    (void)smp, (void)sview;
    for (int l = 0; l < 4; ++l)
        rgba[0][l] = (float)(i[l] + offset[0]), rgba[1][l] = (float)(j[l] + offset[1]), rgba[2][l] = (float)(k[l] + offset[2]) + 64 * (float)sview, rgba[3][l] = (float)lod[l];
}

static struct tgsi_sampler echo_sampler = {echo_samples, echo_dims, echo_texel, NULL};

void tr_set_shadow(unsigned unit, int shadow) {
    if (unit < PIPE_MAX_SHADER_SAMPLER_VIEWS) shadow_unit[unit] = shadow;
}

struct tr {
    struct tgsi_exec_machine* m;
    struct tgsi_token* tokens;
    struct tgsi_exec_vector* in;
    struct tgsi_exec_consts_info cb[PIPE_MAX_CONSTANT_BUFFERS];
};

void* tr_create(const char* text, int fs) {
    struct tr* t = calloc(1, sizeof *t);
    t->tokens = calloc(1 << 20, sizeof(struct tgsi_token));
    if (!tgsi_text_translate(text, t->tokens, 1 << 20)) {
        free(t->tokens), free(t);
        return NULL;
    }
    t->m = tgsi_exec_machine_create(fs ? MESA_SHADER_FRAGMENT : MESA_SHADER_VERTEX);
    tgsi_exec_machine_bind_shader(t->m, t->tokens, &echo_sampler, NULL, NULL);
    // Inputs are written directly instead of being interpolated by the declarations.
    t->m->NumDeclarations = 0;
    return t;
}

void tr_set_input(void* p, unsigned idx, unsigned lane, const uint32_t v[4]) {
    struct tr* t = p;
    for (int c = 0; c < 4; ++c) t->m->Inputs[idx].xyzw[c].u[lane] = v[c];
}

void tr_set_sv(void* p, unsigned idx, unsigned lane, const uint32_t v[4]) {
    struct tr* t = p;
    for (int c = 0; c < 4; ++c) t->m->SystemValue[idx].xyzw[c].u[lane] = v[c];
}

void tr_set_const(void* p, unsigned buf, const void* data, unsigned size) {
    struct tr* t = p;
    if (buf >= PIPE_MAX_CONSTANT_BUFFERS) return;
    t->cb[buf].ptr = data, t->cb[buf].size = size;
}

// Returns the lanes not killed.
unsigned tr_run(void* p) {
    struct tr* t = p;
    tgsi_exec_set_constant_buffers(t->m, PIPE_MAX_CONSTANT_BUFFERS, t->cb);
    t->m->NonHelperMask = 0xf;
    for (unsigned i = 0; i < PIPE_MAX_SHADER_OUTPUTS; ++i) memset(&t->m->Outputs[i], 0, sizeof t->m->Outputs[i]);
    tgsi_exec_machine_run(t->m, 0);
    return 0xf & ~t->m->KillMask;
}

void tr_get_output(void* p, unsigned idx, unsigned lane, uint32_t v[4]) {
    struct tr* t = p;
    for (int c = 0; c < 4; ++c) v[c] = t->m->Outputs[idx].xyzw[c].u[lane];
}

void tr_destroy(void* p) {
    struct tr* t = p;
    if (!t) return;
    tgsi_exec_machine_destroy(t->m);
    free(t->tokens), free(t);
}

#include "tgsi/tgsi_sanity.h"

// Parses TGSI text and runs the sanity checker; returns 1 when both pass.
int tr_check(const char* text) {
    static struct tgsi_token tokens[1 << 20];
    return tgsi_text_translate(text, tokens, 1 << 20) && tgsi_sanity_check(tokens);
}
