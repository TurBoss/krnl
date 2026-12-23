// NVIDIA Tegra20/30 GR3D jobs: the open command stream of the 3D channel, its register shadow, upload memory
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nvidia-tegra/gr3d_job.h"
#include "drivers/nvidia-tegra/gr3d_regs.h"
#include "drivers/nvidia-tegra/layout.h"

namespace fb::tegra::gr3d {

namespace {

constexpr uint32_t f2u(float f) { return __builtin_bit_cast(uint32_t, f); }

// The job start: register values from NVIDIA's context init and libgrate as the grate driver sends them
// (grate_draw.c grate_init_state), Tegra114 registers included as grate writes them on Tegra30
struct Imm {
    uint16_t reg, value;
};
constexpr Imm kInitA[] = {
    {0xe44, 0}, {0x807, 0}, {0xc00, 0}, {0xc01, 0}, {0xc02, 0}, {0xc03, 0}, {0xc30, 0}, {0xc31, 0}, {0xc32, 0},
    {0xc33, 0}, {0xc40, 0}, {0xc41, 0}, {0xc42, 0}, {0xc43, 0}, {0xc50, 0}, {0xc51, 0}, {0xc52, 0}, {0xc53, 0},
};
constexpr Imm kInitB[] = {{0xe80, 0x0f00}, {0xe84, 0}, {0xe85, 0}, {0xe86, 0}, {0xe87, 0},
                          {0x907, 0}, {0x908, 0}, {0x909, 0}, {0x90a, 0}, {0x90b, 0}, {0xb00, 3}};
constexpr Imm kInitC[] = {
    {0x7e0, 1}, {0x7e1, 0}, {0xb01, 0}, {0xb04, 0}, {0xb06, 0}, {0xb07, 0}, {0xb08, 0}, {0xb09, 0}, {0xb0a, 0},
    {0xb0b, 0}, {0xb0c, 0}, {0xb0d, 0}, {0xb0e, 0}, {0xb0f, 0}, {0xb10, 0}, {0xb11, 0}, {0xb12, 0}, {0xb14, 0},
    {0xe40, 0}, {0xe41, 0}, {0x00d, 0}, {0x00e, 0}, {0x00f, 0}, {0x010, 0}, {0x011, 0}, {0x012, 0}, {0x013, 0},
    {0x014, 0}, {0x015, 0}, {kVpAttribInOutSelect, 0}, {kDrawParams, 0}, {0x124, 7}, {0x125, 0}, {0x126, 0},
};
constexpr uint32_t kInit200[] = {0x11, 0xffff, 0x00ff0000, 0, 0};
constexpr Imm kInitD[] = {{0x209, 0}, {0x20a, 0}, {0x20b, 3}, {kLinkerInst0, 0}, {kLinkerInst0 + 1, 0}};
// CULL_FACE_LINKER_SETUP .. 0x35b
constexpr uint32_t kInitCull[] = {
    0xb8e00000, 0, 0, 0x1401, f2u(1.0f), f2u(1.0f), f2u(1.0f), f2u(0.0f), f2u(0.0f), 0x2, f2u(0.5f), f2u(1.0f), 0, 0, 0,
    f2u(0.0f), f2u(0.0f), f2u(0.5f - 1.0f / 2097152.0f), f2u(0.0f), f2u(0.0f), f2u(0.5f - 1.0f / 2097152.0f), f2u(1.0f),
    f2u(1.0f), f2u(1.0f), 0x205,
};
constexpr Imm kInitE[] = {{0x363, 0}, {0x364, 0}, {kStencilFront1, 0x07ff}, {kStencilBack1, 0x07ff}};
// STENCIL_PARAMS .. 0x413
constexpr uint32_t kInitStencil[] = {0x40, 0x310, 0, 0xfffff, 1, 0, 0, 0, 0x1fff1fff, 0, 6, 0, 8, 0x48, 0, 0, 0, 0};
constexpr Imm kInitF[] = {{kFpPseqUploadInstBufferFlush, 0}, {kFpPseqCfg, 7}, {0x502, 0}, {kFpPseqUnk503, 0}};
constexpr Imm kInitG[] = {{0x540, 0}, {0x542, 0}, {0x543, 0}, {0x544, 0}, {kFpPseqQuadId, 0}, {kFpPseqDwCfg, 0},
                          {0x60e, 0}, {0x702, 0}, {0x740, 0x35}, {0x741, 0}, {0x742, 0}, {0x902, 0}, {kRtEnable, 0}};
constexpr Imm kInitH[] = {{kAluBufferSize, 0}, {kTramSetup, 0}, {kFpUploadInstIdCommon, 0}, {0xe25, 0}, {kDither, 0},
                          {kTexCacheCtl, 1}, {kStencilFront2, 0}, {kStencilBack2, 0}};

void imms(Job& j, const Imm* t, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) job_reg(j, t[i].reg, t[i].value);
}
template <uint32_t N> void imms(Job& j, const Imm (&t)[N]) { imms(j, t, N); }

void zeros(Job& j, uint32_t reg, uint32_t n) {
    job_push(j, op::incr(reg, n));
    for (uint32_t i = 0; i < n; ++i) job_push(j, 0);
    for (uint32_t i = 0; i < n; ++i) j.regs[reg + i] = 0, j.valid[(reg + i) / 32] |= 1u << ((reg + i) % 32);
}

void zero_port(Job& j, uint32_t id, uint32_t port, uint32_t n) {
    job_reg(j, id, 0);
    job_push(j, op::nonincr(port, n));
    for (uint32_t i = 0; i < n; ++i) job_push(j, 0);
}

void job_init(Job& j) {
    const bool t30 = j.drv->dev.soc.t30();
    __builtin_memset(j.valid, 0, sizeof(j.valid));
    j.vs_id = j.fs_id = 0, j.fp_dma = false, j.rt_set = false, j.tex_valid = 0, j.vs_consts_valid = false;
    j.wait2d = 0;
    job_push(j, op::setclass(kClassGr3d));
    // jobs of other channels use other sync points: the unit finishes them before the state below (grate)
    job_reg(j, 0x00d, 0);
    job_sync(j, kCondOpDone);
    job_wait_self(j);
    imms(j, kInitA);
    zeros(j, 0xe70, 16);
    imms(j, kInitB);
    // 0x75x after 0xb00, else NPOT textures read wrong sizes (grate)
    zeros(j, kTextureDesc3_0, 16);
    zeros(j, 0x770, 48);
    imms(j, kInitC);
    job_regs(j, 0x200, kInit200, 5);
    imms(j, kInitD);
    job_regs(j, kCullFaceLinkerSetup, kInitCull, sizeof(kInitCull) / 4);
    imms(j, kInitE);
    job_regs(j, kStencilParams, kInitStencil, sizeof(kInitStencil) / 4);
    imms(j, kInitF);
    zeros(j, kFpPseqEngineInst, 32);
    imms(j, kInitG);
    // fragment data cache; 0xa07 = 0x30 is NVIDIA's Tegra30 value (libardrv)
    const uint32_t fdc[13] = {0xe01, 0, 0x1ff, 0x1ff, 0x1ff, 0x30, 0x20, t30 ? 0x30u : 0x1ffu, 0x100, 0x0f0f0f0f, 0, 0, 0};
    job_regs(j, kFdcControl, fdc, 13);
    imms(j, kInitH);
    // state NVIDIA's context init clears (libardrv NvArdInitContext): MFU 0x608..0x60b, the 0x602 and 0x802 ports, 0xe2b
    zeros(j, 0x608, 4);
    zero_port(j, 0x600, 0x602, 16);
    zero_port(j, 0x800, 0x802, 16);
    job_reg(j, 0xe2b, 0);
    // per unit 0xe41 under the write mask (NvArdi_InitSLI)
    job_reg(j, kUnitMask, 1);
    job_reg(j, kUnitSetup, 1);
    job_reg(j, kUnitMask, 2);
    job_reg(j, kUnitSetup, 3);
    job_reg(j, kUnitMask, kUnitBoth);
}

} // namespace

bool Arena::alloc(Device& d, const Channel& ch, uint32_t bytes, uint32_t align, uint8_t*& cpu, uint32_t& iova) {
    for (size_t pass = 0; pass < 2; ++pass)
        for (size_t i = 0; i < blocks.size(); ++i) {
            Block& b = blocks[i];
            // a block of an earlier job is free again once that job is done
            if (!b.in_job && !pass) continue;
            if (!b.in_job) {
                if (!syncpt_passed(syncpt_read(d.host, ch.syncpt), b.fence)) continue;
                b.used = 0;
            }
            const uint32_t at = align_up(b.used, align);
            if (at > b.bo.bytes || bytes > b.bo.bytes - at) continue;
            b.used = at + bytes, b.in_job = true;
            cpu = b.bo.cpu + at, iova = b.bo.iova + at;
            return true;
        }
    Block b;
    if (!bo_alloc(d, bytes > block_bytes ? bytes : block_bytes, b.bo) || !blocks.push(b)) {
        bo_free(d, b.bo);
        return false;
    }
    Block& n = blocks[blocks.size() - 1];
    n.used = bytes, n.in_job = true;
    cpu = n.bo.cpu, iova = n.bo.iova;
    return true;
}

void Arena::hold(uint32_t iova) {
    for (size_t i = 0; i < blocks.size(); ++i)
        if (iova - blocks[i].bo.iova < blocks[i].bo.bytes) blocks[i].in_job = true;
}

void Arena::retire(uint32_t fence) {
    for (size_t i = 0; i < blocks.size(); ++i)
        if (blocks[i].in_job) blocks[i].in_job = false, blocks[i].fence = fence;
}

void Arena::release(Device& d) {
    for (size_t i = 0; i < blocks.size(); ++i) bo_free(d, blocks[i].bo);
    blocks.reset();
}

bool Job::held(uint32_t reg, const uint32_t* v, uint32_t n) const {
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t r = reg + i;
        if (r >= kRegs || !(valid[r / 32] >> (r % 32) & 1u) || regs[r] != v[i]) return false;
    }
    return true;
}

void Job::forget(uint32_t reg, uint32_t n) {
    for (uint32_t r = reg; r < reg + n && r < kRegs; ++r) valid[r / 32] &= ~(1u << (r % 32));
}

uint32_t job_init_words() { return 512; }

bool job_room(Job& j, uint32_t words) {
    if (j.open && (j.s.room() < words + 8u || j.draws >= kMaxJobDraws) && !job_submit(j)) return false;
    if (j.open) return true;
    const uint32_t need = words + job_init_words() + 8u;
    if (!stream_begin(j.drv->dev, j.s, need > kJobWords ? need : kJobWords)) return false;
    j.open = true, j.draws = 0, ++j.serial;
    job_init(j);
    return !j.s.overflow;
}

bool job_submit(Job& j) {
    if (!j.open) return true;
    j.open = false;
    Device& d = j.drv->dev;
    // the last draw's work is done before the next job resets the units: jobs end with their OP_DONE (stream_submit)
    const bool ok = stream_submit(d, d.gr3d, kClassGr3d, j.s, j.fence);
    j.arena.retire(ok ? j.fence : d.gr3d.fence);
    return ok;
}

bool job_idle(Job& j) {
    const bool ok = job_submit(j);
    Device& d = j.drv->dev;
    return wait_fence(d, d.gr3d, d.gr3d.fence) && ok;
}

void job_push(Job& j, uint32_t w) { j.s.push(w); }

void job_reg(Job& j, uint32_t reg, uint32_t v) {
    if (v <= 0xffffu) job_push(j, op::imm(reg, v));
    else job_push(j, op::incr(reg, 1)), job_push(j, v);
    if (reg < kRegs) j.regs[reg] = v, j.valid[reg / 32] |= 1u << (reg % 32);
}

void job_regs(Job& j, uint32_t reg, const uint32_t* v, uint32_t n) {
    if (n == 1) return job_reg(j, reg, v[0]);
    job_push(j, op::incr(reg, n));
    for (uint32_t i = 0; i < n; ++i) {
        job_push(j, v[i]);
        const uint32_t r = reg + i;
        if (r < kRegs) j.regs[r] = v[i], j.valid[r / 32] |= 1u << (r % 32);
    }
}

bool job_emit(Job& j, uint32_t reg, uint32_t v) {
    if (j.held(reg, &v, 1)) return false;
    job_reg(j, reg, v);
    return true;
}

bool job_emit_regs(Job& j, uint32_t reg, const uint32_t* v, uint32_t n) {
    if (j.held(reg, v, n)) return false;
    job_regs(j, reg, v, n);
    return true;
}

void job_mask(Job& j, uint32_t reg, uint32_t mask, const uint32_t* v) {
    job_push(j, op::mask(reg, mask));
    for (uint32_t i = 0, k = 0; i < 16; ++i)
        if (mask >> i & 1u) {
            job_push(j, v[k]);
            j.regs[reg + i] = v[k++], j.valid[(reg + i) / 32] |= 1u << ((reg + i) % 32);
        }
}

void job_port(Job& j, uint32_t reg, const uint32_t* v, uint32_t n) {
    job_push(j, op::nonincr(reg, n));
    for (uint32_t i = 0; i < n; ++i) job_push(j, v[i]);
}

void job_sync(Job& j, uint32_t cond) {
    job_push(j, op::nonincr(kIncrSyncpt, 1));
    job_push(j, incr_syncpt(cond, j.drv->dev.gr3d.syncpt));
    ++j.s.incrs;
}

// The stream's own increments complete at the channel's fence plus their number (one stream open at a time)
void job_wait_self(Job& j) { job_wait(j, j.drv->dev.gr3d.syncpt, j.drv->dev.gr3d.fence + j.s.incrs); }

void job_wait(Job& j, uint32_t syncpt, uint32_t thresh) {
    job_push(j, op::setclass(kClassHost1x, kHostWaitSyncpt, 1));
    job_push(j, wait_syncpt(syncpt, thresh));
    job_push(j, op::setclass(kClassGr3d));
}

} // namespace fb::tegra::gr3d
