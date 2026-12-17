// Host test: a driver attaches its 3D backend and its VRAM window at run time through `set` on /dev/fb0/ctl.
// Before that, buffers live in system memory and no draw reaches it; afterwards the heap grows and draws go to the driver.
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

constexpr size_t kVram = 16u << 20;
std::vector<uint32_t> g_vram(kVram / 4);
fb::FbDev g_card;

struct File {
    uint32_t pid, fid, shm;
    explicit File(uint32_t p) : pid(p), fid(static_cast<uint32_t>(mock::g_kernel.open_drm(p))), shm(100 + p) {
        mock::g_kernel.shm[shm].resize(1u << 16);
    }
    uint8_t* mem() { return mock::g_kernel.shm[shm].data(); }
    int32_t post(abi::OpCode op, uint32_t len, const char* path = nullptr) {
        mock::Request r;
        if (path) mock::g_kernel.post(r, pid, op, len ? shm : 0, len, path);
        else mock::g_kernel.post(r, pid, op, len ? shm : 0, len, mock::Kernel::kDrm, 0, fid);
        return mock::g_kernel.wait(r);
    }
    abi::DrmResp ask(const abi::DrmReq& r) {
        abi::DrmResp a{};
        memcpy(mem(), &r, sizeof(r));
        if (post(abi::OpCode::kWrite, sizeof(r)) < 0 || post(abi::OpCode::kRead, sizeof(a)) < 0) return a.status = abi::kErrIo, a;
        return memcpy(&a, mem(), sizeof(a)), a;
    }
    uint32_t buffer() {
        abi::DrmReq r{};
        r.op = static_cast<uint32_t>(abi::DrmOp::kGemCreate), r.flags = abi::kGemFlagBuffer | abi::kGemFlagVram, r.width = 4096;
        const abi::DrmResp a = ask(r);
        return a.status ? 0 : a.handle;
    }
    int32_t control(const char* s) { return strcpy(reinterpret_cast<char*>(mem()), s), post(abi::OpCode::kWrite, static_cast<uint32_t>(strlen(s)), "/dev/fb0/ctl"); }
    void leave() { mock::g_kernel.close_drm(pid, fid); }
};

const GemBo* bo(uint32_t h) {
    for (const GemBo& b : g_gem_bos)
        if (b.used && b.handle == h) return &b;
    return nullptr;
}

void attach() {
    File a(31);
    const GemBo* before = bo(a.buffer());
    check(before && !before->in_vram, "without a VRAM window: system memory");
    check(a.control("set pipe3d 0") > 0 && !g_card.pipe_draw, "off stays off");
    check(a.control("set other 1") < 0, "an unknown key is refused");
    check(a.control("set pipe3d 1") > 0 && g_card.pipe_draw && g_card.vram_bytes == kVram, "attached");
    const GemBo* after = bo(a.buffer());
    check(after && after->in_vram && after->vram_off >= g_card.fb_bytes && after->vram_off + 4096 <= kVram, "the heap grows into the new window");
    check(a.control("set pipe3d 1") > 0 && g_card.vram_bytes == kVram, "a second switch changes nothing");
    a.leave();
}

} // namespace

fb::FbDev* fb::probe_fb(abi::IoRing&) {
    fb::FbDev& d = g_card;
    d.name = "mock", d.pixels = g_vram.data(), d.hw_present = true;
    d.width = 320, d.height = 200, d.pitch = 1280, d.bpp = 32, d.fb_bytes = 1280 * 200;
    d.hw_set = [](fb::FbDev* self, const char* key, size_t len, uint32_t value) {
        if (len != 6 || memcmp(key, "pipe3d", 6)) return false;
        if (!value || self->pipe_draw) return true;
        self->pipe_draw = [](fb::FbDev*, gpu::pipe::State&, const gpu::pipe::Draw&) { return true; };
        self->vram_bytes = kVram;
        return true;
    };
    return &d;
}

int main() {
    std::thread(server_main, 0).detach();
    attach();
    printf("attach_test: %d checks, %d failed\n", g_checks, g_failed);
    fflush(stdout);
    _Exit(g_failed != 0);
}
