// SBP-2 (ANSI NCITS 325-1998) SCSI-over-FireWire storage driver interface
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/firewire.h"
#include "core/firewire.h"
#include "scsi/scsi.h"

namespace blk::sbp2 {

constexpr size_t   kMaxSbp2Targets       = 8u;
constexpr size_t   kOrbRingSize          = 16u;
constexpr size_t   kMaxPageEntriesPerOrb = 128u;
constexpr uint32_t kMaxSbp2SegBytes      = 65024u; // Sector-aligned max segment < 64 KiB
constexpr uint32_t kMaxSbp2DmaBytes      = static_cast<uint32_t>(kMaxPageEntriesPerOrb * 4096u); // 512 KiB scattered
constexpr uint64_t kStatusFifoBase       = 0xFFFFF0010000ULL;
constexpr uint32_t kStatusFifoSize       = 0x1000u;

// 32-byte SBP-2 Management ORB (wire big-endian)
struct [[gnu::packed]] MgmtOrb {
    uint64_t password;
    uint64_t login_response;
    uint32_t control;
    uint32_t lengths;
    uint64_t status_fifo;
};
static_assert(sizeof(MgmtOrb) == 32);

// 16-byte SBP-2 Login Response (wire big-endian)
struct [[gnu::packed]] LoginResp {
    uint16_t length;
    uint16_t login_id;
    uint64_t cmd_block_agent;
    uint16_t reserved;
    uint16_t reconnect_hold;
};
static_assert(sizeof(LoginResp) == 16);

// 32-byte SBP-2 Command Block ORB (wire big-endian)
struct [[gnu::packed]] CmdOrb {
    uint64_t next_orb;
    uint64_t data_descriptor;
    uint32_t control;
    uint8_t  cdb[12];
};
static_assert(sizeof(CmdOrb) == 32);

// 8-byte SBP-2 Unrestricted Page Table entry (wire big-endian)
struct [[gnu::packed]] PageTableEntry {
    uint16_t segment_length;
    uint16_t segment_base_hi;
    uint32_t segment_base_lo;
};
static_assert(sizeof(PageTableEntry) == 8);

// Decoded SBP-2 Status Block
struct StatusBlock {
    bool     valid = false;
    uint8_t  src = 0;
    uint8_t  resp = 0;
    bool     dead = false;
    uint8_t  len = 0;
    uint8_t  sbp_status = 0;
    uint64_t orb_offset = 0;
    uint8_t  scsi_status = 0;
    uint8_t  sense_key = 0;
    uint8_t  asc = 0;
    uint8_t  ascq = 0;
};

// DMA workspace for SBP-2 ORB ring, per-ORB page tables, login response, and bounce buffer (24 KiB)
struct Sbp2DmaMem {
    MgmtOrb        mgmt_orb;                                         // 0x0000..0x001F
    LoginResp      login_resp;                                       // 0x0020..0x002F
    uint8_t        pad0[16];                                         // 0x0030..0x003F
    CmdOrb         cmd_orbs[kOrbRingSize];                           // 0x0040..0x023F (512 B)
    uint8_t        pad1[3520];                                       // 0x0240..0x0FFF
    uint8_t        bounce_buf[4096];                                 // 0x1000..0x1FFF (4 KiB)
    PageTableEntry page_tables[kOrbRingSize][kMaxPageEntriesPerOrb]; // 0x2000..0x5FFF (16 KiB)
};
static_assert(sizeof(Sbp2DmaMem) == 24576u);
static_assert((offsetof(Sbp2DmaMem, mgmt_orb) & 3u) == 0u);
static_assert((offsetof(Sbp2DmaMem, cmd_orbs) & 3u) == 0u);
static_assert((offsetof(Sbp2DmaMem, page_tables) & 3u) == 0u);

struct Sbp2Target {
    bool     active = false;
    bool     logged_in = false;
    bool     agent_active = false;
    uint16_t node_id = 0;
    uint8_t  phy_id = 0;
    uint8_t  speed = abi::kFwSpeedS100;
    uint8_t  max_payload = 7u;
    uint16_t lun = 0;
    uint16_t login_id = 0;
    uint16_t reconnect_hold = 0;
    uint8_t  generation = 0;
    uint32_t last_orb_idx = 0;
    uint64_t last_orb_pa = 0;
    uint64_t mgmt_agent_addr = 0;
    uint64_t cmd_agent_addr = 0;
    uint64_t status_fifo_addr = 0;
};

struct Sbp2Hba {
    scsi::ScsiHba base{};
    firewire::FwHost* host = nullptr;
    abi::IoRing*  ring = nullptr;
    firewire::FwBus   bus{};
    Sbp2DmaMem*   dma = nullptr;
    uint64_t      dma_pa = 0;
    uint8_t       target_count = 0;
    Sbp2Target    targets[kMaxSbp2Targets]{};
    uint32_t      next_orb_idx = 0;
    uint8_t       orb_owner[kOrbRingSize]{};
    StatusBlock   status_queue[kOrbRingSize]{};
    uint32_t      status_head = 0;
    uint32_t      status_tail = 0;
    uint32_t      status_count = 0;
};

// Command request descriptor for pipelined multi-ORB submission via sbp2_submit_batch().
struct Sbp2CmdReq {
    const uint8_t* cdb = nullptr;
    uint8_t        cdb_len = 0;
    scsi::ScsiDir  dir = scsi::ScsiDir::kNone;
    const SgSeg*   segs = nullptr;
    size_t         seg_count = 0;
    uint8_t        scsi_status = 0xFFu;
    bool           ok = false;
};

// Compute SBP-2 Command Block ORB max_payload field: 2^(max_payload + 2) bytes.
uint8_t compute_max_payload(uint8_t speed, uint8_t max_rec);

// Parse a raw big-endian SBP-2 Status Block into `out`.
bool parse_status_block(const uint8_t* raw, uint32_t len, StatusBlock* out);

// Initialize an Sbp2Hba over an existing FwHost and DMA workspace (used by driver and unit tests).
// Scans the FireWire bus, logs into all discovered SBP-2 units, and populates `hba`.
bool init_sbp2_hba(Sbp2Hba* hba, abi::IoRing& ring, firewire::FwHost* host, Sbp2DmaMem* dma, uint64_t dma_pa);

// Execute a single management ORB (LOGIN / RECONNECT / LOGOUT / ABORT_TASK_SET / TARGET_RESET).
bool sbp2_mgmt_orb(Sbp2Hba* hba, Sbp2Target* tgt, uint8_t func);

// Submit a batch of SCSI commands chained via next_orb with a single ORB_POINTER or DOORBELL kick.
bool sbp2_submit_batch(Sbp2Hba* hba, uint8_t target, Sbp2CmdReq* reqs, size_t count);

// Probe an IEEE 1394 OHCI PCI controller for SBP-2 storage disks.
BlkDev* probe_sbp2_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo);

} // namespace blk::sbp2
