#include "abi/endian.h"
#include "common/ring_client.h"
#include "drivers/blk_drv.h"

namespace {

inline void mb() { blk::blk_mb(); }

uintptr_t shm_va_base() {
#if __SIZEOF_POINTER__ == 8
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

    // Parse standard MBR/GPT partition table at sector 0 and expose /dev/blk0pN.
    struct MbrPart {
        bool     valid;
        uint8_t  type;
        uint32_t start_lba;
        uint32_t sectors;
        int32_t  ep;
    };
    MbrPart parts[4]{};
    if (dev) {
        char sec0[512]{};
        if (dev->read_sector(dev, ring, 0, sec0, 512) &&
            static_cast<uint8_t>(sec0[510]) == 0x55u &&
            static_cast<uint8_t>(sec0[511]) == 0xAAu) {
            static constexpr const char* kPartPaths[4] = {
                "/dev/blk0p1", "/dev/blk0p2", "/dev/blk0p3", "/dev/blk0p4"
            };
            bool parsed_gpt = false;
            if (static_cast<uint8_t>(sec0[446 + 4]) == 0xEEu) {
                char gpt_hdr[512]{};
                if (dev->read_sector(dev, ring, 1, gpt_hdr, 512) &&
                    gpt_hdr[0] == 'E' && gpt_hdr[1] == 'F' && gpt_hdr[2] == 'I' && gpt_hdr[3] == ' ' &&
                    gpt_hdr[4] == 'P' && gpt_hdr[5] == 'A' && gpt_hdr[6] == 'R' && gpt_hdr[7] == 'T') {
                    const uint64_t ent_lba = abi::rd_le64(reinterpret_cast<const uint8_t*>(gpt_hdr + 72));
                    const uint32_t ent_cnt = abi::rd_le32(reinterpret_cast<const uint8_t*>(gpt_hdr + 80));
                    const uint32_t ent_sz  = abi::rd_le32(reinterpret_cast<const uint8_t*>(gpt_hdr + 84));
                    char gpt_ent[512]{};
                    if (ent_sz == 128u && ent_cnt > 0 && dev->read_sector(dev, ring, ent_lba, gpt_ent, 512)) {
                        parsed_gpt = true;
                        const size_t lim = (ent_cnt < 4u) ? ent_cnt : 4u;
                        for (size_t i = 0; i < lim; ++i) {
                            const uint8_t* e = reinterpret_cast<const uint8_t*>(gpt_ent + i * 128);
                            bool nonempty = false;
                            for (size_t g = 0; g < 16; ++g) if (e[g] != 0) { nonempty = true; break; }
                            if (!nonempty) continue;
                            const uint64_t first = abi::rd_le64(e + 32);
                            const uint64_t last  = abi::rd_le64(e + 40);
                            if (first > 0 && last >= first) {
                                parts[i].valid = true;
                                parts[i].type = 0x83u;
                                parts[i].start_lba = static_cast<uint32_t>(first);
                                parts[i].sectors = static_cast<uint32_t>(last - first + 1u);
                                parts[i].ep = usr::ring_call(ring, usr::make_sqe(
                                    abi::OpCode::kServe, 0,
                                    reinterpret_cast<uintptr_t>(kPartPaths[i]),
                                    usr::cstr_len(kPartPaths[i]), 0, 103));
                            }
                        }
                    }
                }
            }
            if (!parsed_gpt) {
                for (size_t i = 0; i < 4; ++i) {
                    const uint8_t* e = reinterpret_cast<const uint8_t*>(sec0 + 446 + i * 16);
                    const uint8_t ptype = e[4];
                    const uint32_t start = abi::rd_le32(e + 8);
                    const uint32_t count = abi::rd_le32(e + 12);
                    if (ptype != 0 && count > 0) {
                        parts[i].valid = true;
                        parts[i].type = ptype;
                        parts[i].start_lba = start;
                        parts[i].sectors = count;
                        parts[i].ep = usr::ring_call(ring, usr::make_sqe(
                            abi::OpCode::kServe, 0,
                            reinterpret_cast<uintptr_t>(kPartPaths[i]),
                            usr::cstr_len(kPartPaths[i]), 0, 103));
                    }
                }
            }
        }
    }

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
            {
                uint32_t lba_base = 0;
                uint32_t lba_limit = 0xFFFFFFFFu;
                bool valid_ep = (cur_ep == ep_disk);
                for (size_t i = 0; i < 4; ++i) {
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
                                    for (size_t i = 0; i < 4; ++i) {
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
