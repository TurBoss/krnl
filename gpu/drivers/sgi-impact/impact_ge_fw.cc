// SGI IMPACT: IRIX microcode files and messages of the GE bring-up
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/common/firmware.h"
#include "drivers/sgi-impact/impact_ge.h"

#include "common/klog.h"
#include "usr/usr.h"

namespace fb::impact {

namespace {

bool load_one(const fw::Reader& r, const char* name, gpu::Vec<uint8_t>& out, size_t min, size_t max) {
    uint8_t* buf = nullptr;
    size_t len = 0;
    if (!r.load(name, &buf, &len, min, max)) return false;
    const bool ok = out.append(buf, len);
    usr::free(buf);
    return ok;
}

size_t name_of(char* out, size_t cap, const char* base, const char* set, const char* ext) {
    const char* part[4] = {"sgi/mgras/", base, set, ext};
    size_t n = 0;
    for (const char* s : part)
        for (; *s && n + 1 < cap; ++s) out[n++] = *s;
    out[n] = '\0';
    return n;
}

} // namespace

bool ge_files_load(ImpactDev* d, const char* set, GeFiles& f) {
    fw::Reader r(*d->ring);
    char hq[48], ge[48], u[48];
    name_of(hq, sizeof(hq), "hq3", set, ".bin");
    name_of(ge, sizeof(ge), "ge11", set, ".bin");
    name_of(u, sizeof(u), "hq3", set, ".u");
    return load_one(r, hq, f.hq, kHq3Bytes, kHq3Bytes) && load_one(r, ge, f.ge, kGe11Bytes, kGe11Bytes) &&
           load_one(r, u, f.u, kUcodeUMin, 1u << 20);
}

void ge_log(ImpactDev* d, const char* what, uint32_t v) {
    usr::KlogLine(*d->ring).s("[sgi-impact] ").s(what).s(" (").x(v).s(")");
}

} // namespace fb::impact
