// IEEE 1394 Self-ID decoder, async transaction engine, and IEEE 1212 Config ROM parser
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/firewire.h"

namespace firewire {
namespace {

constexpr size_t kRomMaxQuads = 256u; // Standard 1 KiB Config ROM (0x400..0x7FC)

void copy_cstr(char* dst, size_t dst_cap, const char* src) {
    if (!dst || dst_cap == 0u) return;
    size_t i = 0u;
    if (src) {
        while (src[i] != '\0' && i + 1u < dst_cap) {
            dst[i] = src[i];
            ++i;
        }
    }
    dst[i] = '\0';
}

bool is_busy_event(uint8_t evt) {
    return evt == abi::kFwEvtAckBusyX || evt == abi::kFwEvtAckBusyA ||
           evt == abi::kFwEvtAckBusyB || evt == abi::kFwEvtAckTardy;
}

bool async_xact(FwHost* host, uint8_t generation, uint16_t dest_id, uint8_t speed,
                uint8_t tcode, uint16_t ext_tcode, uint64_t csr_addr,
                uint32_t quad_val, const void* tx_data, uint32_t tx_len,
                uint32_t* out_quad, void* rx_buf, uint32_t rx_cap, uint32_t* out_rx_len,
                uint8_t* out_rcode) {
    if (!host || !host->send_at_req || !host->poll_ar_resp) return false;
    if (out_rcode) *out_rcode = 0xFFu;
    if (out_rx_len) *out_rx_len = 0u;

    const bool is_write = (tcode == abi::kFwTcodeWriteQuadletReq || tcode == abi::kFwTcodeWriteBlockReq);

    for (uint32_t attempt = 0u; attempt < 4u; ++attempt) {
        if (host->get_generation && host->get_generation(host) != generation) return false;

        const uint8_t tlabel = static_cast<uint8_t>(host->next_tlabel++ & 0x3Fu);
        FwAsyncReq req{};
        req.generation   = generation;
        req.dest_id      = dest_id;
        req.speed        = speed;
        req.tlabel       = tlabel;
        req.tcode        = tcode;
        req.ext_tcode    = ext_tcode;
        req.dest_offset  = csr_addr;
        req.quadlet_data = quad_val;
        req.data         = tx_data;
        req.data_len     = tx_len;

        const uint8_t evt = host->send_at_req(host, req);
        if (evt == abi::kFwEvtBusReset) return false;
        if (is_busy_event(evt)) {
            if (host->wait_event) host->wait_event(host, 2u);
            continue;
        }
        if (evt == abi::kFwEvtAckComplete) {
            if (!is_write) return false;
            if (out_rcode) *out_rcode = abi::kFwRcodeComplete;
            return true;
        }
        if (evt != abi::kFwEvtAckPending) {
            return false;
        }

        // Split transaction: short active poll spin before sleeping on wait_event.
        for (uint32_t poll = 0u; poll < 564u; ++poll) {
            if ((poll & 0x3Fu) == 0u && host->get_generation && host->get_generation(host) != generation) {
                return false;
            }
            if (host->poll_ar_req) (void)host->poll_ar_req(host);

            FwAsyncResp resp{};
            resp.data     = static_cast<uint8_t*>(rx_buf);
            resp.data_cap = rx_cap;
            if (host->poll_ar_resp(host, &resp)) {
                if (resp.tlabel == tlabel &&
                    (resp.src_id & 0x3Fu) == (dest_id & 0x3Fu)) {
                    if (out_rcode) *out_rcode = resp.rcode;
                    if (resp.rcode != abi::kFwRcodeComplete) return false;
                    if (out_quad) *out_quad = resp.quadlet_data;
                    if (out_rx_len) *out_rx_len = resp.data_len;
                    return true;
                }
                continue;
            }
            if (poll >= 64u && host->wait_event) host->wait_event(host, 1u);
        }
    }
    return false;
}

// Extract ASCII text from an IEEE 1212 textual descriptor leaf at `leaf_idx`.
void parse_text_leaf(const uint32_t* quads, size_t quad_count, size_t leaf_idx,
                     char* out_str, size_t out_cap) {
    if (!out_str || out_cap == 0u || leaf_idx >= quad_count) return;
    const uint16_t leaf_len = static_cast<uint16_t>((quads[leaf_idx] >> 16) & 0xFFFFu);
    if (leaf_len < 3u || leaf_idx + 1u + leaf_len > quad_count) return;

    // Quadlet +1: specifier_type (bits 31:24) + specifier_id (bits 23:0)
    // Quadlet +2: language_id
    // Quadlets +3..leaf_len: minimal ASCII characters packed big-endian
    const uint8_t spec_type = static_cast<uint8_t>((quads[leaf_idx + 1u] >> 24) & 0xFFu);
    if (spec_type != 0u) return;

    size_t pos = 0u;
    for (size_t q = 2u; q < leaf_len && pos + 1u < out_cap; ++q) {
        const uint32_t w = quads[leaf_idx + 1u + q];
        for (int shift = 24; shift >= 0 && pos + 1u < out_cap; shift -= 8) {
            const char c = static_cast<char>((w >> shift) & 0xFFu);
            if (c == '\0') {
                out_str[pos] = '\0';
                // Trim trailing spaces
                while (pos > 0u && out_str[pos - 1u] == ' ') out_str[--pos] = '\0';
                return;
            }
            if (c >= 0x20 && c <= 0x7E) {
                out_str[pos++] = c;
            }
        }
    }
    out_str[pos] = '\0';
    while (pos > 0u && out_str[pos - 1u] == ' ') out_str[--pos] = '\0';
}

void parse_lun_directory(const uint32_t* quads, size_t quad_count, size_t dir_idx,
                         FwUnitInfo* unit) {
    if (!unit || dir_idx >= quad_count) return;
    const uint16_t dir_len = static_cast<uint16_t>((quads[dir_idx] >> 16) & 0xFFFFu);
    if (dir_len == 0u || dir_idx + 1u + dir_len > quad_count) return;

    for (size_t i = 0u; i < dir_len; ++i) {
        const size_t eidx = dir_idx + 1u + i;
        const uint32_t entry = quads[eidx];
        const uint8_t key = static_cast<uint8_t>((entry >> 24) & 0xFFu);
        const uint32_t val = entry & 0x00FFFFFFu;
        if (key == abi::kFwRomKeyLun) {
            if (unit->lun_count < kFwMaxLunsPerUnit) {
                unit->luns[unit->lun_count] = static_cast<uint16_t>(val & 0xFFFFu);
                unit->lun_dev_types[unit->lun_count] = static_cast<uint8_t>((val >> 16) & 0x1Fu);
                ++unit->lun_count;
            }
        } else if (key == abi::kFwRomKeyModelId && unit->model_id == 0u) {
            unit->model_id = val;
        } else if (key == abi::kFwRomKeyTextDesc && unit->model_name[0] == '\0') {
            parse_text_leaf(quads, quad_count, eidx + val, unit->model_name, sizeof(unit->model_name));
        }
    }
}

void parse_unit_directory(const uint32_t* quads, size_t quad_count, size_t dir_idx,
                          uint16_t node_id, uint8_t speed, const FwConfigRom& rom,
                          FwUnitInfo* unit) {
    if (!unit || dir_idx >= quad_count) return;
    const uint16_t dir_len = static_cast<uint16_t>((quads[dir_idx] >> 16) & 0xFFFFu);
    if (dir_len == 0u || dir_idx + 1u + dir_len > quad_count) return;

    *unit = FwUnitInfo{};
    unit->present   = true;
    unit->node_id   = node_id;
    unit->phy_id    = static_cast<uint8_t>(node_id & 0x3Fu);
    unit->speed     = speed;
    unit->max_rec   = rom.max_rec;
    unit->vendor_id = rom.vendor_id;
    unit->model_id  = rom.model_id;
    copy_cstr(unit->vendor_name, sizeof(unit->vendor_name), rom.vendor_name);
    copy_cstr(unit->model_name, sizeof(unit->model_name), rom.model_name);

    for (size_t i = 0u; i < dir_len; ++i) {
        const size_t eidx = dir_idx + 1u + i;
        const uint32_t entry = quads[eidx];
        const uint8_t key = static_cast<uint8_t>((entry >> 24) & 0xFFu);
        const uint32_t val = entry & 0x00FFFFFFu;

        switch (key) {
            case abi::kFwRomKeySpecifierId:
                unit->specifier_id = val;
                break;
            case abi::kFwRomKeyVersion:
                unit->version = val;
                break;
            case abi::kFwRomKeyModelId:
                unit->model_id = val;
                break;
            case abi::kFwRomKeyMgmtAgent:
                unit->mgmt_agent_addr = abi::kFwCsrBase + (static_cast<uint64_t>(val) << 2);
                break;
            case abi::kFwRomKeyFirmwareRev:
                unit->firmware_rev = val;
                break;
            case abi::kFwRomKeyReconnectTo:
                unit->reconnect_timeout = val;
                break;
            case abi::kFwRomKeyUnitChars:
                unit->unit_characteristics = val;
                break;
            case abi::kFwRomKeyLun:
                if (unit->lun_count < kFwMaxLunsPerUnit) {
                    unit->luns[unit->lun_count] = static_cast<uint16_t>(val & 0xFFFFu);
                    unit->lun_dev_types[unit->lun_count] = static_cast<uint8_t>((val >> 16) & 0x1Fu);
                    ++unit->lun_count;
                }
                break;
            case abi::kFwRomKeyLunDir:
                parse_lun_directory(quads, quad_count, eidx + val, unit);
                break;
            case abi::kFwRomKeyTextDesc:
                parse_text_leaf(quads, quad_count, eidx + val, unit->model_name, sizeof(unit->model_name));
                break;
            default:
                break;
        }
    }
}

struct RomCache {
    FwHost*  host = nullptr;
    uint8_t  generation = 0;
    uint16_t node_id = 0;
    uint8_t  speed = abi::kFwSpeedS100;
    uint32_t quads[kRomMaxQuads]{};
    uint32_t valid_bits[kRomMaxQuads / 32u]{};
    size_t   max_idx = 0u;

    bool fetch(size_t idx) {
        if (idx >= kRomMaxQuads) return false;
        const uint32_t mask = 1u << (idx & 31u);
        if ((valid_bits[idx >> 5] & mask) != 0u) return true;
        uint32_t v = 0u;
        if (!read_quadlet(host, generation, node_id, speed,
                          abi::kFwCsrConfigRom + static_cast<uint64_t>(idx) * 4ULL, &v)) {
            return false;
        }
        quads[idx] = v;
        valid_bits[idx >> 5] |= mask;
        if (idx + 1u > max_idx) max_idx = idx + 1u;
        return true;
    }

    bool fetch_range(size_t start, size_t count) {
        for (size_t i = 0u; i < count; ++i) {
            if (!fetch(start + i)) return false;
        }
        return true;
    }

    void fetch_directory(size_t dir_idx, int depth) {
        if (depth > 3 || !fetch(dir_idx)) return;
        const uint16_t dir_len = static_cast<uint16_t>((quads[dir_idx] >> 16) & 0xFFFFu);
        if (dir_len == 0u || dir_idx + 1u + dir_len > kRomMaxQuads) return;
        if (!fetch_range(dir_idx + 1u, dir_len)) return;

        for (size_t i = 0u; i < dir_len; ++i) {
            const size_t eidx = dir_idx + 1u + i;
            const uint32_t entry = quads[eidx];
            const uint8_t key = static_cast<uint8_t>((entry >> 24) & 0xFFu);
            const uint32_t val = entry & 0x00FFFFFFu;
            if (key == abi::kFwRomKeyUnitDir || key == abi::kFwRomKeyLunDir) {
                fetch_directory(eidx + val, depth + 1);
            } else if (key == abi::kFwRomKeyTextDesc) {
                const size_t lidx = eidx + val;
                if (fetch(lidx)) {
                    const uint16_t llen = static_cast<uint16_t>((quads[lidx] >> 16) & 0xFFFFu);
                    if (llen > 0u && lidx + 1u + llen <= kRomMaxQuads) {
                        (void)fetch_range(lidx + 1u, llen);
                    }
                }
            }
        }
    }
};

} // namespace

bool decode_self_id(const uint32_t* quads, size_t quad_count,
                    uint8_t generation, uint16_t local_node_id,
                    FwTopology* out_topo) {
    if (!quads || !out_topo || quad_count < 2u || (quad_count & 1u) != 0u) return false;

    *out_topo = FwTopology{};
    out_topo->generation    = generation;
    out_topo->local_node_id = local_node_id;
    out_topo->bus_id        = static_cast<uint16_t>((local_node_id >> 6) & 0x3FFu);
    out_topo->local_phy_id  = static_cast<uint8_t>(local_node_id & 0x3Fu);

    bool expect_more = false;
    uint8_t cur_phy = 0u;
    uint8_t next_seq = 0u;
    uint8_t count = 0u;

    for (size_t i = 0u; i < quad_count; i += 2u) {
        const uint32_t q     = quads[i];
        const uint32_t q_inv = quads[i + 1u];
        // IEEE 1394-1995 §4.3.4.1: every Self-ID quadlet is followed by its bitwise complement.
        if ((q ^ q_inv) != 0xFFFFFFFFu) return false;
        // Top 2 bits must be 10b (Self-ID PHY packet).
        if ((q >> 30) != 2u) return false;

        const uint8_t phy_id = static_cast<uint8_t>((q >> 24) & 0x3Fu);
        const bool is_ext = ((q >> 23) & 1u) != 0u;
        const bool more   = (q & 1u) != 0u;

        if (!is_ext) {
            if (expect_more) return false;
            if (phy_id >= abi::kFwMaxNodes || phy_id != count) return false;

            FwNodeInfo& n = out_topo->nodes[phy_id];
            n = FwNodeInfo{};
            n.present         = true;
            n.phy_id          = phy_id;
            n.node_id         = static_cast<uint16_t>((out_topo->bus_id << 6) | phy_id);
            n.link_active     = ((q >> 22) & 1u) != 0u;
            n.gap_count       = static_cast<uint8_t>((q >> 16) & 0x3Fu);
            n.max_speed       = static_cast<uint8_t>((q >> 14) & 0x3u);
            n.contender       = ((q >> 11) & 1u) != 0u;
            n.power_class     = static_cast<uint8_t>((q >> 8) & 0x7u);
            n.initiated_reset = ((q >> 1) & 1u) != 0u;

            uint8_t ports = 0u;
            if (((q >> 6) & 0x3u) != 0u) ++ports;
            if (((q >> 4) & 0x3u) != 0u) ++ports;
            if (((q >> 2) & 0x3u) != 0u) ++ports;
            n.port_count = ports;

            out_topo->root_id = phy_id;
            if (n.link_active && n.contender) {
                out_topo->irm_id = phy_id;
            }

            cur_phy = phy_id;
            next_seq = 0u;
            expect_more = more;
            ++count;
        } else {
            if (!expect_more || phy_id != cur_phy) return false;
            const uint8_t seq = static_cast<uint8_t>((q >> 20) & 0x7u);
            if (seq != next_seq || seq > 2u) return false;

            FwNodeInfo& n = out_topo->nodes[phy_id];
            for (int shift = 16; shift >= 2; shift -= 2) {
                if (((q >> shift) & 0x3u) != 0u) ++n.port_count;
            }
            ++next_seq;
            expect_more = more;
        }
    }

    if (expect_more || count == 0u) return false;
    out_topo->node_count = count;
    return true;
}

bool read_quadlet(FwHost* host, uint8_t generation, uint16_t dest_id, uint8_t speed,
                  uint64_t csr_addr, uint32_t* out_val, uint8_t* out_rcode) {
    if (!out_val) return false;
    uint32_t v = 0u;
    if (!async_xact(host, generation, dest_id, speed, abi::kFwTcodeReadQuadletReq, 0u,
                    csr_addr, 0u, nullptr, 0u, &v, nullptr, 0u, nullptr, out_rcode)) {
        return false;
    }
    *out_val = v;
    return true;
}

bool write_quadlet(FwHost* host, uint8_t generation, uint16_t dest_id, uint8_t speed,
                   uint64_t csr_addr, uint32_t val, uint8_t* out_rcode) {
    return async_xact(host, generation, dest_id, speed, abi::kFwTcodeWriteQuadletReq, 0u,
                      csr_addr, val, nullptr, 0u, nullptr, nullptr, 0u, nullptr, out_rcode);
}

bool read_block(FwHost* host, uint8_t generation, uint16_t dest_id, uint8_t speed,
                uint64_t csr_addr, void* out_buf, uint32_t len, uint8_t* out_rcode) {
    if (!out_buf || len == 0u) return false;
    uint32_t got = 0u;
    if (!async_xact(host, generation, dest_id, speed, abi::kFwTcodeReadBlockReq, 0u,
                    csr_addr, 0u, nullptr, len, nullptr, out_buf, len, &got, out_rcode)) {
        return false;
    }
    return got >= len;
}

bool write_block(FwHost* host, uint8_t generation, uint16_t dest_id, uint8_t speed,
                 uint64_t csr_addr, const void* buf, uint32_t len, uint8_t* out_rcode) {
    if (!buf || len == 0u) return false;
    return async_xact(host, generation, dest_id, speed, abi::kFwTcodeWriteBlockReq, 0u,
                      csr_addr, 0u, buf, len, nullptr, nullptr, 0u, nullptr, out_rcode);
}

bool lock_compare_swap(FwHost* host, uint8_t generation, uint16_t dest_id, uint8_t speed,
                       uint64_t csr_addr, uint32_t expected, uint32_t desired,
                       uint32_t* out_old, uint8_t* out_rcode) {
    uint8_t tx[8]{};
    abi::wr_be32(tx, expected);
    abi::wr_be32(tx + 4, desired);
    uint8_t rx[4]{};
    uint32_t rx_len = 0u;
    if (!async_xact(host, generation, dest_id, speed, abi::kFwTcodeLockReq,
                    abi::kFwExtTcodeCompareSwap, csr_addr, 0u, tx, sizeof(tx),
                    nullptr, rx, sizeof(rx), &rx_len, out_rcode)) {
        return false;
    }
    if (rx_len < 4u) return false;
    if (out_old) *out_old = abi::rd_be32(rx);
    return true;
}

bool parse_config_rom_quads(const uint32_t* quads, size_t quad_count,
                            uint16_t node_id, uint8_t speed, FwConfigRom* out_rom) {
    if (!quads || !out_rom || quad_count < 5u) return false;
    *out_rom = FwConfigRom{};

    const uint8_t info_len = static_cast<uint8_t>((quads[0] >> 24) & 0xFFu);
    if (info_len < 4u || quads[1] != abi::kFwBusInfoMagic) return false;

    const uint32_t bus_opt = quads[2];
    out_rom->valid       = true;
    out_rom->bus_options = bus_opt;
    out_rom->max_rec     = static_cast<uint8_t>((bus_opt >> 12) & 0xFu);
    out_rom->max_rom     = static_cast<uint8_t>((bus_opt >> 8) & 0x3u);
    out_rom->link_spd    = static_cast<uint8_t>(bus_opt & 0x7u);
    out_rom->guid        = (static_cast<uint64_t>(quads[3]) << 32) | static_cast<uint64_t>(quads[4]);

    const size_t root_idx = 1u + static_cast<size_t>(info_len);
    if (root_idx >= quad_count) return true;

    const uint16_t root_len = static_cast<uint16_t>((quads[root_idx] >> 16) & 0xFFFFu);
    if (root_len == 0u || root_idx + 1u + root_len > quad_count) return true;

    // First pass: capture root vendor/model IDs and textual descriptors
    uint8_t last_key = 0u;
    for (size_t i = 0u; i < root_len; ++i) {
        const size_t eidx = root_idx + 1u + i;
        const uint32_t entry = quads[eidx];
        const uint8_t key = static_cast<uint8_t>((entry >> 24) & 0xFFu);
        const uint32_t val = entry & 0x00FFFFFFu;

        if (key == abi::kFwRomKeyVendorId) {
            out_rom->vendor_id = val;
            last_key = key;
        } else if (key == abi::kFwRomKeyModelId) {
            out_rom->model_id = val;
            last_key = key;
        } else if (key == abi::kFwRomKeyTextDesc) {
            if (last_key == abi::kFwRomKeyModelId) {
                parse_text_leaf(quads, quad_count, eidx + val, out_rom->model_name, sizeof(out_rom->model_name));
            } else if (out_rom->vendor_name[0] == '\0') {
                parse_text_leaf(quads, quad_count, eidx + val, out_rom->vendor_name, sizeof(out_rom->vendor_name));
            }
        }
    }

    // Second pass: parse all Unit Directories (inheriting root vendor/model metadata)
    for (size_t i = 0u; i < root_len; ++i) {
        const size_t eidx = root_idx + 1u + i;
        const uint32_t entry = quads[eidx];
        const uint8_t key = static_cast<uint8_t>((entry >> 24) & 0xFFu);
        const uint32_t val = entry & 0x00FFFFFFu;
        if (key == abi::kFwRomKeyUnitDir && out_rom->unit_count < kFwMaxUnitsPerNode) {
            parse_unit_directory(quads, quad_count, eidx + val, node_id, speed, *out_rom,
                                 &out_rom->units[out_rom->unit_count]);
            if (out_rom->units[out_rom->unit_count].present) {
                ++out_rom->unit_count;
            }
        }
    }

    return true;
}

bool read_config_rom(FwHost* host, uint8_t generation, uint16_t node_id, uint8_t speed,
                     FwConfigRom* out_rom) {
    if (!host || !out_rom) return false;
    *out_rom = FwConfigRom{};

    RomCache cache{};
    cache.host       = host;
    cache.generation = generation;
    cache.node_id    = node_id;
    cache.speed      = speed;

    // Fetch Bus Info Block (quadlets 0..4)
    if (!cache.fetch_range(0u, 5u)) return false;
    const uint8_t info_len = static_cast<uint8_t>((cache.quads[0] >> 24) & 0xFFu);
    if (info_len < 4u || cache.quads[1] != abi::kFwBusInfoMagic) return false;

    const size_t root_idx = 1u + static_cast<size_t>(info_len);
    cache.fetch_directory(root_idx, 0);

    return parse_config_rom_quads(cache.quads, cache.max_idx, node_id, speed, out_rom);
}

bool scan_bus(FwHost* host, FwBus* out_bus) {
    if (!host || !out_bus || !host->get_self_ids || !host->get_node_id) return false;
    *out_bus = FwBus{};
    out_bus->host = host;

    uint32_t self_ids[256]{};
    size_t self_id_count = 0u;
    uint8_t gen = 0u;
    if (!host->get_self_ids(host, self_ids, 256u, &self_id_count, &gen)) {
        return false;
    }

    const uint16_t local_id = host->get_node_id(host);
    if (!decode_self_id(self_ids, self_id_count, gen, local_id, &out_bus->topo)) {
        return false;
    }

    for (uint8_t phy = 0u; phy < out_bus->topo.node_count && out_bus->dev_count < kFwMaxDevices; ++phy) {
        const FwNodeInfo& node = out_bus->topo.nodes[phy];
        if (!node.present || !node.link_active || phy == out_bus->topo.local_phy_id) continue;

        const uint8_t spd = effective_speed(out_bus->topo, phy);
        FwDevice& dev = out_bus->devs[out_bus->dev_count];
        dev = FwDevice{};
        dev.active  = true;
        dev.node_id = node.node_id;
        dev.phy_id  = phy;
        dev.speed   = spd;
        if (read_config_rom(host, gen, node.node_id, spd, &dev.rom)) {
            ++out_bus->dev_count;
        }
    }
    return true;
}

} // namespace firewire
