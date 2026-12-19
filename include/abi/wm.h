// Window manager & compositor IPC protocol (/wm/session, /wm/status)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace abi {

enum class WmOp : uint32_t {
    kCreateWindow  = 1, // width, height, flags, title -> returns win_id (>= 1)
    kDestroyWindow = 2, // win_id -> 0
    kAttachBuffer  = 3, // win_id, slot (0..1), width, height, flags + kSqeFlagPassFd(BO cap fd) -> 0
    kCommit        = 4, // win_id, slot (0..1), x, y, width, height (damage; 0 = full window) -> 0
    kMoveWindow    = 5, // win_id, x, y -> 0
    kRaiseWindow   = 6, // win_id -> 0
};

constexpr uint32_t kWmFlagOpaque      = 1u << 0; // Window content is fully opaque (enables occlusion culling / kBlit2d)
constexpr uint32_t kWmFlagBorderless  = 1u << 1; // Omit server-side titlebar & border
constexpr uint32_t kWmFlagBottomUp    = 1u << 2; // Source buffer origin is bottom-left (e.g. OpenGL)

struct WmReq {
    uint32_t op;
    uint32_t win_id;
    uint32_t slot;      // Buffer slot (0 or 1 for double-buffered surfaces)
    uint32_t flags;     // kWmFlag*
    int32_t  x;
    int32_t  y;
    uint32_t width;
    uint32_t height;
    char     title[32];
};

static_assert(sizeof(WmReq) == 64, "WmReq must fit inline in IpcMsg::data");

} // namespace abi
