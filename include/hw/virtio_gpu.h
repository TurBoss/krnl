// VirtIO GPU: features, commands and their structures, for drivers and device models
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace hw {

inline constexpr uint16_t kVgpuControlQueue = 0, kVgpuCursorQueue = 1, kVgpuQueues = 2;
struct VgpuConfig {
    uint32_t events_read, events_clear, scanouts, capsets;
};
inline constexpr uint32_t kVgpuMaxScanouts = 16, kVgpuCursorSize = 64;

inline constexpr uint32_t kVgpuFeatVirgl        = 1u << 0;
inline constexpr uint32_t kVgpuFeatEdid         = 1u << 1;
inline constexpr uint32_t kVgpuFeatResourceBlob = 1u << 3;
inline constexpr uint32_t kVgpuFeatContextInit  = 1u << 4;

inline constexpr uint32_t kVgpuCmdGetDisplayInfo       = 0x0100u;
inline constexpr uint32_t kVgpuCmdResourceCreate2d     = 0x0101u;
inline constexpr uint32_t kVgpuCmdResourceUnref        = 0x0102u;
inline constexpr uint32_t kVgpuCmdSetScanout           = 0x0103u;
inline constexpr uint32_t kVgpuCmdResourceFlush        = 0x0104u;
inline constexpr uint32_t kVgpuCmdTransferToHost2d     = 0x0105u;
inline constexpr uint32_t kVgpuCmdResourceAttachBack   = 0x0106u;
inline constexpr uint32_t kVgpuCmdResourceDetachBack   = 0x0107u;
inline constexpr uint32_t kVgpuCmdGetCapsetInfo        = 0x0108u;
inline constexpr uint32_t kVgpuCmdGetCapset            = 0x0109u;
inline constexpr uint32_t kVgpuCmdGetEdid              = 0x010Au;
inline constexpr uint32_t kVgpuCmdResourceCreateBlob   = 0x010Cu;
inline constexpr uint32_t kVgpuCmdCtxCreate            = 0x0200u;
inline constexpr uint32_t kVgpuCmdCtxAttachResource    = 0x0202u;
inline constexpr uint32_t kVgpuCmdCtxDetachResource    = 0x0203u;
inline constexpr uint32_t kVgpuCmdResourceCreate3d     = 0x0204u;
inline constexpr uint32_t kVgpuCmdTransferFromHost3d   = 0x0206u;
inline constexpr uint32_t kVgpuCmdSubmit3d             = 0x0207u;
inline constexpr uint32_t kVgpuCmdUpdateCursor         = 0x0300u;
inline constexpr uint32_t kVgpuCmdMoveCursor           = 0x0301u;

// Formats of 2D resources: the bytes of a pixel in memory
enum VgpuFormat : uint32_t {
    kVgpuFmtB8G8R8A8Unorm2d = 1,
    kVgpuFmtB8G8R8X8Unorm2d = 2,
    kVgpuFmtA8R8G8B8Unorm2d = 3,
    kVgpuFmtX8R8G8B8Unorm2d = 4,
    kVgpuFmtR8G8B8A8Unorm2d = 67,
    kVgpuFmtX8B8G8R8Unorm2d = 68,
    kVgpuFmtA8B8G8R8Unorm2d = 121,
    kVgpuFmtR8G8B8X8Unorm2d = 134,
};

inline constexpr uint32_t kVgpuRespOkNoData      = 0x1100u;
inline constexpr uint32_t kVgpuRespOkDisplayInfo = 0x1101u;
inline constexpr uint32_t kVgpuRespOkCapsetInfo  = 0x1102u;
inline constexpr uint32_t kVgpuRespOkCapset      = 0x1103u;
inline constexpr uint32_t kVgpuRespOkEdid        = 0x1104u;
inline constexpr uint32_t kVgpuRespErrUnspec = 0x1200u, kVgpuRespErrOutOfMemory = 0x1201u, kVgpuRespErrScanout = 0x1202u, kVgpuRespErrResource = 0x1203u,
                          kVgpuRespErrContext = 0x1204u, kVgpuRespErrParameter = 0x1205u;
inline constexpr uint32_t kVgpuFlagFence = 1u << 0; // of a header: the answer has the same flag and fence_id
inline constexpr uint32_t kVgpuResFlagY0Top      = 1u << 0;

inline constexpr uint32_t kVgpuCapsetVirgl       = 1u;
inline constexpr uint32_t kVgpuCapsetVirgl2      = 2u;
inline constexpr uint32_t kVgpuCapsetVenus       = 4u;
inline constexpr uint32_t kVgpuBlobMemGuest      = 1u;
inline constexpr uint32_t kVgpuBlobFlagMappable  = 1u;

struct VgpuCtrlHdr {
    uint32_t type;
    uint32_t flags;
    uint64_t fence_id;
    uint32_t ctx_id;
    uint8_t  ring_idx;
    uint8_t  pad[3];
};

struct VgpuRect {
    uint32_t x, y, width, height;
};

struct VgpuDisplayOne {
    VgpuRect r;
    uint32_t enabled, flags;
};

struct VgpuRespDisplayInfo {
    VgpuCtrlHdr    hdr;
    VgpuDisplayOne pmodes[kVgpuMaxScanouts];
};

struct VgpuGetEdid {
    VgpuCtrlHdr hdr;
    uint32_t    scanout, padding;
};

struct VgpuRespEdid {
    VgpuCtrlHdr hdr;
    uint32_t    size, padding;
    uint8_t     edid[1024];
};

struct VgpuGetCapsetInfo {
    VgpuCtrlHdr hdr;
    uint32_t    capset_index, padding;
};

struct VgpuRespCapsetInfo {
    VgpuCtrlHdr hdr;
    uint32_t    capset_id, capset_max_version, capset_max_size, padding;
};

struct VgpuGetCapset {
    VgpuCtrlHdr hdr;
    uint32_t    capset_id, capset_version;
};

struct VgpuRespCapset {
    VgpuCtrlHdr hdr;
    uint8_t     data[256];
};

struct VgpuVenusCaps {
    uint32_t wire_format_version;
    uint32_t vk_xml_version;
    uint32_t vk_ext_command_serialization_spec_version;
    uint32_t vk_mesa_venus_protocol_spec_version;
    uint32_t supports_blob_id_0;
};

struct VgpuSetScanout {
    VgpuCtrlHdr hdr;
    VgpuRect    r;
    uint32_t    scanout_id, resource_id;
};

struct VgpuResourceFlush {
    VgpuCtrlHdr hdr;
    VgpuRect    r;
    uint32_t    resource_id, pad;
};

struct VgpuCtxCreate {
    VgpuCtrlHdr hdr;
    uint32_t    nlen, context_init;
    char        debug_name[64];
};

struct VgpuCtxResource {
    VgpuCtrlHdr hdr;
    uint32_t    resource_id, pad;
};

struct VgpuResourceUnref {
    VgpuCtrlHdr hdr;
    uint32_t    resource_id, pad;
};

struct VgpuResourceCreate3d {
    VgpuCtrlHdr hdr;
    uint32_t    resource_id, target, format, bind;
    uint32_t    width, height, depth, array_size;
    uint32_t    last_level, nr_samples, flags, pad;
};

struct VgpuCmdSubmit3d {
    VgpuCtrlHdr hdr;
    uint32_t    size, pad;
};

struct VgpuResourceCreate2d {
    VgpuCtrlHdr hdr;
    uint32_t    resource_id, format, width, height;
};

struct VgpuMemEntry {
    uint64_t addr;
    uint32_t length, padding;
};

struct VgpuResourceAttachBacking {
    VgpuCtrlHdr  hdr;
    uint32_t     resource_id, nr_entries;
    VgpuMemEntry entry;
};

struct VgpuResourceCreateBlob {
    VgpuCtrlHdr  hdr;
    uint32_t     resource_id;
    uint32_t     blob_mem;
    uint32_t     blob_flags;
    uint32_t     nr_entries;
    uint64_t     blob_id;
    uint64_t     size;
    VgpuMemEntry entry;
};

struct VgpuTransferToHost2d {
    VgpuCtrlHdr hdr;
    VgpuRect    r;
    uint64_t    offset;
    uint32_t    resource_id, padding;
};

struct VgpuTransferHost3d {
    VgpuCtrlHdr hdr;
    uint32_t x, y, z, width, height, depth;
    uint64_t offset;
    uint32_t resource_id, level, stride, layer_stride;
};

struct VgpuCursorPos {
    uint32_t scanout_id, x, y, padding;
};

struct VgpuUpdateCursor {
    VgpuCtrlHdr   hdr;
    VgpuCursorPos pos;
    uint32_t      resource_id, hot_x, hot_y, padding;
};

} // namespace hw
