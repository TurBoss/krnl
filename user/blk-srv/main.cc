#include "../../include/abi/endian.h"
#include "../../include/abi/pci.h"
#include "../common/ring_client.h"

namespace {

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

inline uint8_t pci_mmio_r8(uintptr_t addr) {
    return *reinterpret_cast<volatile uint8_t*>(addr);
}

inline void pci_mmio_w8(uintptr_t addr, uint8_t val) {
    *reinterpret_cast<volatile uint8_t*>(addr) = val;
}

inline uint16_t pci_mmio_r16(uintptr_t addr) {
    return abi::le16_to_cpu(*reinterpret_cast<volatile uint16_t*>(addr));
}

inline void pci_mmio_w16(uintptr_t addr, uint16_t val) {
    *reinterpret_cast<volatile uint16_t*>(addr) = abi::cpu_to_le16(val);
}

inline void pci_mmio_w32(uintptr_t addr, uint32_t val) {
    *reinterpret_cast<volatile uint32_t*>(addr) = abi::cpu_to_le32(val);
}

inline void mb() {
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

#if defined(__i386__) || defined(__x86_64__)
inline void io_w8(uint16_t port, uint8_t val) { asm volatile("outb %0, %1" : : "a"(val), "Nd"(port)); }
inline uint8_t io_r8(uint16_t port) {
    uint8_t v = 0;
    asm volatile("inb %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}
inline void io_w16(uint16_t port, uint16_t val) { asm volatile("outw %0, %1" : : "a"(val), "Nd"(port)); }
inline void io_w32(uint16_t port, uint32_t val) { asm volatile("outl %0, %1" : : "a"(val), "Nd"(port)); }
inline uint16_t io_r16(uint16_t port) {
    uint16_t v = 0;
    asm volatile("inw %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}
#endif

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

struct VirtioBlkDev {
    bool ready = false;
    bool is_pci = false;
    bool is_pci_mmio = false;
    bool is_pci_modern = false;
    uintptr_t mmio = 0;
    uintptr_t modern_notify = 0;
    uintptr_t modern_isr = 0;
    uint16_t io_port = 0;
    uintptr_t dma_va = 0;
    uint64_t dma_pa = 0;
    uint16_t qsz = 8;
    uint32_t avail_off = 0x100;
    uint32_t used_off = 0x200;
    uint32_t buf_off = 0x400;
    uint16_t avail_idx = 0;
    uint16_t last_used_idx = 0;
    uint32_t irq_id = 0;
    uint32_t irq_wakeups = 0;

    bool init_mmio(uintptr_t mmio_va, uintptr_t va, uint64_t pa) {
        is_pci = false;
        mmio = mmio_va;
        dma_va = va;
        dma_pa = pa;
        qsz = 8;
        avail_off = 0x100;
        used_off = 0x200;
        buf_off = 0x400;

        if (mmio_r32(mmio + kVirtioMagic) != 0x74726976u ||
            mmio_r32(mmio + kVirtioVersion) != 2u ||
            mmio_r32(mmio + kVirtioDeviceId) != 2u) {
            return false;
        }
        mmio_w32(mmio + kVirtioStatus, 0);
        mb();
        mmio_w32(mmio + kVirtioStatus, 1u | 2u);
        mmio_w32(mmio + kVirtioDevFeatSel, 0);
        mmio_w32(mmio + kVirtioDrvFeatSel, 0);
        mmio_w32(mmio + kVirtioDrvFeat, 0);
        mmio_w32(mmio + kVirtioStatus, 1u | 2u | 8u);
        if ((mmio_r32(mmio + kVirtioStatus) & 8u) == 0) return false;

        mmio_w32(mmio + kVirtioQueueSel, 0);
        if (mmio_r32(mmio + kVirtioQueueNumMax) < 8) return false;
        mmio_w32(mmio + kVirtioQueueNum, 8);

        const uint64_t desc_pa  = dma_pa + 0x000;
        const uint64_t avail_pa = dma_pa + avail_off;
        const uint64_t used_pa  = dma_pa + used_off;

        mmio_w32(mmio + kVirtioQueueDescLow,  static_cast<uint32_t>(desc_pa));
        mmio_w32(mmio + kVirtioQueueDescHigh, static_cast<uint32_t>(desc_pa >> 32));
        mmio_w32(mmio + kVirtioQueueDrvLow,   static_cast<uint32_t>(avail_pa));
        mmio_w32(mmio + kVirtioQueueDrvHigh,  static_cast<uint32_t>(avail_pa >> 32));
        mmio_w32(mmio + kVirtioQueueDevLow,   static_cast<uint32_t>(used_pa));
        mmio_w32(mmio + kVirtioQueueDevHigh,  static_cast<uint32_t>(used_pa >> 32));
        mmio_w32(mmio + kVirtioQueueReady, 1);
        mmio_w32(mmio + kVirtioStatus, 1u | 2u | 8u | 4u);
        ready = true;
        return true;
    }

    bool init_pci(abi::IoRing& ring, uint16_t port, uintptr_t va) {
#if defined(__i386__) || defined(__x86_64__)
        is_pci = true;
        io_port = port;
        dma_va = va;

        io_w8(static_cast<uint16_t>(io_port + 0x12), 0); // Reset
        mb();
        io_w8(static_cast<uint16_t>(io_port + 0x12), 1u | 2u); // ACK | DRIVER
        io_w32(static_cast<uint16_t>(io_port + 0x04), 0); // Guest features = 0

        io_w16(static_cast<uint16_t>(io_port + 0x0E), 0); // Queue 0
        qsz = io_r16(static_cast<uint16_t>(io_port + 0x0C));
        if (qsz < 4) return false;

        avail_off = 16u * qsz;
        used_off = (avail_off + 6u + 2u * qsz + 4095u) & ~4095u;
        buf_off = (used_off + 6u + 8u * qsz + 4095u) & ~4095u;
        const uint32_t total_dma = buf_off + 4096u;

        uint64_t pa = 0;
        abi::Sqe dma_sqe = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, va, total_dma, 0, 101);
        dma_sqe.aux[0] = reinterpret_cast<uintptr_t>(&pa);
        if (usr::ring_call(ring, dma_sqe) != 0 || pa == 0) {
            return false;
        }
        dma_pa = pa;

        io_w32(static_cast<uint16_t>(io_port + 0x08), static_cast<uint32_t>(dma_pa >> 12));
        io_w8(static_cast<uint16_t>(io_port + 0x12), 1u | 2u | 4u); // DRIVER_OK
        ready = true;
        return true;
#else
        (void)ring;
        (void)port;
        (void)va;
        return false;
#endif
    }

    bool init_pci_mmio(abi::IoRing& ring, uintptr_t mmio_va, uintptr_t va) {
        is_pci = false;
        is_pci_mmio = true;
        mmio = mmio_va;
        dma_va = va;

        pci_mmio_w8(mmio + 0x12, 0); // Reset
        mb();
        pci_mmio_w8(mmio + 0x12, 1u | 2u); // ACK | DRIVER
        pci_mmio_w32(mmio + 0x04, 0); // Guest features = 0

        pci_mmio_w16(mmio + 0x0E, 0); // Queue 0
        qsz = pci_mmio_r16(mmio + 0x0C);
        if (qsz < 4 || qsz > 1024) return false;

        avail_off = 16u * qsz;
        used_off = (avail_off + 6u + 2u * qsz + 4095u) & ~4095u;
        buf_off = (used_off + 6u + 8u * qsz + 4095u) & ~4095u;
        const uint32_t total_dma = buf_off + 4096u;

        uint64_t pa = 0;
        abi::Sqe dma_sqe = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, va, total_dma, 0, 101);
        dma_sqe.aux[0] = reinterpret_cast<uintptr_t>(&pa);
        if (usr::ring_call(ring, dma_sqe) != 0 || pa == 0) {
            return false;
        }
        dma_pa = pa;

        pci_mmio_w32(mmio + 0x08, static_cast<uint32_t>(dma_pa >> 12));
        pci_mmio_w8(mmio + 0x12, 1u | 2u | 4u); // DRIVER_OK
        ready = true;
        return true;
    }

    bool init_pci_modern(abi::IoRing& ring, uintptr_t bar_va, const abi::VirtioPciCaps& caps, uintptr_t va) {
        if (!caps.valid || bar_va == 0) return false;
        is_pci = false;
        is_pci_mmio = false;
        is_pci_modern = true;
        const uintptr_t cfg = bar_va + caps.common_off;
        mmio = cfg;
        modern_isr = bar_va + caps.isr_off;
        dma_va = va;
        qsz = 8;
        avail_off = 0x100;
        used_off = 0x200;
        buf_off = 0x400;

        uint64_t pa = 0;
        abi::Sqe dma_sqe = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, va, 4096, 0, 101);
        dma_sqe.aux[0] = reinterpret_cast<uintptr_t>(&pa);
        if (usr::ring_call(ring, dma_sqe) != 0 || pa == 0) return false;
        dma_pa = pa;

        pci_mmio_w8(cfg + 0x14, 0); // Reset
        mb();
        pci_mmio_w8(cfg + 0x14, 1u | 2u); // ACK | DRIVER
        pci_mmio_w32(cfg + 0x08, 0); // driver_feature_select = 0
        pci_mmio_w32(cfg + 0x0C, 0); // driver_feature = 0
        pci_mmio_w32(cfg + 0x08, 1); // driver_feature_select = 1
        pci_mmio_w32(cfg + 0x0C, 1u); // VIRTIO_F_VERSION_1
        pci_mmio_w8(cfg + 0x14, 1u | 2u | 8u); // FEATURES_OK
        if ((pci_mmio_r8(cfg + 0x14) & 8u) == 0) return false;

        pci_mmio_w16(cfg + 0x16, 0); // queue_select = 0
        if (pci_mmio_r16(cfg + 0x18) < 8) return false;
        pci_mmio_w16(cfg + 0x18, 8); // queue_size = 8
        const uint16_t notify_off = pci_mmio_r16(cfg + 0x1E);
        modern_notify = bar_va + caps.notify_off + static_cast<uintptr_t>(notify_off) * caps.notify_mult;

        const uint64_t desc_pa  = dma_pa + 0x000;
        const uint64_t avail_pa = dma_pa + avail_off;
        const uint64_t used_pa  = dma_pa + used_off;
        pci_mmio_w32(cfg + 0x20, static_cast<uint32_t>(desc_pa));
        pci_mmio_w32(cfg + 0x24, static_cast<uint32_t>(desc_pa >> 32));
        pci_mmio_w32(cfg + 0x28, static_cast<uint32_t>(avail_pa));
        pci_mmio_w32(cfg + 0x2C, static_cast<uint32_t>(avail_pa >> 32));
        pci_mmio_w32(cfg + 0x30, static_cast<uint32_t>(used_pa));
        pci_mmio_w32(cfg + 0x34, static_cast<uint32_t>(used_pa >> 32));
        pci_mmio_w16(cfg + 0x1C, 1); // queue_enable = 1
        pci_mmio_w8(cfg + 0x14, 1u | 2u | 8u | 4u); // DRIVER_OK
        ready = true;
        return true;
    }

    void notify_queue0() {
        if (is_pci_modern) {
            pci_mmio_w16(modern_notify, 0);
        } else if (is_pci_mmio) {
            pci_mmio_w16(mmio + 0x10, 0);
        } else if (is_pci) {
#if defined(__i386__) || defined(__x86_64__)
            io_w16(static_cast<uint16_t>(io_port + 0x10), 0);
#endif
        } else {
            mmio_w32(mmio + kVirtioQueueNotify, 0);
        }
    }

    void wait_completion(abi::IoRing& ring, volatile uint16_t* used_idx_ptr) {
        if (irq_id != 0) {
            while (*used_idx_ptr == last_used_idx) {
                usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIrqWait, irq_id, 0, 0, 0, 108));
                ++irq_wakeups;
                mb();
            }
            if (is_pci_mmio) {
                (void)pci_mmio_r8(mmio + 0x13);
            } else if (is_pci) {
#if defined(__i386__) || defined(__x86_64__)
                (void)io_r8(static_cast<uint16_t>(io_port + 0x13)); // VirtIO-PCI ISR read-to-clear
#endif
            } else {
                const uint32_t isr = mmio_r32(mmio + 0x060); // VirtIO-MMIO InterruptStatus
                if (isr != 0) {
                    mmio_w32(mmio + 0x064, isr); // VirtIO-MMIO InterruptACK
                }
            }
            // Drain any already-latched IRQ so PIC/PLIC/GICv2 is unmasked for the next op.
            usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIrqPoll, irq_id, 0, 0, 0, 109));
            return;
        }
        while (*used_idx_ptr == last_used_idx) {
            mb();
        }
    }

    struct DirectReq {
        bool     is_write;
        uint64_t sector;
        uint64_t phys_buf;
        uint32_t byte_len;
        uint32_t req_id;
    };

    bool io_direct_batch(abi::IoRing& ring, const DirectReq* reqs, size_t count) {
        if (!ready || count == 0 || count > 2) return false;
        auto* desc = reinterpret_cast<volatile VirtqDesc*>(dma_va + 0x000);
        auto* avail_idx_ptr = reinterpret_cast<volatile uint16_t*>(dma_va + avail_off + 2);
        auto* avail_ring = reinterpret_cast<volatile uint16_t*>(dma_va + avail_off + 4);
        auto* used_idx_ptr = reinterpret_cast<volatile uint16_t*>(dma_va + used_off + 2);

        for (size_t i = 0; i < count; ++i) {
            const DirectReq& q = reqs[i];
            if (q.phys_buf == 0 || q.byte_len == 0 || (q.byte_len & 511u) != 0) return false;
            const uint16_t d0 = static_cast<uint16_t>(i * 3u);
            const uint32_t h_off = buf_off + static_cast<uint32_t>(i) * 0x20u;
            const uint32_t s_off = buf_off + 0x300u + static_cast<uint32_t>(i);
            auto* hdr  = reinterpret_cast<volatile VirtioBlkReqHdr*>(dma_va + h_off);
            auto* stat = reinterpret_cast<volatile uint8_t*>(dma_va + s_off);
            hdr->type     = q.is_write ? 1u : 0u;
            hdr->reserved = 0;
            hdr->sector   = q.sector;
            *stat         = 0xFF;

            desc[d0 + 0].addr  = dma_pa + h_off;
            desc[d0 + 0].len   = sizeof(VirtioBlkReqHdr);
            desc[d0 + 0].flags = kVringDescFNext;
            desc[d0 + 0].next  = static_cast<uint16_t>(d0 + 1u);

            desc[d0 + 1].addr  = q.phys_buf;
            desc[d0 + 1].len   = q.byte_len;
            desc[d0 + 1].flags = q.is_write ? kVringDescFNext : (kVringDescFNext | kVringDescFWrite);
            desc[d0 + 1].next  = static_cast<uint16_t>(d0 + 2u);

            desc[d0 + 2].addr  = dma_pa + s_off;
            desc[d0 + 2].len   = 1;
            desc[d0 + 2].flags = kVringDescFWrite;
            desc[d0 + 2].next  = 0;

            avail_ring[avail_idx % qsz] = d0;
            ++avail_idx;
        }
        mb();
        *avail_idx_ptr = avail_idx;
        mb();
        notify_queue0();

        const uint16_t target_used = static_cast<uint16_t>(last_used_idx + static_cast<uint16_t>(count));
        while (*used_idx_ptr != target_used) {
            wait_completion(ring, used_idx_ptr);
            mb();
            last_used_idx = *used_idx_ptr;
            if (static_cast<int16_t>(last_used_idx - target_used) >= 0) break;
        }
        last_used_idx = *used_idx_ptr;
        bool all_ok = true;
        for (size_t i = 0; i < count; ++i) {
            const uint32_t s_off = buf_off + 0x300u + static_cast<uint32_t>(i);
            if (*reinterpret_cast<volatile uint8_t*>(dma_va + s_off) != 0) all_ok = false;
        }
        return all_ok;
    }

    bool io_direct(abi::IoRing& ring, bool is_write, uint64_t sector, uint64_t phys_buf, uint32_t byte_len) {
        const DirectReq req{is_write, sector, phys_buf, byte_len, 0};
        return io_direct_batch(ring, &req, 1);
    }

    bool read_sector(abi::IoRing& ring, uint64_t sector, char* out_buf, size_t len) {
        if (!ready) return false;
        auto* desc = reinterpret_cast<volatile VirtqDesc*>(dma_va + 0x000);
        auto* avail_idx_ptr = reinterpret_cast<volatile uint16_t*>(dma_va + avail_off + 2);
        auto* avail_ring = reinterpret_cast<volatile uint16_t*>(dma_va + avail_off + 4);
        auto* used_idx_ptr = reinterpret_cast<volatile uint16_t*>(dma_va + used_off + 2);

        auto* hdr  = reinterpret_cast<volatile VirtioBlkReqHdr*>(dma_va + buf_off + 0x000);
        auto* data = reinterpret_cast<const volatile char*>(dma_va + buf_off + 0x100);
        auto* stat = reinterpret_cast<volatile uint8_t*>(dma_va + buf_off + 0x300);

        hdr->type = 0; // VIRTIO_BLK_T_IN
        hdr->reserved = 0;
        hdr->sector = sector;
        *stat = 0xFF;

        desc[0].addr  = dma_pa + buf_off + 0x000;
        desc[0].len   = sizeof(VirtioBlkReqHdr);
        desc[0].flags = kVringDescFNext;
        desc[0].next  = 1;

        desc[1].addr  = dma_pa + buf_off + 0x100;
        desc[1].len   = 512;
        desc[1].flags = kVringDescFNext | kVringDescFWrite;
        desc[1].next  = 2;

        desc[2].addr  = dma_pa + buf_off + 0x300;
        desc[2].len   = 1;
        desc[2].flags = kVringDescFWrite;
        desc[2].next  = 0;

        avail_ring[avail_idx % qsz] = 0;
        mb();
        *avail_idx_ptr = ++avail_idx;
        mb();
        notify_queue0();

        wait_completion(ring, used_idx_ptr);
        mb();
        last_used_idx = *used_idx_ptr;
        if (*stat != 0) return false;

        size_t copy_len = len > 512 ? 512 : len;
        for (size_t i = 0; i < copy_len; ++i) {
            out_buf[i] = data[i];
        }
        return true;
    }

    bool write_sector(abi::IoRing& ring, uint64_t sector, const char* in_buf, size_t len) {
        if (!ready) return false;
        auto* desc = reinterpret_cast<volatile VirtqDesc*>(dma_va + 0x000);
        auto* avail_idx_ptr = reinterpret_cast<volatile uint16_t*>(dma_va + avail_off + 2);
        auto* avail_ring = reinterpret_cast<volatile uint16_t*>(dma_va + avail_off + 4);
        auto* used_idx_ptr = reinterpret_cast<volatile uint16_t*>(dma_va + used_off + 2);

        auto* hdr  = reinterpret_cast<volatile VirtioBlkReqHdr*>(dma_va + buf_off);
        auto* data = reinterpret_cast<volatile char*>(dma_va + buf_off + 0x100);
        auto* stat = reinterpret_cast<volatile uint8_t*>(dma_va + buf_off + 0x300);

        hdr->type     = 1; // VIRTIO_BLK_T_OUT
        hdr->reserved = 0;
        hdr->sector   = sector;
        *stat         = 0xFF;

        const size_t copy_len = len > 512 ? 512 : len;
        for (size_t i = 0; i < copy_len; ++i) data[i] = in_buf[i];
        for (size_t i = copy_len; i < 512; ++i) data[i] = 0;

        desc[0].addr  = dma_pa + buf_off;
        desc[0].len   = sizeof(VirtioBlkReqHdr);
        desc[0].flags = kVringDescFNext;
        desc[0].next  = 1;

        desc[1].addr  = dma_pa + buf_off + 0x100;
        desc[1].len   = 512;
        desc[1].flags = kVringDescFNext; // Device-readable!
        desc[1].next  = 2;

        desc[2].addr  = dma_pa + buf_off + 0x300;
        desc[2].len   = 1;
        desc[2].flags = kVringDescFWrite;
        desc[2].next  = 0;

        avail_ring[avail_idx % qsz] = 0;
        mb();
        *avail_idx_ptr = ++avail_idx;
        mb();
        notify_queue0();

        wait_completion(ring, used_idx_ptr);
        mb();
        last_used_idx = *used_idx_ptr;
        return *stat == 0;
    }
};

} // namespace

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    abi::IoRing ring;
    usr::ring_init(ring);

    abi::BlkDevInfo blk{};
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kDevMap, 0,
                                       reinterpret_cast<uintptr_t>(&blk),
                                       sizeof(blk), 1, 100));

    VirtioBlkDev dev;
    uint8_t* ramdisk = nullptr;
    constexpr uint32_t kRamdiskBaseSec = 64;
    constexpr uint32_t kRamdiskSectors = 448; // 224 KiB demand-zero fallback RAM disk for non-VirtIO targets
    if (blk.present != 0) {
        if (blk.io_port != 0) {
            dev.init_pci(ring, static_cast<uint16_t>(blk.io_port), dma_va_base());
        } else if (blk.mmio_va != 0) {
            const uintptr_t mva = static_cast<uintptr_t>(blk.mmio_va);
            if (mmio_r32(mva + kVirtioMagic) == 0x74726976u) {
                uint64_t dma_pa = 0;
                abi::Sqe dma_sqe = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, dma_va_base(), 4096, 0, 101);
                dma_sqe.aux[0] = reinterpret_cast<uintptr_t>(&dma_pa);
                if (usr::ring_call(ring, dma_sqe) == 0 && dma_pa != 0) {
                    dev.init_mmio(mva, dma_va_base(), dma_pa);
                }
            } else {
                dev.init_pci_mmio(ring, mva, dma_va_base());
            }
            if (dev.ready && blk.irq != 0 &&
                usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIrqClaim, blk.irq, 0, 0, 0, 106)) == 0) {
                dev.irq_id = blk.irq;
            }
        }
    }
    // Zero-BootInfo PCI discovery fallback: scan /dev/pci for VirtIO-blk and claim via kDevMap(op_flags=3).
    if (!dev.ready) {
        const int32_t pfd = usr::p9_open(ring, "/dev/pci", abi::kOpenRead);
        if (pfd >= 0) {
            char pbuf[1024]{};
            const int32_t pn = usr::p9_read(ring, pfd, pbuf, sizeof(pbuf) - 1);
            usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(pfd), 0, 0, 0, 108));
            if (pn > 0) {
                pbuf[pn] = '\0';
                auto hex_n = [](const char* s, int digs) -> uint16_t {
                    uint16_t v = 0;
                    for (int i = 0; i < digs; ++i) {
                        const char c = s[i];
                        uint16_t d = 0;
                        if (c >= '0' && c <= '9') d = static_cast<uint16_t>(c - '0');
                        else if (c >= 'a' && c <= 'f') d = static_cast<uint16_t>(10 + c - 'a');
                        else if (c >= 'A' && c <= 'F') d = static_cast<uint16_t>(10 + c - 'A');
                        v = static_cast<uint16_t>((v << 4) | d);
                    }
                    return v;
                };
                const char* p = pbuf;
                while (*p != '\0' && !dev.ready) {
                    const char* ln = p;
                    while (*p != '\0' && *p != '\n') ++p;
                    const size_t ll = static_cast<size_t>(p - ln);
                    if (*p == '\n') ++p;
                    if (ll < 17 || ln[2] != ':' || ln[5] != '.' || ln[12] != ':') continue;
                    const uint16_t vend = hex_n(ln + 8, 4);
                    const uint16_t did  = hex_n(ln + 13, 4);
                    if (vend == abi::kPciVendVirtio &&
                        (did == abi::kPciDevVirtioBlkLegacy || did == abi::kPciDevVirtioBlkModern)) {
                        const uint8_t bus  = static_cast<uint8_t>(hex_n(ln, 2));
                        const uint8_t slot = static_cast<uint8_t>(hex_n(ln + 3, 2));
                        const uint8_t func = static_cast<uint8_t>(ln[6] - '0');
                        abi::PciDevInfo pinfo{};
                        abi::Sqe q = usr::make_sqe(abi::OpCode::kDevMap, 0,
                                                   reinterpret_cast<uintptr_t>(&pinfo),
                                                   sizeof(pinfo), 3, 109);
                        q.aux[0] = abi::pci_encode_bdf(bus, slot, func);
                        if (usr::ring_call(ring, q) == 0 && pinfo.present) {
                            if (pinfo.virtio.valid && pinfo.mmio_va != 0) {
                                dev.init_pci_modern(ring, static_cast<uintptr_t>(pinfo.mmio_va),
                                                    pinfo.virtio, dma_va_base());
                            } else if (!pinfo.bar0_is_io && pinfo.mmio_va != 0) {
                                dev.init_pci_mmio(ring, static_cast<uintptr_t>(pinfo.mmio_va), dma_va_base());
                            } else if (pinfo.bar0_is_io && pinfo.bar0_addr != 0) {
                                dev.init_pci(ring, static_cast<uint16_t>(pinfo.bar0_addr), dma_va_base());
                            }
                            if (dev.ready && pinfo.irq != 0 &&
                                usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIrqClaim, pinfo.irq, 0, 0, 0, 110)) == 0) {
                                dev.irq_id = pinfo.irq;
                            }
                        }
                    }
                }
            }
        }
    }
    if (!dev.ready) {
        const uintptr_t rd_va = shm_va_base() + 0x40000u;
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

    // Parse standard MBR partition table at sector 0 (bytes 446..511) and expose /dev/blk0pN.
    struct MbrPart {
        bool     valid;
        uint8_t  type;
        uint32_t start_lba;
        uint32_t sectors;
        int32_t  ep;
    };
    MbrPart parts[4]{};
    if (dev.ready) {
        char sec0[512]{};
        if (dev.read_sector(ring, 0, sec0, 512) &&
            static_cast<uint8_t>(sec0[510]) == 0x55u &&
            static_cast<uint8_t>(sec0[511]) == 0xAAu) {
            static constexpr const char* kPartPaths[4] = {
                "/dev/blk0p1", "/dev/blk0p2", "/dev/blk0p3", "/dev/blk0p4"
            };
            // Check for Protective MBR (type 0xEE) -> GPT partition table at LBA 1.
            bool parsed_gpt = false;
            if (static_cast<uint8_t>(sec0[446 + 4]) == 0xEEu) {
                char gpt_hdr[512]{};
                if (dev.read_sector(ring, 1, gpt_hdr, 512) &&
                    gpt_hdr[0] == 'E' && gpt_hdr[1] == 'F' && gpt_hdr[2] == 'I' && gpt_hdr[3] == ' ' &&
                    gpt_hdr[4] == 'P' && gpt_hdr[5] == 'A' && gpt_hdr[6] == 'R' && gpt_hdr[7] == 'T') {
                    const uint64_t ent_lba = abi::rd_le64(reinterpret_cast<const uint8_t*>(gpt_hdr + 72));
                    const uint32_t ent_cnt = abi::rd_le32(reinterpret_cast<const uint8_t*>(gpt_hdr + 80));
                    const uint32_t ent_sz  = abi::rd_le32(reinterpret_cast<const uint8_t*>(gpt_hdr + 84));
                    char gpt_ent[512]{};
                    if (ent_sz == 128u && ent_cnt > 0 && dev.read_sector(ring, ent_lba, gpt_ent, 512)) {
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
    for (;;) {
        const int32_t r = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIpcRecv,
                                                             abi::kIpcRecvAny,
                                                             reinterpret_cast<uintptr_t>(&msg),
                                                             sizeof(msg), 0, 104));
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
                    const uint32_t nsecs = (msg.len + 511u) / 512u;
                    if (msg.file_offset >= lba_limit || nsecs > lba_limit - msg.file_offset) {
                        reply_code = abi::kErrInval;
                    } else {
                        const uint32_t phys_sec = lba_base + msg.file_offset;
                        const bool is_write = (msg.op == static_cast<uint32_t>(abi::OpCode::kWrite));
                        bool done_direct = false;
                        // Zero-copy direct-DMA fast path: VirtIO DMAs straight to/from caller's pinned SHM page,
                        // and opportunistically batches a second queued direct-DMA IPC into one doorbell!
                        if (dev.ready && (msg.len & 511u) == 0 && msg.len <= 4096u) {
                            uint64_t shm_pa = 0;
                            abi::Sqe pin = usr::make_sqe(abi::OpCode::kDmaAlloc, msg.shm_id, 0, msg.len, 1, 110);
                            pin.offset = msg.shm_offset;
                            pin.aux[0] = reinterpret_cast<uintptr_t>(&shm_pa);
                            if (usr::ring_call(ring, pin) == 0 && shm_pa != 0) {
                                VirtioBlkDev::DirectReq batch[2]{};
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
                                        // Reply to second non-batchable request (e.g. 0-byte sync barrier) after batch[0].
                                        mb();
                                        dev.io_direct_batch(ring, batch, 1);
                                        mb();
                                        usr::ring_push(ring, usr::make_sqe(abi::OpCode::kIpcReply, msg.req_id, 0, 0, abi::kErrOk, 105));
                                        usr::ring_push(ring, usr::make_sqe(abi::OpCode::kIpcReply, msg2.req_id, 0, 0, abi::kErrOk, 106));
                                        abi::sys_ring_enter(&ring, 0);
                                        ring.cq_head = ring.cq_tail;
                                        continue;
                                    }
                                }
                                mb();
                                dev.io_direct_batch(ring, batch, bcnt);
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
                                    if (dev.ready) {
                                        dev.write_sector(ring, phys_sec, target, msg.len);
                                    } else if (ramdisk && phys_sec >= kRamdiskBaseSec &&
                                               phys_sec + nsecs <= kRamdiskBaseSec + kRamdiskSectors) {
                                        const size_t n = msg.len > 4096u ? 4096u : msg.len;
                                        uint8_t* slot = ramdisk + (phys_sec - kRamdiskBaseSec) * 512u;
                                        for (size_t i = 0; i < n; ++i) slot[i] = static_cast<uint8_t>(target[i]);
                                    }
                                } else {
                                    if (dev.ready) {
                                        if (!dev.read_sector(ring, phys_sec, target, msg.len)) {
                                            for (size_t i = 0; i < msg.len; ++i) target[i] = 0;
                                        }
                                    } else if (ramdisk && phys_sec >= kRamdiskBaseSec &&
                                               phys_sec + nsecs <= kRamdiskBaseSec + kRamdiskSectors) {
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
            usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIpcReply, msg.req_id,
                                               0, 0, static_cast<uint32_t>(reply_code), 105));
        }
    }
}
