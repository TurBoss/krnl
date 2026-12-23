// VirtIO queues, PCI registers and requests, for drivers and device models
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace hw {

// Device status
inline constexpr uint8_t kVirtioStatusAck = 1, kVirtioStatusDriver = 2, kVirtioStatusDriverOk = 4, kVirtioStatusFeaturesOk = 8;

// Split virtqueue
inline constexpr uint16_t kVringDescFNext = 1, kVringDescFWrite = 2;
inline constexpr uint16_t kVringAvailNoInterrupt = 1;

struct [[gnu::packed]] VirtqDesc {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
};

struct [[gnu::packed]] VirtqUsedElem {
    uint32_t id;
    uint32_t len;
};

// Available and used ring: flags and index, 16 bits each, then the entries
inline constexpr uint32_t kVringIdx = 2, kVringEntries = 4;
// Legacy devices take one page number; the used ring begins at the next page behind the available one.
inline constexpr uint32_t kVringPage = 4096;

// Legacy PCI registers in BAR 0, without MSI-X
inline constexpr uint32_t kVirtioLegacyDevFeatures = 0x00, kVirtioLegacyDrvFeatures = 0x04, kVirtioLegacyQueuePfn = 0x08, kVirtioLegacyQueueSize = 0x0C, kVirtioLegacyQueueSel = 0x0E,
                          kVirtioLegacyNotify = 0x10, kVirtioLegacyStatus = 0x12, kVirtioLegacyIsr = 0x13, kVirtioLegacyConfig = 0x14;
inline constexpr uint8_t kVirtioIsrQueue = 1, kVirtioIsrConfig = 2;

inline constexpr uint16_t kVirtioPciVendor = 0x1AF4, kVirtioPciNet = 0x1000, kVirtioPciBlk = 0x1001; // legacy device IDs
inline constexpr uint16_t kVirtioIdNet = 1, kVirtioIdBlk = 2;

// Block device
inline constexpr uint32_t kVirtioBlkFSegMax = 1u << 2, kVirtioBlkFReadOnly = 1u << 5, kVirtioBlkFFlush = 1u << 9, kVirtioBlkFDiscard = 1u << 13;
inline constexpr uint32_t kVirtioBlkTIn = 0, kVirtioBlkTOut = 1, kVirtioBlkTFlush = 4, kVirtioBlkTGetId = 8, kVirtioBlkTDiscard = 11;
inline constexpr uint8_t kVirtioBlkOk = 0, kVirtioBlkIoError = 1, kVirtioBlkUnsupported = 2;
inline constexpr uint32_t kVirtioBlkSector = 512, kVirtioBlkIdBytes = 20;

struct VirtioBlkReqHdr {
    uint32_t type;
    uint32_t reserved;
    uint64_t sector;
};

struct [[gnu::packed]] VirtioBlkConfig {
    uint64_t capacity; // sectors
    uint32_t size_max;
    uint32_t seg_max;
};

// Network device: queue 0 receives, 1 sends
inline constexpr uint32_t kVirtioNetFCsum = 1u << 0, kVirtioNetFGuestCsum = 1u << 1, kVirtioNetFMac = 1u << 5, kVirtioNetFHostTso4 = 1u << 11, kVirtioNetFHostTso6 = 1u << 12,
                          kVirtioNetFStatus = 1u << 16, kVirtioNetFCtrlVq = 1u << 17, kVirtioNetFCtrlRx = 1u << 18;
inline constexpr uint8_t kVirtioNetHdrNeedsCsum = 1, kVirtioNetHdrDataValid = 2;
inline constexpr uint16_t kVirtioNetLinkUp = 1;

struct [[gnu::packed]] VirtioNetHdr {
    uint8_t flags;
    uint8_t gso_type;
    uint16_t hdr_len;
    uint16_t gso_size;
    uint16_t csum_start;
    uint16_t csum_offset;
}; // and 16 bits of buffers with mergeable buffers or VirtIO 1.0

struct [[gnu::packed]] VirtioNetConfig {
    uint8_t mac[6];
    uint16_t status;
};

} // namespace hw
