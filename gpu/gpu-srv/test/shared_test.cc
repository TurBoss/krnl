// Host test: buffers whose pages a client shares with the GPU: contents, limits, and when the pages are free again
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "mock_kernel.h"
#include "core/shader/ir.h"
#include <atomic>

using abi::GpuCmdOp;

namespace {

int g_checks, g_failed;
void check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) ++g_failed, printf("FAIL %s\n", what);
}

constexpr size_t kVram = 16u << 20;
constexpr uint32_t kMiB = 1u << 20;
std::vector<uint32_t> g_vram(kVram / 4);
fb::FbDev g_card;
std::atomic<uint64_t> g_token, g_done;
std::atomic<bool> g_quick; // work finishes at once, else when the test says so
std::atomic<int> g_waits, g_maps, g_unmaps;
std::atomic<bool> g_refuse;

// What the GPU reaches behind the video memory
std::map<uint64_t, std::vector<uint64_t>> g_table;
std::atomic<uint64_t> g_next{kVram + 4096};

uint8_t* at(uint64_t off) {
    if (off < kVram) return reinterpret_cast<uint8_t*>(g_vram.data()) + off;
    const auto it = --g_table.upper_bound(off);
    const uint64_t in = off - it->first;
    return reinterpret_cast<uint8_t*>(it->second.at(in / 4096)) + in % 4096;
}

struct Client {
    uint32_t pid, shm;
    explicit Client(uint32_t p) : pid(p), shm(100 + p) { mock::g_kernel.shm[shm].resize(kMiB); }
    uint8_t* mem() { return mock::g_kernel.shm[shm].data(); }
    int32_t post(abi::OpCode op, uint32_t len) {
        mock::Request r;
        mock::g_kernel.post(r, pid, op, len ? shm : 0, len);
        return mock::g_kernel.wait(r);
    }
    int32_t call(const abi::DrmReq& r) { return memcpy(mem(), &r, sizeof(r)), post(abi::OpCode::kWrite, sizeof(r)); }
    abi::DrmResp ask(const abi::DrmReq& r) {
        abi::DrmResp a{};
        (void)call(r), post(abi::OpCode::kRead, sizeof(a));
        return memcpy(&a, mem(), sizeof(a)), a;
    }
    abi::DrmResp make(uint32_t bytes, uint32_t flags = abi::kGemFlagBuffer | abi::kGemFlagShm) {
        abi::DrmReq r{};
        r.op = static_cast<uint32_t>(abi::DrmOp::kGemCreate), r.flags = flags, r.width = bytes;
        return ask(r);
    }
    abi::DrmResp resources() {
        abi::DrmReq r{};
        r.op = static_cast<uint32_t>(abi::DrmOp::kGetResources);
        return ask(r);
    }
    uint32_t caps() { return resources().caps; }
    void close(uint32_t h) {
        abi::DrmReq r{};
        r.op = static_cast<uint32_t>(abi::DrmOp::kGemClose), r.handle = h;
        check(call(r) >= 0, "gem close");
    }
    int32_t submit(std::vector<uint32_t> cmd, GpuCmdOp op, uint32_t from = 0) {
        cmd.insert(cmd.begin(), static_cast<uint32_t>(op) | static_cast<uint32_t>(cmd.size() + 1) << 16);
        abi::DrmReq r{};
        r.op = static_cast<uint32_t>(abi::DrmOp::kCsSubmit), r.cs_bytes = static_cast<uint32_t>(cmd.size() * 4);
        r.cs_shm_id = from ? from : shm, r.cs_shm_off = from ? 0 : 4096;
        memcpy(mock::g_kernel.shm[r.cs_shm_id].data() + r.cs_shm_off, cmd.data(), cmd.size() * 4);
        return call(r);
    }
    int32_t read(uint32_t h, uint32_t off, uint32_t n, uint32_t to) {
        abi::DrmReq r{};
        r.op = static_cast<uint32_t>(abi::DrmOp::kBufRead), r.handle = h, r.x = off, r.width = n;
        r.cs_shm_id = to, r.cs_shm_off = 4096;
        return call(r);
    }
    void leave() { post(abi::OpCode::kClose, 0); }
};

bool exists(uint32_t shm) {
    std::lock_guard<std::mutex> l(mock::g_kernel.m);
    return mock::g_kernel.shm.count(shm) != 0;
}
bool gone_soon(uint32_t shm) { // the server looks at it 50 ms after the last request
    for (int i = 0; i < 400 && exists(shm); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return !exists(shm);
}
void finish_all() { g_done = g_token.load(); }

void contents(bool gpu) {
    Client c(10);
    g_quick = true;
    check(c.caps() & abi::kDrmCapShmBuffer, "the capability");
    const int maps = g_maps;
    const abi::DrmResp a = c.make(5000), b = c.make(3 * kMiB), v = c.make(8192, abi::kGemFlagBuffer);
    check(!a.status && a.shm_id && a.size == 5000 && !b.status && b.shm_id && b.shm_id != a.shm_id, "two buffers");
    check(!v.status && !v.shm_id, "one that is not shared");
    check(g_maps - maps == (gpu ? 2 : 0), "the GPU has their pages");
    auto &pa = mock::g_kernel.shm[a.shm_id], &pb = mock::g_kernel.shm[b.shm_id];
    check(pa.size() == 8192 && pb.size() == 3 * kMiB && mock::g_kernel.granted[a.shm_id] == c.pid, "whole pages for this client alone");
    bool zero = true;
    for (uint8_t x : pa) zero &= !x;
    check(zero, "filled with 0");

    for (size_t i = 0; i < pb.size(); ++i) pb[i] = static_cast<uint8_t>(i * 7 + (i >> 12));
    check(c.submit({a.handle, 100, b.handle, 2 * kMiB + 8, 4096}, GpuCmdOp::kPipeCopyBuffer) >= 0 &&
          !memcmp(&pa[100], &pb[2 * kMiB + 8], 4096), "a copy between them without any transfer");
    check(c.submit({v.handle, 0, a.handle, 0, 5000}, GpuCmdOp::kPipeCopyBuffer) >= 0 && c.read(v.handle, 0, 5000, c.shm) >= 0 &&
          !memcmp(c.mem() + 4096, pa.data(), 5000), "a copy into an ordinary one");
    check(c.submit({b.handle, 4092, 8, 0x11223344, 0x55667788}, GpuCmdOp::kBufWrite) >= 0 && pb[4092] == 0x44 && pb[4099] == 0x55, "kBufWrite");
    check(c.read(b.handle, 4090, 70000, c.shm) >= 0 && !memcmp(c.mem() + 4096, &pb[4090], 70000), "kBufRead");
    check(c.submit({a.handle, 4000, b.handle, 0, 1001}, GpuCmdOp::kPipeCopyBuffer) < 0, "a copy past the end is refused");

    check(c.submit({b.handle, 0, a.handle, 0, 16}, GpuCmdOp::kPipeCopyBuffer, b.shm_id) < 0, "commands from a shared buffer are refused");
    check(c.read(a.handle, 0, 64, b.shm_id) < 0, "results into one, too");
    check(exists(b.shm_id) && c.read(b.handle, 4090, 70000, c.shm) >= 0, "and it stays as it is");
    g_quick = false;
    c.leave(), finish_all();
    check(gone_soon(a.shm_id) && gone_soon(b.shm_id) && !g_card.sys_used, "the client leaves: all pages are free");
}

void life() {
    Client c(11);
    const abi::DrmResp a = c.make(kMiB);
    const int unmaps = g_unmaps, waits = g_waits;
    c.close(a.handle);
    check(exists(a.shm_id) && g_unmaps == unmaps && g_waits == waits && g_card.sys_used == kMiB, "closed in use: the pages stay and count");
    finish_all();
    check(gone_soon(a.shm_id) && g_unmaps == unmaps + 1 && !g_card.sys_used, "free once the fence passed");

    g_refuse = true;
    const size_t objects = mock::g_kernel.granted.size();
    check(c.make(kMiB).status == abi::kErrNoMem && mock::g_kernel.granted.size() == objects && !g_card.sys_used, "the GPU cannot map it: nothing is left");
    g_refuse = false;
    c.leave();
}

void limits() {
    Client a(12), b(13), d(14);
    (void)a.caps();
    g_card.sys_limit = 8 * kMiB;
    check(a.resources().vram_off == 4, "the client can ask for its limit");
    const abi::DrmResp x = a.make(3 * kMiB), y = a.make(kMiB);
    check(!x.status && !y.status && a.make(1).status == abi::kErrNoMem, "half of the limit for one client");
    check(!b.make(3 * kMiB).status && !d.make(kMiB).status, "other clients have their own");
    check(d.make(kMiB).status == abi::kErrNoMem, "all clients together");
    const int waits = g_waits;
    a.close(x.handle);
    check(!a.make(2 * kMiB).status && g_waits == waits + 1, "room that only waits for its fence");
    g_card.sys_used += 2 * kMiB;
    check(d.make(kMiB).status == abi::kErrNoMem, "what the driver holds counts");
    g_card.sys_used -= 2 * kMiB;
    check(a.make(0).status == abi::kErrInval, "no size");
    a.leave(), b.leave(), d.leave(), finish_all();
    check(gone_soon(y.shm_id) && !g_card.sys_used, "all free");
    g_card.sys_limit = 64 * kMiB;
}

void reset() {
    Client c(15);
    const abi::DrmResp a = c.make(kMiB), b = c.make(kMiB);
    g_card.gpu_reset(&g_card, {false, true, 1, 0, 0}), g_card.gpu_reset(&g_card, {true, true, 0, 0, 0});
    c.close(a.handle), finish_all();
    (void)c.make(64, abi::kGemFlagBuffer); // looks at the fences
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    check(exists(a.shm_id) && g_card.sys_used == 2 * kMiB, "an engine may still run: the pages stay and count");
    g_card.gpu_reset(&g_card, {true, true, 1, 0, 0});
    (void)c.make(64, abi::kGemFlagBuffer);
    check(gone_soon(a.shm_id) && exists(b.shm_id) && g_card.sys_used == kMiB, "a reset that works frees them");
    c.leave(), finish_all();
    check(gone_soon(b.shm_id), "the other one");
}

void loss_during_write() {
    Client c(22);
    const auto a = c.make(4096);
    const auto wait = g_card.hw_wait_idle;
    const auto write = g_card.pipe_write;
    auto upload = [&] { return c.submit({a.handle, 0, 4, 42}, GpuCmdOp::kBufWrite); };
    g_card.pipe_write = [](fb::FbDev*, uint64_t, const void*, uint32_t) { return false; };
    check(upload() == abi::kErrInval, "ordinary write failure preserves the error");
    const auto flush = g_card.pipe_raster_flush;
    g_card.pipe_raster_flush = [](fb::FbDev*, bool) { return false; };
    check(upload() == abi::kErrInval, "ordinary flush failure preserves the error");
    g_card.pipe_raster_flush = [](fb::FbDev* d, bool) { d->hw_lost = true; return false; };
    check(upload() == abi::kErrReset && !mock::g_kernel.shm[a.shm_id][0], "failed final flush preserves device loss");
    g_card.pipe_raster_flush = flush;
    g_card.hw_lost = false;
    g_card.pipe_write = nullptr;
    g_card.hw_wait_idle = [](fb::FbDev* d) { d->hw_lost = true; };
    check(upload() == abi::kErrReset && !mock::g_kernel.shm[a.shm_id][0], "lost wait stops shared write");
    g_card.hw_wait_idle = wait;
    g_card.pipe_write = write;
    g_card.hw_lost = false;
    c.leave(), finish_all();
    check(gone_soon(a.shm_id), "write buffer released after recovery");
}

void loss_during_read() {
    Client c(19);
    const auto a = c.make(4096);
    mock::g_kernel.shm[a.shm_id][0] = 99;
    const auto wait = g_card.hw_wait_idle;
    g_card.hw_wait_idle = [](fb::FbDev* d) { d->hw_lost = true; };
    abi::DrmReq r{};
    r.op = static_cast<uint32_t>(abi::DrmOp::kBufRead), r.handle = a.handle, r.width = 4;
    r.cs_shm_id = c.shm, r.cs_shm_off = 4096;
    const auto result = c.ask(r);
    check(result.status == abi::kErrReset && !result.size && !c.mem()[4096], "lost wait stops shared readback");
    g_card.hw_wait_idle = wait;
    g_card.hw_lost = false;
    c.leave(), finish_all();
    check(gone_soon(a.shm_id), "read buffer released after recovery");
}

void indirect_query(bool software) {
    Client c(software ? 21 : 20);
    if (software) {
        g_card.pipe_dispatch_supported = [](fb::FbDev*, const gpu::pipe::State&, const gpu::pipe::Dispatch&) { return false; };
        g_card.hw_sys_cpu = [](const fb::FbDev*, uint64_t off, uint64_t size) -> uint8_t* {
            auto it = g_table.upper_bound(off);
            if (it == g_table.begin()) return nullptr;
            --it;
            const uint64_t bytes = it->second.size() * 4096, start = off - it->first;
            return start < bytes && size <= bytes - start ? at(off) : nullptr;
        };
    }
    const auto a = c.make(4096);
    auto* args = mock::g_kernel.shm[a.shm_id].data() + 16;
    abi::wr_le32(args, 2), abi::wr_le32(args + 4, 3), abi::wr_le32(args + 8, 5);
    gpu::shader::Module m;
    m.stage = gpu::shader::Stage::kCompute, m.local_size[0] = 4;
    m.emit(gpu::shader::Op::kNop);
    gpu::Vec<uint8_t> wire;
    check(gpu::shader::serialize(m, wire), "compute shader wire");
    std::vector<uint32_t> cmd(2 + (wire.size() + 3) / 4);
    cmd[0] = 1, cmd[1] = static_cast<uint32_t>(wire.size());
    memcpy(&cmd[2], wire.data(), wire.size());
    check(c.submit(cmd, GpuCmdOp::kPipeShaderCreate) >= 0 && c.submit({1}, GpuCmdOp::kPipeBindCompute) >= 0, "bind compute");
    check(c.submit({7, static_cast<uint32_t>(abi::PipeQueryType::kCsInvocations), 0}, GpuCmdOp::kPipeQueryBegin) >= 0, "begin counter");
    const int waits = g_waits;
    check(c.submit({a.handle, 16}, GpuCmdOp::kPipeDispatchIndirect) >= 0 && g_waits > waits, "wait for indirect arguments");
    // Skipped indirect work must not change the preceding valid count.
    abi::wr_le32(args, 2);
    abi::wr_le32(args + 4, gpu::pipe::kMaxGroups + 1);
    check(c.submit({a.handle, 16}, GpuCmdOp::kPipeDispatchIndirect) >= 0, "oversized indirect dispatch skipped");
    check(c.submit({7}, GpuCmdOp::kPipeQueryEnd) >= 0, "end counter");
    abi::DrmReq r{};
    r.op = static_cast<uint32_t>(abi::DrmOp::kPipeQuery), r.handle = 7, r.flags = abi::kPipeQueryWait;
    r.cs_shm_id = c.shm, r.cs_shm_off = 8192;
    check(c.call(r) >= 0 && abi::rd_le32(c.mem() + 8196) == abi::kPipeQueryReady && abi::rd_le64(c.mem() + 8200) == 120,
          software ? "software shared indirect invocation count" : "shared indirect invocation count before dispatch");
    if (software) {
        const auto wait = g_card.hw_wait_idle;
        g_card.hw_wait_idle = [](fb::FbDev* d) { d->hw_lost = true; };
        check(c.submit({a.handle, 16}, GpuCmdOp::kPipeDispatchIndirect) == abi::kErrReset, "lost wait stops software dispatch");
        g_card.hw_wait_idle = wait;
        g_card.hw_lost = false;
        g_card.pipe_dispatch_supported = nullptr;
        g_card.hw_sys_cpu = nullptr;
    }
    c.leave(), finish_all();
    check(gone_soon(a.shm_id), "argument buffer released");
}

// A compute texture view runs on the GPU only with FbDev::pipe_tex_views, as draws do
std::atomic<int> g_hw_dispatches;
void dispatch_views() {
    Client c(22);
    const auto hook = g_card.pipe_dispatch;
    g_card.pipe_dispatch = [](fb::FbDev*, gpu::pipe::State& st, const gpu::pipe::Dispatch&) {
        const gpu::pipe::Texture& t = st.tex[gpu::pipe::kStageCs][0].tex;
        check(t.target == abi::PipeTexTarget::k2D && t.first_layer == 1 && t.layers == 1, "the view reaches the driver");
        return ++g_hw_dispatches, true;
    };
    abi::DrmReq q{};
    q.op = static_cast<uint32_t>(abi::DrmOp::kGemCreate), q.flags = abi::kGemFlagTexture;
    q.fmt = static_cast<uint32_t>(abi::PipeFmt::kR8G8B8A8Unorm), q.target = static_cast<uint32_t>(abi::PipeTexTarget::k2DArray);
    q.width = q.height = 4, q.depth = 2;
    const abi::DrmResp tex = c.ask(q);
    check(!tex.status && tex.handle, "array texture");
    gpu::shader::Module m;
    m.stage = gpu::shader::Stage::kCompute, m.local_size[0] = 1;
    m.sampler(0, gpu::shader::TexTarget::k2D);
    m.emit(gpu::shader::Op::kNop);
    gpu::Vec<uint8_t> wire;
    check(gpu::shader::serialize(m, wire), "compute shader wire");
    std::vector<uint32_t> cmd(2 + (wire.size() + 3) / 4);
    cmd[0] = 2, cmd[1] = static_cast<uint32_t>(wire.size());
    memcpy(&cmd[2], wire.data(), wire.size());
    check(c.submit(cmd, GpuCmdOp::kPipeShaderCreate) >= 0 && c.submit({2}, GpuCmdOp::kPipeBindCompute) >= 0, "bind compute");
    const std::vector<uint32_t> view = {2, 0, tex.handle, static_cast<uint32_t>(abi::PipeTexTarget::k2D), 0x03020100, 0, 0, 1, 1};
    check(c.submit(view, GpuCmdOp::kPipeSetTexture) >= 0, "texture view");
    const int hw = g_hw_dispatches;
    (void)c.submit({1, 1, 1}, GpuCmdOp::kPipeDispatch);
    check(g_hw_dispatches == hw, "a view without pipe_tex_views stays off the GPU");
    g_card.pipe_tex_views = true;
    check(c.submit({1, 1, 1}, GpuCmdOp::kPipeDispatch) >= 0 && g_hw_dispatches == hw + 1, "a view with pipe_tex_views on the GPU");
    g_card.pipe_tex_views = false, g_card.pipe_dispatch = hook;
    c.leave(), finish_all();
}

// A view of another target carries the target the texture was created with: a cube sampled as a 2D array; a texture
// bound as created has the same storage target as target
abi::PipeTexTarget g_seen_target, g_seen_storage;
void view_targets() {
    Client c(23);
    const auto hook = g_card.pipe_dispatch;
    g_card.pipe_tex_views = true;
    g_card.pipe_dispatch = [](fb::FbDev*, gpu::pipe::State& st, const gpu::pipe::Dispatch&) {
        const gpu::pipe::Texture& t = st.tex[gpu::pipe::kStageCs][0].tex;
        g_seen_target = t.target, g_seen_storage = gpu::pipe::stored_target(t);
        return true;
    };
    abi::DrmReq q{};
    q.op = static_cast<uint32_t>(abi::DrmOp::kGemCreate), q.flags = abi::kGemFlagTexture;
    q.fmt = static_cast<uint32_t>(abi::PipeFmt::kR8G8B8A8Unorm), q.target = static_cast<uint32_t>(abi::PipeTexTarget::kCube);
    q.width = q.height = 32, q.depth = 6;
    const abi::DrmResp tex = c.ask(q);
    check(!tex.status && tex.handle, "cube texture");
    using T = abi::PipeTexTarget;
    for (const T vt : {T::k2DArray, T::kCube}) {
        gpu::shader::Module m;
        m.stage = gpu::shader::Stage::kCompute, m.local_size[0] = 1;
        m.sampler(0, vt == T::kCube ? gpu::shader::TexTarget::kCube : gpu::shader::TexTarget::k2DArray);
        m.emit(gpu::shader::Op::kNop);
        gpu::Vec<uint8_t> wire;
        check(gpu::shader::serialize(m, wire), "compute shader wire");
        std::vector<uint32_t> cmd(2 + (wire.size() + 3) / 4);
        cmd[0] = 3, cmd[1] = static_cast<uint32_t>(wire.size());
        memcpy(&cmd[2], wire.data(), wire.size());
        check(c.submit(cmd, GpuCmdOp::kPipeShaderCreate) >= 0 && c.submit({3}, GpuCmdOp::kPipeBindCompute) >= 0, "bind compute");
        const std::vector<uint32_t> view = {2, 0, tex.handle, static_cast<uint32_t>(vt), 0x03020100, 0, 0, 0, 6};
        g_seen_target = g_seen_storage = T::kBuffer;
        check(c.submit(view, GpuCmdOp::kPipeSetTexture) >= 0 && c.submit({1, 1, 1}, GpuCmdOp::kPipeDispatch) >= 0, "dispatch with a view");
        check(g_seen_target == vt && g_seen_storage == T::kCube, vt == T::kCube ? "a cube bound as created: its target" : "a cube viewed as a 2D array: stored as a cube");
        (void)c.submit({3}, GpuCmdOp::kPipeShaderDestroy);
    }
    g_card.pipe_tex_views = false, g_card.pipe_dispatch = hook;
    c.leave(), finish_all();
}

void loss_during_copy() {
    Client c(17);
    const auto a = c.make(4096), b = c.make(4096);
    const auto copy = g_card.pipe_copy;
    g_card.pipe_copy = nullptr;
    g_card.pipe_copy_rows = [](fb::FbDev* d, uint64_t, uint64_t, uint64_t, uint64_t, uint32_t, uint32_t) {
        d->hw_lost = true;
        return false;
    };
    mock::g_kernel.shm[a.shm_id][0] = 99;
    check(c.submit({b.handle, 0, a.handle, 0, 4096}, GpuCmdOp::kPipeCopyBuffer) == abi::kErrReset &&
          !mock::g_kernel.shm[b.shm_id][0], "a failed GPU copy cannot fall through to the CPU after loss");
    g_card.pipe_copy_rows = nullptr;
    g_card.pipe_copy = copy;
    g_card.hw_lost = false;
    c.leave(), finish_all();
    check(gone_soon(a.shm_id) && gone_soon(b.shm_id), "copy buffers released after recovery");
}

void loss_during_map() {
    Client c(18);
    const auto map = g_card.hw_sys_map;
    g_card.hw_sys_map = [](fb::FbDev* d, const uint64_t*, uint32_t, uint32_t, uint8_t*, uint64_t&) {
        d->hw_lost = true;
        return false;
    };
    const auto id = mock::g_kernel.next_shm;
    check(c.make(kMiB).status == abi::kErrReset && exists(id) && g_card.sys_used == kMiB,
          "failed mapping stays pinned and counted until recovery");
    check(!(c.caps() & abi::kDrmCapShmBuffer), "no shared capability during loss");
    for (int i = 0; i < 3; ++i)
        check(c.make(kMiB).status == abi::kErrReset && mock::g_kernel.next_shm == id + 1 && g_card.sys_used == kMiB,
              "no new allocations while lost");
    g_card.hw_sys_map = map;
    g_card.hw_lost = false;
    (void)c.caps();
    check(gone_soon(id) && !g_card.sys_used, "recovery releases failed mapping");
    c.leave();
}

void without_hooks() {
    const auto map = g_card.hw_sys_map;
    g_card.hw_sys_map = nullptr;
    Client c(16);
    const abi::DrmResp a = c.make(kMiB);
    check(!(c.caps() & abi::kDrmCapShmBuffer) && !a.status && a.handle && !a.shm_id, "a driver without the hooks: an ordinary buffer");
    c.leave(), finish_all();
    g_card.hw_sys_map = map;
}

} // namespace

fb::FbDev* fb::probe_fb(abi::IoRing&) {
    fb::FbDev& d = g_card;
    d.name = "mock", d.pixels = g_vram.data(), d.hw_present = true;
    d.sys_reach = 16 * kMiB, d.width = 320, d.height = 200, d.pitch = 1280, d.bpp = 32, d.fb_bytes = 1280 * 200, d.vram_bytes = kVram;
    d.hw_wait_idle = [](fb::FbDev*) { ++g_waits, finish_all(); };
    d.hw_rest = [](fb::FbDev*) { return g_done >= g_token; };
    d.hw_fence = [](fb::FbDev*) -> uint64_t { return ++g_token; };
    d.hw_fence_passed = [](fb::FbDev*, uint64_t token) { return g_quick || token <= g_done; };
    d.pipe_draw = [](fb::FbDev*, gpu::pipe::State&, const gpu::pipe::Draw&) { return false; };
    d.pipe_caps = [](fb::FbDev*, abi::PipeCaps& caps) {
        caps.features |= abi::kPipeFeatCompute;
        caps.features2 |= abi::kPipeFeat2PipelineStats;
        caps.max_cs_threads = caps.max_cs_size_x = caps.max_cs_size_y = caps.max_cs_size_z = 64;
    };
    d.pipe_shader_create = [](fb::FbDev* dev, const gpu::shader::Module&) { return reinterpret_cast<gpu::pipe::Shader*>(dev); };
    d.pipe_shader_destroy = [](fb::FbDev*, gpu::pipe::Shader*) {};
    d.pipe_dispatch = [](fb::FbDev*, gpu::pipe::State&, const gpu::pipe::Dispatch& dp) {
        if (dp.indirect.size != 12 || dp.indirect.vram < kVram) return false;
        if (abi::rd_le32(at(dp.indirect.vram + 4)) > gpu::pipe::kMaxGroups) return true;
        abi::wr_le32(at(dp.indirect.vram), 0);
        return true;
    };
    d.pipe_copy = [](fb::FbDev*, uint64_t to, uint64_t from, uint64_t n) {
        for (uint64_t i = 0; i < n; ++i) *at(to + i) = *at(from + i);
        return true;
    };
    d.hw_sys_map = [](fb::FbDev*, const uint64_t* bus, uint32_t count, uint32_t page, uint8_t* cpu, uint64_t& off) {
        check(page == 4096 && reinterpret_cast<uintptr_t>(cpu) == bus[0], "arguments of hw_sys_map");
        if (g_refuse) return false;
        off = g_next, g_next += (uint64_t{count} + 1) * page;
        return g_table[off].assign(bus, bus + count), ++g_maps, true;
    };
    d.hw_sys_unmap = [](fb::FbDev*, uint64_t off) { g_unmaps += static_cast<int>(g_table.erase(off)); };
    return &d;
}

int main() {
    std::thread(server_main, 0).detach();
    {
        Client c(9);
        (void)c.caps(), c.leave();
        check(g_card.sys_limit == 16 * kMiB, "the limit follows what the GPU reaches"), g_card.sys_limit = 64 * kMiB;
    }
    contents(true);
    life();
    limits();
    indirect_query(false);
    indirect_query(true);
    dispatch_views();
    view_targets();
    reset();
    loss_during_write();
    loss_during_read();
    loss_during_copy();
    loss_during_map();
    without_hooks();
    g_card.pipe_draw = nullptr, g_card.hw_sys_map = nullptr; // the pipe in software
    contents(false);
    check(g_maps == g_unmaps && g_table.empty(), "no entry is left");
    printf("shared_test: %d checks, %d failed\n", g_checks, g_failed);
    fflush(stdout);
    _Exit(g_failed != 0);
}
