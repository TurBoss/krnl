// /net/<interface>/port: Ethernet frames of a station that shares the interface, such as a virtual machine
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace abi {

// Reads return whole records as many as fit, writes take them: this header in native byte order, then the frame without its
// checksum. The station has the source address of the last frame it sent; it gets the frames to that and to groups.
struct NetPortFrame {
    uint32_t bytes;
};

} // namespace abi
