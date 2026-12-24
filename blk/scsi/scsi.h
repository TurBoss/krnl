// SCSI transport, CDB command, and HBA driver interface
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "drivers/blk_drv.h"

namespace blk::scsi {

enum class ScsiDir : uint8_t {
    kNone = 0,
    kIn   = 1, // Target -> Host (READ, INQUIRY, READ CAPACITY)
    kOut  = 2, // Host -> Target (WRITE)
};

// Standard SCSI status bytes
constexpr uint8_t kScsiStatusGood           = 0x00u;
constexpr uint8_t kScsiStatusCheckCondition = 0x02u;
constexpr uint8_t kScsiStatusTaskAborted    = 0x40u;

// Standard SCSI CDB opcodes
constexpr uint8_t kScsiOpTestUnitReady  = 0x00u;
constexpr uint8_t kScsiOpRequestSense   = 0x03u;
constexpr uint8_t kScsiOpInquiry        = 0x12u;
constexpr uint8_t kScsiOpStartStopUnit  = 0x1Bu;
constexpr uint8_t kScsiOpReadCapacity10 = 0x25u;
constexpr uint8_t kScsiOpRead10         = 0x28u;
constexpr uint8_t kScsiOpWrite10        = 0x2Au;
constexpr uint8_t kScsiOpSyncCache10    = 0x35u;
constexpr uint8_t kScsiOpUnmap          = 0x42u;
constexpr uint8_t kScsiOpReadToc        = 0x43u;
constexpr uint8_t kScsiOpGetConfig      = 0x46u;
constexpr uint8_t kScsiOpReadDiscInfo   = 0x51u;
constexpr uint8_t kScsiOpReadTrackInfo  = 0x52u;
constexpr uint8_t kScsiOpSendOpcInfo    = 0x54u;
constexpr uint8_t kScsiOpModeSelect10   = 0x55u;
constexpr uint8_t kScsiOpModeSense10    = 0x5Au;
constexpr uint8_t kScsiOpCloseTrackSess = 0x5Bu;
constexpr uint8_t kScsiOpRead16         = 0x88u;
constexpr uint8_t kScsiOpWrite16        = 0x8Au;
constexpr uint8_t kScsiOpServiceIn16    = 0x9Eu;
constexpr uint8_t kScsiOpBlank          = 0xA1u;
constexpr uint8_t kScsiOpReadCd         = 0xBEu;
constexpr uint8_t kScsiSaReadCapacity16 = 0x10u;

struct ScsiCmd {
    uint8_t  cdb[16];
    uint8_t  cdb_len;
    ScsiDir  dir;
    void*    buf;
    uint32_t len;
    // Results
    uint32_t moved;     // bytes of the data stage
    uint8_t  status;    // 0xFF without one
    uint8_t  sense[18]; // zero if there is none
};

struct ScsiHba {
    const char* name = "scsi-hba";
    uint8_t     max_targets = 8u;
    uint8_t     host_id = 7u;
    uint32_t    max_dma_bytes = 4096u;
    uint32_t    max_cmd_bytes = 512u; // largest data stage of exec_cdb and exec_queue
    uint32_t    queue_depth = 1u;     // commands exec_queue runs at the same time
    bool        cdb16 = false;        // takes 16-byte CDBs
    bool        dma32 = false;        // exec_cdb_sg takes addresses below 4 GiB only
    uint32_t    units = 0;            // attached ones: release runs with the last
    // An adapter that gets the sense data with the status stores that of a check condition here,
    // the core asks the unit for it otherwise.
    uint8_t     sense[18]{};
    bool        sense_valid = false;

    void take_sense(const volatile uint8_t* from, size_t len) {
        for (size_t i = 0; i < sizeof(sense); ++i) sense[i] = i < len ? from[i] : 0u;
        sense_valid = true;
    }

    // Optional: runs up to queue_depth commands of a unit at the same time and stores their results with the sense data.
    void (*exec_queue)(ScsiHba* hba, abi::IoRing& ring, uint8_t target, uint8_t lun, ScsiCmd* cmds, size_t count) = nullptr;

    // Optional: stops and frees the adapter, once its last unit is released.
    void (*release)(ScsiHba* hba, abi::IoRing& ring) = nullptr;

    // Execute a single SCSI CDB on (target, lun).
    // Returns true if command completed with SCSI status GOOD (0x00).
    bool (*exec_cdb)(ScsiHba* hba, abi::IoRing& ring, uint8_t target, uint8_t lun,
                     const uint8_t* cdb, uint8_t cdb_len,
                     ScsiDir dir, void* buf, uint32_t buf_len,
                     uint8_t* out_status) = nullptr;

    // Optional zero-copy scatter-gather CDB execution using physical DMA segments.
    bool (*exec_cdb_sg)(ScsiHba* self, abi::IoRing& ring, uint8_t target, uint8_t lun,
                        const uint8_t* cdb, uint8_t cdb_len, ScsiDir dir,
                        const SgSeg* segs, size_t seg_count,
                        uint8_t* scsi_status) = nullptr;
};

// Scans targets 0..max_targets-1 (skipping host_id) for disks, tape drives and optical drives, the latter two also when empty.
// Returns the first unit, the further ones follow in next_unit.
BlkDev* attach_scsi_disk(ScsiHba* hba, abi::IoRing& ring);
// The same for an adapter of its own, which is released if it has no unit.
BlkDev* attach_scsi_adapter(ScsiHba* hba, abi::IoRing& ring);

// SCSI HBA PCI and platform probe entry points (blk/scsi/)
BlkDev* probe_virtio_scsi_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo);
BlkDev* probe_esp_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo);
BlkDev* probe_esp_platform(abi::IoRing& ring, const abi::PlatformDevInfo& dev);
BlkDev* probe_pdm_esp(abi::IoRing& ring, const abi::PlatformDevInfo& dev);
BlkDev* probe_performa_esp(abi::IoRing& ring, const abi::PlatformDevInfo& dev);
BlkDev* probe_next_esp(abi::IoRing& ring, const abi::PlatformDevInfo& dev);
BlkDev* probe_m2_scsi(abi::IoRing& ring, const abi::PlatformDevInfo& dev);
BlkDev* probe_x68k_spc(abi::IoRing& ring, const abi::PlatformDevInfo& dev);
BlkDev* probe_magicst2_wd33c93(abi::IoRing& ring, const abi::PlatformDevInfo& dev);
BlkDev* probe_lsi53c8xx_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo);
BlkDev* probe_mptsas_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo);
BlkDev* probe_aic7xxx_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo);
BlkDev* probe_qla1040_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo);
BlkDev* probe_qla2xxx_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo);

} // namespace blk::scsi
