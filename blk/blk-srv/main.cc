#include "abi/endian.h"
#include "common/ring_client.h"
#include "drivers/blk_drv.h"

namespace {

inline void mb() { blk::blk_mb(); }

uintptr_t shm_va_base() {
#if __SIZEOF_POINTER__ == 8 && !defined(__sparc__)
    return 0x0000001000120000ULL;
#else
    return 0x10120000U;
#endif
}

constexpr size_t kMaxMappedShm = 64;
constexpr uintptr_t kShmSlotStride = 0x40000u; // 256 KiB per SHM slot (supports multi-page client SHMs)
uintptr_t g_shm_va[kMaxMappedShm];

char* map_client_shm(abi::IoRing& ring, uint32_t shm_id) {
    if (shm_id == 0 || shm_id >= kMaxMappedShm) return nullptr;
    if (g_shm_va[shm_id] == 0) {
        const uintptr_t va = shm_va_base() + static_cast<uintptr_t>(shm_id) * kShmSlotStride;
        if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmMap, shm_id, va, 0, 0, 200)) != 0) {
            return nullptr;
        }
        g_shm_va[shm_id] = va;
    }
    return reinterpret_cast<char*>(g_shm_va[shm_id]);
}

} // namespace

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    abi::IoRing ring;
    usr::ring_init(ring);

    blk::BlkDev* dev = blk::probe_blk(ring);
    uint8_t* ramdisk = nullptr;
    constexpr uint32_t kRamdiskBaseSec = 64;
    constexpr uint32_t kRamdiskSectors = 448; // 224 KiB demand-zero fallback RAM disk for non-VirtIO targets
    if (!dev) {
        const uintptr_t rd_va = shm_va_base() + kMaxMappedShm * kShmSlotStride;
        if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kMap, 0, rd_va,
                                               kRamdiskSectors * 512u,
                                               abi::kProtRead | abi::kProtWrite | abi::kMapLazy, 107)) == 0) {
            ramdisk = reinterpret_cast<uint8_t*>(rd_va);
        }
    }

    static constexpr char kDevPath[] = "/dev/blk0";
    const int32_t ep_disk = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kServe, 0,
                                                               reinterpret_cast<uintptr_t>(kDevPath),
                                                               sizeof(kDevPath) - 1, 0, 102));

    static constexpr char kAlias[] = "/disk0";
    abi::Sqe bind_sqe = usr::make_sqe(abi::OpCode::kBind, 0,
                                      reinterpret_cast<uintptr_t>(kAlias),
                                      sizeof(kAlias) - 1, 0, 103);
    bind_sqe.aux[0] = reinterpret_cast<uintptr_t>(kDevPath);
    bind_sqe.aux[1] = sizeof(kDevPath) - 1;
    usr::ring_call(ring, bind_sqe);

    // Parse Apple Partition Map (APM), GPT, or MBR (+ EBR extended) partition table
    // and expose /dev/blk0p1..p16 plus /dev/blk0.parts.
    constexpr size_t kMaxParts = 16;
    struct DiskPart {
        bool     valid;
        uint8_t  type;
        uint32_t start_lba;
        uint32_t sectors;
        int32_t  ep;
        char     label[24];
    };
    static constexpr const char* kPartPaths[kMaxParts] = {
        "/dev/blk0p1",  "/dev/blk0p2",  "/dev/blk0p3",  "/dev/blk0p4",
        "/dev/blk0p5",  "/dev/blk0p6",  "/dev/blk0p7",  "/dev/blk0p8",
        "/dev/blk0p9",  "/dev/blk0p10", "/dev/blk0p11", "/dev/blk0p12",
        "/dev/blk0p13", "/dev/blk0p14", "/dev/blk0p15", "/dev/blk0p16",
    };
    DiskPart parts[kMaxParts]{};
    const char* part_scheme = "none";
    auto register_part = [&](size_t idx, uint8_t ptype, uint32_t start, uint32_t count, const char* lbl) {
        if (idx >= kMaxParts || count == 0) return;
        parts[idx].valid = true;
        parts[idx].type = ptype;
        parts[idx].start_lba = start;
        parts[idx].sectors = count;
        size_t j = 0;
        if (lbl) {
            while (lbl[j] != '\0' && j + 1 < sizeof(parts[idx].label)) {
                parts[idx].label[j] = lbl[j];
                ++j;
            }
        }
        parts[idx].label[j] = '\0';
        parts[idx].ep = usr::ring_call(ring, usr::make_sqe(
            abi::OpCode::kServe, 0,
            reinterpret_cast<uintptr_t>(kPartPaths[idx]),
            usr::cstr_len(kPartPaths[idx]), 0, 103));
    };
    if (dev) {
        char sec0[512]{};
        if (dev->read_sector(dev, ring, 0, sec0, 512)) {
            bool parsed = false;
            // 1. Apple Partition Map (APM): "ER" Driver Descriptor Map at block 0 or "PM" at block 1.
            uint32_t apm_blk_sz = 512u;
            bool try_apm = false;
            if (sec0[0] == 'E' && sec0[1] == 'R') {
                const uint16_t bsz = abi::rd_be16(reinterpret_cast<const uint8_t*>(sec0 + 2));
                if (bsz == 512u || bsz == 2048u) {
                    apm_blk_sz = bsz;
                    try_apm = true;
                }
            }
            char sec1[512]{};
            const uint32_t sec_per_blk = apm_blk_sz / 512u;
            if (!try_apm && dev->read_sector(dev, ring, 1, sec1, 512) && sec1[0] == 'P' && sec1[1] == 'M') {
                try_apm = true;
            }
            if (try_apm && dev->read_sector(dev, ring, sec_per_blk, sec1, 512) &&
                sec1[0] == 'P' && sec1[1] == 'M') {
                const uint32_t map_cnt = abi::rd_be32(reinterpret_cast<const uint8_t*>(sec1 + 4));
                if (map_cnt > 0 && map_cnt <= 256u) {
                    parsed = true;
                    part_scheme = "APM";
                    size_t pidx = 0;
                    for (uint32_t m = 0; m < map_cnt && pidx < kMaxParts; ++m) {
                        char psec[512]{};
                        if (!dev->read_sector(dev, ring, (1u + m) * sec_per_blk, psec, 512)) break;
                        if (psec[0] != 'P' || psec[1] != 'M') break;
                        const uint32_t pstart = abi::rd_be32(reinterpret_cast<const uint8_t*>(psec + 8)) * sec_per_blk;
                        const uint32_t pcount = abi::rd_be32(reinterpret_cast<const uint8_t*>(psec + 12)) * sec_per_blk;
                        char ptype_str[24]{};
                        for (size_t k = 0; k < 23 && psec[48 + k] != '\0'; ++k) ptype_str[k] = psec[48 + k];
                        // Skip Apple_Free gaps; expose partition map & all real Apple/Unix partitions.
                        if (ptype_str[0] == 'A' && ptype_str[6] == 'F' && ptype_str[7] == 'r' &&
                            ptype_str[8] == 'e' && ptype_str[9] == 'e') {
                            continue;
                        }
                        uint8_t code = 0xAFu; // Apple HFS/APM default
                        if (ptype_str[0] == 'A' && ptype_str[6] == 'U' && ptype_str[7] == 'N') code = 0x83u;
                        register_part(pidx++, code, pstart, pcount, ptype_str);
                    }
                }
            }
            // 2. GPT (GUID Partition Table): protective MBR (0xEE) or "EFI PART" at LBA 1.
            if (!parsed && static_cast<uint8_t>(sec0[510]) == 0x55u && static_cast<uint8_t>(sec0[511]) == 0xAAu) {
                bool has_ee = false;
                for (size_t i = 0; i < 4; ++i) {
                    if (static_cast<uint8_t>(sec0[446 + i * 16 + 4]) == 0xEEu) has_ee = true;
                }
                if (has_ee) {
                    char gpt_hdr[512]{};
                    if (dev->read_sector(dev, ring, 1, gpt_hdr, 512) &&
                        gpt_hdr[0] == 'E' && gpt_hdr[1] == 'F' && gpt_hdr[2] == 'I' && gpt_hdr[3] == ' ' &&
                        gpt_hdr[4] == 'P' && gpt_hdr[5] == 'A' && gpt_hdr[6] == 'R' && gpt_hdr[7] == 'T') {
                        const uint64_t ent_lba = abi::rd_le64(reinterpret_cast<const uint8_t*>(gpt_hdr + 72));
                        const uint32_t ent_cnt = abi::rd_le32(reinterpret_cast<const uint8_t*>(gpt_hdr + 80));
                        const uint32_t ent_sz  = abi::rd_le32(reinterpret_cast<const uint8_t*>(gpt_hdr + 84));
                        if (ent_sz >= 128u && ent_sz <= 512u && (512u % ent_sz) == 0 && ent_cnt > 0) {
                            parsed = true;
                            part_scheme = "GPT";
                            const uint32_t per_sec = 512u / ent_sz;
                            const uint32_t max_ent = (ent_cnt < 128u) ? ent_cnt : 128u;
                            size_t pidx = 0;
                            char gpt_ent[512]{};
                            uint32_t loaded_sec = 0xFFFFFFFFu;
                            for (uint32_t i = 0; i < max_ent && pidx < kMaxParts; ++i) {
                                const uint32_t s_idx = i / per_sec;
                                if (s_idx != loaded_sec) {
                                    if (!dev->read_sector(dev, ring, ent_lba + s_idx, gpt_ent, 512)) break;
                                    loaded_sec = s_idx;
                                }
                                const uint8_t* e = reinterpret_cast<const uint8_t*>(gpt_ent + (i % per_sec) * ent_sz);
                                bool nonempty = false;
                                for (size_t g = 0; g < 16; ++g) if (e[g] != 0) { nonempty = true; break; }
                                if (!nonempty) continue;
                                const uint64_t first = abi::rd_le64(e + 32);
                                const uint64_t last  = abi::rd_le64(e + 40);
                                if (first > 0 && last >= first) {
                                    const uint32_t g0 = abi::rd_le32(e);
                                    const char* glbl = (g0 == 0xC12A7328u) ? "EFI_System"
                                                     : (g0 == 0x0FC63DAFu) ? "Linux_FS"
                                                     : (g0 == 0xEBD0A0A2u) ? "Basic_Data"
                                                     : (g0 == 0x48465300u) ? "Apple_HFS+"
                                                                           : "GPT_Part";
                                    const uint8_t pcode = (g0 == 0xC12A7328u) ? 0xEFu
                                                        : (g0 == 0xEBD0A0A2u) ? 0x0Cu
                                                        : (g0 == 0x48465300u) ? 0xAFu : 0x83u;
                                    register_part(pidx++, pcode, static_cast<uint32_t>(first),
                                                  static_cast<uint32_t>(last - first + 1u), glbl);
                                }
                            }
                        }
                    }
                }
            }
            // 3. Standard MBR (+ EBR extended/logical partitions 0x05/0x0F).
            if (!parsed && static_cast<uint8_t>(sec0[510]) == 0x55u && static_cast<uint8_t>(sec0[511]) == 0xAAu) {
                part_scheme = "MBR";
                uint32_t ext_base = 0;
                for (size_t i = 0; i < 4; ++i) {
                    const uint8_t* e = reinterpret_cast<const uint8_t*>(sec0 + 446 + i * 16);
                    const uint8_t ptype = e[4];
                    const uint32_t start = abi::rd_le32(e + 8);
                    const uint32_t count = abi::rd_le32(e + 12);
                    if (ptype == 0 || count == 0) continue;
                    if (ptype == 0x05u || ptype == 0x0Fu) {
                        ext_base = start;
                        continue;
                    }
                    const char* mlbl = (ptype == 0x83u) ? "Linux"
                                     : (ptype == 0x0Bu || ptype == 0x0Cu) ? "FAT32"
                                     : (ptype == 0xEFu) ? "EFI" : "MBR";
                    register_part(i, ptype, start, count, mlbl);
                }
                if (ext_base != 0) {
                    uint32_t ebr_lba = ext_base;
                    size_t log_idx = 4;
                    for (int chain = 0; chain < 12 && log_idx < kMaxParts; ++chain) {
                        char ebr[512]{};
                        if (!dev->read_sector(dev, ring, ebr_lba, ebr, 512) ||
                            static_cast<uint8_t>(ebr[510]) != 0x55u ||
                            static_cast<uint8_t>(ebr[511]) != 0xAAu) break;
                        const uint8_t* e0 = reinterpret_cast<const uint8_t*>(ebr + 446);
                        if (e0[4] != 0 && abi::rd_le32(e0 + 12) > 0) {
                            register_part(log_idx++, e0[4], ebr_lba + abi::rd_le32(e0 + 8),
                                          abi::rd_le32(e0 + 12), "Logical");
                        }
                        const uint8_t* e1 = reinterpret_cast<const uint8_t*>(ebr + 446 + 16);
                        const uint32_t next_off = abi::rd_le32(e1 + 8);
                        if (e1[4] == 0 || next_off == 0) break;
                        ebr_lba = ext_base + next_off;
                    }
                }
            }
        }
    }
    static constexpr char kPartsInfoPath[] = "/dev/blk0.parts";
    const int32_t ep_parts = usr::ring_call(ring, usr::make_sqe(
        abi::OpCode::kServe, 0, reinterpret_cast<uintptr_t>(kPartsInfoPath),
        sizeof(kPartsInfoPath) - 1, 0, 104));

    abi::IpcMsg msg;
    bool has_reply = false;
    bool has_pending_msg = false;
    uint32_t reply_req_id = 0;
    uint32_t reply_status = 0;
    for (;;) {
        int32_t r = 1;
        if (has_pending_msg) {
            has_pending_msg = false;
        } else {
            r = usr::ipc_reply_and_recv(ring, abi::kIpcRecvAny, &msg,
                                        has_reply, reply_req_id, reply_status);
            has_reply = false;
        }
        if (r > 0) {
            const int32_t cur_ep = static_cast<int32_t>(msg.reserved);
            int32_t reply_code = abi::kErrOk;
            if (cur_ep == ep_parts) {
                if (msg.op == static_cast<uint32_t>(abi::OpCode::kRead) && msg.shm_id != 0 && msg.len > 0) {
                    char* dst = map_client_shm(ring, msg.shm_id);
                    if (dst && msg.shm_offset <= 262144u && msg.len <= 262144u - msg.shm_offset) {
                        static char ptxt[1024];
                        size_t pos = 0;
                        pos = usr::append_str(ptxt, pos, "scheme=");
                        pos = usr::append_str(ptxt, pos, part_scheme);
                        ptxt[pos++] = '\n';
                        for (size_t i = 0; i < kMaxParts; ++i) {
                            if (!parts[i].valid) continue;
                            if (pos + 80 >= sizeof(ptxt)) break;
                            pos = usr::append_str(ptxt, pos, kPartPaths[i]);
                            pos = usr::append_str(ptxt, pos, " lba=");
                            pos = usr::append_uint(ptxt, pos, parts[i].start_lba);
                            pos = usr::append_str(ptxt, pos, " sectors=");
                            pos = usr::append_uint(ptxt, pos, parts[i].sectors);
                            pos = usr::append_str(ptxt, pos, " type=");
                            pos = usr::append_str(ptxt, pos, parts[i].label[0] ? parts[i].label : "part");
                            ptxt[pos++] = '\n';
                        }
                        const size_t off = msg.file_offset;
                        size_t n = 0;
                        if (off < pos) {
                            n = pos - off;
                            if (n > msg.len) n = msg.len;
                            for (size_t k = 0; k < n; ++k) dst[msg.shm_offset + k] = ptxt[off + k];
                        }
                        reply_code = static_cast<int32_t>(n);
                    } else {
                        reply_code = abi::kErrInval;
                    }
                }
            } else {
                uint32_t lba_base = 0;
                uint32_t lba_limit = 0xFFFFFFFFu;
                bool valid_ep = (cur_ep == ep_disk);
                for (size_t i = 0; i < kMaxParts; ++i) {
                    if (parts[i].valid && cur_ep == parts[i].ep) {
                        lba_base = parts[i].start_lba;
                        lba_limit = parts[i].sectors;
                        valid_ep = true;
                        break;
                    }
                }
                if (valid_ep && msg.shm_id != 0 && msg.len > 0) {
                    if (msg.len > 16384u || msg.shm_offset > 262144u || msg.len > 262144u - msg.shm_offset) {
                        reply_code = abi::kErrInval;
                    } else {
                    const uint32_t nsecs = (msg.len + 511u) / 512u;
                    if (msg.file_offset >= lba_limit || nsecs > lba_limit - msg.file_offset) {
                        reply_code = abi::kErrInval;
                    } else {
                        const uint32_t phys_sec = lba_base + msg.file_offset;
                        const bool is_write = (msg.op == static_cast<uint32_t>(abi::OpCode::kWrite));
                        bool done_direct = false;
                        // Zero-copy direct-DMA fast path with 2-request doorbell batching.
                        if (dev && dev->io_direct_batch && (msg.len & 511u) == 0 && msg.len <= 4096u) {
                            uint64_t shm_pa = 0;
                            abi::Sqe pin = usr::make_sqe(abi::OpCode::kDmaAlloc, msg.shm_id, 0, msg.len, 1, 110);
                            pin.offset = msg.shm_offset;
                            pin.aux[0] = reinterpret_cast<uintptr_t>(&shm_pa);
                            if (usr::ring_call(ring, pin) == 0 && shm_pa != 0) {
                                blk::DirectReq batch[2]{};
                                batch[0] = {is_write, phys_sec, shm_pa, msg.len, msg.req_id};
                                size_t bcnt = 1;
                                abi::IpcMsg msg2{};
                                if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIpcRecv,
                                                                       abi::kIpcRecvAny,
                                                                       reinterpret_cast<uintptr_t>(&msg2),
                                                                       sizeof(msg2), 1, 111)) > 0) {
                                    const int32_t ep2 = static_cast<int32_t>(msg2.reserved);
                                    uint32_t base2 = 0, lim2 = 0xFFFFFFFFu;
                                    bool ok2 = (ep2 == ep_disk);
                                    for (size_t i = 0; i < kMaxParts; ++i) {
                                        if (parts[i].valid && ep2 == parts[i].ep) {
                                            base2 = parts[i].start_lba;
                                            lim2 = parts[i].sectors;
                                            ok2 = true;
                                            break;
                                        }
                                    }
                                    const uint32_t n2 = (msg2.len + 511u) / 512u;
                                    uint64_t pa2 = 0;
                                    if (ok2 && msg2.shm_id != 0 && msg2.len > 0 && (msg2.len & 511u) == 0 &&
                                        msg2.len <= 4096u && msg2.file_offset < lim2 && n2 <= lim2 - msg2.file_offset) {
                                        abi::Sqe pin2 = usr::make_sqe(abi::OpCode::kDmaAlloc, msg2.shm_id, 0, msg2.len, 1, 112);
                                        pin2.offset = msg2.shm_offset;
                                        pin2.aux[0] = reinterpret_cast<uintptr_t>(&pa2);
                                        if (usr::ring_call(ring, pin2) == 0 && pa2 != 0) {
                                            batch[1] = {msg2.op == static_cast<uint32_t>(abi::OpCode::kWrite),
                                                        base2 + msg2.file_offset, pa2, msg2.len, msg2.req_id};
                                            bcnt = 2;
                                        }
                                    }
                                    if (bcnt == 1) {
                                        mb();
                                        dev->io_direct_batch(dev, ring, batch, 1);
                                        mb();
                                        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIpcReply, msg.req_id, 0, 0, abi::kErrOk, 105));
                                        msg = msg2;
                                        has_pending_msg = true;
                                        has_reply = false;
                                        continue;
                                    }
                                }
                                mb();
                                dev->io_direct_batch(dev, ring, batch, bcnt);
                                mb();
                                if (bcnt == 2) {
                                    usr::ring_push(ring, usr::make_sqe(abi::OpCode::kIpcReply, batch[0].req_id, 0, 0, abi::kErrOk, 105));
                                    usr::ring_push(ring, usr::make_sqe(abi::OpCode::kIpcReply, batch[1].req_id, 0, 0, abi::kErrOk, 106));
                                    abi::sys_ring_enter(&ring, 0);
                                    ring.cq_head = ring.cq_tail;
                                    continue;
                                }
                                done_direct = true;
                            }
                        }
                        if (!done_direct) {
                            char* dst = map_client_shm(ring, msg.shm_id);
                            if (dst) {
                                char* target = dst + msg.shm_offset;
                                if (is_write) {
                                    mb();
                                    if (dev) {
                                        dev->write_sector(dev, ring, phys_sec, target, msg.len);
                                    } else if (ramdisk && phys_sec >= kRamdiskBaseSec &&
                                               phys_sec - kRamdiskBaseSec <= kRamdiskSectors &&
                                               nsecs <= kRamdiskSectors - (phys_sec - kRamdiskBaseSec)) {
                                        const size_t n = msg.len > 4096u ? 4096u : msg.len;
                                        uint8_t* slot = ramdisk + (phys_sec - kRamdiskBaseSec) * 512u;
                                        for (size_t i = 0; i < n; ++i) slot[i] = static_cast<uint8_t>(target[i]);
                                    }
                                } else {
                                    if (dev) {
                                        if (!dev->read_sector(dev, ring, phys_sec, target, msg.len)) {
                                            for (size_t i = 0; i < msg.len; ++i) target[i] = 0;
                                        }
                                    } else if (ramdisk && phys_sec >= kRamdiskBaseSec &&
                                               phys_sec - kRamdiskBaseSec <= kRamdiskSectors &&
                                               nsecs <= kRamdiskSectors - (phys_sec - kRamdiskBaseSec)) {
                                        const size_t n = msg.len > 4096u ? 4096u : msg.len;
                                        const uint8_t* slot = ramdisk + (phys_sec - kRamdiskBaseSec) * 512u;
                                        for (size_t i = 0; i < n; ++i) target[i] = static_cast<char>(slot[i]);
                                    } else {
                                        for (size_t i = 0; i < msg.len; ++i) target[i] = 0;
                                    }
                                    mb();
                                }
                            }
                        }
                    }
                    }
                }
            }
            has_reply = true;
            reply_req_id = msg.req_id;
            reply_status = static_cast<uint32_t>(reply_code);
        }
    }
}
