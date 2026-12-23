// Broadcom V3D pipe hooks: memory, fences and the work of gpu-srv
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/bcm-v3d/pipe.h"
#include "drivers/bcm-v3d/texture.h"
#include "common/klog.h"
#include "drivers/fb_drv.h"

namespace fb::v3d {

namespace P = gpu::pipe;

Pipe g_pipe;

namespace {

constexpr uint64_t kIdleUs = 30000000u; // longer than kJobLimitUs: the hang check ends a job before

Bo* sys_at(uint64_t off) {
    for (uint32_t i = 0; i < g_pipe.sys.size(); ++i)
        if (g_pipe.sys[i].gpu == gpu_addr(off)) return &g_pipe.sys[i];
    return nullptr;
}

bool take(FbDev* self, uint64_t bytes, uint64_t& off, uint8_t*& cpu) {
    Device& d = *g_pipe.dev;
    if (!bytes || bytes > 0xffffffffu - pte::kPage) return false;
    if (self->sys_limit && (bytes > self->sys_limit || self->sys_used > self->sys_limit - bytes)) return false;
    Bo bo;
    if (!bo_alloc(d, static_cast<uint32_t>(bytes), bo)) {
        // Memory held for finished work may be what is missing
        reclaim(d);
        if (!bo_alloc(d, static_cast<uint32_t>(bytes), bo)) return false;
    }
    if (!g_pipe.sys.push(bo)) return bo_free(d, bo), false;
    self->sys_used += bo.bytes;
    off = bo.gpu - kVaBase, cpu = bo.cpu;
    return true;
}

void give(FbDev* self, uint64_t off) {
    Bo* bo = sys_at(off);
    if (!bo) return;
    self->sys_used -= bo->bytes;
    bo_free(*g_pipe.dev, *bo);
    *bo = g_pipe.sys.back();
    g_pipe.sys.resize(g_pipe.sys.size() - 1);
}

uint8_t* sys_cpu(const FbDev* self, uint64_t off, uint64_t bytes) {
    if (off + bytes <= self->vram_bytes) return reinterpret_cast<uint8_t*>(const_cast<uint32_t*>(self->pixels)) + off;
    for (uint32_t i = 0; i < g_pipe.sys.size(); ++i) {
        const Bo& b = g_pipe.sys[i];
        const uint64_t at = b.gpu - kVaBase;
        if (off >= at && off - at <= b.bytes && bytes <= b.bytes - (off - at)) return b.cpu + (off - at);
    }
    return nullptr;
}

uint64_t fence(FbDev*) {
    flush(*g_pipe.dev);
    return last_seq(g_pipe.queue);
}

bool fence_passed(FbDev*, uint64_t token) {
    Device& d = *g_pipe.dev;
    progress(d, g_pipe.queue);
    reclaim(d);
    return passed(g_pipe.queue, token);
}

void wait_idle(FbDev*) {
    Device& d = *g_pipe.dev;
    flush(d);
    if (!wait(d, g_pipe.queue, last_seq(g_pipe.queue), kIdleUs) && !g_pipe.queue.lost) stop_all(d, g_pipe.queue);
    reclaim(d);
}

void hw_flush(FbDev*) { flush(*g_pipe.dev); }

bool work(FbDev*, uint32_t n, GpuWork& w) {
    if (n) return false;
    const Queue& q = g_pipe.queue;
    w.count = static_cast<uint32_t>(q.next_seq);
    w.last = static_cast<uint32_t>(last_seq(q));
    w.next = static_cast<uint32_t>(q.done_seq + 1);
    w.done = static_cast<uint32_t>(q.done_seq);
    return true;
}

uint64_t tex_size(FbDev*, const P::Texture& t) {
    Layout l;
    return tex_layout(g_pipe.dev->ver(), t, l) ? l.alloc_size : 0;
}

uint64_t tex_align(FbDev*, const P::Texture& t) {
    Layout l;
    return tex_layout(g_pipe.dev->ver(), t, l) ? l.align : 0;
}

// CPU access to a texture waits for the GPU work queued before
bool tex_access(FbDev* self, const P::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w,
                uint32_t h, void* rows, bool write) {
    Layout l;
    if (!tex_layout(g_pipe.dev->ver(), t, l) || t.mem.size < l.size) return false;
    uint8_t* cpu = sys_cpu(self, t.mem.vram, l.size);
    if (!cpu) return false;
    wait_idle(self);
    return tex_copy(l, cpu, level, layer, x, y, w, h, rows, write);
}

bool tex_write(FbDev* self, const P::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w,
               uint32_t h, const void* data) {
    return tex_access(self, t, level, layer, x, y, w, h, const_cast<void*>(data), true);
}

bool tex_read(FbDev* self, const P::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w,
              uint32_t h, void* data) {
    return tex_access(self, t, level, layer, x, y, w, h, data, false);
}

bool clear(FbDev*, P::State& st, const P::Clear& c) {
    Device& d = *g_pipe.dev;
    return batch_clear(d, g_pipe.queue, g_pipe.arena, g_pipe.batch, st, c);
}

} // namespace

void reclaim(Device& d) { g_pipe.arena.reclaim(d, g_pipe.queue); }

bool flush(Device& d) {
    if (!g_pipe.batch.open) return true;
    if (batch_flush(d, g_pipe.queue, g_pipe.arena, g_pipe.batch)) return true;
    usr::KlogLine(*d.ring).s("bcm-v3d: batch lost: out of memory");
    return false;
}

void attach_memory(FbDev& fb, Device& d) {
    g_pipe.dev = &d;
    g_pipe.queue.cl_ctx = &g_pipe.arena;
    g_pipe.queue.cl_cpu = [](void* a, uint32_t gpu, uint32_t* avail) { return static_cast<Arena*>(a)->cpu_of(gpu, avail); };
    fb.hw_sys_take = take, fb.hw_sys_give = give, fb.hw_sys_cpu = sys_cpu;
    fb.sys_reach = d.va_bytes - (kVaBase + d.display_bytes);
    fb.hw_fence = fence, fb.hw_fence_passed = fence_passed;
    fb.hw_wait_idle = wait_idle, fb.hw_flush = hw_flush, fb.hw_work = work;
    fb.pipe_clear = clear;
    fb.pipe_tex_size = tex_size, fb.pipe_tex_align = tex_align, fb.pipe_tex_write = tex_write, fb.pipe_tex_read = tex_read;
}

} // namespace fb::v3d
