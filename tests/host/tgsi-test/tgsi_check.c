// Host test: parse TGSI text with Mesa's tgsi_text parser and run tgsi_sanity on the tokens
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "tgsi/tgsi_text.h"
#include "tgsi/tgsi_sanity.h"
#include "tgsi/tgsi_dump.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Each file may hold several shaders separated by lines starting with "#--".
static int check(const char* name, char* text, int dump) {
    static struct tgsi_token tokens[1 << 20];
    if (!tgsi_text_translate(text, tokens, sizeof tokens / sizeof tokens[0])) {
        printf("FAIL %s: tgsi_text_translate\n", name);
        return 1;
    }
    if (!tgsi_sanity_check(tokens)) {
        printf("FAIL %s: tgsi_sanity_check\n", name);
        return 1;
    }
    if (dump) tgsi_dump(tokens, 0);
    return 0;
}

int main(int argc, char** argv) {
    int fails = 0, n = 0, dump = 0;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "-d")) { dump = 1; continue; }
        FILE* f = fopen(argv[i], "rb");
        if (!f) { printf("FAIL %s: open\n", argv[i]); ++fails; continue; }
        fseek(f, 0, SEEK_END);
        long sz = ftell(f);
        fseek(f, 0, SEEK_SET);
        char* t = malloc(sz + 1);
        if (fread(t, 1, sz, f) != (size_t)sz) sz = 0;
        t[sz] = 0;
        fclose(f);
        fails += check(argv[i], t, dump);
        ++n;
        free(t);
    }
    printf("%d TGSI files checked, %d failures\n", n, fails);
    return fails != 0;
}
