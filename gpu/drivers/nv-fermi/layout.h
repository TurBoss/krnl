// NVIDIA GF100 block-linear texture layout and storage image slots: the nv-common ones under their Fermi names
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/nv-common/gf100_layout.h"

namespace fb::nvf {

namespace P = gpu::pipe;
using nv::gf100::align_up;
using nv::gf100::ImgSlot;
using nv::gf100::img_slot;
using nv::gf100::Layout;
using nv::gf100::Level;
using nv::gf100::mip;
using nv::gf100::ms_shape;
using nv::gf100::MsShape;
using nv::gf100::tex_layout;
using nv::gf100::tile_mode;

} // namespace fb::nvf
