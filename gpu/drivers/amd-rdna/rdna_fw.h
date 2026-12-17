// RDNA firmware authentication and RLC autoload.
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

namespace fb::rdna {

struct Device;

// A stopped server leaves the authenticated firmware resident. Recover only
// a completed KM ring at the expected MC addresses with no outstanding work.
bool firmware_resident(Device& dev);

// PSP 11 discrete GPUs. The caller owns the VRAM allocations until device
// reset, including after a timeout. On success wait for RLC boot completion
// before bringing up any queues.
bool load_firmware(Device& dev, const char* prefix, const char*& error);

} // namespace fb::rdna
