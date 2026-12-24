// PAPR nested virtualization (the H_GUEST_* hypercalls): numbers, return codes and guest state buffer elements
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace hw::papr {

constexpr uint64_t kHGuestGetCapabilities = 0x460, kHGuestSetCapabilities = 0x464, kHGuestCreate = 0x470;
constexpr uint64_t kHGuestCreateVcpu = 0x474, kHGuestGetState = 0x478, kHGuestSetState = 0x47C;
constexpr uint64_t kHGuestRunVcpu = 0x480, kHGuestDelete = 0x488;

constexpr int64_t kHSuccess = 0, kHBusy = 1, kHLongBusyFirst = 9900, kHLongBusyLast = 9905;
constexpr int64_t kHState = -75; // H_GUEST_SET_CAPABILITIES: they are set already

// Processor modes of H_GUEST_GET_CAPABILITIES and H_GUEST_SET_CAPABILITIES
constexpr uint64_t kGuestCapPower9 = 1ull << 62, kGuestCapPower10 = 1ull << 61, kGuestCapPower11 = 1ull << 60;

constexpr uint64_t kGuestStateGuestWide = 1ull << 63; // flag of H_GUEST_GET_STATE and H_GUEST_SET_STATE
constexpr uint64_t kGuestCreateFirst = ~0ull;         // continue token of the first H_GUEST_CREATE
constexpr unsigned kGuestMaxVcpus = 2048;
constexpr uint64_t kRunBufferMax = 16384; // bytes of a registered buffer of H_GUEST_RUN_VCPU

// Elements of a guest state buffer: a count of 4 bytes, then id and size of 2 bytes each and the value, big endian
constexpr unsigned kGsbHeader = 4, kGsbElementHeader = 4;
constexpr uint16_t kGsbRunOutMinSize = 0x0002, kGsbTbOffset = 0x0004;
constexpr uint16_t kGsbPartitionTable = 0x0005; // address of the root, bits it translates, bytes of the root
constexpr uint16_t kGsbProcessTable = 0x0006;   // address, bytes
constexpr uint16_t kGsbRunInput = 0x0C00, kGsbRunOutput = 0x0C01; // address, bytes
constexpr uint16_t kGsbGpr0 = 0x1000, kGsbHdecExpiry = 0x1020, kGsbNia = 0x1021, kGsbMsr = 0x1022, kGsbLr = 0x1023;
constexpr uint16_t kGsbXer = 0x1024, kGsbCtr = 0x1025, kGsbSrr0 = 0x1027, kGsbSrr1 = 0x1028, kGsbDar = 0x1029;
constexpr uint16_t kGsbDecExpiry = 0x102A, kGsbLpcr = 0x102C, kGsbHfscr = 0x102D, kGsbFscr = 0x102E, kGsbFpscr = 0x102F;
constexpr uint16_t kGsbSprg0 = 0x1036, kGsbAmr = 0x1046, kGsbIamr = 0x1047, kGsbUamor = 0x1049, kGsbDscr = 0x104C;
constexpr uint16_t kGsbTar = 0x104D;
constexpr uint16_t kGsbCr = 0x2000, kGsbPidr = 0x2001, kGsbDsisr = 0x2002, kGsbVscr = 0x2003, kGsbVrsave = 0x2004;
constexpr uint16_t kGsbVsr0 = 0x3000;
constexpr uint16_t kGsbHdar = 0xF000, kGsbHdsisr = 0xF001, kGsbHeir = 0xF002, kGsbAsdr = 0xF003;

} // namespace hw::papr
