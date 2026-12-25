// A pvr-sgx device and pipe on the register model, and the draws the tests make with them
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/shader/glsl.h"
#include "drivers/pvr-sgx/pipe.h"
#include "model.h"
#include <cstring>
#include <memory>

namespace rig {

namespace P = gpu::pipe;
namespace S = gpu::shader;
using F = abi::PipeFmt;

extern int fails, checks;
void check(bool ok, const char* fmt, ...) __attribute__((format(printf, 2, 3)));

pvr::sgx::PlatformOps ops_for(model::Sgx& m);

using Program = S::glsl::Program;
const Program& program(const char* vs, const char* fs);

struct Vtx { float pos[3], uv[2]; uint8_t col[4]; };

struct Image {
    std::vector<uint32_t> px;
    P::Surface s;
    Image(uint32_t w, uint32_t h, F fmt = F::kB8G8R8A8Unorm, uint32_t samples = 1);
};

void clear_on(fb::FbDev& fb, const P::State& st, uint32_t mask, uint32_t argb, float depth = 1.0f, uint8_t stencil = 0);
fb::FbDev::RasterResult draw_on(fb::FbDev& fb, P::State& st, const Program& p, const std::vector<Vtx>& v,
                                abi::PipePrim prim = abi::PipePrim::kTriangles, const float* mvp = nullptr,
                                const std::vector<float>* fs_consts = nullptr);

struct Rig {
    model::Sgx m;
    pvr::sgx::Device dev;
    std::unique_ptr<pvr::sgx::Pipe> pipe;
    std::unique_ptr<fb::FbDev> fb;
    uint32_t w, h, scanout_pa = 0;

    // scanout: the display's memory is contiguous and known to the device
    Rig(uint32_t gen, uint32_t rev, uint32_t w = 320, uint32_t h = 240, bool scanout = true);
    ~Rig();
    P::State state(const Image& color, const Image* zs = nullptr);
    void clear(const P::State& st, uint32_t mask, uint32_t argb, float depth = 1.0f, uint8_t stencil = 0);
    void draw(P::State& st, const Program& p, const std::vector<Vtx>& v, abi::PipePrim prim = abi::PipePrim::kTriangles,
              const float* mvp = nullptr, const std::vector<float>* fs_consts = nullptr);
    void finish(const char* what); // no error of the model, no fault
    const volatile uint32_t* scanout() const { return fb->pixels; }
};

std::vector<Vtx> quad(float x0, float y0, float x1, float y1, float z, uint32_t rgba);
P::TexBinding texture(const std::vector<uint32_t>& px, uint32_t w, uint32_t h, uint32_t levels = 1,
                      abi::PipeTexTarget target = abi::PipeTexTarget::k2D, uint32_t depth = 1);

} // namespace rig
