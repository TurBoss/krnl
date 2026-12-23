// Host transport for libvk: gpu-srv's BO table, pipe decoder and software pipeline in process
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include <chrono>
#include "vk/vk_int.h"
#include "gpu-srv/pipe_srv.h"
#include "core/pipe.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

namespace {

struct Bo {
    uint32_t handle;
    std::vector<uint8_t> mem;
    uint32_t width, height, pitch, bpp, flags;
    gpu::pipe::Texture tex;
    uint32_t owner; // the file (gpu-srv client) that made it, 1: the instance's
};
std::vector<Bo*> g_bos;
uint32_t g_next = 1, g_refs = 0;
fb::FbDev g_dev{};
gpusrv::PipeClient* g_pc = nullptr;
// Request windows by id - 1, idle ones in g_idle; g_mu serializes the server as gpu-srv does
std::vector<std::vector<uint8_t>*> g_windows;
std::vector<uint32_t> g_idle;
std::recursive_mutex g_mu;
uint32_t g_presents = 0;
abi::DrmResetStatus g_resets{sizeof(abi::DrmResetStatus), 0, 0, 0, 0, 0};
bool g_busy = false;
uint32_t g_polls = 0;
bool g_lose_queries = false;
int32_t g_refuse = 0; // status of the next submission, 1: no answer
uint32_t g_drop[static_cast<uint32_t>(abi::PipeFmt::kCount)]{}, g_drop_hw = 0; // kFmtCap* bits withheld, kPipeFeat* added
const bool g_shared = std::getenv("VK_HOST_SHARED"); // buffers with the pages of the client
// VK_HOST_ROW_ALIGN=n: texture rows padded as FbDev::pipe_tex_row_align
const uint32_t g_row_align = std::getenv("VK_HOST_ROW_ALIGN") ? static_cast<uint32_t>(std::atoi(std::getenv("VK_HOST_ROW_ALIGN"))) : 0;
uint32_t g_mapped = 0, g_reads = 0, g_writes = 0;    // pages the client has, kBufRead, kBufWrite
constexpr uint32_t kW = 640, kH = 480;

Bo* find_bo(uint32_t h) {
    for (Bo* b : g_bos)
        if (b->handle == h) return b;
    return nullptr;
}

bool exec_cs(gpusrv::PipeClient& pc, uint32_t file, const uint8_t* p, size_t n) {
    bool ok = true;
    for (size_t pos = 0; pos + 4 <= n;) {
        const uint32_t h = abi::rd_le32(p + pos), op = h & 0xffff, words = h >> 16;
        if (!words || pos + words * 4u > n) return false;
        g_writes += op == static_cast<uint32_t>(abi::GpuCmdOp::kBufWrite);
        if (gpusrv::is_pipe_op(static_cast<abi::GpuCmdOp>(op))) {
            const int32_t rc = gpusrv::pipe_exec(&g_dev, pc, {file}, p + pos, words);
            if (rc) {
                std::printf("vk_host: pipe op 0x%04x (%u words) failed: %d\n", op, words, rc);
                ok = false;
            }
        } else if (op == static_cast<uint32_t>(abi::GpuCmdOp::kPresent)) {
            ++g_presents;
        } else {
            std::printf("vk_host: unexpected command 0x%04x\n", op);
            ok = false;
        }
        pos += words * 4u;
    }
    return ok;
}

} // namespace

namespace usr {
void init_heap(abi::IoRing*) {}
} // namespace usr

namespace gpusrv {
bool bo_view(fb::FbDev*, uint32_t handle, FileId file, BoView& out, BoUse, bool) {
    Bo* b = find_bo(handle);
    if (!b || b->owner != file.fid) return false;
    out = {};
    out.cpu = b->mem.data(), out.size = b->mem.size(), out.width = b->width, out.height = b->height;
    out.pitch = b->pitch, out.bpp = b->bpp, out.flags = b->flags, out.tex = b->tex;
    return true;
}
bool host_write_2d(fb::FbDev*, const BoView&, uint32_t, uint32_t, uint32_t, uint32_t, const uint8_t*, uint32_t, int32_t&) {
    return false; // no 2D engine
}
uint64_t host_now_ns() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}
bool vram_alloc(fb::FbDev*, uint64_t, uint64_t&, uint64_t) { return false; } // no colour view copies on the host
void vram_free(uint64_t, uint64_t) {}
void raster_progress() {}
} // namespace gpusrv

namespace vki {

// An open of the device as gpu-srv keeps it: its pipe client and objects
struct DrmFile {
    gpusrv::PipeClient* pc;
    uint32_t id;
};
uint32_t g_next_file = 2;

DrmFile* drm_file_open() {
    std::lock_guard<std::recursive_mutex> g(g_mu);
    return new DrmFile{gpusrv::pipe_client_create(), g_next_file++};
}

void drm_file_close(DrmFile* f) {
    if (!f) return;
    std::lock_guard<std::recursive_mutex> g(g_mu);
    for (size_t i = g_bos.size(); i-- > 0;)
        if (g_bos[i]->owner == f->id) delete g_bos[i], g_bos.erase(g_bos.begin() + static_cast<long>(i));
    gpusrv::pipe_client_destroy(&g_dev, f->pc);
    delete f;
}

uint8_t* buf_map(uint32_t shm_id, size_t bytes) { // the handle serves as the id
    std::lock_guard<std::recursive_mutex> g(g_mu);
    Bo* b = find_bo(shm_id);
    return b && b->mem.size() >= bytes ? ++g_mapped, b->mem.data() : nullptr;
}
void buf_unmap(uint32_t) {
    std::lock_guard<std::recursive_mutex> g(g_mu);
    --g_mapped;
}

void* window_get(uint8_t*& data, uint32_t& id, size_t& bytes) {
    std::lock_guard<std::recursive_mutex> g(g_mu);
    if (g_idle.empty()) {
        g_windows.push_back(new std::vector<uint8_t>(kWindowBytes, 0));
        g_idle.push_back(static_cast<uint32_t>(g_windows.size()));
    }
    id = g_idle.back();
    g_idle.pop_back();
    data = g_windows[id - 1]->data(), bytes = kWindowBytes;
    return g_windows[id - 1];
}
void window_put(void* slot) {
    std::lock_guard<std::recursive_mutex> g(g_mu);
    for (size_t i = 0; slot && i < g_windows.size(); ++i)
        if (g_windows[i] == slot) g_idle.push_back(static_cast<uint32_t>(i + 1));
}
void lock_wait(volatile uint32_t* w, uint32_t v) {
    if (__atomic_load_n(w, __ATOMIC_RELAXED) == v) std::this_thread::yield();
}
void lock_wake(volatile uint32_t*) {}

bool drm_open(Conn& c) {
    std::lock_guard<std::recursive_mutex> g(g_mu);
    if (g_refs++ == 0) {
        g_dev.width = kW, g_dev.height = kH, g_dev.bpp = 32, g_dev.pitch = kW * 4;
        g_pc = gpusrv::pipe_client_create();
    }
    c.width = kW, c.height = kH, c.caps = abi::kDrmCapPipe | (g_shared ? abi::kDrmCapShmBuffer : 0u), c.vram_bytes = 1u << 30;
    std::strcpy(c.driver, "host-sw");
    gpusrv::pipe_caps(&g_dev, c.pipe);
    for (uint32_t i = 0; i < static_cast<uint32_t>(abi::PipeFmt::kCount); ++i)
        gpusrv::pipe_fmt_caps(&g_dev, static_cast<abi::PipeFmt>(i), c.fmt_caps[i]);
    c.has_fmt_caps = true;
    // VK_HOST_CAPS=file (nvt_test NVT_CAPS_OUT): report a driver's caps, draws still run in software
    if (const char* path = std::getenv("VK_HOST_CAPS"))
        if (FILE* f = std::fopen(path, "rb")) {
            uint32_t n = 0;
            if (std::fread(&c.pipe, sizeof(c.pipe), 1, f) == 1 && std::fread(&n, 4, 1, f) == 1)
                for (uint32_t i = 0; i < n && i < static_cast<uint32_t>(abi::PipeFmt::kCount); ++i)
                    if (std::fread(&c.fmt_caps[i], 4, 1, f) != 1) break;
            std::fclose(f);
        }
    // VK_HOST_DROP_CAPS="format:bits ...": a device without these kFmtCap* bits
    if (const char* s = std::getenv("VK_HOST_DROP_CAPS"))
        for (char* e; *s; s = e) {
            const unsigned long f = std::strtoul(s, &e, 0);
            if (e == s || *e != ':' || f >= static_cast<uint32_t>(abi::PipeFmt::kCount)) std::abort();
            g_drop[f] = static_cast<uint32_t>(std::strtoul(e + 1, &e, 0));
        }
    for (uint32_t i = 0; i < static_cast<uint32_t>(abi::PipeFmt::kCount); ++i) c.fmt_caps[i] &= ~g_drop[i];
    c.pipe.features |= g_drop_hw;
    return true;
}

void drm_close() {
    std::lock_guard<std::recursive_mutex> g(g_mu);
    if (--g_refs) return;
    if (g_reads + g_writes) std::printf("vk_host: %u buffer reads, %u buffer writes\n", g_reads, g_writes);
    g_reads = g_writes = 0;
    gpusrv::pipe_client_destroy(&g_dev, g_pc);
    g_pc = nullptr;
    for (Bo* b : g_bos) delete b;
    g_bos.clear();
}

// The request header in front of the command stream in the window, as the server reads an inline submission. Its answer
// as gpu-srv's: the bytes written or the status; a server that does not answer leaves kErrTimedOut from the kernel
int32_t window_submit_inline(void* slot, DrmFile* f, uint32_t cs_bytes, uint32_t losses) {
    abi::DrmReq req{};
    req.op = static_cast<uint32_t>(abi::DrmOp::kCsSubmit), req.flags = abi::kCsSubmitLosses, req.handle = losses;
    req.cs_bytes = cs_bytes, req.cs_shm_off = sizeof(abi::DrmReq);
    abi::DrmResp r{};
    if (window_call(slot, f, req, &r)) return static_cast<int32_t>(sizeof(req) + cs_bytes);
    return r.status ? r.status : abi::kErrTimedOut;
}

bool drm_call(const abi::DrmReq& req, abi::DrmResp* resp, DrmFile* f) {
    Window w(f);
    return w.call(req, resp);
}

bool window_call(void* slot, DrmFile* f, const abi::DrmReq& req, abi::DrmResp* resp) {
    std::lock_guard<std::recursive_mutex> g(g_mu);
    if (!slot) return false;
    gpusrv::PipeClient& pc = f ? *f->pc : *g_pc;
    const uint32_t file = f ? f->id : 1;
    // the payload window the request names: libvk passes its own
    std::vector<uint8_t>& shm = req.cs_shm_id && req.cs_shm_id <= g_windows.size() ? *g_windows[req.cs_shm_id - 1]
                                                                                   : *static_cast<std::vector<uint8_t>*>(slot);
    abi::DrmResp r{};
    const auto op = static_cast<abi::DrmOp>(req.op);
    if (op == abi::DrmOp::kGemCreate) {
        Bo* b = new Bo{};
        b->handle = g_next++, b->flags = req.flags, b->owner = file;
        uint64_t bytes;
        if (req.flags & abi::kGemFlagBuffer) {
            bytes = req.width, b->width = req.width, b->height = 1, b->bpp = 8, b->pitch = req.width;
        } else if (req.flags & abi::kGemFlagTexture) {
            gpu::pipe::Texture& t = b->tex;
            t.fmt = static_cast<abi::PipeFmt>(req.fmt), t.target = static_cast<abi::PipeTexTarget>(req.target);
            t.width = req.width, t.height = req.height, t.depth = req.depth ? req.depth : 1, t.levels = req.levels ? req.levels : 1;
            static uint32_t serial = 0;
            t.serial = ++serial;
            t.samples = req.pitch ? req.pitch : 1;
            t.row_align = g_row_align; // as main.cc texture_desc
            bytes = gpu::pipe::linear_offset(t, t.levels, 0);
            b->width = t.width, b->height = t.height, b->bpp = gpu::pipe::fmt_info(t.fmt).bytes * 8u;
            b->pitch = gpu::pipe::linear_pitch(t, 0);
        } else {
            b->width = req.width, b->height = req.height, b->bpp = req.bpp;
            b->pitch = req.width * req.bpp / 8u, bytes = uint64_t{b->pitch} * req.height;
        }
        b->mem.assign(bytes, 0);
        g_bos.push_back(b);
        r.handle = b->handle, r.size = static_cast<uint32_t>(bytes);
        if (g_shared && (req.flags & abi::kGemFlagBuffer) && (req.flags & abi::kGemFlagShm)) r.shm_id = b->handle;
    } else if (op == abi::DrmOp::kGemClose) {
        bool found = false;
        for (size_t i = 0; i < g_bos.size(); ++i)
            if (g_bos[i]->handle == req.handle && g_bos[i]->owner == file) {
                delete g_bos[i];
                g_bos.erase(g_bos.begin() + static_cast<long>(i));
                found = true;
                break;
            }
        if (!found) r.status = abi::kErrInval;
    } else if (op == abi::DrmOp::kCsSubmit) {
        const int32_t s = g_refuse;
        g_refuse = 0;
        if (s == 1) return false;
        if (s) r.status = s;
        else if (!exec_cs(pc, file, shm.data() + req.cs_shm_off, req.cs_bytes)) r.status = abi::kErrInval;
        r.size = g_resets.guilty + g_resets.innocent + g_resets.unknown;
        if ((req.flags & abi::kCsSubmitLosses) && req.handle != r.size) r.status = abi::kErrReset; // drm_ctl.cc cs_status
    } else if (op == abi::DrmOp::kResetStatus) {
        std::memcpy(shm.data() + req.cs_shm_off, &g_resets, sizeof(g_resets));
    } else if (op == abi::DrmOp::kBufRead) {
        ++g_reads;
        Bo* b = find_bo(req.handle);
        if (!b || b->owner != file || uint64_t{req.x} + req.width > b->mem.size() || uint64_t{req.cs_shm_off} + req.width > shm.size())
            r.status = abi::kErrInval;
        else
            std::memcpy(shm.data() + req.cs_shm_off, b->mem.data() + req.x, req.width), r.size = req.width;
    } else if (op == abi::DrmOp::kPipeQuery) {
        abi::PipeQueryResult q{};
        r.status = gpusrv::pipe_query_result(&g_dev, pc, req.handle, req.flags & abi::kPipeQueryWait, q);
        if (g_lose_queries) q.available = abi::kPipeQueryLost, q.value = 0;
        if (g_busy) q = {};
        ++g_polls;
        if (r.status == 0) std::memcpy(shm.data() + req.cs_shm_off, &q, sizeof(q));
    } else if (op == abi::DrmOp::kModeGetModes) {
        abi::DrmModeInfo m{};
        m.width = kW, m.height = kH, m.refresh_hz = 60, m.flags = abi::kDrmModeFlagCurrent | abi::kDrmModeFlagPreferred;
        std::memcpy(shm.data() + req.cs_shm_off, &m, sizeof(m));
        r.handle = 1, r.size = sizeof(m);
    } else if (op == abi::DrmOp::kPageFlip) {
    } else {
        r.status = abi::kErrInval;
    }
    if (resp) *resp = r;
    return r.status == 0;
}

} // namespace vki

// Live BOs and presents, for leak checks of the test programs
extern "C" uint32_t vk_host_live_bos() { return static_cast<uint32_t>(g_bos.size()) + g_mapped; }
extern "C" uint32_t vk_host_presents() { return g_presents; }
// GPU resets: counted for this client, seen by the query that waits, or the one after which nothing runs
extern "C" void vk_host_busy(bool on) { g_busy = on; }       // no query result arrives
extern "C" uint32_t vk_host_polls() { return g_polls; }
extern "C" void vk_host_reset(bool counted, bool queries, bool down) {
    g_resets.innocent += counted, g_lose_queries = queries, g_resets.flags = down ? abi::kResetGpuDown : 0;
}
extern "C" void vk_host_refuse(int32_t status) { g_refuse = status; }
extern "C" void vk_host_drop_caps(uint32_t fmt, uint32_t bits, uint32_t features) { g_drop[fmt] = bits, g_drop_hw = features; }
