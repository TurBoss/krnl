// Host test of FbDev::hw_bo_place: a card that renders only into two fixed screen windows and the depth window behind
// them. The driver places the second colour buffer and the depth buffer there, one client at a time; everything else
// it refuses, and those buffers get system memory. Released ranges go back to the driver, never into the heap.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "mock_kernel.h"
#include "soft_card.h"

namespace {

int g_checks, g_failed;
void check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) ++g_failed, printf("FAIL %s\n", what);
}

constexpr uint32_t kW = 320, kH = 200, kPitch = 4096; // rows of a power of two pixels, as the windows of the card
constexpr uint64_t kWindow = uint64_t{kPitch} * kH + 4096;
std::vector<uint32_t> g_vram(3 * kWindow / 4);
fb::FbDev g_card;
bool g_colour_taken, g_depth_taken;
uint32_t g_asked, g_unplaced;
uint64_t g_unplaced_off;
fb::BoKind g_last_kind;

bool place(fb::FbDev*, const fb::BoPlace& q, uint64_t& off) {
    ++g_asked, g_last_kind = q.kind;
    const bool screen = q.width == kW && q.height == kH && q.pitch == kPitch && q.bytes <= kWindow;
    if (q.kind == fb::BoKind::kColor && screen && !g_colour_taken) return off = kWindow, g_colour_taken = true;
    if (q.kind == fb::BoKind::kDepth && screen && !g_depth_taken) return off = 2 * kWindow, g_depth_taken = true;
    return false;
}
void unplace(fb::FbDev*, uint64_t off, uint64_t) {
    ++g_unplaced, g_unplaced_off = off;
    if (off == kWindow) g_colour_taken = false;
    if (off == 2 * kWindow) g_depth_taken = false;
}

struct File {
    uint32_t pid, fid, shm;
    explicit File(uint32_t p) : pid(p), fid(static_cast<uint32_t>(mock::g_kernel.open_drm(p))), shm(100 + p) {
        mock::g_kernel.shm[shm].resize(1u << 16);
    }
    uint8_t* mem() { return mock::g_kernel.shm[shm].data(); }
    int32_t post(abi::OpCode op, uint32_t len) {
        mock::Request r;
        mock::g_kernel.post(r, pid, op, len ? shm : 0, len, mock::Kernel::kDrm, 0, fid);
        return mock::g_kernel.wait(r);
    }
    abi::DrmResp ask(const abi::DrmReq& r) {
        abi::DrmResp a{};
        memcpy(mem(), &r, sizeof(r));
        if (post(abi::OpCode::kWrite, sizeof(r)) < 0 || post(abi::OpCode::kRead, sizeof(a)) < 0) return a.status = abi::kErrIo, a;
        return memcpy(&a, mem(), sizeof(a)), a;
    }
    uint32_t create(uint32_t flags, uint32_t use, uint32_t w = kW, uint32_t h = kH) {
        abi::DrmReq r{};
        r.op = static_cast<uint32_t>(abi::DrmOp::kGemCreate), r.flags = flags, r.width = w, r.height = h, r.x = use;
        const abi::DrmResp a = ask(r);
        return a.status ? 0 : a.handle;
    }
    uint32_t colour() { return create(abi::kGemFlagVram, abi::kTexUseTarget); }
    uint32_t depth() { return create(abi::kGemFlagVram | abi::kGemFlagDepth24S8, abi::kTexUseDepth); }
    void close(uint32_t h) {
        abi::DrmReq r{};
        r.op = static_cast<uint32_t>(abi::DrmOp::kGemClose), r.handle = h;
        ask(r);
    }
    void leave() { mock::g_kernel.close_drm(pid, fid); }
};

const GemBo* bo(uint32_t h) {
    for (const GemBo& b : g_gem_bos)
        if (b.used && b.handle == h) return &b;
    return nullptr;
}
bool at(uint32_t h, uint64_t off) {
    const GemBo* b = bo(h);
    return b && b->in_vram && !b->sys && b->vram_off == off && b->pixels == g_card.pixels + off / 4;
}
bool in_system(uint32_t h) {
    const GemBo* b = bo(h);
    return b && !(b->in_vram && !b->sys);
}

void two_clients() {
    File a(41), b(42);
    const uint32_t ac = a.colour(), az = a.depth();
    check(at(ac, kWindow), "the first colour buffer is in the second screen window");
    check(at(az, 2 * kWindow), "its depth buffer is in the depth window");
    const uint32_t bc = b.colour(), bz = b.depth();
    check(in_system(bc) && in_system(bz), "a second client's buffers: system memory while the windows are taken");
    const uint32_t buf = a.create(abi::kGemFlagBuffer | abi::kGemFlagVram, 0, 4096, 0);
    check(g_last_kind == fb::BoKind::kLinear && in_system(buf), "a linear buffer is refused: system memory");
    const uint32_t small = a.create(abi::kGemFlagVram, abi::kTexUseTarget, 64, 64);
    check(in_system(small), "a colour buffer of another size: system memory");

    a.close(ac);
    check(g_unplaced == 1 && g_unplaced_off == kWindow && !g_colour_taken, "the released window goes back to the driver");
    uint64_t off = 0;
    check(!gpusrv::vram_alloc(&g_card, 4096, off), "and never into a heap");
    const uint32_t bc2 = b.colour();
    check(at(bc2, kWindow), "the second client gets the window now");
    a.leave();
    check(!g_depth_taken, "a client that leaves releases its depth window");
    check(at(b.depth(), 2 * kWindow), "which the other client can take");
    b.leave();
    check(!g_colour_taken && !g_depth_taken, "all windows back");
    printf("place_test: %u placement questions, %u releases\n", g_asked, g_unplaced);
}

} // namespace

fb::FbDev* fb::probe_fb(abi::IoRing&) {
    fb::FbDev& d = g_card;
    d.name = "mock", d.pixels = g_vram.data(), d.hw_present = true;
    d.width = kW, d.height = kH, d.pitch = kPitch, d.bpp = 32, d.fb_bytes = size_t{kPitch} * kH;
    d.vram_bytes = 3 * kWindow; // the driver places, gpu-srv has no heap
    d.hw_bo_place = place, d.hw_bo_unplace = unplace;
    return &d;
}

int main() {
    std::thread(server_main, 0).detach();
    two_clients();
    printf("place_test: %d checks, %d failed\n", g_checks, g_failed);
    fflush(stdout);
    _Exit(g_failed != 0);
}
