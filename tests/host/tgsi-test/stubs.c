// Host stubs for the few Mesa util symbols the TGSI parser / sanity checker pull in
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void _debug_vprintf(const char* fmt, va_list ap) { vfprintf(stderr, fmt, ap); }
double _mesa_strtod(const char* s, char** end) { return strtod(s, end); }
float _mesa_strtof(const char* s, char** end) { return strtof(s, end); }
// Sanity errors are only counted when TGSI_PRINT_SANITY is enabled.
const char* debug_get_option_cached(const char* name, const char* dfault) { return strcmp(name, "TGSI_PRINT_SANITY") ? dfault : "1"; }
bool debug_parse_bool_option(const char* str, bool dfault) { return str ? !strcmp(str, "1") : dfault; }
const void* util_format_description(int format) { (void)format; return NULL; }

#include "cso_cache/cso_hash.h"
#include <string.h>

// Same lookup as Mesa's cso_cache.c, without pulling in the pipe context dependencies.
void* cso_hash_find_data_from_template(struct cso_hash* hash, unsigned hash_key, void* templ, int size) {
    struct cso_hash_iter iter = cso_hash_find(hash, hash_key);
    while (!cso_hash_iter_is_null(iter)) {
        void* d = cso_hash_iter_data(iter);
        if (!memcmp(d, templ, size)) return d;
        iter = cso_hash_iter_next(iter);
    }
    return NULL;
}
