// Host test for the SMU 13 mailbox sequence of the GFX11 bring-up.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "host_alloc.h"
#include "drivers/amd-rdna/rdna_device.h"
#include "drivers/amd-rdna/rdna_smu.h"
#include <assert.h>
#include <cstdio>

namespace fb::rdna {
namespace {
uint32_t mmio[0x20000];
constexpr uint32_t kMp1 = 0x16000, kMsg = kMp1 + 0x282, kParam = kMp1 + 0x292, kResp = kMp1 + 0x29a;
uint32_t log[16][2], sent, refuse;
uint64_t running, enable_to;
} // namespace

// PMFW counterpart: answer a posted message at the driver's polling points.
void Device::delay(uint32_t) const {
    if (read(kResp) || !read(kMsg) || sent >= 16) return;
    const uint32_t msg = read(kMsg), param = read(kParam);
    log[sent][0] = msg, log[sent][1] = param;
    ++sent;
    write(kResp, msg == refuse ? 0xfd : 1);
    if (msg == 6 && msg != refuse) running = enable_to;
    if (msg == 2) write(kParam, 0x00524a00);
    if (msg == 0xc) write(kParam, static_cast<uint32_t>(running));
    if (msg == 0xd) write(kParam, static_cast<uint32_t>(running >> 32));
}
bool Device::wait(uint32_t, uint32_t, uint32_t, uint32_t) const { return true; }
} // namespace fb::rdna

int main() {
    using namespace fb::rdna;
    Device d{};
    d.isa = Isa::kGfx11;
    d.mmio = reinterpret_cast<uintptr_t>(mmio);
    d.regs = gc11_regs(0x1260, 0xa000, 0x14, 0xd20, 0x10400, 0x16000);
    IpBlock mp1{};
    mp1.hw_id = kHwMp1, mp1.major = 13, mp1.revision = 7, mp1.first_base = 0, mp1.bases = 1;
    assert(d.ip.ips.push(mp1) && d.ip.base_list.push(kMp1));
    SmuState s;
    assert(smu_start(d, 8ull << 30, s)); // PMFW not running: no mailbox response
    mmio[kResp] = 1;
    running = 0x63;
    enable_to = 1ull << 37 | 0x63;
    assert(!smu_start(d, 8ull << 30, s));
    assert(mmio[0x14] == (0x03b00000u | 0x3010024u)); // MP1_Public | smnMP1_FIRMWARE_FLAGS
    static constexpr uint32_t order[][2] = {{2, 0}, {0xc, 0}, {0xd, 0}, {5, 0x8020}, {4, 0x71000063},
                                            {6, 0}, {0xc, 0}, {0xd, 0}};
    assert(sent == 8);
    for (unsigned i = 0; i < 8; ++i) assert(log[i][0] == order[i][0] && log[i][1] == order[i][1]);
    assert(s.version == 0x00524a00 && s.features == enable_to && s.response == 1);
    // A restarted server finds the features enabled and keeps GFXOFF disallowed.
    sent = 0, running |= 1ull << 19;
    assert(!smu_start(d, 8ull << 30, s) && sent == 4 && log[3][0] == 0x29);

    sent = 0, running = 0x63, enable_to = 0x63;
    assert(smu_start(d, 8ull << 30, s) && sent == 8); // GFX IMU did not come up
    sent = 0, refuse = 6;
    assert(smu_start(d, 8ull << 30, s) && s.response == 0xfd && sent == 6);
    std::puts("RDNA SMU tests passed");
}
