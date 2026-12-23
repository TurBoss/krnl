// Machine side of the Intel 82077 / NEC uPD765 floppy disk controller driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/blk_drv.h"

namespace blk {

// Register access and data transfer of one controller, provided by the machine attachment.
struct FdcBus {
    uint8_t (*rd)(FdcBus* self, uint8_t reg) = nullptr; // reg: 82077 register index 0 to 7
    void (*wr)(FdcBus* self, uint8_t reg, uint8_t v) = nullptr;
    // DMA of the data phase; the controller's terminal count input ends the command with the last byte.
    // Without DMA (dma_bytes 0) the bytes go through the FIFO.
    void (*dma_start)(FdcBus* self, bool to_device, const uint8_t* data, uint32_t bytes) = nullptr;
    // Stops the channel and returns the bytes moved; those of a read are copied to `data`.
    uint32_t (*dma_end)(FdcBus* self, bool to_device, uint8_t* data, uint32_t bytes) = nullptr;
    void (*release)(FdcBus* self, abi::IoRing& ring) = nullptr;
    uint32_t dma_bytes = 0;      // largest DMA transfer
    uint32_t irq = 0;
    uint8_t  cylinders = 80;     // of the drive
    uint8_t  step_ms = 8;        // step rate of the drive
    uint8_t  fifo_threshold = 8; // bytes, enhanced controllers only
};

// Resets the controller and looks for drive `drive`; takes over `bus`, also on failure.
// The device is a slot: the disk in it is examined when it is inserted.
BlkDev* attach_floppy(abi::IoRing& ring, FdcBus* bus, uint8_t drive);

} // namespace blk
