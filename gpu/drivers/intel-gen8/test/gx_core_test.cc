// Host test of the shared packer helpers and 3DSTATE_CLIP against the SKL vol 2a layout
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/intel-gen8/gx.h"
#include <cstdio>

static unsigned errors;
#define CHECK(c) ((c) ? (void)0 : (void)(++errors, printf("%s:%d: %s\n", __FILE__, __LINE__, #c)))

using namespace fb::gen8::gx;

int main() {
    CHECK(pk::u(0x1ff, 4, 7) == 0xf0 && pk::a(0x12345, 6, 31) == 0x12340 && pk::s(-1, 0, 3) == 0xf);
    CHECK(pk::uf(1.5f, 0, 10, 3) == 12 && pk::uf(-1.0f, 0, 10, 3) == 0 && pk::uf(1e9f, 0, 10, 3) == 0x7ff);
    CHECK(pk::sf(-0.5f, 0, 7, 2) == 0xfe && pk::mask(0, 63) == ~0ull);

    T3DSTATE_CLIP<90> c;
    c.ClipEnable = c.GuardbandClipTestEnable = c.StatisticsEnable = true;
    c.ClipMode = c.CLIPMODE_REJECT_ALL, c.MinimumPointWidth = 0.125f, c.MaximumPointWidth = 255.875f, c.MaximumVPIndex = 15;
    c.TriangleFanProvokingVertexSelect = 2, c.UserClipDistanceCullTestEnableBitmask = 0x81;
    uint32_t dw[T3DSTATE_CLIP<90>::kLength];
    c.pack(dw);
    CHECK(dw[0] == 0x78120002);
    CHECK(dw[1] == (1u << 10 | 0x81));
    CHECK(dw[2] == (1u << 31 | 1u << 26 | 3u << 13 | 2));
    CHECK(dw[3] == (1u << 17 | 0x7ffu << 6 | 15));
    printf("gx core: %s, %u errors\n", errors ? "FAIL" : "ok", errors);
    return errors != 0;
}
