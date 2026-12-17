// Host regression tests for krnl's UTC calendar and C locale time formatting
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "libc/time.h"
#include <stdio.h>
#include <string.h>

namespace {

int failures = 0;

void check(bool ok, const char* what) {
    if (!ok) {
        printf("FAIL calendar %s\n", what);
        ++failures;
    }
}

void expect(time_t when, const char* format, const char* expected) {
    tm t{};
    check(gmtime_r(&when, &t) == &t, "gmtime_r");
    char buf[128]{};
    const size_t len = strlen(expected);
    const size_t n = strftime(buf, len + 1, format, &t);
    if (n != len || strcmp(buf, expected) != 0) {
        printf("FAIL calendar %s expected '%s', got '%s'\n", format, expected, buf);
        ++failures;
    }
    buf[len] = '!';
    check(strftime(buf, len, format, &t) == 0 && buf[len] == '!', "truncation");
}

} // namespace

int main() {
    const time_t epoch = 0, before = -1;
    const tm* shared = gmtime(&epoch);
    tm prev{};
    check(localtime_r(&before, &prev) == &prev && prev.tm_year == 69 && prev.tm_yday == 364, "pre-epoch");
    check(shared && shared->tm_year == 70 && shared->tm_yday == 0, "reentrant conversion left gmtime intact");

    for (int day = 0; day < 366; ++day) {
        const time_t when = 1704067200LL + day * 86400;
        tm t{};
        check(gmtime_r(&when, &t) == &t && t.tm_year == 124 && t.tm_yday == day, "2024 day of year");
    }
    expect(-1, "%F %T %z %Z", "1969-12-31 23:59:59 +0000 UTC");
    expect(0, "%Y", "1970");
    expect(0, "%c | %x %X | %r", "Thu Jan  1 00:00:00 1970 | 01/01/70 00:00:00 | 12:00:00 AM");
    expect(-2203844155LL, "%F %j", "1900-03-01 060");
    expect(951829445, "%F %j", "2000-02-29 060");
    expect(4107589445LL, "%F %j", "2100-03-01 060");
    expect(1709211845, "%A %B %d %C%y %h %R %r", "Thursday February 29 2024 Feb 13:04 01:04:05 PM");
    expect(1709471045, "%D %w %u %U %W %V", "03/03/24 0 7 09 09 09");
    expect(1546261445, "%G-W%V-%u %g %U %W", "2019-W01-1 19 52 53");
    expect(1609506245, "%G-W%V-%u %g %U %W", "2020-W53-5 20 00 00");
    expect(0, "%EY%t%Om%% %Od%n", "1970\t01% 01\n");
    expect(0, "", "");
    const time_t extreme = INT64_MAX;
    check(gmtime_r(&extreme, &prev) == nullptr, "unrepresentable tm_year");
    if (failures) return 1;
    puts("PASS calendar");
    return 0;
}
