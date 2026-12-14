// SBP-2 (ANSI NCITS 325-1998) SCSI-over-FireWire storage driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/sbp2/sbp2.h"
#include "ohci/ohci.h"

namespace blk::sbp2 {
namespace {

Sbp2Hba g_sbp2_hba{};

inline uint64_t dma_pa_of(const Sbp2Hba* hba, const void* ptr) {
    return hba->dma_pa + static_cast<uint64_t>(
        reinterpret_cast<uintptr_t>(ptr) - reinterpret_cast<uintptr_t>(hba->dma));
}

// Compute SBP-2 Command Block ORB max_payload field: 2^(max_payload + 2) bytes.
uint8_t compute_max_payload(uint8_t speed, uint8_t max_rec) {
    uint8_t spd_cap = static_cast<uint8_t>(speed + 7u); // S100=7 (512B), S200=8 (1KB), S400=9 (2KB)
    if (spd_cap > 9u) spd_cap = 9u;
    if (max_rec >= 2u) {
        const uint8_t rec_cap = static_cast<uint8_t>(max_rec - 1u);
        if (rec_cap < spd_cap) spd_cap = rec_cap;
    }
    return spd_cap;
}

void sbp2_status_fifo_cb(void* ctx, uint16_t /*src_node_id*/, uint64_t /*dest_offset*/,
                         const uint8_t* data, uint32_t len) {
    auto* hba = static_cast<Sbp2Hba*>(ctx);
    StatusBlock sb{};
    if (!parse_status_block(data, len, &sb)) return;

    // Accept status matching the expected ORB offset (or unsolicited if no specific ORB)
    if (sb.src == 0u && hba->expect_orb_offset != 0u &&
        (sb.orb_offset & 0x0000FFFFFFFFFFFFULL) != (hba->expect_orb_offset & 0x0000FFFFFFFFFFFFULL)) {
        return;
    }
    hba->last_status = sb;
    hba->status_received = true;
}

bool wait_for_status(Sbp2Hba* hba, uint64_t orb_pa, StatusBlock* out_sb) {
    hba->expect_orb_offset = orb_pa;
    for (uint32_t tries = 0u; tries < 500u; ++tries) {
        if (hba->host->poll_ar_req) (void)hba->host->poll_ar_req(hba->host);
        if (hba->status_received) {
            if (out_sb) *out_sb = hba->last_status;
            return true;
        }
        if (hba->host->wait_event) hba->host->wait_event(hba->host, 2u);
    }
    return false;
}

bool write_orb_pointer(Sbp2Hba* hba, const Sbp2Target* tgt, uint64_t csr_addr, uint64_t orb_pa) {
    const uint16_t local_id = hba->host->get_node_id(hba->host);
    const uint64_t ptr = abi::fw_make_addr(local_id, orb_pa);
    uint8_t raw[8]{};
    abi::wr_be64(raw, ptr);
    return firewire::write_block(hba->host, tgt->generation, tgt->node_id, tgt->speed,
                           csr_addr, raw, sizeof(raw));
}

bool sbp2_agent_reset(Sbp2Hba* hba, const Sbp2Target* tgt) {
    return firewire::write_quadlet(hba->host, tgt->generation, tgt->node_id, tgt->speed,
                             tgt->cmd_agent_addr + abi::kSbp2RegAgentReset, 0u);
}

bool sbp2_ensure_online(Sbp2Hba* hba, Sbp2Target* tgt) {
    if (!hba || !hba->host || !tgt || !tgt->active) return false;
    const uint8_t cur_gen = hba->host->get_generation(hba->host);
    if (tgt->logged_in && tgt->generation == cur_gen) return true;

    // Bus generation changed: attempt RECONNECT first, then fall back to fresh LOGIN
    tgt->generation = cur_gen;
    if (tgt->logged_in) {
        if (sbp2_mgmt_orb(hba, tgt, abi::kSbp2FuncReconnect)) {
            (void)sbp2_agent_reset(hba, tgt);
            return true;
        }
        tgt->logged_in = false;
    }
    return sbp2_mgmt_orb(hba, tgt, abi::kSbp2FuncLogin);
}

bool sbp2_exec_cdb_sg(scsi::ScsiHba* scsi_hba, abi::IoRing& /*ring*/,
                      uint8_t target, uint8_t /*lun*/,
                      const uint8_t* cdb, uint8_t cdb_len, scsi::ScsiDir dir,
                      const SgSeg* segs, size_t seg_count, uint8_t* out_status) {
    auto* hba = reinterpret_cast<Sbp2Hba*>(scsi_hba);
    if (out_status) *out_status = 0xFFu;
    if (!hba || !hba->host || !hba->dma || !cdb || cdb_len == 0u || cdb_len > 12u) return false;
    if (target >= hba->target_count) return false;

    Sbp2Target* tgt = &hba->targets[target];
    if (!sbp2_ensure_online(hba, tgt)) return false;

    const uint16_t local_id = hba->host->get_node_id(hba->host);
    CmdOrb& orb = hba->dma->cmd_orb;
    orb = CmdOrb{};
    orb.next_orb = abi::cpu_to_be64(abi::kSbp2NullOrbPtr);

    uint32_t data_size_field = 0u;
    bool use_pt = false;
    uint64_t desc_addr = 0u;

    if (dir != scsi::ScsiDir::kNone && segs && seg_count > 0u) {
        if (seg_count == 1u && segs[0].byte_len > 0u && segs[0].byte_len <= 65535u) {
            // Direct single-buffer DMA transfer
            desc_addr = abi::fw_make_addr(local_id, segs[0].phys_addr);
            data_size_field = segs[0].byte_len;
            use_pt = false;
        } else {
            // Unrestricted SBP-2 page table (page_size = 0)
            size_t pt_count = 0u;
            for (size_t i = 0u; i < seg_count; ++i) {
                uint64_t pa  = segs[i].phys_addr;
                uint32_t rem = segs[i].byte_len;
                while (rem > 0u) {
                    if (pt_count >= kMaxPageEntries) return false;
                    const uint32_t chunk = (rem > 65024u) ? 65024u : rem;
                    PageTableEntry& e = hba->dma->page_table[pt_count++];
                    e.segment_length  = abi::cpu_to_be16(static_cast<uint16_t>(chunk));
                    e.segment_base_hi = abi::cpu_to_be16(static_cast<uint16_t>((pa >> 32) & 0xFFFFu));
                    e.segment_base_lo = abi::cpu_to_be32(static_cast<uint32_t>(pa & 0xFFFFFFFFu));
                    pa  += chunk;
                    rem -= chunk;
                }
            }
            if (pt_count == 0u) return false;
            desc_addr = abi::fw_make_addr(local_id, dma_pa_of(hba, hba->dma->page_table));
            data_size_field = static_cast<uint32_t>(pt_count);
            use_pt = true;
        }
    }

    // SBP-2 §5.1.1: dir=1 => target writes to host (SCSI READ / kIn),
    //               dir=0 => target reads from host (SCSI WRITE / kOut).
    const uint32_t dir_bit = (dir == scsi::ScsiDir::kIn) ? 1u : 0u;
    const uint32_t ctrl = (1u << 31) |                                      // notify = 1
                          (0u << 29) |                                      // rq_fmt = 0
                          (dir_bit << 27) |                                 // dir
                          (static_cast<uint32_t>(tgt->speed & 0x7u) << 24) |
                          (static_cast<uint32_t>(tgt->max_payload & 0xFu) << 20) |
                          ((use_pt ? 1u : 0u) << 19) |                      // page_table_present
                          (0u << 16) |                                      // page_size = 0 (unrestricted)
                          (data_size_field & 0xFFFFu);

    orb.data_descriptor = abi::cpu_to_be64(desc_addr);
    orb.control         = abi::cpu_to_be32(ctrl);
    for (uint8_t i = 0u; i < cdb_len; ++i) orb.cdb[i] = cdb[i];
    firewire::fw_mb();

    const uint64_t orb_pa = dma_pa_of(hba, &hba->dma->cmd_orb);
    hba->status_received = false;
    hba->expect_orb_offset = orb_pa;

    if (!write_orb_pointer(hba, tgt, tgt->cmd_agent_addr + abi::kSbp2RegOrbPointer, orb_pa)) {
        return false;
    }

    StatusBlock sb{};
    if (!wait_for_status(hba, orb_pa, &sb)) {
        (void)sbp2_agent_reset(hba, tgt);
        return false;
    }

    if (sb.dead) {
        (void)sbp2_agent_reset(hba, tgt);
    }

    if (sb.resp != abi::kSbp2RespRequestComplete) {
        if (out_status) *out_status = 0xFFu;
        return false;
    }

    if (out_status) *out_status = sb.scsi_status;
    return sb.sbp_status == abi::kSbp2StatusOk && sb.scsi_status == scsi::kScsiStatusGood;
}

bool sbp2_exec_cdb(scsi::ScsiHba* scsi_hba, abi::IoRing& ring,
                   uint8_t target, uint8_t lun,
                   const uint8_t* cdb, uint8_t cdb_len, scsi::ScsiDir dir,
                   void* buf, uint32_t buf_len, uint8_t* out_status) {
    auto* hba = reinterpret_cast<Sbp2Hba*>(scsi_hba);
    if (!hba || !hba->dma || buf_len > sizeof(hba->dma->bounce_buf)) return false;

    if (dir == scsi::ScsiDir::kOut && buf && buf_len > 0u) {
        const auto* src = static_cast<const uint8_t*>(buf);
        for (uint32_t i = 0u; i < buf_len; ++i) hba->dma->bounce_buf[i] = src[i];
        firewire::fw_mb();
    }

    bool ok = false;
    if (dir == scsi::ScsiDir::kNone || !buf || buf_len == 0u) {
        ok = sbp2_exec_cdb_sg(scsi_hba, ring, target, lun, cdb, cdb_len,
                              scsi::ScsiDir::kNone, nullptr, 0u, out_status);
    } else {
        const SgSeg seg{dma_pa_of(hba, hba->dma->bounce_buf), buf_len};
        ok = sbp2_exec_cdb_sg(scsi_hba, ring, target, lun, cdb, cdb_len, dir, &seg, 1u, out_status);
    }
    if (!ok) return false;

    if (dir == scsi::ScsiDir::kIn && buf && buf_len > 0u) {
        firewire::fw_mb();
        auto* dst = static_cast<uint8_t*>(buf);
        const auto* src = reinterpret_cast<const volatile uint8_t*>(hba->dma->bounce_buf);
        for (uint32_t i = 0u; i < buf_len; ++i) dst[i] = src[i];
    }
    return true;
}

} // namespace

bool parse_status_block(const uint8_t* raw, uint32_t len, StatusBlock* out) {
    if (!raw || !out || len < 8u) return false;
    *out = StatusBlock{};

    const uint32_t q0 = abi::rd_be32(raw);
    const uint32_t q1 = abi::rd_be32(raw + 4u);

    out->valid      = true;
    out->src        = static_cast<uint8_t>((q0 >> 30) & 0x3u);
    out->resp       = static_cast<uint8_t>((q0 >> 28) & 0x3u);
    out->dead       = ((q0 >> 27) & 1u) != 0u;
    out->len        = static_cast<uint8_t>((q0 >> 24) & 0x7u);
    out->sbp_status = static_cast<uint8_t>((q0 >> 16) & 0xFFu);
    out->orb_offset = (static_cast<uint64_t>(q0 & 0xFFFFu) << 32) | static_cast<uint64_t>(q1);

    if (out->len >= 2u && len >= 12u) {
        const uint32_t q2 = abi::rd_be32(raw + 8u);
        out->scsi_status = static_cast<uint8_t>((q2 >> 24) & 0x3Fu);
        out->sense_key   = static_cast<uint8_t>((q2 >> 16) & 0x0Fu);
        out->asc         = static_cast<uint8_t>((q2 >> 8) & 0xFFu);
        out->ascq        = static_cast<uint8_t>(q2 & 0xFFu);
    } else if (out->resp == abi::kSbp2RespRequestComplete && out->sbp_status == abi::kSbp2StatusOk) {
        out->scsi_status = scsi::kScsiStatusGood;
    } else {
        out->scsi_status = 0xFFu;
    }
    return true;
}

bool sbp2_mgmt_orb(Sbp2Hba* hba, Sbp2Target* tgt, uint8_t func) {
    if (!hba || !hba->host || !hba->dma || !tgt) return false;

    const uint16_t local_id = hba->host->get_node_id(hba->host);
    const uint64_t login_resp_pa = dma_pa_of(hba, &hba->dma->login_resp);
    const uint64_t mgmt_orb_pa   = dma_pa_of(hba, &hba->dma->mgmt_orb);

    hba->dma->login_resp = LoginResp{};
    MgmtOrb& orb = hba->dma->mgmt_orb;
    orb = MgmtOrb{};

    uint32_t ctrl = (1u << 31) | (static_cast<uint32_t>(func & 0xFu) << 16);
    if (func == abi::kSbp2FuncLogin) {
        orb.login_response = abi::cpu_to_be64(abi::fw_make_addr(local_id, login_resp_pa));
        ctrl |= (1u << 28) | // exclusive = 1
                (3u << 20) | // reconnect = 3 (16s hold)
                static_cast<uint32_t>(tgt->lun);
        orb.lengths = abi::cpu_to_be32(static_cast<uint32_t>(sizeof(LoginResp)));
    } else {
        ctrl |= static_cast<uint32_t>(tgt->login_id);
    }
    orb.control     = abi::cpu_to_be32(ctrl);
    orb.status_fifo = abi::cpu_to_be64(abi::fw_make_addr(local_id, tgt->status_fifo_addr));
    firewire::fw_mb();

    hba->status_received = false;
    hba->expect_orb_offset = mgmt_orb_pa;

    if (!write_orb_pointer(hba, tgt, tgt->mgmt_agent_addr, mgmt_orb_pa)) {
        return false;
    }

    StatusBlock sb{};
    if (!wait_for_status(hba, mgmt_orb_pa, &sb)) return false;
    if (sb.resp != abi::kSbp2RespRequestComplete || sb.sbp_status != abi::kSbp2StatusOk) {
        return false;
    }

    if (func == abi::kSbp2FuncLogin) {
        firewire::fw_mb();
        const uint16_t rlen = abi::be16_to_cpu(hba->dma->login_resp.length);
        if (rlen < 12u) return false;
        tgt->login_id       = abi::be16_to_cpu(hba->dma->login_resp.login_id);
        tgt->cmd_agent_addr = abi::be64_to_cpu(hba->dma->login_resp.cmd_block_agent) & 0x0000FFFFFFFFFFFFULL;
        tgt->reconnect_hold = abi::be16_to_cpu(hba->dma->login_resp.reconnect_hold);
        tgt->logged_in      = true;
        // Enable unsolicited status & reset fetch agent to clean state
        (void)firewire::write_quadlet(hba->host, tgt->generation, tgt->node_id, tgt->speed,
                                tgt->cmd_agent_addr + abi::kSbp2RegUnsolStatusEn, 0u);
    } else if (func == abi::kSbp2FuncLogout) {
        tgt->logged_in = false;
    }
    return true;
}

bool init_sbp2_hba(Sbp2Hba* hba, firewire::FwHost* host, Sbp2DmaMem* dma, uint64_t dma_pa) {
    if (!hba || !host || !dma) return false;
    *hba = Sbp2Hba{};
    hba->host   = host;
    hba->dma    = dma;
    hba->dma_pa = dma_pa;

    if (host->set_status_fifo) {
        host->set_status_fifo(host, kStatusFifoBase, kStatusFifoSize, sbp2_status_fifo_cb, hba);
    }

    if (!firewire::scan_bus(host, &hba->bus)) return false;

    for (uint8_t di = 0u; di < hba->bus.dev_count && hba->target_count < kMaxSbp2Targets; ++di) {
        const firewire::FwDevice& dev = hba->bus.devs[di];
        if (!dev.active || !dev.rom.valid) continue;

        for (uint8_t ui = 0u; ui < dev.rom.unit_count && hba->target_count < kMaxSbp2Targets; ++ui) {
            const firewire::FwUnitInfo& unit = dev.rom.units[ui];
            if (!unit.present) continue;
            if (unit.specifier_id != abi::kSbp2SpecifierId || unit.version != abi::kSbp2Version) {
                continue;
            }
            if (unit.mgmt_agent_addr == 0u) continue;

            const uint8_t nluns = (unit.lun_count > 0u) ? unit.lun_count : 1u;
            for (uint8_t li = 0u; li < nluns && hba->target_count < kMaxSbp2Targets; ++li) {
                Sbp2Target& tgt = hba->targets[hba->target_count];
                tgt = Sbp2Target{};
                tgt.active           = true;
                tgt.node_id          = unit.node_id;
                tgt.phy_id           = unit.phy_id;
                tgt.speed            = unit.speed;
                tgt.max_payload      = compute_max_payload(unit.speed, unit.max_rec);
                tgt.lun              = (unit.lun_count > 0u) ? unit.luns[li] : 0u;
                tgt.generation       = hba->bus.topo.generation;
                tgt.mgmt_agent_addr  = unit.mgmt_agent_addr;
                tgt.status_fifo_addr = kStatusFifoBase + static_cast<uint64_t>(hba->target_count) * 64ULL;

                if (sbp2_mgmt_orb(hba, &tgt, abi::kSbp2FuncLogin)) {
                    ++hba->target_count;
                }
            }
        }
    }

    hba->base.name          = "fw-sbp2";
    hba->base.max_targets   = hba->target_count;
    hba->base.host_id       = 0xFFu; // No target index reserved for initiator
    hba->base.max_dma_bytes = 65536u;
    hba->base.exec_cdb      = sbp2_exec_cdb;
    hba->base.exec_cdb_sg   = sbp2_exec_cdb_sg;
    return hba->target_count > 0u;
}

BlkDev* probe_sbp2_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    firewire::FwHost* host = firewire::probe_ohci_pci(ring, pinfo);
    if (!host) return nullptr;

    uint64_t pa = 0u;
    const uintptr_t va = blk_dma_va_base();
    abi::Sqe sqe = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, va, sizeof(Sbp2DmaMem), 0, 228);
    sqe.aux[0] = reinterpret_cast<uintptr_t>(&pa);
    if (usr::ring_call(ring, sqe) != 0 || pa == 0u || pa + sizeof(Sbp2DmaMem) > 0xFFFFFFFFULL) {
        return nullptr;
    }

    auto* raw = reinterpret_cast<uint8_t*>(va);
    for (size_t i = 0u; i < sizeof(Sbp2DmaMem); ++i) raw[i] = 0u;

    if (!init_sbp2_hba(&g_sbp2_hba, host, reinterpret_cast<Sbp2DmaMem*>(va), pa)) {
        return nullptr;
    }
    return scsi::attach_scsi_disk(&g_sbp2_hba.base, ring);
}

} // namespace blk::sbp2
