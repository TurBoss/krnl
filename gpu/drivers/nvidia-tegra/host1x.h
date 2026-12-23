// NVIDIA Tegra20/30 host1x: command DMA channels, sync points, opcodes
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/nvidia-tegra/soc.h"

namespace fb::tegra {

// Opcodes of the command stream (Linux drivers/gpu/host1x/hw/opcodes.h:71-118)
namespace op {
constexpr uint32_t setclass(uint32_t cls, uint32_t offset = 0, uint32_t mask = 0) {
    return (offset & 0xFFFu) << 16 | (cls & 0x3FFu) << 6 | (mask & 0x3Fu);
}
constexpr uint32_t incr(uint32_t offset, uint32_t count) { return 1u << 28 | (offset & 0xFFFu) << 16 | (count & 0xFFFFu); }
constexpr uint32_t nonincr(uint32_t offset, uint32_t count) { return 2u << 28 | (offset & 0xFFFu) << 16 | (count & 0xFFFFu); }
constexpr uint32_t mask(uint32_t offset, uint32_t bits) { return 3u << 28 | (offset & 0xFFFu) << 16 | (bits & 0xFFFFu); }
constexpr uint32_t imm(uint32_t offset, uint32_t value) { return 4u << 28 | (offset & 0xFFFu) << 16 | (value & 0xFFFFu); }
constexpr uint32_t restart(uint32_t addr) { return 5u << 28 | addr >> 4; }
constexpr uint32_t gather(uint32_t count) { return 6u << 28 | (count & 0x3FFFu); }
constexpr uint32_t kNop = nonincr(0, 0);
constexpr uint32_t kGatherMax = 0x3FFFu;
} // namespace op

// Classes (Linux include/linux/host1x.h) and the sync point register every class has at offset 0
constexpr uint32_t kClassHost1x = 0x01, kClassGr2d = 0x51, kClassGr2dSb = 0x52, kClassGr3d = 0x60;
constexpr uint32_t kIncrSyncpt = 0x00;
enum SyncCond : uint32_t { kCondImmediate = 0, kCondOpDone = 1, kCondRdDone = 2, kCondRegWrSafe = 3 };
constexpr uint32_t incr_syncpt(uint32_t cond, uint32_t id) { return (cond & 0xFFu) << 8 | (id & 0xFFu); }
// Host class: WAIT_SYNCPT (hw_host1x01_uclass.h:60-75)
constexpr uint32_t kHostWaitSyncpt = 0x08;
constexpr uint32_t wait_syncpt(uint32_t id, uint32_t thresh) { return (id & 0xFFu) << 24 | (thresh & 0xFFFFFFu); }

struct Host1x {
    uintptr_t base = 0;
    uint32_t channels = 8, syncpts = 32; // host1x01 of Tegra20 and Tegra30 (Linux host1x/dev.c:93-106)
};
constexpr uint32_t kSyncOffset = 0x3000, kChannelStride = 0x4000;

uint32_t syncpt_read(const Host1x& h, uint32_t id);
void syncpt_cpu_incr(const Host1x& h, uint32_t id);
// Wrapping comparison: value has reached thresh
inline bool syncpt_passed(uint32_t value, uint32_t thresh) { return static_cast<int32_t>(value - thresh) >= 0; }
bool syncpt_wait(const Host1x& h, uint32_t id, uint32_t thresh, uint32_t timeout_us);

// A channel's push buffer: slots of two words and a RESTART behind the last one, as Linux cdma.c lays it out
struct Channel {
    const Host1x* host = nullptr;
    uint32_t index = 0;
    uint32_t* pb = nullptr; // CPU view (write-combining)
    uint32_t pb_iova = 0;
    uint32_t pb_bytes = 0;  // without the RESTART word
    uint32_t put = 0;       // byte offset of the next slot
    uint32_t syncpt = 0;
    uint32_t fence = 0;     // sync point value after everything submitted
};
// pb: pb_bytes + 4 bytes, pb_bytes a multiple of 8
bool channel_init(Channel& ch, const Host1x& h, uint32_t index, uint32_t* pb, uint32_t pb_iova, uint32_t pb_bytes,
                  uint32_t syncpt);
void channel_stop(Channel& ch);
// Gathers words at iova (in the device address space) to class cls; incrs: sync point increments the words do.
// Returns the sync point value to wait for, or false when the push buffer stays full.
bool channel_submit(Channel& ch, uint32_t cls, uint32_t iova, uint32_t words, uint32_t incrs, uint32_t& fence);

} // namespace fb::tegra
