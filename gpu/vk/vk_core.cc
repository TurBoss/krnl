// Vulkan 1.0 freestanding client implementation over /dev/dri/card0 gpu::pipe
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "vk/vulkan.h"
#include "abi/drm.h"
#include "abi/endian.h"
#include "common/ring_client.h"
#include "core/mem.h"
#include "core/shader/ir.h"
#include "core/shader/spirv.h"
#include "core/vec.h"
#include "usr/usr.h"

namespace {

using abi::GpuCmdOp;
using abi::PipeBlendEq;
using abi::PipeBlendFactor;
using abi::PipeCompare;
using abi::PipeCull;
using abi::PipeFilter;
using abi::PipeFmt;
using abi::PipeMipFilter;
using abi::PipePolyMode;
using abi::PipePrim;
using abi::PipeStencilOp;
using abi::PipeTexTarget;
using abi::PipeWrap;

constexpr size_t kVkShmBytes = 64u * 1024u;
constexpr size_t kVkCsOffset = sizeof(abi::DrmReq);
constexpr size_t kVkCsCap    = kVkShmBytes - kVkCsOffset;
constexpr size_t kVkMaxChunk = 32u * 1024u; // payload chunk for kBufWrite / kTexWrite / kPipeShaderCreate

uintptr_t vk_shm_va() {
#if __SIZEOF_POINTER__ == 8 && !defined(__sparc__)
    return 0x0000001000280000ULL;
#else
    return 0x10280000U;
#endif
}

uint32_t f32_bits(float f) {
    uint32_t u = 0u;
    __builtin_memcpy(&u, &f, 4u);
    return u;
}

PipeFmt map_vk_fmt(VkFormat f) {
    switch (f) {
        case VK_FORMAT_B8G8R8A8_UNORM:          return PipeFmt::kB8G8R8A8Unorm;
        case VK_FORMAT_R8G8B8A8_UNORM:          return PipeFmt::kR8G8B8A8Unorm;
        case VK_FORMAT_R5G6B5_UNORM_PACK16:     return PipeFmt::kB5G6R5Unorm;
        case VK_FORMAT_R8_UNORM:                return PipeFmt::kR8Unorm;
        case VK_FORMAT_R8G8_UNORM:              return PipeFmt::kR8G8Unorm;
        case VK_FORMAT_R8G8B8A8_SNORM:          return PipeFmt::kR8G8B8A8Snorm;
        case VK_FORMAT_R8G8B8A8_UINT:           return PipeFmt::kR8G8B8A8Uint;
        case VK_FORMAT_R8G8B8A8_SINT:           return PipeFmt::kR8G8B8A8Sint;
        case VK_FORMAT_A2B10G10R10_UNORM_PACK32:return PipeFmt::kR10G10B10A2Unorm;
        case VK_FORMAT_R16_SFLOAT:              return PipeFmt::kR16Float;
        case VK_FORMAT_R16G16_SFLOAT:           return PipeFmt::kR16G16Float;
        case VK_FORMAT_R16G16B16A16_SFLOAT:     return PipeFmt::kR16G16B16A16Float;
        case VK_FORMAT_R32_UINT:                return PipeFmt::kR32Uint;
        case VK_FORMAT_R32_SINT:                return PipeFmt::kR32Sint;
        case VK_FORMAT_R32_SFLOAT:              return PipeFmt::kR32Float;
        case VK_FORMAT_R32G32_SFLOAT:           return PipeFmt::kR32G32Float;
        case VK_FORMAT_R32G32B32_SFLOAT:        return PipeFmt::kR32G32B32Float;
        case VK_FORMAT_R32G32B32A32_SFLOAT:     return PipeFmt::kR32G32B32A32Float;
        case VK_FORMAT_D16_UNORM:               return PipeFmt::kZ16Unorm;
        case VK_FORMAT_D24_UNORM_S8_UINT:       return PipeFmt::kZ24UnormS8Uint;
        case VK_FORMAT_D32_SFLOAT:              return PipeFmt::kZ32Float;
        default:                                return PipeFmt::kB8G8R8A8Unorm;
    }
}

uint32_t vk_fmt_bpp(VkFormat f) {
    switch (f) {
        case VK_FORMAT_R8_UNORM: return 1u;
        case VK_FORMAT_R8G8_UNORM:
        case VK_FORMAT_R5G6B5_UNORM_PACK16:
        case VK_FORMAT_R16_SFLOAT:
        case VK_FORMAT_D16_UNORM: return 2u;
        case VK_FORMAT_R16G16B16A16_SFLOAT:
        case VK_FORMAT_R32G32_SFLOAT: return 8u;
        case VK_FORMAT_R32G32B32_SFLOAT: return 12u;
        case VK_FORMAT_R32G32B32A32_SFLOAT: return 16u;
        default: return 4u;
    }
}

bool is_depth_fmt(VkFormat f) {
    return f == VK_FORMAT_D16_UNORM || f == VK_FORMAT_D24_UNORM_S8_UINT || f == VK_FORMAT_D32_SFLOAT;
}

PipePrim map_prim(VkPrimitiveTopology t) {
    switch (t) {
        case VK_PRIMITIVE_TOPOLOGY_POINT_LIST:     return PipePrim::kPoints;
        case VK_PRIMITIVE_TOPOLOGY_LINE_LIST:      return PipePrim::kLines;
        case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP:     return PipePrim::kLineStrip;
        case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP: return PipePrim::kTriangleStrip;
        case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN:   return PipePrim::kTriangleFan;
        default:                                   return PipePrim::kTriangles;
    }
}

PipeCompare map_cmp(VkCompareOp c) {
    return static_cast<PipeCompare>(static_cast<uint32_t>(c) & 7u);
}

PipeStencilOp map_stencil_op(VkStencilOp op) {
    return static_cast<PipeStencilOp>(static_cast<uint32_t>(op) & 7u);
}

PipeBlendFactor map_blend_factor(VkBlendFactor f) {
    const uint32_t v = static_cast<uint32_t>(f);
    return (v <= static_cast<uint32_t>(PipeBlendFactor::kSrcAlphaSaturate))
               ? static_cast<PipeBlendFactor>(v) : PipeBlendFactor::kOne;
}

PipeBlendEq map_blend_eq(VkBlendOp op) {
    const uint32_t v = static_cast<uint32_t>(op);
    return (v <= static_cast<uint32_t>(PipeBlendEq::kMax))
               ? static_cast<PipeBlendEq>(v) : PipeBlendEq::kAdd;
}

PipeCull map_cull(VkFlags c) {
    if ((c & VK_CULL_MODE_FRONT_BIT) && (c & VK_CULL_MODE_BACK_BIT)) return PipeCull::kFrontAndBack;
    if (c & VK_CULL_MODE_FRONT_BIT) return PipeCull::kFront;
    if (c & VK_CULL_MODE_BACK_BIT)  return PipeCull::kBack;
    return PipeCull::kNone;
}

PipePolyMode map_poly(VkPolygonMode m) {
    if (m == VK_POLYGON_MODE_LINE)  return PipePolyMode::kLine;
    if (m == VK_POLYGON_MODE_POINT) return PipePolyMode::kPoint;
    return PipePolyMode::kFill;
}

PipeWrap map_wrap(VkSamplerAddressMode m) {
    const uint32_t v = static_cast<uint32_t>(m);
    return (v <= static_cast<uint32_t>(PipeWrap::kMirrorClampToEdge))
               ? static_cast<PipeWrap>(v) : PipeWrap::kRepeat;
}

PipeFilter map_filter(VkFilter f) {
    return (f == VK_FILTER_LINEAR) ? PipeFilter::kLinear : PipeFilter::kNearest;
}

} // namespace

struct VkInstance_T {
    bool active = false;
};

struct VkPhysicalDevice_T {
    bool          probed = false;
    abi::IoRing   ring{};
    int32_t       drm_fd = -1;
    int32_t       shm_id = -1;
    char*         shm_buf = nullptr;
    uint32_t      width = 0u, height = 0u, caps = 0u;
    abi::PipeCaps pipe_caps{};
    char          driver[16]{};
};

struct VkQueue_T {
    VkDevice dev = nullptr;
};

struct VkSwapchainKHR_T {
    bool     active = false;
    VkDevice dev = nullptr;
    uint32_t width = 0u, height = 0u;
    uint32_t bo[2] = {abi::kDrmHandleScanout, abi::kDrmHandleScanout};
    uint32_t z_bo = 0u;
    uint32_t cur_buf = 0u;
    bool     double_buf = false;
    bool     vsync = false;
};

struct VkDeviceMemory_T {
    uint8_t* ptr = nullptr;
    size_t   size = 0u;
    uint32_t gem_handle = 0u;
    bool     dirty = false;
};

struct VkBuffer_T {
    VkDeviceSize   size = 0u;
    VkFlags        usage = 0u;
    VkDeviceMemory mem = nullptr;
    VkDeviceSize   mem_off = 0u;
};

struct VkImage_T {
    uint32_t width = 0u, height = 0u;
    VkFormat format = VK_FORMAT_B8G8R8A8_UNORM;
    VkFlags  usage = 0u;
    uint32_t gem_handle = 0u;
};

struct VkImageView_T {
    VkImage  image = nullptr;
    VkFormat format = VK_FORMAT_B8G8R8A8_UNORM;
};

struct VkSampler_T {
    VkFilter             mag_filter = VK_FILTER_NEAREST;
    VkFilter             min_filter = VK_FILTER_NEAREST;
    VkSamplerAddressMode addr_u = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    VkSamplerAddressMode addr_v = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    VkSamplerAddressMode addr_w = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    bool                 compare_en = false;
    VkCompareOp          compare_op = VK_COMPARE_OP_NEVER;
};

struct VkFramebuffer_T {
    gpu::Vec<VkImageView> color_views;
    VkImageView           depth_view = nullptr;
    uint32_t              width = 0u, height = 0u;
};

struct VkShaderModule_T {
    gpu::Vec<uint32_t> words;
};

struct VkRenderPass_T {
    VkFormat color_fmt = VK_FORMAT_B8G8R8A8_UNORM;
    bool     has_depth = false;
};

struct VkPipelineLayout_T {
    uint32_t push_const_ranges = 0u;
};

struct VkDescriptorSetLayout_T {
    uint32_t binding_count = 0u;
};

struct VkDescriptorPool_T {
    uint32_t max_sets = 0u;
};

struct VkDescBinding {
    uint32_t         binding = 0u;
    VkDescriptorType type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    VkImage          image = nullptr;
    VkSampler        sampler = nullptr;
    VkBuffer         buffer = nullptr;
    VkDeviceSize     buf_offset = 0u;
    VkDeviceSize     buf_range = 0u;
};

struct VkDescriptorSet_T {
    gpu::Vec<VkDescBinding> bindings;
};

struct VkFence_T {
    bool signaled = false;
};

struct VkSemaphore_T {
    bool signaled = false;
};

struct VkPipeline_T {
    uint32_t                    vs_id = 0u;
    uint32_t                    fs_id = 0u;
    gpu::shader::SpirvReflection vs_refl{};
    gpu::shader::SpirvReflection fs_refl{};

    VkPrimitiveTopology         topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    bool                        prim_restart = false;

    VkFlags                     cull_mode = VK_CULL_MODE_NONE;
    VkFrontFace                 front_face = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    VkPolygonMode               poly_mode = VK_POLYGON_MODE_FILL;
    bool                        depth_clamp = false;
    bool                        depth_bias = false;
    float                       bias_const = 0.0f, bias_clamp = 0.0f, bias_slope = 0.0f;
    float                       line_width = 1.0f;

    bool                        depth_test = false;
    bool                        depth_write = false;
    VkCompareOp                 depth_cmp = VK_COMPARE_OP_LESS;
    bool                        stencil_test = false;
    VkStencilOpState            stencil_front{};
    VkStencilOpState            stencil_back{};

    gpu::Vec<VkPipelineColorBlendAttachmentState> blends;
    float                       blend_const[4] = {0.0f, 0.0f, 0.0f, 0.0f};

    gpu::Vec<VkVertexInputBindingDescription>   vb_descs;
    gpu::Vec<VkVertexInputAttributeDescription> va_descs;
};

enum class VkCmdKind : uint8_t {
    kBeginRenderPass,
    kEndRenderPass,
    kBindPipeline,
    kBindDescSets,
    kSetViewport,
    kSetScissor,
    kPushConstants,
    kBindVertexBuf,
    kBindIndexBuf,
    kCopyBuffer,
    kCopyBufToImg,
    kBlitImage,
    kDraw,
    kDrawIndexed,
};

struct VkCmd {
    VkCmdKind kind = VkCmdKind::kEndRenderPass;
    union {
        struct {
            VkFramebuffer fb;
            VkRect2D      area;
            uint32_t      clear_count;
            float         clear_rgba[4];
            float         clear_depth;
            uint32_t      clear_stencil;
            bool          has_depth;
        } rp;
        struct { VkPipeline pipe; } bind_pipe;
        struct { uint32_t first_set; uint32_t count; VkDescriptorSet sets[4]; } bind_desc;
        struct { VkViewport vp; } vp;
        struct { VkRect2D sc; } sc;
        struct { VkFlags stages; uint32_t offset; uint32_t size; uint8_t data[128]; } push;
        struct { uint32_t slot; VkBuffer buf; VkDeviceSize offset; } bind_vb;
        struct { VkBuffer buf; VkDeviceSize offset; VkIndexType type; } bind_ib;
        struct { VkBuffer src; VkBuffer dst; VkDeviceSize src_off; VkDeviceSize dst_off; VkDeviceSize size; } copy_buf;
        struct { VkBuffer src; VkImage dst; VkDeviceSize src_off; uint32_t w; uint32_t h; } copy_img;
        struct { VkImage src; VkImage dst; int32_t sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1; VkFilter filter; } blit;
        struct { uint32_t count; uint32_t instances; uint32_t first; uint32_t first_inst; } draw;
        struct { uint32_t count; uint32_t instances; uint32_t first_idx; int32_t vtx_off; uint32_t first_inst; } draw_idx;
    };
};

struct VkCommandPool_T {
    uint32_t queue_family = 0u;
};

struct VkCommandBuffer_T {
    VkDevice        dev = nullptr;
    gpu::Vec<VkCmd> cmds;
};

struct VkDevice_T {
    bool               active = false;
    VkPhysicalDevice   phys = nullptr;
    VkQueue_T          queue{};
    VkSwapchainKHR_T   swapchain{};
    size_t             cs_used = 0u;
    uint32_t           next_shader_id = 1u;
    uint8_t            push_buf[256]{};
    uint32_t           push_max_bytes = 0u;
};

namespace {

VkInstance_T       g_inst{};
VkPhysicalDevice_T g_phys{};
alignas(VkDevice_T) uint8_t g_dev_storage[sizeof(VkDevice_T)];

VkDevice_T& dev_singleton() { return *reinterpret_cast<VkDevice_T*>(g_dev_storage); }

bool drm_call(VkPhysicalDevice_T& p, const abi::DrmReq& req, abi::DrmResp* out) {
    if (p.drm_fd < 0 || !p.shm_buf) return false;
    __builtin_memcpy(p.shm_buf, &req, sizeof(abi::DrmReq));
    abi::Sqe wr = usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(p.drm_fd), 0, sizeof(abi::DrmReq), 0, 201);
    wr.flags  = abi::kSqeFlagShm;
    wr.aux[0] = static_cast<uint32_t>(p.shm_id);
    int32_t wres = usr::ring_call(p.ring, wr);
    while (wres == abi::kErrAgain) wres = usr::ring_call(p.ring, wr);
    if (wres < 0) return false;

    abi::Sqe rd = usr::make_sqe(abi::OpCode::kRead, static_cast<uint32_t>(p.drm_fd), 0, sizeof(abi::DrmResp), 0, 202);
    rd.flags  = abi::kSqeFlagShm;
    rd.aux[0] = static_cast<uint32_t>(p.shm_id);
    int32_t rres = usr::ring_call(p.ring, rd);
    while (rres == abi::kErrAgain) rres = usr::ring_call(p.ring, rd);
    if (rres < static_cast<int32_t>(sizeof(abi::DrmResp))) return false;
    if (out) __builtin_memcpy(out, p.shm_buf, sizeof(abi::DrmResp));
    return true;
}

uint32_t gem_create(VkPhysicalDevice_T& p, abi::DrmReq& r) {
    r.op = static_cast<uint32_t>(abi::DrmOp::kGemCreate);
    abi::DrmResp resp{};
    return (drm_call(p, r, &resp) && resp.status == 0) ? resp.handle : 0u;
}

void gem_close(VkPhysicalDevice_T& p, uint32_t h) {
    if (h == 0u || h == abi::kDrmHandleScanout) return;
    abi::DrmReq r{};
    r.op = static_cast<uint32_t>(abi::DrmOp::kGemClose);
    r.handle = h;
    abi::DrmResp resp{};
    drm_call(p, r, &resp);
}

uint8_t* cs_base(VkDevice_T& d) {
    return reinterpret_cast<uint8_t*>(d.phys->shm_buf) + kVkCsOffset;
}

void cs_flush(VkDevice_T& d) {
    if (d.cs_used == 0u || !d.phys) return;
    abi::DrmReq req{};
    req.op = static_cast<uint32_t>(abi::DrmOp::kCsSubmit);
    req.cs_shm_id = static_cast<uint32_t>(d.phys->shm_id);
    req.cs_shm_off = static_cast<uint32_t>(kVkCsOffset);
    req.cs_bytes = static_cast<uint32_t>(d.cs_used);
    abi::DrmResp resp{};
    drm_call(*d.phys, req, &resp);
    d.cs_used = 0u;
}

void cs_reserve(VkDevice_T& d, size_t bytes) {
    if (d.cs_used + bytes > kVkCsCap) cs_flush(d);
}

void cs_push_words(VkDevice_T& d, const uint32_t* w, size_t n) {
    const size_t bytes = n * 4u;
    cs_reserve(d, bytes);
    uint8_t* dst = cs_base(d) + d.cs_used;
    for (size_t i = 0u; i < n; ++i) abi::wr_le32(dst + i * 4u, w[i]);
    d.cs_used += bytes;
}

void cs_push_data(VkDevice_T& d, GpuCmdOp op, const uint32_t* args, size_t nargs,
                  const void* data, size_t nbytes) {
    const size_t dwords = (nbytes + 3u) >> 2;
    const size_t total_w = 1u + nargs + dwords;
    cs_reserve(d, total_w * 4u);
    uint8_t* dst = cs_base(d) + d.cs_used;
    abi::wr_le32(dst, abi::gpu_cmd_hdr(op, static_cast<uint16_t>(total_w)));
    for (size_t i = 0u; i < nargs; ++i) abi::wr_le32(dst + (1u + i) * 4u, args[i]);
    if (nbytes > 0u) {
        uint8_t* p = dst + (1u + nargs) * 4u;
        __builtin_memcpy(p, data, nbytes);
        for (size_t i = nbytes; i < dwords * 4u; ++i) p[i] = 0u;
    }
    d.cs_used += total_w * 4u;
}

void sync_mem_to_gpu(VkDevice_T& d, VkDeviceMemory mem) {
    if (!mem || !mem->ptr || !mem->dirty || mem->size == 0u) return;
    if (mem->gem_handle == 0u) {
        cs_flush(d);
        abi::DrmReq r{};
        r.flags = abi::kGemFlagBuffer;
        r.width = static_cast<uint32_t>(mem->size);
        mem->gem_handle = gem_create(*d.phys, r);
        if (mem->gem_handle == 0u) return;
    }
    size_t off = 0u;
    while (off < mem->size) {
        const size_t n = (mem->size - off > kVkMaxChunk) ? kVkMaxChunk : (mem->size - off);
        const uint32_t a[3] = {mem->gem_handle, static_cast<uint32_t>(off), static_cast<uint32_t>(n)};
        cs_push_data(d, GpuCmdOp::kBufWrite, a, 3u, mem->ptr + off, n);
        off += n;
    }
    mem->dirty = false;
}

uint32_t upload_pipe_shader(VkDevice_T& d, const gpu::shader::Module& mod) {
    gpu::Vec<uint8_t> wire;
    if (!gpu::shader::serialize(mod, wire) || wire.empty()) return 0u;
    const uint32_t id = d.next_shader_id++;
    if (wire.size() <= kVkMaxChunk) {
        const uint32_t a[2] = {id, static_cast<uint32_t>(wire.size())};
        cs_push_data(d, GpuCmdOp::kPipeShaderCreate, a, 2u, wire.data(), wire.size());
    } else {
        cs_flush(d);
        abi::DrmReq r{};
        r.flags = abi::kGemFlagBuffer;
        r.width = static_cast<uint32_t>(wire.size());
        const uint32_t bo = gem_create(*d.phys, r);
        if (bo == 0u) return 0u;
        size_t off = 0u;
        while (off < wire.size()) {
            const size_t n = (wire.size() - off > kVkMaxChunk) ? kVkMaxChunk : (wire.size() - off);
            const uint32_t a[3] = {bo, static_cast<uint32_t>(off), static_cast<uint32_t>(n)};
            cs_push_data(d, GpuCmdOp::kBufWrite, a, 3u, wire.data() + off, n);
            off += n;
        }
        const uint32_t w[5] = {
            abi::gpu_cmd_hdr(GpuCmdOp::kPipeShaderCreateBo, 5u),
            id, bo, 0u, static_cast<uint32_t>(wire.size()),
        };
        cs_push_words(d, w, 5u);
        cs_flush(d);
        gem_close(*d.phys, bo);
    }
    return id;
}

void emit_pipe_shader_destroy(VkDevice_T& d, uint32_t id) {
    if (id == 0u) return;
    const uint32_t w[2] = {abi::gpu_cmd_hdr(GpuCmdOp::kPipeShaderDestroy, 2u), id};
    cs_push_words(d, w, 2u);
}

void bind_stage_descriptors(VkDevice_T& d, uint32_t stage, const gpu::shader::SpirvReflection& refl,
                            const VkDescriptorSet* sets, uint32_t first_set, uint32_t set_count) {
    auto find_binding = [&](uint32_t set_idx, uint32_t binding) -> const VkDescBinding* {
        if (set_idx < first_set || set_idx >= first_set + set_count) return nullptr;
        VkDescriptorSet ds = sets[set_idx - first_set];
        if (!ds) return nullptr;
        for (size_t i = 0u; i < ds->bindings.size(); ++i) {
            if (ds->bindings[i].binding == binding) return &ds->bindings[i];
        }
        return nullptr;
    };

    for (size_t i = 0u; i < refl.ubos.size(); ++i) {
        const auto& u = refl.ubos[i];
        const VkDescBinding* b = find_binding(u.set, u.binding);
        if (!b || !b->buffer || !b->buffer->mem) continue;
        sync_mem_to_gpu(d, b->buffer->mem);
        const uint32_t off = static_cast<uint32_t>(b->buffer->mem_off + b->buf_offset);
        const uint32_t sz = (b->buf_range > 0u) ? static_cast<uint32_t>(b->buf_range)
                                                : static_cast<uint32_t>(b->buffer->size - b->buf_offset);
        const uint32_t w[6] = {
            abi::gpu_cmd_hdr(GpuCmdOp::kPipeBindConstBuffer, 6u),
            stage, u.cbuf, b->buffer->mem->gem_handle, off, sz,
        };
        cs_push_words(d, w, 6u);
    }

    for (size_t i = 0u; i < refl.textures.size(); ++i) {
        const auto& t = refl.textures[i];
        const VkDescBinding* ib = find_binding(t.image_set, t.image_binding);
        if (!ib || !ib->image || ib->image->gem_handle == 0u) continue;
        const VkDescBinding* sb = t.combined ? ib : find_binding(t.sampler_set, t.sampler_binding);
        const VkSampler samp = sb ? sb->sampler : nullptr;

        const uint32_t swz = static_cast<uint32_t>(abi::kPipeSwzR) |
                             (static_cast<uint32_t>(abi::kPipeSwzG) << 8) |
                             (static_cast<uint32_t>(abi::kPipeSwzB) << 16) |
                             (static_cast<uint32_t>(abi::kPipeSwzA) << 24);
        const uint32_t tw[8] = {
            abi::gpu_cmd_hdr(GpuCmdOp::kPipeSetTexture, 8u),
            stage, t.unit, ib->image->gem_handle,
            static_cast<uint32_t>(PipeTexTarget::k2D), swz, 0u, 0u,
        };
        cs_push_words(d, tw, 8u);

        const uint32_t wrap_u = static_cast<uint32_t>(samp ? map_wrap(samp->addr_u) : PipeWrap::kRepeat);
        const uint32_t wrap_v = static_cast<uint32_t>(samp ? map_wrap(samp->addr_v) : PipeWrap::kRepeat);
        const uint32_t wrap_w = static_cast<uint32_t>(samp ? map_wrap(samp->addr_w) : PipeWrap::kRepeat);
        const uint32_t min_f  = static_cast<uint32_t>(samp ? map_filter(samp->min_filter) : PipeFilter::kNearest);
        const uint32_t mag_f  = static_cast<uint32_t>(samp ? map_filter(samp->mag_filter) : PipeFilter::kNearest);
        const uint32_t cmp    = (samp && samp->compare_en) ? static_cast<uint32_t>(map_cmp(samp->compare_op)) : abi::kPipeNone;
        const uint32_t sw[18] = {
            abi::gpu_cmd_hdr(GpuCmdOp::kPipeSetSampler, 18u),
            stage, t.unit, wrap_u, wrap_v, wrap_w, min_f, mag_f,
            static_cast<uint32_t>(PipeMipFilter::kNone),
            f32_bits(0.0f), f32_bits(0.0f), f32_bits(1000.0f),
            1u, cmp, 0u, 0u, 0u, 0u,
        };
        cs_push_words(d, sw, 18u);
    }
}

void emit_stencil_words(uint32_t* dst, const VkStencilOpState& s) {
    dst[0] = static_cast<uint32_t>(map_cmp(s.compareOp));
    dst[1] = static_cast<uint32_t>(map_stencil_op(s.failOp));
    dst[2] = static_cast<uint32_t>(map_stencil_op(s.depthFailOp));
    dst[3] = static_cast<uint32_t>(map_stencil_op(s.passOp));
    dst[4] = s.reference & 0xFFu;
    dst[5] = s.compareMask & 0xFFu;
    dst[6] = s.writeMask & 0xFFu;
}

} // namespace

// --- Instance / PhysicalDevice / Device ---

VkResult vkCreateInstance(const VkInstanceCreateInfo* /*pCreateInfo*/, VkInstance* pInstance) {
    if (!pInstance) return VK_ERROR_INITIALIZATION_FAILED;
    g_inst = VkInstance_T{};
    g_inst.active = true;
    g_phys = VkPhysicalDevice_T{};
    *pInstance = &g_inst;
    return VK_SUCCESS;
}

void vkDestroyInstance(VkInstance instance) {
    if (!instance) return;
    if (g_phys.drm_fd >= 0) {
        usr::ring_call(g_phys.ring, usr::make_sqe(abi::OpCode::kClose,
                       static_cast<uint32_t>(g_phys.drm_fd), 0, 0, 0, 205));
        g_phys.drm_fd = -1;
    }
    if (g_phys.shm_id > 0) {
        usr::ring_call(g_phys.ring, usr::make_sqe(abi::OpCode::kShmUnmap,
                       static_cast<uint32_t>(g_phys.shm_id), vk_shm_va(), 0, 0, 205));
        g_phys.shm_id = -1;
        g_phys.shm_buf = nullptr;
    }
    g_phys.probed = false;
    instance->active = false;
}

VkResult vkEnumeratePhysicalDevices(VkInstance instance, uint32_t* pCount, VkPhysicalDevice* pDevices) {
    if (!instance || !instance->active || !pCount) return VK_ERROR_INITIALIZATION_FAILED;
    if (!g_phys.probed) {
        usr::ring_init(g_phys.ring);
        usr::init_heap(&g_phys.ring);
        const int32_t shm_id = usr::ring_call(g_phys.ring,
            usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, static_cast<uint32_t>(kVkShmBytes), 0, 200));
        if (shm_id <= 0 ||
            usr::ring_call(g_phys.ring, usr::make_sqe(abi::OpCode::kShmMap, static_cast<uint32_t>(shm_id),
                                                      vk_shm_va(), static_cast<uint32_t>(kVkShmBytes), 0, 200)) != 0) {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        g_phys.shm_id = shm_id;
        g_phys.shm_buf = reinterpret_cast<char*>(vk_shm_va());

        int32_t fd = usr::p9_open(g_phys.ring, "/dev/dri/card0", abi::kOpenRead | abi::kOpenWrite);
        while (fd == abi::kErrAgain) {
            fd = usr::p9_open(g_phys.ring, "/dev/dri/card0", abi::kOpenRead | abi::kOpenWrite);
        }
        if (fd < 0) return VK_ERROR_INITIALIZATION_FAILED;
        g_phys.drm_fd = fd;

        abi::DrmReq req{};
        req.op = static_cast<uint32_t>(abi::DrmOp::kGetResources);
        abi::DrmResp resp{};
        if (!drm_call(g_phys, req, &resp)) return VK_ERROR_INITIALIZATION_FAILED;
        g_phys.width = resp.width;
        g_phys.height = resp.height;
        g_phys.caps = resp.caps;
        for (size_t i = 0u; i < 16u; ++i) g_phys.driver[i] = resp.driver[i];
        g_phys.driver[15] = '\0';

        // Query programmable pipeline capabilities
        if (g_phys.caps & abi::kDrmCapPipe) {
            abi::DrmReq pc{};
            pc.op = static_cast<uint32_t>(abi::DrmOp::kPipeCaps);
            pc.cs_shm_id = static_cast<uint32_t>(g_phys.shm_id);
            pc.cs_shm_off = static_cast<uint32_t>(kVkCsOffset);
            pc.cs_bytes = sizeof(abi::PipeCaps);
            abi::DrmResp pr{};
            if (drm_call(g_phys, pc, &pr) && pr.status == 0) {
                __builtin_memcpy(&g_phys.pipe_caps, g_phys.shm_buf + kVkCsOffset, sizeof(abi::PipeCaps));
            }
        }
        g_phys.probed = true;
    }

    if (!pDevices) { *pCount = 1u; return VK_SUCCESS; }
    if (*pCount >= 1u) { pDevices[0] = &g_phys; *pCount = 1u; }
    return VK_SUCCESS;
}

void vkGetPhysicalDeviceProperties(VkPhysicalDevice physicalDevice, VkPhysicalDeviceProperties* pProperties) {
    if (!physicalDevice || !pProperties) return;
    *pProperties = VkPhysicalDeviceProperties{};
    pProperties->apiVersion = (1u << 22u);
    pProperties->driverVersion = 2u;
    pProperties->maxImageDimension2D = physicalDevice->pipe_caps.max_tex_size
                                           ? physicalDevice->pipe_caps.max_tex_size : 4096u;
    pProperties->screenWidth = physicalDevice->width;
    pProperties->screenHeight = physicalDevice->height;
    pProperties->hw3dSupported = ((physicalDevice->caps & abi::kDrmCap3dAccel) != 0u) ? VK_TRUE : VK_FALSE;
    pProperties->depthBufferSupported = VK_TRUE;
    for (size_t i = 0u; i < 16u; ++i) pProperties->deviceName[i] = physicalDevice->driver[i];
    pProperties->deviceName[15] = '\0';
}

VkResult vkCreateDevice(VkPhysicalDevice physicalDevice, const VkDeviceCreateInfo* /*pCreateInfo*/, VkDevice* pDevice) {
    if (!physicalDevice || !physicalDevice->probed || !pDevice) return VK_ERROR_INITIALIZATION_FAILED;
    VkDevice_T& d = dev_singleton();
    __builtin_memset(&d, 0, sizeof(VkDevice_T));
    d.active = true;
    d.phys = physicalDevice;
    d.queue.dev = &d;
    d.next_shader_id = 1u;
    *pDevice = &d;
    return VK_SUCCESS;
}

void vkDestroyDevice(VkDevice device) {
    if (!device || !device->active) return;
    cs_flush(*device);
    if (device->swapchain.active) vkDestroySwapchainKHR(device, &device->swapchain);
    device->active = false;
}

void vkGetDeviceQueue(VkDevice device, uint32_t /*queueFamilyIndex*/, uint32_t /*queueIndex*/, VkQueue* pQueue) {
    if (device && pQueue) *pQueue = &device->queue;
}

VkResult vkDeviceWaitIdle(VkDevice device) {
    if (!device || !device->active) return VK_ERROR_DEVICE_LOST;
    cs_flush(*device);
    return VK_SUCCESS;
}

VkResult vkQueueWaitIdle(VkQueue queue) {
    if (!queue || !queue->dev) return VK_ERROR_DEVICE_LOST;
    return vkDeviceWaitIdle(queue->dev);
}

// --- Swapchain ---

VkResult vkCreateSwapchainKHR(VkDevice device, const VkSwapchainCreateInfoKHR* pCreateInfo, VkSwapchainKHR* pSwapchain) {
    if (!device || !device->phys || !pCreateInfo || !pSwapchain) return VK_ERROR_INITIALIZATION_FAILED;
    VkSwapchainKHR_T& sc = device->swapchain;
    sc = VkSwapchainKHR_T{};
    sc.active = true;
    sc.dev = device;
    sc.width = pCreateInfo->imageExtent.width > 0u ? pCreateInfo->imageExtent.width : device->phys->width;
    sc.height = pCreateInfo->imageExtent.height > 0u ? pCreateInfo->imageExtent.height : device->phys->height;
    sc.vsync = (pCreateInfo->vsync == VK_TRUE);
    sc.bo[0] = abi::kDrmHandleScanout;
    sc.bo[1] = abi::kDrmHandleScanout;

    abi::DrmReq gc{};
    gc.flags = abi::kGemFlagScanout | abi::kGemFlagVram;
    gc.width = sc.width; gc.height = sc.height; gc.bpp = 32u;
    const uint32_t h0 = gem_create(*device->phys, gc);
    if (h0 != 0u) {
        sc.bo[0] = h0;
        sc.bo[1] = h0;
        gc.flags = abi::kGemFlagVram;
        const uint32_t h1 = gem_create(*device->phys, gc);
        if (h1 != 0u) {
            sc.bo[1] = h1;
            sc.double_buf = true;
        }
    }

    // Prefer Z24S8 depth+stencil BO if supported, fall back to Z16
    abi::DrmReq zgc{};
    zgc.flags = abi::kGemFlagVram | abi::kGemFlagDepth24S8;
    zgc.width = sc.width; zgc.height = sc.height; zgc.bpp = 32u;
    sc.z_bo = gem_create(*device->phys, zgc);
    if (sc.z_bo == 0u) {
        zgc.flags = abi::kGemFlagVram | abi::kGemFlagDepth;
        zgc.bpp = 16u;
        sc.z_bo = gem_create(*device->phys, zgc);
    }

    sc.cur_buf = sc.double_buf ? 1u : 0u;
    *pSwapchain = &sc;
    return VK_SUCCESS;
}

void vkDestroySwapchainKHR(VkDevice device, VkSwapchainKHR swapchain) {
    if (!device || !device->phys || !swapchain || !swapchain->active) return;
    cs_flush(*device);

    abi::DrmReq pf{};
    pf.op = static_cast<uint32_t>(abi::DrmOp::kPageFlip);
    pf.handle = abi::kDrmHandleScanout;
    abi::DrmResp pfr{};
    drm_call(*device->phys, pf, &pfr);

    gem_close(*device->phys, swapchain->z_bo);
    if (swapchain->double_buf) gem_close(*device->phys, swapchain->bo[1]);
    gem_close(*device->phys, swapchain->bo[0]);
    swapchain->active = false;
}

VkResult vkAcquireNextImageKHR(VkDevice /*device*/, VkSwapchainKHR swapchain, uint32_t* pImageIndex) {
    if (!swapchain || !swapchain->active || !pImageIndex) return VK_ERROR_INITIALIZATION_FAILED;
    *pImageIndex = swapchain->cur_buf;
    return VK_SUCCESS;
}

VkResult vkQueuePresentKHR(VkQueue queue, const VkPresentInfoKHR* pPresentInfo) {
    if (!queue || !queue->dev || !pPresentInfo || pPresentInfo->swapchainCount == 0u) return VK_ERROR_INITIALIZATION_FAILED;
    VkDevice_T& d = *queue->dev;
    VkSwapchainKHR sc = pPresentInfo->pSwapchains[0];
    if (!sc || !sc->active) return VK_ERROR_INITIALIZATION_FAILED;
    const uint32_t w[7] = {
        abi::gpu_cmd_hdr(GpuCmdOp::kPresent, 7u),
        sc->bo[sc->cur_buf], 0u, 0u, 0u, 0u,
        sc->vsync ? abi::kPageFlipFlagVsync : 0u,
    };
    cs_push_words(d, w, 7u);
    cs_flush(d);
    if (sc->double_buf) sc->cur_buf ^= 1u;
    return VK_SUCCESS;
}

// --- Buffers, Memory, Images, Views, Samplers, Framebuffers ---

VkResult vkCreateBuffer(VkDevice device, const VkBufferCreateInfo* pCreateInfo, VkBuffer* pBuffer) {
    if (!device || !pCreateInfo || !pBuffer) return VK_ERROR_INITIALIZATION_FAILED;
    auto* b = gpu::make<VkBuffer_T>();
    if (!b) return VK_ERROR_OUT_OF_HOST_MEMORY;
    b->size = pCreateInfo->size;
    b->usage = pCreateInfo->usage;
    *pBuffer = b;
    return VK_SUCCESS;
}

void vkDestroyBuffer(VkDevice /*device*/, VkBuffer buffer) {
    gpu::destroy(buffer);
}

VkResult vkAllocateMemory(VkDevice device, const VkMemoryAllocateInfo* pAllocateInfo, VkDeviceMemory* pMemory) {
    if (!device || !pAllocateInfo || !pMemory || pAllocateInfo->allocationSize == 0u) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    auto* m = gpu::make<VkDeviceMemory_T>();
    if (!m) return VK_ERROR_OUT_OF_HOST_MEMORY;
    const size_t sz = static_cast<size_t>(pAllocateInfo->allocationSize);
    m->ptr = static_cast<uint8_t*>(usr::malloc(sz));
    if (!m->ptr) { gpu::destroy(m); return VK_ERROR_OUT_OF_HOST_MEMORY; }
    __builtin_memset(m->ptr, 0, sz);
    m->size = sz;
    m->dirty = true;
    *pMemory = m;
    return VK_SUCCESS;
}

void vkFreeMemory(VkDevice device, VkDeviceMemory memory) {
    if (!memory) return;
    if (device && device->phys && memory->gem_handle != 0u) {
        cs_flush(*device);
        gem_close(*device->phys, memory->gem_handle);
    }
    if (memory->ptr) usr::free(memory->ptr);
    gpu::destroy(memory);
}

VkResult vkBindBufferMemory(VkDevice /*device*/, VkBuffer buffer, VkDeviceMemory memory, VkDeviceSize offset) {
    if (!buffer || !memory || offset > memory->size) return VK_ERROR_INITIALIZATION_FAILED;
    buffer->mem = memory;
    buffer->mem_off = offset;
    return VK_SUCCESS;
}

VkResult vkMapMemory(VkDevice /*device*/, VkDeviceMemory memory, VkDeviceSize offset, VkDeviceSize /*size*/, void** ppData) {
    if (!memory || !memory->ptr || !ppData || offset > memory->size) return VK_ERROR_INITIALIZATION_FAILED;
    *ppData = memory->ptr + static_cast<size_t>(offset);
    memory->dirty = true;
    return VK_SUCCESS;
}

void vkUnmapMemory(VkDevice /*device*/, VkDeviceMemory memory) {
    if (memory) memory->dirty = true;
}

VkResult vkCreateImage(VkDevice device, const VkImageCreateInfo* pCreateInfo, VkImage* pImage) {
    if (!device || !device->phys || !pCreateInfo || !pImage) return VK_ERROR_INITIALIZATION_FAILED;
    auto* img = gpu::make<VkImage_T>();
    if (!img) return VK_ERROR_OUT_OF_HOST_MEMORY;
    img->width = pCreateInfo->extent.width > 0u ? pCreateInfo->extent.width : 1u;
    img->height = pCreateInfo->extent.height > 0u ? pCreateInfo->extent.height : 1u;
    img->format = pCreateInfo->format;
    img->usage = pCreateInfo->usage;

    cs_flush(*device);
    abi::DrmReq r{};
    if (is_depth_fmt(img->format)) {
        r.flags = abi::kGemFlagVram |
                  ((img->format == VK_FORMAT_D24_UNORM_S8_UINT) ? abi::kGemFlagDepth24S8 : abi::kGemFlagDepth);
        r.width = img->width;
        r.height = img->height;
        r.bpp = (img->format == VK_FORMAT_D16_UNORM) ? 16u : 32u;
    } else {
        r.flags = abi::kGemFlagTexture;
        r.width = img->width;
        r.height = img->height;
        r.fmt = static_cast<uint32_t>(map_vk_fmt(img->format));
        r.levels = 1u;
        r.depth = 1u;
        r.target = static_cast<uint32_t>(PipeTexTarget::k2D);
    }
    img->gem_handle = gem_create(*device->phys, r);
    if (img->gem_handle == 0u) { gpu::destroy(img); return VK_ERROR_OUT_OF_DEVICE_MEMORY; }
    *pImage = img;
    return VK_SUCCESS;
}

void vkDestroyImage(VkDevice device, VkImage image) {
    if (!image) return;
    if (device && device->phys && image->gem_handle != 0u) {
        cs_flush(*device);
        gem_close(*device->phys, image->gem_handle);
    }
    gpu::destroy(image);
}

VkResult vkCreateImageView(VkDevice /*device*/, const VkImageViewCreateInfo* pCreateInfo, VkImageView* pView) {
    if (!pCreateInfo || !pCreateInfo->image || !pView) return VK_ERROR_INITIALIZATION_FAILED;
    auto* v = gpu::make<VkImageView_T>();
    if (!v) return VK_ERROR_OUT_OF_HOST_MEMORY;
    v->image = pCreateInfo->image;
    v->format = (pCreateInfo->format != VK_FORMAT_UNDEFINED) ? pCreateInfo->format : pCreateInfo->image->format;
    *pView = v;
    return VK_SUCCESS;
}

void vkDestroyImageView(VkDevice /*device*/, VkImageView view) {
    gpu::destroy(view);
}

VkResult vkCreateSampler(VkDevice /*device*/, const VkSamplerCreateInfo* pCreateInfo, VkSampler* pSampler) {
    if (!pCreateInfo || !pSampler) return VK_ERROR_INITIALIZATION_FAILED;
    auto* s = gpu::make<VkSampler_T>();
    if (!s) return VK_ERROR_OUT_OF_HOST_MEMORY;
    s->mag_filter = pCreateInfo->magFilter;
    s->min_filter = pCreateInfo->minFilter;
    s->addr_u = pCreateInfo->addressModeU;
    s->addr_v = pCreateInfo->addressModeV;
    s->addr_w = pCreateInfo->addressModeW;
    s->compare_en = (pCreateInfo->compareEnable == VK_TRUE);
    s->compare_op = pCreateInfo->compareOp;
    *pSampler = s;
    return VK_SUCCESS;
}

void vkDestroySampler(VkDevice /*device*/, VkSampler sampler) {
    gpu::destroy(sampler);
}

VkResult vkCreateFramebuffer(VkDevice /*device*/, const VkFramebufferCreateInfo* pCreateInfo, VkFramebuffer* pFramebuffer) {
    if (!pCreateInfo || !pFramebuffer) return VK_ERROR_INITIALIZATION_FAILED;
    auto* fb = gpu::make<VkFramebuffer_T>();
    if (!fb) return VK_ERROR_OUT_OF_HOST_MEMORY;
    fb->width = pCreateInfo->width;
    fb->height = pCreateInfo->height;
    for (uint32_t i = 0u; i < pCreateInfo->attachmentCount; ++i) {
        VkImageView iv = pCreateInfo->pAttachments ? pCreateInfo->pAttachments[i] : nullptr;
        if (!iv) continue;
        if (is_depth_fmt(iv->format)) {
            fb->depth_view = iv;
        } else {
            fb->color_views.push(iv);
        }
    }
    *pFramebuffer = fb;
    return VK_SUCCESS;
}

void vkDestroyFramebuffer(VkDevice /*device*/, VkFramebuffer framebuffer) {
    gpu::destroy(framebuffer);
}

// --- Shaders, RenderPass, PipelineLayout, GraphicsPipelines ---

VkResult vkCreateShaderModule(VkDevice /*device*/, const VkShaderModuleCreateInfo* pCreateInfo, VkShaderModule* pShaderModule) {
    if (!pCreateInfo || !pShaderModule || !pCreateInfo->pCode || pCreateInfo->codeSize < 20u ||
        (pCreateInfo->codeSize & 3u) != 0u) {
        return VK_ERROR_INVALID_SHADER_NV;
    }
    if (pCreateInfo->pCode[0] != 0x07230203u) return VK_ERROR_INVALID_SHADER_NV;
    auto* sm = gpu::make<VkShaderModule_T>();
    if (!sm) return VK_ERROR_OUT_OF_HOST_MEMORY;
    const size_t nwords = pCreateInfo->codeSize >> 2;
    if (!sm->words.resize(nwords)) { gpu::destroy(sm); return VK_ERROR_OUT_OF_HOST_MEMORY; }
    __builtin_memcpy(sm->words.data(), pCreateInfo->pCode, pCreateInfo->codeSize);
    *pShaderModule = sm;
    return VK_SUCCESS;
}

void vkDestroyShaderModule(VkDevice /*device*/, VkShaderModule shaderModule) {
    gpu::destroy(shaderModule);
}

size_t vkGetShaderModuleTgsi(VkShaderModule shaderModule, char* out, size_t outCap) {
    if (!shaderModule || !out || outCap == 0u) return 0u;
    static constexpr const char kMsg[] = "SPIR-V -> gpu::shader::Module (gpu::pipe)\n";
    size_t n = sizeof(kMsg) - 1u;
    if (n >= outCap) n = outCap - 1u;
    __builtin_memcpy(out, kMsg, n);
    out[n] = '\0';
    return n;
}

VkResult vkCreateRenderPass(VkDevice /*device*/, const VkRenderPassCreateInfo* pCreateInfo, VkRenderPass* pRenderPass) {
    if (!pCreateInfo || !pRenderPass) return VK_ERROR_INITIALIZATION_FAILED;
    auto* rp = gpu::make<VkRenderPass_T>();
    if (!rp) return VK_ERROR_OUT_OF_HOST_MEMORY;
    rp->color_fmt = pCreateInfo->colorFormat;
    rp->has_depth = (pCreateInfo->hasDepth == VK_TRUE);
    *pRenderPass = rp;
    return VK_SUCCESS;
}

void vkDestroyRenderPass(VkDevice /*device*/, VkRenderPass renderPass) {
    gpu::destroy(renderPass);
}

VkResult vkCreatePipelineLayout(VkDevice /*device*/, const VkPipelineLayoutCreateInfo* pCreateInfo, VkPipelineLayout* pLayout) {
    if (!pLayout) return VK_ERROR_INITIALIZATION_FAILED;
    auto* pl = gpu::make<VkPipelineLayout_T>();
    if (!pl) return VK_ERROR_OUT_OF_HOST_MEMORY;
    pl->push_const_ranges = pCreateInfo ? pCreateInfo->pushConstantRangeCount : 0u;
    *pLayout = pl;
    return VK_SUCCESS;
}

void vkDestroyPipelineLayout(VkDevice /*device*/, VkPipelineLayout layout) {
    gpu::destroy(layout);
}

VkResult vkCreateGraphicsPipelines(VkDevice device, uint32_t createInfoCount,
                                   const VkGraphicsPipelineCreateInfo* pCreateInfos, VkPipeline* pPipelines) {
    if (!device || !pCreateInfos || !pPipelines || createInfoCount == 0u) return VK_ERROR_INITIALIZATION_FAILED;
    for (uint32_t ci = 0u; ci < createInfoCount; ++ci) {
        const auto& info = pCreateInfos[ci];
        auto* p = gpu::make<VkPipeline_T>();
        if (!p) return VK_ERROR_OUT_OF_HOST_MEMORY;

        // Compile SPIR-V stages into native gpu::pipe shaders
        for (uint32_t s = 0u; s < info.stageCount; ++s) {
            const auto& st = info.pStages[s];
            if (!st.module || st.module->words.empty()) {
                vkDestroyPipeline(device, p);
                return VK_ERROR_INVALID_SHADER_NV;
            }
            gpu::shader::SpirvOptions opt{};
            opt.stage = (st.stage == VK_SHADER_STAGE_FRAGMENT_BIT)
                            ? gpu::shader::Stage::kFragment : gpu::shader::Stage::kVertex;
            opt.entry = (st.pName && st.pName[0]) ? st.pName : "main";
            gpu::shader::Module mod{};
            gpu::shader::SpirvReflection refl{};
            gpu::shader::SpirvError err{};
            if (!gpu::shader::spirv_to_ir(st.module->words.data(), st.module->words.size(),
                                          opt, mod, &refl, &err)) {
                vkDestroyPipeline(device, p);
                return VK_ERROR_INVALID_SHADER_NV;
            }
            const uint32_t sid = upload_pipe_shader(*device, mod);
            if (sid == 0u) {
                vkDestroyPipeline(device, p);
                return VK_ERROR_OUT_OF_DEVICE_MEMORY;
            }
            if (opt.stage == gpu::shader::Stage::kVertex) {
                p->vs_id = sid;
                p->vs_refl = static_cast<gpu::shader::SpirvReflection&&>(refl);
            } else {
                p->fs_id = sid;
                p->fs_refl = static_cast<gpu::shader::SpirvReflection&&>(refl);
            }
        }

        if (info.pInputAssemblyState) {
            p->topology = info.pInputAssemblyState->topology;
            p->prim_restart = (info.pInputAssemblyState->primitiveRestartEnable == VK_TRUE);
        }
        if (info.pRasterizationState) {
            const auto& rs = *info.pRasterizationState;
            p->cull_mode = rs.cullMode;
            p->front_face = rs.frontFace;
            p->poly_mode = rs.polygonMode;
            p->depth_clamp = (rs.depthClampEnable == VK_TRUE);
            p->depth_bias = (rs.depthBiasEnable == VK_TRUE);
            p->bias_const = rs.depthBiasConstantFactor;
            p->bias_clamp = rs.depthBiasClamp;
            p->bias_slope = rs.depthBiasSlopeFactor;
            p->line_width = rs.lineWidth > 0.0f ? rs.lineWidth : 1.0f;
        }
        if (info.pDepthStencilState) {
            const auto& ds = *info.pDepthStencilState;
            p->depth_test = (ds.depthTestEnable == VK_TRUE);
            p->depth_write = (ds.depthWriteEnable == VK_TRUE);
            p->depth_cmp = ds.depthCompareOp;
            p->stencil_test = (ds.stencilTestEnable == VK_TRUE);
            p->stencil_front = ds.front;
            p->stencil_back = ds.back;
        }
        if (info.pColorBlendState) {
            const auto& cb = *info.pColorBlendState;
            for (uint32_t i = 0u; i < 4u; ++i) p->blend_const[i] = cb.blendConstants[i];
            for (uint32_t i = 0u; i < cb.attachmentCount; ++i) {
                p->blends.push(cb.pAttachments[i]);
            }
        }
        if (p->blends.empty()) {
            VkPipelineColorBlendAttachmentState def{};
            def.blendEnable = VK_FALSE;
            def.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
            def.dstColorBlendFactor = VK_BLEND_FACTOR_ZERO;
            def.colorBlendOp = VK_BLEND_OP_ADD;
            def.colorWriteMask = 0xFu;
            p->blends.push(def);
        }
        if (info.pVertexInputState) {
            const auto& vi = *info.pVertexInputState;
            for (uint32_t i = 0u; i < vi.vertexBindingDescriptionCount; ++i) {
                p->vb_descs.push(vi.pVertexBindingDescriptions[i]);
            }
            for (uint32_t i = 0u; i < vi.vertexAttributeDescriptionCount; ++i) {
                p->va_descs.push(vi.pVertexAttributeDescriptions[i]);
            }
        }
        pPipelines[ci] = p;
    }
    return VK_SUCCESS;
}

void vkDestroyPipeline(VkDevice device, VkPipeline pipeline) {
    if (!pipeline) return;
    if (device && device->active) {
        emit_pipe_shader_destroy(*device, pipeline->vs_id);
        emit_pipe_shader_destroy(*device, pipeline->fs_id);
    }
    gpu::destroy(pipeline);
}

// --- Descriptors, Fences & Semaphores ---

VkResult vkCreateDescriptorSetLayout(VkDevice /*device*/, const VkDescriptorSetLayoutCreateInfo* pCreateInfo,
                                     VkDescriptorSetLayout* pLayout) {
    if (!pLayout) return VK_ERROR_INITIALIZATION_FAILED;
    auto* l = gpu::make<VkDescriptorSetLayout_T>();
    if (!l) return VK_ERROR_OUT_OF_HOST_MEMORY;
    l->binding_count = pCreateInfo ? pCreateInfo->bindingCount : 0u;
    *pLayout = l;
    return VK_SUCCESS;
}

void vkDestroyDescriptorSetLayout(VkDevice /*device*/, VkDescriptorSetLayout layout) { gpu::destroy(layout); }

VkResult vkCreateDescriptorPool(VkDevice /*device*/, const VkDescriptorPoolCreateInfo* pCreateInfo,
                                VkDescriptorPool* pPool) {
    if (!pPool) return VK_ERROR_INITIALIZATION_FAILED;
    auto* pool = gpu::make<VkDescriptorPool_T>();
    if (!pool) return VK_ERROR_OUT_OF_HOST_MEMORY;
    pool->max_sets = pCreateInfo ? pCreateInfo->maxSets : 0u;
    *pPool = pool;
    return VK_SUCCESS;
}

void vkDestroyDescriptorPool(VkDevice /*device*/, VkDescriptorPool pool) { gpu::destroy(pool); }

VkResult vkAllocateDescriptorSets(VkDevice /*device*/, const VkDescriptorSetAllocateInfo* pAllocateInfo,
                                  VkDescriptorSet* pSets) {
    if (!pAllocateInfo || !pSets) return VK_ERROR_INITIALIZATION_FAILED;
    for (uint32_t i = 0u; i < pAllocateInfo->descriptorSetCount; ++i) {
        auto* ds = gpu::make<VkDescriptorSet_T>();
        if (!ds) return VK_ERROR_OUT_OF_HOST_MEMORY;
        pSets[i] = ds;
    }
    return VK_SUCCESS;
}

void vkUpdateDescriptorSets(VkDevice /*device*/, uint32_t writeCount, const VkWriteDescriptorSet* pWrites) {
    if (!pWrites) return;
    for (uint32_t i = 0u; i < writeCount; ++i) {
        const auto& w = pWrites[i];
        if (!w.dstSet) continue;
        VkDescBinding* slot = nullptr;
        for (size_t k = 0u; k < w.dstSet->bindings.size(); ++k) {
            if (w.dstSet->bindings[k].binding == w.dstBinding) {
                slot = &w.dstSet->bindings[k];
                break;
            }
        }
        if (!slot) {
            if (!w.dstSet->bindings.push(VkDescBinding{})) continue;
            slot = &w.dstSet->bindings.back();
        }
        slot->binding = w.dstBinding;
        slot->type = w.descriptorType;
        if (w.pImageInfo) {
            slot->image = w.pImageInfo->image;
            slot->sampler = w.pImageInfo->sampler;
        }
        if (w.pBufferInfo) {
            slot->buffer = w.pBufferInfo->buffer;
            slot->buf_offset = w.pBufferInfo->offset;
            slot->buf_range = w.pBufferInfo->range;
        }
    }
}

VkResult vkCreateFence(VkDevice /*device*/, const VkFenceCreateInfo* pCreateInfo, VkFence* pFence) {
    if (!pFence) return VK_ERROR_INITIALIZATION_FAILED;
    auto* f = gpu::make<VkFence_T>();
    if (!f) return VK_ERROR_OUT_OF_HOST_MEMORY;
    f->signaled = pCreateInfo && ((pCreateInfo->flags & 1u) != 0u);
    *pFence = f;
    return VK_SUCCESS;
}

void vkDestroyFence(VkDevice /*device*/, VkFence fence) { gpu::destroy(fence); }

VkResult vkWaitForFences(VkDevice device, uint32_t fenceCount, const VkFence* pFences,
                         VkBool32 /*waitAll*/, uint64_t /*timeout*/) {
    if (device && device->active) cs_flush(*device);
    if (pFences) {
        for (uint32_t i = 0u; i < fenceCount; ++i) {
            if (pFences[i]) pFences[i]->signaled = true;
        }
    }
    return VK_SUCCESS;
}

VkResult vkResetFences(VkDevice /*device*/, uint32_t fenceCount, const VkFence* pFences) {
    if (pFences) {
        for (uint32_t i = 0u; i < fenceCount; ++i) {
            if (pFences[i]) pFences[i]->signaled = false;
        }
    }
    return VK_SUCCESS;
}

VkResult vkCreateSemaphore(VkDevice /*device*/, const VkSemaphoreCreateInfo* /*pCreateInfo*/, VkSemaphore* pSemaphore) {
    if (!pSemaphore) return VK_ERROR_INITIALIZATION_FAILED;
    auto* s = gpu::make<VkSemaphore_T>();
    if (!s) return VK_ERROR_OUT_OF_HOST_MEMORY;
    *pSemaphore = s;
    return VK_SUCCESS;
}

void vkDestroySemaphore(VkDevice /*device*/, VkSemaphore semaphore) { gpu::destroy(semaphore); }

// --- Command Pools & Command Buffers ---

VkResult vkCreateCommandPool(VkDevice /*device*/, const VkCommandPoolCreateInfo* pCreateInfo, VkCommandPool* pPool) {
    if (!pPool) return VK_ERROR_INITIALIZATION_FAILED;
    auto* cp = gpu::make<VkCommandPool_T>();
    if (!cp) return VK_ERROR_OUT_OF_HOST_MEMORY;
    cp->queue_family = pCreateInfo ? pCreateInfo->queueFamilyIndex : 0u;
    *pPool = cp;
    return VK_SUCCESS;
}

void vkDestroyCommandPool(VkDevice /*device*/, VkCommandPool pool) { gpu::destroy(pool); }

VkResult vkAllocateCommandBuffers(VkDevice device, const VkCommandBufferAllocateInfo* pAllocateInfo,
                                  VkCommandBuffer* pCmdBufs) {
    if (!device || !pAllocateInfo || !pCmdBufs) return VK_ERROR_INITIALIZATION_FAILED;
    for (uint32_t i = 0u; i < pAllocateInfo->commandBufferCount; ++i) {
        auto* cb = gpu::make<VkCommandBuffer_T>();
        if (!cb) return VK_ERROR_OUT_OF_HOST_MEMORY;
        cb->dev = device;
        pCmdBufs[i] = cb;
    }
    return VK_SUCCESS;
}

void vkFreeCommandBuffers(VkDevice /*device*/, VkCommandPool /*commandPool*/, uint32_t commandBufferCount,
                          const VkCommandBuffer* pCommandBuffers) {
    if (!pCommandBuffers) return;
    for (uint32_t i = 0u; i < commandBufferCount; ++i) gpu::destroy(pCommandBuffers[i]);
}

VkResult vkResetCommandBuffer(VkCommandBuffer cmdBuf, VkFlags /*flags*/) {
    if (!cmdBuf) return VK_ERROR_INITIALIZATION_FAILED;
    cmdBuf->cmds.clear();
    return VK_SUCCESS;
}

VkResult vkBeginCommandBuffer(VkCommandBuffer cmdBuf, const VkCommandBufferBeginInfo* /*pBeginInfo*/) {
    if (!cmdBuf) return VK_ERROR_INITIALIZATION_FAILED;
    cmdBuf->cmds.clear();
    return VK_SUCCESS;
}

VkResult vkEndCommandBuffer(VkCommandBuffer cmdBuf) {
    return cmdBuf ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED;
}

void vkCmdBeginRenderPass(VkCommandBuffer cmdBuf, const VkRenderPassBeginInfo* pBeginInfo, VkSubpassContents /*contents*/) {
    if (!cmdBuf || !pBeginInfo) return;
    VkCmd c{};
    c.kind = VkCmdKind::kBeginRenderPass;
    c.rp.fb = pBeginInfo->framebuffer;
    c.rp.area = pBeginInfo->renderArea;
    c.rp.clear_count = pBeginInfo->clearValueCount;
    c.rp.has_depth = pBeginInfo->renderPass ? pBeginInfo->renderPass->has_depth : false;
    c.rp.clear_depth = 1.0f;
    c.rp.clear_stencil = 0u;
    if (pBeginInfo->clearValueCount >= 1u && pBeginInfo->pClearValues) {
        for (uint32_t i = 0u; i < 4u; ++i) c.rp.clear_rgba[i] = pBeginInfo->pClearValues[0].color.float32[i];
    }
    if (pBeginInfo->clearValueCount >= 2u && pBeginInfo->pClearValues) {
        c.rp.clear_depth = pBeginInfo->pClearValues[1].depthStencil.depth;
        c.rp.clear_stencil = pBeginInfo->pClearValues[1].depthStencil.stencil;
    }
    cmdBuf->cmds.push(c);
}

void vkCmdEndRenderPass(VkCommandBuffer cmdBuf) {
    if (!cmdBuf) return;
    VkCmd c{};
    c.kind = VkCmdKind::kEndRenderPass;
    cmdBuf->cmds.push(c);
}

void vkCmdBindPipeline(VkCommandBuffer cmdBuf, VkPipelineBindPoint /*bindPoint*/, VkPipeline pipeline) {
    if (!cmdBuf || !pipeline) return;
    VkCmd c{};
    c.kind = VkCmdKind::kBindPipeline;
    c.bind_pipe.pipe = pipeline;
    cmdBuf->cmds.push(c);
}

void vkCmdBindDescriptorSets(VkCommandBuffer cmdBuf, VkPipelineBindPoint /*bindPoint*/, VkPipelineLayout /*layout*/,
                             uint32_t firstSet, uint32_t setCount, const VkDescriptorSet* pSets) {
    if (!cmdBuf || !pSets || setCount == 0u) return;
    VkCmd c{};
    c.kind = VkCmdKind::kBindDescSets;
    c.bind_desc.first_set = firstSet;
    c.bind_desc.count = (setCount > 4u) ? 4u : setCount;
    for (uint32_t i = 0u; i < c.bind_desc.count; ++i) c.bind_desc.sets[i] = pSets[i];
    cmdBuf->cmds.push(c);
}

void vkCmdSetViewport(VkCommandBuffer cmdBuf, uint32_t /*firstViewport*/, uint32_t viewportCount,
                      const VkViewport* pViewports) {
    if (!cmdBuf || !pViewports || viewportCount == 0u) return;
    VkCmd c{};
    c.kind = VkCmdKind::kSetViewport;
    c.vp.vp = pViewports[0];
    cmdBuf->cmds.push(c);
}

void vkCmdSetScissor(VkCommandBuffer cmdBuf, uint32_t /*firstScissor*/, uint32_t scissorCount,
                     const VkRect2D* pScissors) {
    if (!cmdBuf || !pScissors || scissorCount == 0u) return;
    VkCmd c{};
    c.kind = VkCmdKind::kSetScissor;
    c.sc.sc = pScissors[0];
    cmdBuf->cmds.push(c);
}

void vkCmdPushConstants(VkCommandBuffer cmdBuf, VkPipelineLayout /*layout*/, VkFlags stageFlags,
                        uint32_t offset, uint32_t size, const void* pValues) {
    if (!cmdBuf || !pValues || size == 0u) return;
    const uint8_t* src = static_cast<const uint8_t*>(pValues);
    uint32_t pos = 0u;
    while (pos < size) {
        const uint32_t chunk = (size - pos > 128u) ? 128u : (size - pos);
        VkCmd c{};
        c.kind = VkCmdKind::kPushConstants;
        c.push.stages = stageFlags;
        c.push.offset = offset + pos;
        c.push.size = chunk;
        __builtin_memcpy(c.push.data, src + pos, chunk);
        cmdBuf->cmds.push(c);
        pos += chunk;
    }
}

void vkCmdBindVertexBuffers(VkCommandBuffer cmdBuf, uint32_t firstBinding, uint32_t bindingCount,
                            const VkBuffer* pBuffers, const VkDeviceSize* pOffsets) {
    if (!cmdBuf || !pBuffers) return;
    for (uint32_t i = 0u; i < bindingCount; ++i) {
        VkCmd c{};
        c.kind = VkCmdKind::kBindVertexBuf;
        c.bind_vb.slot = firstBinding + i;
        c.bind_vb.buf = pBuffers[i];
        c.bind_vb.offset = pOffsets ? pOffsets[i] : 0u;
        cmdBuf->cmds.push(c);
    }
}

void vkCmdBindIndexBuffer(VkCommandBuffer cmdBuf, VkBuffer buffer, VkDeviceSize offset, VkIndexType indexType) {
    if (!cmdBuf || !buffer) return;
    VkCmd c{};
    c.kind = VkCmdKind::kBindIndexBuf;
    c.bind_ib.buf = buffer;
    c.bind_ib.offset = offset;
    c.bind_ib.type = indexType;
    cmdBuf->cmds.push(c);
}

void vkCmdCopyBuffer(VkCommandBuffer cmdBuf, VkBuffer srcBuffer, VkBuffer dstBuffer,
                     uint32_t regionCount, const VkBufferCopy* pRegions) {
    if (!cmdBuf || !srcBuffer || !dstBuffer || !pRegions) return;
    for (uint32_t i = 0u; i < regionCount; ++i) {
        VkCmd c{};
        c.kind = VkCmdKind::kCopyBuffer;
        c.copy_buf.src = srcBuffer;
        c.copy_buf.dst = dstBuffer;
        c.copy_buf.src_off = pRegions[i].srcOffset;
        c.copy_buf.dst_off = pRegions[i].dstOffset;
        c.copy_buf.size = pRegions[i].size;
        cmdBuf->cmds.push(c);
    }
}

void vkCmdCopyBufferToImage(VkCommandBuffer cmdBuf, VkBuffer srcBuffer, VkImage dstImage,
                            uint32_t regionCount, const VkBufferImageCopy* pRegions) {
    if (!cmdBuf || !srcBuffer || !dstImage || !pRegions) return;
    for (uint32_t i = 0u; i < regionCount; ++i) {
        VkCmd c{};
        c.kind = VkCmdKind::kCopyBufToImg;
        c.copy_img.src = srcBuffer;
        c.copy_img.dst = dstImage;
        c.copy_img.src_off = pRegions[i].bufferOffset;
        c.copy_img.w = pRegions[i].imageExtent.width;
        c.copy_img.h = pRegions[i].imageExtent.height;
        cmdBuf->cmds.push(c);
    }
}

void vkCmdBlitImage(VkCommandBuffer cmdBuf, VkImage srcImage, VkImage dstImage,
                    uint32_t regionCount, const VkImageBlit* pRegions, VkFilter filter) {
    if (!cmdBuf || !srcImage || !dstImage || !pRegions) return;
    for (uint32_t i = 0u; i < regionCount; ++i) {
        VkCmd c{};
        c.kind = VkCmdKind::kBlitImage;
        c.blit.src = srcImage;
        c.blit.dst = dstImage;
        c.blit.sx0 = pRegions[i].srcOffsets[0][0];
        c.blit.sy0 = pRegions[i].srcOffsets[0][1];
        c.blit.sx1 = pRegions[i].srcOffsets[1][0];
        c.blit.sy1 = pRegions[i].srcOffsets[1][1];
        c.blit.dx0 = pRegions[i].dstOffsets[0][0];
        c.blit.dy0 = pRegions[i].dstOffsets[0][1];
        c.blit.dx1 = pRegions[i].dstOffsets[1][0];
        c.blit.dy1 = pRegions[i].dstOffsets[1][1];
        c.blit.filter = filter;
        cmdBuf->cmds.push(c);
    }
}

void vkCmdPipelineBarrier(VkCommandBuffer /*cmdBuf*/, VkFlags /*srcStageMask*/, VkFlags /*dstStageMask*/) {
    // Pipe commands are ordered in-stream by gpu-srv
}

void vkCmdDraw(VkCommandBuffer cmdBuf, uint32_t vertexCount, uint32_t instanceCount,
               uint32_t firstVertex, uint32_t firstInstance) {
    if (!cmdBuf || vertexCount == 0u || instanceCount == 0u) return;
    VkCmd c{};
    c.kind = VkCmdKind::kDraw;
    c.draw.count = vertexCount;
    c.draw.instances = instanceCount;
    c.draw.first = firstVertex;
    c.draw.first_inst = firstInstance;
    cmdBuf->cmds.push(c);
}

void vkCmdDrawIndexed(VkCommandBuffer cmdBuf, uint32_t indexCount, uint32_t instanceCount,
                      uint32_t firstIndex, int32_t vertexOffset, uint32_t firstInstance) {
    if (!cmdBuf || indexCount == 0u || instanceCount == 0u) return;
    VkCmd c{};
    c.kind = VkCmdKind::kDrawIndexed;
    c.draw_idx.count = indexCount;
    c.draw_idx.instances = instanceCount;
    c.draw_idx.first_idx = firstIndex;
    c.draw_idx.vtx_off = vertexOffset;
    c.draw_idx.first_inst = firstInstance;
    cmdBuf->cmds.push(c);
}

// --- Queue Submission (executes recorded commands directly on gpu::pipe) ---

VkResult vkQueueSubmit(VkQueue queue, uint32_t submitCount, const VkSubmitInfo* pSubmits, VkFence fence) {
    if (!queue || !queue->dev) return VK_ERROR_DEVICE_LOST;
    VkDevice_T& d = *queue->dev;

    VkPipeline cur_pipe = nullptr;
    VkBuffer   bound_vb[16]{};
    VkDeviceSize bound_vb_off[16]{};
    uint32_t   bound_vb_mask = 0u;
    VkBuffer   bound_ib = nullptr;
    VkDeviceSize bound_ib_off = 0u;
    VkIndexType bound_ib_type = VK_INDEX_TYPE_UINT16;
    VkDescriptorSet bound_sets[4]{};
    uint32_t   bound_first_set = 0u, bound_set_count = 0u;
    bool       push_dirty = false;
    bool       desc_dirty = false;
    bool       vb_dirty = false;
    bool       ib_dirty = false;

    auto flush_draw_bindings = [&]() {
        if (!cur_pipe) return;
        if (vb_dirty) {
            for (size_t i = 0u; i < cur_pipe->vb_descs.size(); ++i) {
                const auto& vd = cur_pipe->vb_descs[i];
                if (vd.binding >= 16u || !((bound_vb_mask >> vd.binding) & 1u)) continue;
                VkBuffer vb = bound_vb[vd.binding];
                if (!vb || !vb->mem) continue;
                sync_mem_to_gpu(d, vb->mem);
                const uint32_t off = static_cast<uint32_t>(vb->mem_off + bound_vb_off[vd.binding]);
                const uint32_t div = (vd.inputRate == VK_VERTEX_INPUT_RATE_INSTANCE) ? 1u : 0u;
                const uint32_t w[6] = {
                    abi::gpu_cmd_hdr(GpuCmdOp::kPipeSetVertexBuffer, 6u),
                    vd.binding, vb->mem->gem_handle, off, vd.stride, div,
                };
                cs_push_words(d, w, 6u);
            }
            vb_dirty = false;
        }
        if (ib_dirty && bound_ib && bound_ib->mem) {
            sync_mem_to_gpu(d, bound_ib->mem);
            const uint32_t idx_bytes = (bound_ib_type == VK_INDEX_TYPE_UINT32) ? 4u : 2u;
            const uint32_t restart_idx = (idx_bytes == 4u) ? 0xFFFFFFFFu : 0xFFFFu;
            const uint32_t w[6] = {
                abi::gpu_cmd_hdr(GpuCmdOp::kPipeSetIndexBuffer, 6u),
                bound_ib->mem->gem_handle,
                static_cast<uint32_t>(bound_ib->mem_off + bound_ib_off),
                idx_bytes,
                cur_pipe->prim_restart ? 1u : 0u,
                restart_idx,
            };
            cs_push_words(d, w, 6u);
            ib_dirty = false;
        }
        if (push_dirty && d.push_max_bytes > 0u) {
            const uint32_t sz = (d.push_max_bytes + 15u) & ~15u;
            if (cur_pipe->vs_refl.push_constant_size > 0u) {
                const uint32_t a[3] = {0u, 0u, sz};
                cs_push_data(d, GpuCmdOp::kPipeSetConstants, a, 3u, d.push_buf, sz);
            }
            if (cur_pipe->fs_refl.push_constant_size > 0u) {
                const uint32_t a[3] = {1u, 0u, sz};
                cs_push_data(d, GpuCmdOp::kPipeSetConstants, a, 3u, d.push_buf, sz);
            }
            push_dirty = false;
        }
        if (desc_dirty && bound_set_count > 0u) {
            bind_stage_descriptors(d, 0u, cur_pipe->vs_refl, bound_sets, bound_first_set, bound_set_count);
            bind_stage_descriptors(d, 1u, cur_pipe->fs_refl, bound_sets, bound_first_set, bound_set_count);
            desc_dirty = false;
        }
    };

    for (uint32_t si = 0u; si < submitCount; ++si) {
        const auto& sub = pSubmits[si];
        for (uint32_t ci = 0u; ci < sub.commandBufferCount; ++ci) {
            VkCommandBuffer cb = sub.pCommandBuffers[ci];
            if (!cb) continue;
            for (size_t k = 0u; k < cb->cmds.size(); ++k) {
                const VkCmd& c = cb->cmds[k];
                switch (c.kind) {
                    case VkCmdKind::kBeginRenderPass: {
                        uint32_t ncolor = 0u;
                        uint32_t col_h[8]{};
                        uint32_t zs_h = abi::kPipeNone;
                        uint32_t fb_w = d.swapchain.width;
                        uint32_t fb_h = d.swapchain.height;
                        if (c.rp.fb && !c.rp.fb->color_views.empty()) {
                            ncolor = static_cast<uint32_t>(c.rp.fb->color_views.size());
                            if (ncolor > 8u) ncolor = 8u;
                            for (uint32_t i = 0u; i < ncolor; ++i) {
                                col_h[i] = c.rp.fb->color_views[i]->image->gem_handle;
                            }
                            if (c.rp.fb->depth_view && c.rp.fb->depth_view->image) {
                                zs_h = c.rp.fb->depth_view->image->gem_handle;
                            }
                            fb_w = c.rp.fb->width;
                            fb_h = c.rp.fb->height;
                        } else if (d.swapchain.active) {
                            ncolor = 1u;
                            col_h[0] = d.swapchain.bo[d.swapchain.cur_buf];
                            if (c.rp.has_depth && d.swapchain.z_bo != 0u) zs_h = d.swapchain.z_bo;
                        }

                        uint32_t tw[5u + 8u * 3u]{};
                        const uint32_t nwords = 5u + ncolor * 3u;
                        tw[0] = abi::gpu_cmd_hdr(GpuCmdOp::kPipeSetTargets, static_cast<uint16_t>(nwords));
                        tw[1] = ncolor;
                        tw[2] = zs_h;
                        tw[3] = 0u;
                        tw[4] = 0u;
                        for (uint32_t i = 0u; i < ncolor; ++i) {
                            tw[5u + i * 3u + 0u] = col_h[i];
                            tw[5u + i * 3u + 1u] = 0u;
                            tw[5u + i * 3u + 2u] = 0u;
                        }
                        cs_push_words(d, tw, nwords);

                        // Default viewport + scissor to renderArea (or FB)
                        const uint32_t rw = c.rp.area.extent.width > 0u ? c.rp.area.extent.width : fb_w;
                        const uint32_t rh = c.rp.area.extent.height > 0u ? c.rp.area.extent.height : fb_h;
                        const uint32_t sw[6] = {
                            abi::gpu_cmd_hdr(GpuCmdOp::kPipeSetScissor, 6u),
                            1u,
                            static_cast<uint32_t>(c.rp.area.offset.x < 0 ? 0 : c.rp.area.offset.x),
                            static_cast<uint32_t>(c.rp.area.offset.y < 0 ? 0 : c.rp.area.offset.y),
                            rw, rh,
                        };
                        cs_push_words(d, sw, 6u);

                        if (c.rp.clear_count > 0u) {
                            uint32_t cmask = abi::kPipeClearNoMasks | abi::kPipeClearColor;
                            if (c.rp.clear_count >= 2u && zs_h != abi::kPipeNone) {
                                cmask |= abi::kPipeClearDepth | abi::kPipeClearStencil;
                            }
                            const uint32_t cw[8] = {
                                abi::gpu_cmd_hdr(GpuCmdOp::kPipeClear, 8u),
                                cmask,
                                f32_bits(c.rp.clear_rgba[0]), f32_bits(c.rp.clear_rgba[1]),
                                f32_bits(c.rp.clear_rgba[2]), f32_bits(c.rp.clear_rgba[3]),
                                f32_bits(c.rp.clear_depth), c.rp.clear_stencil & 0xFFu,
                            };
                            cs_push_words(d, cw, 8u);
                        }
                        break;
                    }
                    case VkCmdKind::kEndRenderPass:
                        break;
                    case VkCmdKind::kBindPipeline: {
                        cur_pipe = c.bind_pipe.pipe;
                        if (!cur_pipe) break;
                        const uint32_t shw[3] = {
                            abi::gpu_cmd_hdr(GpuCmdOp::kPipeBindShaders, 3u),
                            cur_pipe->vs_id, cur_pipe->fs_id,
                        };
                        cs_push_words(d, shw, 3u);

                        // Raster state (Vulkan: HalfZ + FlatFirst)
                        uint32_t rs_flags = abi::kPipeRsClipHalfZ | abi::kPipeRsFlatFirst;
                        if (cur_pipe->front_face == VK_FRONT_FACE_COUNTER_CLOCKWISE) rs_flags |= abi::kPipeRsFrontCcw;
                        if (cur_pipe->depth_clamp) rs_flags |= abi::kPipeRsDepthClamp;
                        if (cur_pipe->depth_bias)  rs_flags |= abi::kPipeRsOffsetFill;
                        const uint32_t pm = static_cast<uint32_t>(map_poly(cur_pipe->poly_mode));
                        const uint32_t rsw[12] = {
                            abi::gpu_cmd_hdr(GpuCmdOp::kPipeSetRaster, 12u),
                            rs_flags,
                            static_cast<uint32_t>(map_cull(cur_pipe->cull_mode)),
                            pm, pm,
                            f32_bits(cur_pipe->bias_slope), f32_bits(cur_pipe->bias_const),
                            f32_bits(cur_pipe->bias_clamp),
                            f32_bits(1.0f), f32_bits(cur_pipe->line_width),
                            0u,
                        };
                        cs_push_words(d, rsw, 12u);

                        // Depth/Stencil state
                        uint32_t ds_flags = 0u;
                        if (cur_pipe->depth_test)   ds_flags |= abi::kPipeDsDepthTest;
                        if (cur_pipe->depth_write)  ds_flags |= abi::kPipeDsDepthWrite;
                        if (cur_pipe->stencil_test) ds_flags |= abi::kPipeDsStencil;
                        uint32_t dsw[17]{};
                        dsw[0] = abi::gpu_cmd_hdr(GpuCmdOp::kPipeSetDepthStencil, 17u);
                        dsw[1] = ds_flags;
                        dsw[2] = static_cast<uint32_t>(map_cmp(cur_pipe->depth_cmp));
                        emit_stencil_words(dsw + 3u, cur_pipe->stencil_front);
                        emit_stencil_words(dsw + 10u, cur_pipe->stencil_back);
                        cs_push_words(d, dsw, 17u);

                        // Blend state
                        for (size_t i = 0u; i < cur_pipe->blends.size(); ++i) {
                            const auto& b = cur_pipe->blends[i];
                            const uint32_t bw[10] = {
                                abi::gpu_cmd_hdr(GpuCmdOp::kPipeSetBlend, 10u),
                                static_cast<uint32_t>(i),
                                (b.blendEnable == VK_TRUE) ? 1u : 0u,
                                static_cast<uint32_t>(map_blend_factor(b.srcColorBlendFactor)),
                                static_cast<uint32_t>(map_blend_factor(b.dstColorBlendFactor)),
                                static_cast<uint32_t>(map_blend_eq(b.colorBlendOp)),
                                static_cast<uint32_t>(map_blend_factor(b.srcAlphaBlendFactor)),
                                static_cast<uint32_t>(map_blend_factor(b.dstAlphaBlendFactor)),
                                static_cast<uint32_t>(map_blend_eq(b.alphaBlendOp)),
                                b.colorWriteMask & 0xFu,
                            };
                            cs_push_words(d, bw, 10u);
                        }
                        const uint32_t bcw[5] = {
                            abi::gpu_cmd_hdr(GpuCmdOp::kPipeSetBlendColor, 5u),
                            f32_bits(cur_pipe->blend_const[0]), f32_bits(cur_pipe->blend_const[1]),
                            f32_bits(cur_pipe->blend_const[2]), f32_bits(cur_pipe->blend_const[3]),
                        };
                        cs_push_words(d, bcw, 5u);

                        // Vertex attribute layout
                        const uint32_t nattr = static_cast<uint32_t>(cur_pipe->va_descs.size());
                        gpu::Vec<uint32_t> vaw;
                        if (vaw.resize(2u + nattr * 4u)) {
                            vaw[0] = abi::gpu_cmd_hdr(GpuCmdOp::kPipeSetVertexAttribs, static_cast<uint16_t>(vaw.size()));
                            vaw[1] = nattr;
                            for (uint32_t i = 0u; i < nattr; ++i) {
                                const auto& a = cur_pipe->va_descs[i];
                                vaw[2u + i * 4u + 0u] = a.location;
                                vaw[2u + i * 4u + 1u] = a.binding;
                                vaw[2u + i * 4u + 2u] = static_cast<uint32_t>(map_vk_fmt(a.format));
                                vaw[2u + i * 4u + 3u] = a.offset;
                            }
                            cs_push_words(d, vaw.data(), vaw.size());
                        }
                        vb_dirty = true;
                        ib_dirty = true;
                        push_dirty = true;
                        desc_dirty = true;
                        break;
                    }
                    case VkCmdKind::kBindDescSets: {
                        bound_first_set = c.bind_desc.first_set;
                        bound_set_count = c.bind_desc.count;
                        for (uint32_t i = 0u; i < bound_set_count; ++i) bound_sets[i] = c.bind_desc.sets[i];
                        desc_dirty = true;
                        break;
                    }
                    case VkCmdKind::kSetViewport: {
                        const uint32_t vpw[7] = {
                            abi::gpu_cmd_hdr(GpuCmdOp::kPipeSetViewport, 7u),
                            f32_bits(c.vp.vp.x), f32_bits(c.vp.vp.y),
                            f32_bits(c.vp.vp.width), f32_bits(c.vp.vp.height),
                            f32_bits(c.vp.vp.minDepth), f32_bits(c.vp.vp.maxDepth),
                        };
                        cs_push_words(d, vpw, 7u);
                        break;
                    }
                    case VkCmdKind::kSetScissor: {
                        const uint32_t sw[6] = {
                            abi::gpu_cmd_hdr(GpuCmdOp::kPipeSetScissor, 6u),
                            1u,
                            static_cast<uint32_t>(c.sc.sc.offset.x < 0 ? 0 : c.sc.sc.offset.x),
                            static_cast<uint32_t>(c.sc.sc.offset.y < 0 ? 0 : c.sc.sc.offset.y),
                            c.sc.sc.extent.width, c.sc.sc.extent.height,
                        };
                        cs_push_words(d, sw, 6u);
                        break;
                    }
                    case VkCmdKind::kPushConstants: {
                        if (c.push.offset < sizeof(d.push_buf)) {
                            uint32_t n = c.push.size;
                            if (c.push.offset + n > sizeof(d.push_buf)) n = static_cast<uint32_t>(sizeof(d.push_buf)) - c.push.offset;
                            __builtin_memcpy(d.push_buf + c.push.offset, c.push.data, n);
                            if (c.push.offset + n > d.push_max_bytes) d.push_max_bytes = c.push.offset + n;
                            push_dirty = true;
                        }
                        break;
                    }
                    case VkCmdKind::kBindVertexBuf: {
                        if (c.bind_vb.slot < 16u) {
                            bound_vb[c.bind_vb.slot] = c.bind_vb.buf;
                            bound_vb_off[c.bind_vb.slot] = c.bind_vb.offset;
                            bound_vb_mask |= (1u << c.bind_vb.slot);
                            vb_dirty = true;
                        }
                        break;
                    }
                    case VkCmdKind::kBindIndexBuf: {
                        bound_ib = c.bind_ib.buf;
                        bound_ib_off = c.bind_ib.offset;
                        bound_ib_type = c.bind_ib.type;
                        ib_dirty = true;
                        break;
                    }
                    case VkCmdKind::kCopyBuffer: {
                        if (!c.copy_buf.src || !c.copy_buf.dst || !c.copy_buf.src->mem || !c.copy_buf.dst->mem) break;
                        sync_mem_to_gpu(d, c.copy_buf.src->mem);
                        sync_mem_to_gpu(d, c.copy_buf.dst->mem);
                        const uint32_t w[6] = {
                            abi::gpu_cmd_hdr(GpuCmdOp::kPipeCopyBuffer, 6u),
                            c.copy_buf.dst->mem->gem_handle,
                            static_cast<uint32_t>(c.copy_buf.dst->mem_off + c.copy_buf.dst_off),
                            c.copy_buf.src->mem->gem_handle,
                            static_cast<uint32_t>(c.copy_buf.src->mem_off + c.copy_buf.src_off),
                            static_cast<uint32_t>(c.copy_buf.size),
                        };
                        cs_push_words(d, w, 6u);
                        // Also keep CPU shadow coherent for host-visible readbacks
                        if (c.copy_buf.src->mem->ptr && c.copy_buf.dst->mem->ptr) {
                            __builtin_memcpy(c.copy_buf.dst->mem->ptr + c.copy_buf.dst->mem_off + c.copy_buf.dst_off,
                                             c.copy_buf.src->mem->ptr + c.copy_buf.src->mem_off + c.copy_buf.src_off,
                                             static_cast<size_t>(c.copy_buf.size));
                        }
                        break;
                    }
                    case VkCmdKind::kCopyBufToImg: {
                        if (!c.copy_img.src || !c.copy_img.dst || !c.copy_img.src->mem || !c.copy_img.src->mem->ptr) break;
                        const uint32_t bpp = vk_fmt_bpp(c.copy_img.dst->format);
                        const uint32_t w = c.copy_img.w ? c.copy_img.w : c.copy_img.dst->width;
                        const uint32_t h = c.copy_img.h ? c.copy_img.h : c.copy_img.dst->height;
                        const uint32_t row_bytes = w * bpp;
                        const uint32_t rows_per_chunk = (row_bytes > 0u && row_bytes <= kVkMaxChunk)
                                                            ? static_cast<uint32_t>(kVkMaxChunk / row_bytes) : 1u;
                        const uint8_t* src8 = c.copy_img.src->mem->ptr + c.copy_img.src->mem_off + c.copy_img.src_off;
                        for (uint32_t y = 0u; y < h; y += rows_per_chunk) {
                            const uint32_t rh = (y + rows_per_chunk <= h) ? rows_per_chunk : (h - y);
                            const uint32_t a[7] = {c.copy_img.dst->gem_handle, 0u, 0u, 0u, y, w, rh};
                            cs_push_data(d, GpuCmdOp::kTexWrite, a, 7u, src8 + static_cast<size_t>(y) * row_bytes,
                                         static_cast<size_t>(rh) * row_bytes);
                        }
                        break;
                    }
                    case VkCmdKind::kBlitImage: {
                        if (!c.blit.src || !c.blit.dst) break;
                        const uint32_t bw[16] = {
                            abi::gpu_cmd_hdr(GpuCmdOp::kPipeBlit, 16u),
                            c.blit.dst->gem_handle, 0u, 0u,
                            static_cast<uint32_t>(c.blit.dx0), static_cast<uint32_t>(c.blit.dy0),
                            static_cast<uint32_t>(c.blit.dx1 - c.blit.dx0),
                            static_cast<uint32_t>(c.blit.dy1 - c.blit.dy0),
                            c.blit.src->gem_handle, 0u, 0u,
                            static_cast<uint32_t>(c.blit.sx0), static_cast<uint32_t>(c.blit.sy0),
                            static_cast<uint32_t>(c.blit.sx1 - c.blit.sx0),
                            static_cast<uint32_t>(c.blit.sy1 - c.blit.sy0),
                            static_cast<uint32_t>(map_filter(c.blit.filter)),
                        };
                        cs_push_words(d, bw, 16u);
                        break;
                    }
                    case VkCmdKind::kDraw: {
                        flush_draw_bindings();
                        if (!cur_pipe) break;
                        const uint32_t dw[6] = {
                            abi::gpu_cmd_hdr(GpuCmdOp::kPipeDraw, 6u),
                            static_cast<uint32_t>(map_prim(cur_pipe->topology)),
                            c.draw.first, c.draw.count, c.draw.instances, c.draw.first_inst,
                        };
                        cs_push_words(d, dw, 6u);
                        break;
                    }
                    case VkCmdKind::kDrawIndexed: {
                        flush_draw_bindings();
                        if (!cur_pipe) break;
                        const uint32_t dw[7] = {
                            abi::gpu_cmd_hdr(GpuCmdOp::kPipeDrawIndexed, 7u),
                            static_cast<uint32_t>(map_prim(cur_pipe->topology)),
                            c.draw_idx.first_idx, c.draw_idx.count,
                            static_cast<uint32_t>(c.draw_idx.vtx_off),
                            c.draw_idx.instances, c.draw_idx.first_inst,
                        };
                        cs_push_words(d, dw, 7u);
                        break;
                    }
                }
            }
        }
    }

    cs_flush(d);
    if (fence) fence->signaled = true;
    return VK_SUCCESS;
}
