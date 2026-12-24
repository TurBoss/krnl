// virtio-gpu without VirGL: a frame buffer in guest memory, whose changed rows go to the host at the display rate
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "virgl_drv_internal.h"

namespace fb::virgl_drv {
namespace {

constexpr uint32_t kResource = 1;
constexpr uint32_t kChunk = abi::kDmaAllocMaxPages * 4096u; // of the memory: one DMA allocation
constexpr uint32_t kPollUs = 16667, kIdlePolls = 30, kIdleEvery = 6; // looks less often once nothing has changed for a while

struct Scanout2d {
    uint8_t* mem = nullptr;
    size_t bytes = 0;
    gpu::Vec<VgpuMemEntry> chunks{};
    gpu::Vec<uint64_t> rows{}; // a hash of each as the host has it
    bool made = false;
    uint32_t quiet = 0; // polls without a change
} g_2d;

bool command(VirtioGpuDev* d, const void* req, uint32_t bytes) {
    VgpuCtrlHdr resp{};
    return vgpu_send_cmd(d, req, bytes, &resp, sizeof(resp)) && abi::le32_to_cpu(resp.type) == kVgpuRespOkNoData;
}

bool set_mode(FbDev* self, uint32_t w, uint32_t h, uint32_t depth) {
    auto* d = reinterpret_cast<VirtioGpuDev*>(self);
    if (depth != 32u || !w || !h || uint64_t{w} * 4u * h > g_2d.bytes) return false;
    if (g_2d.made) {
        VgpuResourceUnref unref{};
        unref.hdr.type = abi::cpu_to_le32(kVgpuCmdResourceUnref), unref.resource_id = abi::cpu_to_le32(kResource);
        (void)command(d, &unref, sizeof(unref));
        g_2d.made = false;
    }
    VgpuResourceCreate2d create{};
    create.hdr.type = abi::cpu_to_le32(kVgpuCmdResourceCreate2d), create.resource_id = abi::cpu_to_le32(kResource);
    create.format = abi::cpu_to_le32(kVgpuFmtB8G8R8X8Unorm2d), create.width = abi::cpu_to_le32(w), create.height = abi::cpu_to_le32(h);
    if (!command(d, &create, sizeof(create))) return false;
    g_2d.made = true;

    // The request, then all pieces of the memory
    gpu::Vec<uint8_t> attach;
    const size_t head = offsetof(VgpuResourceAttachBacking, entry), entries = g_2d.chunks.size() * sizeof(VgpuMemEntry);
    if (!attach.resize(head + entries)) return false;
    VgpuResourceAttachBacking a{};
    a.hdr.type = abi::cpu_to_le32(kVgpuCmdResourceAttachBack), a.resource_id = abi::cpu_to_le32(kResource);
    a.nr_entries = abi::cpu_to_le32(static_cast<uint32_t>(g_2d.chunks.size()));
    __builtin_memcpy(attach.data(), &a, head);
    __builtin_memcpy(attach.data() + head, g_2d.chunks.data(), entries);
    if (!command(d, attach.data(), static_cast<uint32_t>(attach.size()))) return false;

    VgpuSetScanout scanout{};
    scanout.hdr.type = abi::cpu_to_le32(kVgpuCmdSetScanout), scanout.resource_id = abi::cpu_to_le32(kResource);
    scanout.r.width = abi::cpu_to_le32(w), scanout.r.height = abi::cpu_to_le32(h);
    if (!command(d, &scanout, sizeof(scanout))) return false;

    self->width = w, self->height = h, self->pitch = w * 4u, self->fb_bytes = size_t{w} * 4u * h;
    g_2d.rows.clear(), g_2d.quiet = 0;
    if (!g_2d.rows.resize(h)) return false;
    for (uint64_t& r : g_2d.rows) r = ~uint64_t{0};
    return self->set_depth(depth);
}

uint64_t hash_row(const uint8_t* p, uint32_t pixels) {
    uint64_t h = pixels;
    for (uint32_t i = 0; i + 1u < pixels; i += 2u) {
        uint64_t v;
        __builtin_memcpy(&v, p + size_t{i} * 4u, sizeof(v));
        h = (h ^ v) * 0x9E3779B97F4A7C15ull;
        h ^= h >> 29;
    }
    return h;
}

// Rows that differ from what the host has, in spans
void poll(FbDev* self, uint64_t /*now_us*/) {
    auto* d = reinterpret_cast<VirtioGpuDev*>(self);
    if (!g_2d.made || d->silent) return;
    if (g_2d.quiet >= kIdlePolls && ++g_2d.quiet % kIdleEvery) return;
    bool any = false;
    for (uint32_t y = 0; y < self->height; ++y) {
        const auto changed = [&](uint32_t row) {
            const uint64_t h = hash_row(g_2d.mem + size_t{row} * self->pitch, self->width);
            if (h == g_2d.rows[row]) return false;
            g_2d.rows[row] = h;
            return true;
        };
        if (!changed(y)) continue;
        uint32_t end = y + 1u;
        while (end < self->height && changed(end)) ++end;
        VgpuTransferToHost2d transfer{};
        transfer.hdr.type = abi::cpu_to_le32(kVgpuCmdTransferToHost2d), transfer.resource_id = abi::cpu_to_le32(kResource);
        transfer.r.y = abi::cpu_to_le32(y), transfer.r.width = abi::cpu_to_le32(self->width), transfer.r.height = abi::cpu_to_le32(end - y);
        transfer.offset = abi::cpu_to_le64(uint64_t{y} * self->pitch);
        VgpuResourceFlush flush{};
        flush.hdr.type = abi::cpu_to_le32(kVgpuCmdResourceFlush), flush.resource_id = abi::cpu_to_le32(kResource), flush.r = transfer.r;
        if (!command(d, &transfer, sizeof(transfer)) || !command(d, &flush, sizeof(flush))) return;
        any = true;
        y = end;
    }
    g_2d.quiet = any ? 0u : g_2d.quiet + 1u;
}

// Memory of whole chunks at one range of addresses, which a lazy mapping finds
bool allocate(abi::IoRing& ring, size_t bytes) {
    bytes = (bytes + kChunk - 1u) / kChunk * kChunk;
    uint64_t va = 0;
    abi::Sqe map = usr::make_sqe(abi::OpCode::kMap, 0, 0, static_cast<uint32_t>(bytes), abi::kProtRead | abi::kProtWrite | abi::kMapLazy, 133);
    map.aux[0] = reinterpret_cast<uintptr_t>(&va);
    if (bytes > 0xFFFFFFFFu || usr::ring_call(ring, map) != 0 || !va) return false;
    if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kUnmap, 0, static_cast<uintptr_t>(va), static_cast<uint32_t>(bytes), 0, 134)) != 0) return false;
    for (size_t at = 0; at < bytes; at += kChunk) {
        uint64_t pa = 0;
        abi::Sqe dma = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, static_cast<uintptr_t>(va + at), kChunk, 0, 135);
        dma.aux[0] = reinterpret_cast<uintptr_t>(&pa);
        if (usr::ring_call(ring, dma) != 0 || !pa || !g_2d.chunks.push({abi::cpu_to_le64(pa), abi::cpu_to_le32(kChunk), 0})) return false;
    }
    g_2d.mem = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(va)), g_2d.bytes = bytes;
    return true;
}

} // namespace

bool vgpu_init_2d(VirtioGpuDev* d, abi::IoRing& ring, uint32_t w, uint32_t h) {
    g_2d = Scanout2d{};
    if (!allocate(ring, size_t{w} * 4u * h)) return false;
    FbDev& b = d->base;
    b.name = "virtio-gpu";
    b.hw_present = true;
    b.pixels = reinterpret_cast<volatile uint32_t*>(g_2d.mem);
    b.vram_bytes = g_2d.bytes;
    b.hw_set_mode = set_mode;
    b.hw_poll_display = poll, b.display_poll_us = kPollUs;
    return set_mode(&b, w, h, 32);
}

} // namespace fb::virgl_drv
