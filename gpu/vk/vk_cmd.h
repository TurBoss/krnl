// libvk recorded commands: a byte stream of headers and payloads per command buffer
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "vk/vk_int.h"

namespace vki {

enum class Op : uint16_t {
    kBindPipeline, kViewport, kScissor, kLineWidth, kDepthBias, kBlendConstants, kDepthBounds, kStencil,
    kBindSets, kBindIndex, kBindVertex, kDraw, kDrawIndexed, kDrawIndirect,
    kCopyBuffer, kCopyImage, kBlitImage, kBufferToImage, kImageToBuffer, kUpdateBuffer, kFillBuffer,
    kClearColorImage, kClearDsImage, kClearAttachments, kResolveImage, kEvent,
    kBeginQuery, kEndQuery, kResetQuery, kTimestamp, kCopyQueryResults, kPushConstants,
    kBeginRenderPass, kNextSubpass, kEndRenderPass, kExecute, kWaitEvents, kDispatch, kDispatchIndirect,
};

struct Hdr {
    Op op;
    uint16_t pad;
    uint32_t size; // header + payload + trailing arrays, 8-byte multiple
};

struct CBindPipeline { Pipeline* p; uint32_t compute; };
struct CViewport { VkViewport vp; uint32_t index; };
struct CScissor { VkRect2D sc; uint32_t index; };
struct CFloat { float v[4]; };
struct CStencil { uint32_t which, faces, value; }; // which: 0 compare mask, 1 write mask, 2 reference
struct CBindSets { PipelineLayout* layout; uint32_t first, count, ndyn, compute; }; // + DescriptorSet*[count] + uint32_t[ndyn]
struct CBindIndex { Buffer* buf; VkDeviceSize off; VkIndexType type; };
struct CBindVertex { uint32_t first, count; };                             // + CVb[count]
struct CVb { Buffer* buf; VkDeviceSize off; };
struct CDraw { uint32_t count, instances, first, first_instance; int32_t vertex_offset; };
struct CDispatch { uint32_t x, y, z; };
struct CDispatchIndirect { Buffer* buf; VkDeviceSize off; };
struct CDrawIndirect { Buffer* buf; VkDeviceSize off; uint32_t count, stride; bool indexed; };
struct CCopy { void* src; void* dst; uint32_t n; VkFilter filter; };      // + region[n]
struct CUpdate { Buffer* dst; VkDeviceSize off, size; uint32_t data; };    // + bytes for update
struct CClearImage { Image* img; VkClearValue value; uint32_t n; };       // + VkImageSubresourceRange[n]
struct CClearAtt { uint32_t na, nr; };                                     // + VkClearAttachment[na] + VkClearRect[nr]
struct CEvent { Event* ev; bool set; };
struct CQuery { QueryPool* pool; uint32_t first, count; VkQueryControlFlags flags; };
struct CCopyQuery { QueryPool* pool; uint32_t first, count; Buffer* dst; VkDeviceSize off, stride; VkQueryResultFlags flags; };
struct CPush { uint32_t offset, size; };                                   // + bytes
struct CBeginRp { RenderPass* rp; Framebuffer* fb; VkRect2D area; uint32_t nclear; }; // + VkClearValue[nclear]
struct CExecute { uint32_t n; };                                           // + VkCommandBuffer[n]
struct CWaitEvents { uint32_t n; };                                        // + Event*[n]

inline const void* trailing(const void* payload, size_t payload_size) {
    return static_cast<const uint8_t*>(payload) + ((payload_size + 7u) & ~size_t{7});
}

} // namespace vki
