// Multibyte and wide characters
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/wchar.h"

bool wide_ok() {
    const char* const text = "Gr\u00f6\u00dfe \u20ac \U0001F600";
    wchar_t wide[16];
    char back[32];
    if (MB_CUR_MAX != 4 || mbstowcs(wide, text, 16) != 9 || wcslen(wide) != 9 || wide[2] != 0xF6 || wide[8] != 0x1F600) return false;
    if (wcstombs(back, wide, sizeof(back)) != strlen(text) || strcmp(back, text) != 0 || wcswidth(wide, 16) != 10) return false;
    if (wcstombs(back, wide, 3) != 2 || mbstowcs(nullptr, text, 0) != 9) return false;
    if (mbtowc(wide, "\xC0\x80", 2) != -1 || mbtowc(wide, "\xED\xA0\x80", 3) != -1 || mblen("\xE2\x82", 2) != -1 || mblen("", 1) != 0) return false;

    mbstate_t st{}; // a character in parts
    if (mbrtowc(wide, "\xE2", 1, &st) != static_cast<size_t>(-2) || mbsinit(&st) || mbrtowc(wide, "\x82\xAC", 2, &st) != 2) return false;
    return wide[0] == 0x20AC && mbsinit(&st) && wcrtomb(back, 0xD800, nullptr) == static_cast<size_t>(-1) && wcwidth(0x301) == 0;
}
