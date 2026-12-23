// Encrypted volumes: a disk or partition seen through AES-XTS as another disk
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "blk-srv/lvm2.h"

namespace blk {

// Makes the disk that `request` describes (abi::BlkCryptMap with key and name). Null, with the reason in `error`, if that is not possible.
BlkDev* open_crypt(abi::IoRing& ring, const PvSource& lower, const char* request, size_t len, int32_t* error);

bool is_crypt_dev(const BlkDev* dev);
bool crypt_uses(const BlkDev* dev, const BlkDev* lower);

} // namespace blk
