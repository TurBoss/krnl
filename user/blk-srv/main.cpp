#include "../common/ring_client.hpp"

namespace {

// VirtIO-MMIO v2 (modern) register offsets.
constexpr uintptr_t kVirtioMagic         = 0x000;
constexpr uintptr_t kVirtioVersion       = 0x004;
constexpr uintptr_t kVirtioDeviceId      = 0x008;
constexpr uintptr_t kVirtioDevFeatSel    = 0x014;
constexpr uintptr_t kVirtioDrvFeat       = 0x020;
constexpr uintptr_t kVirtioDrvFeatSel    = 0x024;
constexpr uintptr_t kVirtioQueueSel      = 0x030;
constexpr uintptr_t kVirtioQueueNumMax   = 0x034;
constexpr uintptr_t kVirtioQueueNum      = 0x038;
constexpr uintptr_t kVirtioQueueReady    = 0x044;
constexpr uintptr_t kVirtioQueueNotify   = 0x050;
constexpr uintptr_t kVirtioStatus        = 0x070;
constexpr uintptr_t kVirtioQueueDescLow  = 0x080;
constexpr uintptr_t kVirtioQueueDescHigh = 0x084;
constexpr uintptr_t kVirtioQueueDrvLow   = 0x090;
constexpr uintptr_t kVirtioQueueDrvHigh  = 0x094;
constexpr uintptr_t kVirtioQueueDevLow   = 0x0A0;
constexpr uintptr_t kVirtioQueueDevHigh  = 0x0A4;

constexpr uint16_t kVringDescFNext  = 1;
constexpr uint16_t kVringDescFWrite = 2;

struct VirtqDesc {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
};

struct VirtqAvail {
    uint16_t flags;
    uint16_t idx;
    uint16_t ring[8];
};

struct VirtqUsedElem {
    uint32_t id;
    uint32_t len;
};

struct VirtqUsed {
    uint16_t flags;
    uint16_t idx;
    VirtqUsedElem ring[8];
};

struct VirtioBlkReqHdr {
    uint32_t type;
    uint32_t reserved;
    uint64_t sector;
};

inline uint32_t mmio_r32(uintptr_t addr) {
    return *reinterpret_cast<volatile uint32_t*>(addr);
}

inline void mmio_w32(uintptr_t addr, uint32_t val) {
    *reinterpret_cast<volatile uint32_t*>(addr) = val;
}

inline void mb() {
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

uintptr_t dma_va_base() {
#if __SIZEOF_POINTER__ == 8
    return 0x0000001000110000ULL;
#else
    return 0x10110000U;
#endif
}

uintptr_t shm_va_base() {
#if __SIZEOF_POINTER__ == 8
    return 0x0000001000120000ULL;
#else
    return 0x10120000U;
#endif
}

constexpr size_t kMaxMappedShm = 16;
uintptr_t g_shm_va[kMaxMappedShm];

char* map_client_shm(abi::IoRing& ring, uint32_t shm_id) {
    if (shm_id == 0 || shm_id >= kMaxMappedShm) return nullptr;
    if (g_shm_va[shm_id] == 0) {
        const uintptr_t va = shm_va_base() + static_cast<uintptr_t>(shm_id) * 4096;
        if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmMap, shm_id, va, 4096, 0, 200)) != 0) {
            return nullptr;
        }
        g_shm_va[shm_id] = va;
    }
    return reinterpret_cast<char*>(g_shm_va[shm_id]);
}

bool virtio_blk_read_sector0(uintptr_t mmio, uintptr_t dma_va, uint64_t dma_pa, char* out_buf, size_t out_len) {
    if (mmio_r32(mmio + kVirtioMagic) != 0x74726976u ||
        mmio_r32(mmio + kVirtioVersion) != 2u ||
        mmio_r32(mmio + kVirtioDeviceId) != 2u) {
        return false;
    }

    // Reset & negotiate minimal features.
    mmio_w32(mmio + kVirtioStatus, 0);
    mb();
    mmio_w32(mmio + kVirtioStatus, 1u | 2u); // ACKNOWLEDGE | DRIVER
    mmio_w32(mmio + kVirtioDevFeatSel, 0);
    mmio_w32(mmio + kVirtioDrvFeatSel, 0);
    mmio_w32(mmio + kVirtioDrvFeat, 0);
    mmio_w32(mmio + kVirtioStatus, 1u | 2u | 8u); // FEATURES_OK
    if ((mmio_r32(mmio + kVirtioStatus) & 8u) == 0) {
        return false;
    }

    // Configure Virtqueue 0 inside our 4 KiB DMA page:
    //   0x000: VirtqDesc[8]   (128 B)
    //   0x100: VirtqAvail     (20 B)
    //   0x200: VirtqUsed      (68 B)
    //   0x400: VirtioBlkReqHdr (16 B)
    //   0x500: 512 B sector data
    //   0x700: 1 B status byte
    mmio_w32(mmio + kVirtioQueueSel, 0);
    if (mmio_r32(mmio + kVirtioQueueNumMax) < 8) {
        return false;
    }
    mmio_w32(mmio + kVirtioQueueNum, 8);

    const uint64_t desc_pa  = dma_pa + 0x000;
    const uint64_t avail_pa = dma_pa + 0x100;
    const uint64_t used_pa  = dma_pa + 0x200;
    const uint64_t hdr_pa   = dma_pa + 0x400;
    const uint64_t data_pa  = dma_pa + 0x500;
    const uint64_t stat_pa  = dma_pa + 0x700;

    mmio_w32(mmio + kVirtioQueueDescLow,  static_cast<uint32_t>(desc_pa));
    mmio_w32(mmio + kVirtioQueueDescHigh, static_cast<uint32_t>(desc_pa >> 32));
    mmio_w32(mmio + kVirtioQueueDrvLow,   static_cast<uint32_t>(avail_pa));
    mmio_w32(mmio + kVirtioQueueDrvHigh,  static_cast<uint32_t>(avail_pa >> 32));
    mmio_w32(mmio + kVirtioQueueDevLow,   static_cast<uint32_t>(used_pa));
    mmio_w32(mmio + kVirtioQueueDevHigh,  static_cast<uint32_t>(used_pa >> 32));
    mmio_w32(mmio + kVirtioQueueReady, 1);
    mmio_w32(mmio + kVirtioStatus, 1u | 2u | 8u | 4u); // DRIVER_OK

    auto* desc  = reinterpret_cast<volatile VirtqDesc*>(dma_va + 0x000);
    auto* avail = reinterpret_cast<volatile VirtqAvail*>(dma_va + 0x100);
    auto* used  = reinterpret_cast<volatile VirtqUsed*>(dma_va + 0x200);
    auto* hdr   = reinterpret_cast<volatile VirtioBlkReqHdr*>(dma_va + 0x400);
    auto* data  = reinterpret_cast<const volatile char*>(dma_va + 0x500);
    auto* stat  = reinterpret_cast<volatile uint8_t*>(dma_va + 0x700);

    hdr->type = 0; // VIRTIO_BLK_T_IN
    hdr->reserved = 0;
    hdr->sector = 0;
    *stat = 0xFF;

    desc[0].addr  = hdr_pa;
    desc[0].len   = sizeof(VirtioBlkReqHdr);
    desc[0].flags = kVringDescFNext;
    desc[0].next  = 1;

    desc[1].addr  = data_pa;
    desc[1].len   = 512;
    desc[1].flags = kVringDescFNext | kVringDescFWrite;
    desc[1].next  = 2;

    desc[2].addr  = stat_pa;
    desc[2].len   = 1;
    desc[2].flags = kVringDescFWrite;
    desc[2].next  = 0;

    avail->ring[0] = 0;
    mb();
    avail->idx = 1;
    mb();
    mmio_w32(mmio + kVirtioQueueNotify, 0);

    while (used->idx == 0) {
        mb();
    }
    mb();
    if (*stat != 0) {
        return false;
    }
    for (size_t i = 0; i < out_len; ++i) {
        out_buf[i] = data[i];
    }
    return true;
}

} // namespace

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    abi::IoRing ring;
    usr::ring_init(ring);

    abi::BlkDevInfo blk{};
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kDevMap, 0,
                                       reinterpret_cast<uintptr_t>(&blk),
                                       sizeof(blk), 1, 100));

    char sector_sig[32];
    for (size_t i = 0; i < sizeof(sector_sig); ++i) sector_sig[i] = 0;
    bool have_disk = false;

    if (blk.present != 0) {
        uint64_t dma_pa = 0;
        abi::Sqe dma_sqe = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, dma_va_base(), 4096, 0, 101);
        dma_sqe.aux[0] = reinterpret_cast<uintptr_t>(&dma_pa);
        if (usr::ring_call(ring, dma_sqe) == 0 && dma_pa != 0) {
            have_disk = virtio_blk_read_sector0(static_cast<uintptr_t>(blk.mmio_va),
                                                dma_va_base(), dma_pa, sector_sig, 23);
        }
    }

    if (!have_disk) {
        static constexpr char kFallback[] = "NO-VIRTIO-BLK";
        for (size_t i = 0; i < sizeof(kFallback) - 1; ++i) sector_sig[i] = kFallback[i];
    }

    // Register /dev/blk0 and bind Plan 9 namespace alias /disk0 -> /dev/blk0.
    static constexpr char kDevPath[] = "/dev/blk0";
    const int32_t ep = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kServe, 0,
                                                          reinterpret_cast<uintptr_t>(kDevPath),
                                                          sizeof(kDevPath) - 1, 0, 102));

    static constexpr char kAlias[] = "/disk0";
    abi::Sqe bind_sqe = usr::make_sqe(abi::OpCode::kBind, 0,
                                      reinterpret_cast<uintptr_t>(kAlias),
                                      sizeof(kAlias) - 1, 0, 103);
    bind_sqe.aux[0] = reinterpret_cast<uintptr_t>(kDevPath);
    bind_sqe.aux[1] = sizeof(kDevPath) - 1;
    usr::ring_call(ring, bind_sqe);

    // Serve client zero-copy reads on /dev/blk0 (/disk0).
    abi::IpcMsg msg;
    for (;;) {
        const int32_t r = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIpcRecv,
                                                             static_cast<uint32_t>(ep),
                                                             reinterpret_cast<uintptr_t>(&msg),
                                                             sizeof(msg), 0, 104));
        if (r > 0) {
            if (msg.shm_id != 0) {
                char* dst = map_client_shm(ring, msg.shm_id);
                if (dst) {
                    size_t n = usr::cstr_len(sector_sig);
                    if (n > msg.len) n = msg.len;
                    for (size_t i = 0; i < n; ++i) {
                        dst[msg.shm_offset + i] = sector_sig[i];
                    }
                    if (n < msg.len) dst[msg.shm_offset + n] = '\0';
                }
            }
            usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIpcReply, msg.req_id,
                                               0, 0, abi::kErrOk, 105));
        }
    }
}
