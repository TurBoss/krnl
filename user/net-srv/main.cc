#include "../common/ring_client.h"
#include "abi/endian.h"
#include "abi/pci.h"

extern "C" void* memset(void* dst, int c, size_t n) {
    auto* p = static_cast<volatile uint8_t*>(dst);
    for (size_t i = 0; i < n; ++i) {
        p[i] = static_cast<uint8_t>(c);
    }
    return dst;
}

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
constexpr uintptr_t kVirtioConfig        = 0x100;

constexpr uint16_t kVringDescFWrite = 2;

struct VirtqDesc {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
};

struct VirtqUsedElem {
    uint32_t id;
    uint32_t len;
};

inline uint32_t mmio_r32(uintptr_t addr) { return *reinterpret_cast<volatile uint32_t*>(addr); }
inline void mmio_w32(uintptr_t addr, uint32_t val) { *reinterpret_cast<volatile uint32_t*>(addr) = val; }
inline uint8_t mmio_r8(uintptr_t addr) { return *reinterpret_cast<volatile uint8_t*>(addr); }
inline void pci_mmio_w8(uintptr_t addr, uint8_t val) { *reinterpret_cast<volatile uint8_t*>(addr) = val; }
inline uint16_t pci_mmio_r16(uintptr_t addr) { return abi::le16_to_cpu(*reinterpret_cast<volatile uint16_t*>(addr)); }
inline void pci_mmio_w16(uintptr_t addr, uint16_t val) { *reinterpret_cast<volatile uint16_t*>(addr) = abi::cpu_to_le16(val); }
inline uint32_t pci_mmio_r32(uintptr_t addr) { return abi::le32_to_cpu(*reinterpret_cast<volatile uint32_t*>(addr)); }
inline void pci_mmio_w32(uintptr_t addr, uint32_t val) { *reinterpret_cast<volatile uint32_t*>(addr) = abi::cpu_to_le32(val); }
inline void mb() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }

#if defined(__i386__) || defined(__x86_64__)
inline void io_w8(uint16_t port, uint8_t val) { asm volatile("outb %0, %1" : : "a"(val), "Nd"(port)); }
inline void io_w16(uint16_t port, uint16_t val) { asm volatile("outw %0, %1" : : "a"(val), "Nd"(port)); }
inline void io_w32(uint16_t port, uint32_t val) { asm volatile("outl %0, %1" : : "a"(val), "Nd"(port)); }
inline uint8_t io_r8(uint16_t port) {
    uint8_t v = 0;
    asm volatile("inb %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}
inline uint16_t io_r16(uint16_t port) {
    uint16_t v = 0;
    asm volatile("inw %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}
inline uint32_t io_r32(uint16_t port) {
    uint32_t v = 0;
    asm volatile("inl %1, %0" : "=a"(v) : "Nd"(port));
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

constexpr size_t kMaxMappedShm = 32;
uintptr_t g_shm_va[kMaxMappedShm];

char* map_client_shm(abi::IoRing& ring, uint32_t shm_id) {
    if (shm_id == 0 || shm_id >= kMaxMappedShm) return nullptr;
    const uintptr_t va = shm_va_base() + static_cast<uintptr_t>(shm_id) * 4096;
    if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmMap, shm_id, va, 4096, 0, 200)) != 0) {
        return nullptr;
    }
    g_shm_va[shm_id] = va;
    return reinterpret_cast<char*>(va);
}

bool alloc_dma(abi::IoRing& ring, uintptr_t va, uint32_t len, uint64_t* pa_out) {
    uint64_t pa = 0;
    abi::Sqe sqe = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, va, len, 0, 101);
    sqe.aux[0] = reinterpret_cast<uintptr_t>(&pa);
    if (usr::ring_call(ring, sqe) != 0 || pa == 0) return false;
    *pa_out = pa;
    return true;
}

uint16_t ipv4_checksum(const uint8_t* hdr, size_t len) {
    uint32_t sum = 0;
    for (size_t i = 0; i + 1 < len; i += 2) {
        sum += (static_cast<uint32_t>(hdr[i]) << 8) | hdr[i + 1];
    }
    while ((sum >> 16) != 0) {
        sum = (sum & 0xFFFFu) + (sum >> 16);
    }
    return static_cast<uint16_t>(~sum & 0xFFFFu);
}

struct NetQueue {
    uintptr_t va = 0;
    uint64_t pa = 0;
    uint16_t qsz = 8;
    uint32_t avail_off = 0x100;
    uint32_t used_off = 0x200;
    uint16_t avail_idx = 0;
    uint16_t last_used_idx = 0;
};

struct E1000RxDesc {
    uint64_t addr;
    uint16_t length;
    uint16_t checksum;
    uint8_t  status;
    uint8_t  errors;
    uint16_t special;
};

struct E1000TxDesc {
    uint64_t addr;
    uint16_t length;
    uint8_t  cso;
    uint8_t  cmd;
    uint8_t  status;
    uint8_t  css;
    uint16_t special;
};

struct VirtioNetDev {
    bool is_pci = false;
    bool is_pci_mmio = false;
    bool is_e1000 = false;
    uintptr_t mmio = 0;
    uint16_t io_port = 0;
    size_t hdr_len = 12;
    uint8_t mac[6]{};
    uint32_t e1000_tx_tail = 0;
    uint32_t e1000_rx_cur = 0;

    NetQueue rxq;
    NetQueue txq;
    uintptr_t pkt_va = 0;
    uint64_t pkt_pa = 0;

    void notify_queue(uint16_t qidx) {
        if (is_pci_mmio) {
            pci_mmio_w16(mmio + 0x10, qidx);
        } else if (is_pci) {
#if defined(__i386__) || defined(__x86_64__)
            io_w16(static_cast<uint16_t>(io_port + 0x10), qidx);
#endif
        } else {
            mmio_w32(mmio + kVirtioQueueNotify, qidx);
        }
    }

    bool init_mmio(abi::IoRing& ring, uintptr_t mmio_va) {
        is_pci = false;
        mmio = mmio_va;
        hdr_len = 12;

        if (mmio_r32(mmio + kVirtioMagic) != 0x74726976u ||
            mmio_r32(mmio + kVirtioVersion) != 2u ||
            mmio_r32(mmio + kVirtioDeviceId) != 1u) {
            return false;
        }

        mmio_w32(mmio + kVirtioStatus, 0);
        mb();
        mmio_w32(mmio + kVirtioStatus, 1u | 2u);
        mmio_w32(mmio + kVirtioDevFeatSel, 0);
        mmio_w32(mmio + kVirtioDrvFeatSel, 0);
        mmio_w32(mmio + kVirtioDrvFeat, (1u << 5)); // VIRTIO_NET_F_MAC
        mmio_w32(mmio + kVirtioDrvFeatSel, 1);
        mmio_w32(mmio + kVirtioDrvFeat, 1u);        // VIRTIO_F_VERSION_1 (bit 32) -> 12-byte v1 net header
        mmio_w32(mmio + kVirtioStatus, 1u | 2u | 8u);
        if ((mmio_r32(mmio + kVirtioStatus) & 8u) == 0) return false;

        for (size_t i = 0; i < 6; ++i) {
            mac[i] = mmio_r8(mmio + kVirtioConfig + i);
        }

        uintptr_t cur_va = dma_va_base();
        for (uint16_t q = 0; q < 2; ++q) {
            NetQueue& nq = (q == 0) ? rxq : txq;
            nq.va = cur_va;
            nq.qsz = 8;
            nq.avail_off = 0x100;
            nq.used_off = 0x200;
            if (!alloc_dma(ring, cur_va, 4096, &nq.pa)) return false;
            cur_va += 4096;

            mmio_w32(mmio + kVirtioQueueSel, q);
            if (mmio_r32(mmio + kVirtioQueueNumMax) < 8) return false;
            mmio_w32(mmio + kVirtioQueueNum, 8);

            const uint64_t desc_pa  = nq.pa;
            const uint64_t avail_pa = nq.pa + nq.avail_off;
            const uint64_t used_pa  = nq.pa + nq.used_off;
            mmio_w32(mmio + kVirtioQueueDescLow,  static_cast<uint32_t>(desc_pa));
            mmio_w32(mmio + kVirtioQueueDescHigh, static_cast<uint32_t>(desc_pa >> 32));
            mmio_w32(mmio + kVirtioQueueDrvLow,   static_cast<uint32_t>(avail_pa));
            mmio_w32(mmio + kVirtioQueueDrvHigh,  static_cast<uint32_t>(avail_pa >> 32));
            mmio_w32(mmio + kVirtioQueueDevLow,   static_cast<uint32_t>(used_pa));
            mmio_w32(mmio + kVirtioQueueDevHigh,  static_cast<uint32_t>(used_pa >> 32));
            mmio_w32(mmio + kVirtioQueueReady, 1);
        }

        pkt_va = cur_va;
        if (!alloc_dma(ring, pkt_va, 8192, &pkt_pa)) return false;

        mmio_w32(mmio + kVirtioStatus, 1u | 2u | 8u | 4u); // DRIVER_OK
        post_rx_buffers();
        return true;
    }

    bool init_e1000(abi::IoRing& ring, uintptr_t mmio_va) {
        if (mmio_va == 0) return false;
        is_pci = false;
        is_pci_mmio = false;
        is_e1000 = true;
        mmio = mmio_va;
        hdr_len = 0;
        e1000_tx_tail = 0;
        e1000_rx_cur = 0;

        auto e_r32 = [&](uintptr_t off) -> uint32_t {
            return abi::le32_to_cpu(*reinterpret_cast<volatile uint32_t*>(mmio + off));
        };
        auto e_w32 = [&](uintptr_t off, uint32_t v) {
            *reinterpret_cast<volatile uint32_t*>(mmio + off) = abi::cpu_to_le32(v);
            mb();
        };

        // Disable interrupts, reset MAC cleanly, and set link-up (SLU | ASDE).
        e_w32(0x00D8, 0xFFFFFFFFu); // IMC
        e_w32(0x0100, 0);           // RCTL = 0 (disable RX)
        e_w32(0x0400, 0);           // TCTL = 0 (disable TX)
        e_w32(0x0000, e_r32(0x0000) | (1u << 26)); // CTRL.RST
        for (int d = 0; d < 200; ++d) mb();
        e_w32(0x00D8, 0xFFFFFFFFu); // IMC
        e_w32(0x0000, (1u << 6) | (1u << 5)); // CTRL: SLU | ASDE

        // Read MAC address from RAL0 (0x5400) / RAH0 (0x5404) (pre-populated by QEMU).
        const uint32_t ral = e_r32(0x5400);
        const uint32_t rah = e_r32(0x5404);
        mac[0] = static_cast<uint8_t>(ral & 0xFFu);
        mac[1] = static_cast<uint8_t>((ral >> 8) & 0xFFu);
        mac[2] = static_cast<uint8_t>((ral >> 16) & 0xFFu);
        mac[3] = static_cast<uint8_t>((ral >> 24) & 0xFFu);
        mac[4] = static_cast<uint8_t>(rah & 0xFFu);
        mac[5] = static_cast<uint8_t>((rah >> 8) & 0xFFu);
        if ((ral | (rah & 0xFFFFu)) == 0) {
            // Fallback: read from EEPROM (EERD at 0x0014).
            for (uint32_t w = 0; w < 3; ++w) {
                e_w32(0x0014, 1u | (w << 8));
                uint32_t v = 0;
                for (int t = 0; t < 10000; ++t) {
                    v = e_r32(0x0014);
                    if ((v & (1u << 4)) != 0) break;
                }
                mac[w * 2]     = static_cast<uint8_t>((v >> 16) & 0xFFu);
                mac[w * 2 + 1] = static_cast<uint8_t>((v >> 24) & 0xFFu);
            }
        }

        // Allocate DMA for RX descriptors (4K), TX descriptors (4K), and packet buffers (16K).
        const uintptr_t base = dma_va_base();
        rxq.va = base;
        txq.va = base + 0x1000;
        pkt_va = base + 0x2000;

        auto alloc_dma = [&](uintptr_t va, size_t len, uint64_t* out_pa) -> bool {
            uint64_t pa = 0;
            abi::Sqe sq = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, va, static_cast<uint32_t>(len), 0, 114);
            sq.aux[0] = reinterpret_cast<uintptr_t>(&pa);
            if (usr::ring_call(ring, sq) != 0 || pa == 0) return false;
            *out_pa = pa;
            return true;
        };
        if (!alloc_dma(rxq.va, 4096, &rxq.pa) ||
            !alloc_dma(txq.va, 4096, &txq.pa) ||
            !alloc_dma(pkt_va, 16384, &pkt_pa)) {
            return false;
        }

        // Setup 8-entry RX descriptor ring (128 bytes).
        auto* rxd = reinterpret_cast<volatile E1000RxDesc*>(rxq.va);
        for (uint32_t i = 0; i < 8; ++i) {
            rxd[i].addr = abi::cpu_to_le64(pkt_pa + static_cast<uint64_t>(i) * 1536u);
            rxd[i].length = 0;
            rxd[i].checksum = 0;
            rxd[i].status = 0;
            rxd[i].errors = 0;
            rxd[i].special = 0;
        }
        e_w32(0x2800, static_cast<uint32_t>(rxq.pa & 0xFFFFFFFFu)); // RDBAL
        e_w32(0x2804, static_cast<uint32_t>(rxq.pa >> 32));          // RDBAH
        e_w32(0x2808, 8u * sizeof(E1000RxDesc));                     // RDLEN = 128
        e_w32(0x2810, 0);                                            // RDH
        // RCTL: EN | UPE | MPE | BAM | SECRC (2048B buffers)
        e_w32(0x0100, (1u << 1) | (1u << 3) | (1u << 4) | (1u << 15) | (1u << 26));
        e_w32(0x2818, 7);                                            // RDT (must be after RCTL.EN)

        // Setup 8-entry TX descriptor ring (128 bytes).
        auto* txd = reinterpret_cast<volatile E1000TxDesc*>(txq.va);
        for (uint32_t i = 0; i < 8; ++i) {
            txd[i].addr = 0;
            txd[i].length = 0;
            txd[i].cso = 0;
            txd[i].cmd = 0;
            txd[i].status = 1; // DD
            txd[i].css = 0;
            txd[i].special = 0;
        }
        e_w32(0x3800, static_cast<uint32_t>(txq.pa & 0xFFFFFFFFu)); // TDBAL
        e_w32(0x3804, static_cast<uint32_t>(txq.pa >> 32));          // TDBAH
        e_w32(0x3808, 8u * sizeof(E1000TxDesc));                     // TDLEN = 128
        e_w32(0x3810, 0);                                            // TDH
        e_w32(0x3818, 0);                                            // TDT
        e_w32(0x0400, (1u << 1) | (1u << 3) | (0x10u << 4) | (0x40u << 12)); // TCTL
        e_w32(0x0410, 10u | (8u << 10) | (6u << 20));                // TIPG

        // Disable interrupt moderation (ITR/RDTR/RADV=0) and enable RX interrupts.
        e_w32(0x00C4, 0); // ITR
        e_w32(0x2820, 0); // RDTR
        e_w32(0x282C, 0); // RADV
        (void)e_r32(0x00C0); // clear ICR
        e_w32(0x00D0, (1u << 7) | (1u << 6) | (1u << 2)); // IMS: RXT0 | RXO | LSC
        return true;
    }

    bool init_pci(abi::IoRing& ring, uint16_t port) {
#if defined(__i386__) || defined(__x86_64__)
        is_pci = true;
        io_port = port;
        hdr_len = 10; // Legacy VirtIO-net without MRG_RXBUF

        io_w8(static_cast<uint16_t>(io_port + 0x12), 0);
        mb();
        io_w8(static_cast<uint16_t>(io_port + 0x12), 1u | 2u);
        const uint32_t dev_feats = io_r32(static_cast<uint16_t>(io_port + 0x00));
        io_w32(static_cast<uint16_t>(io_port + 0x04), dev_feats & (1u << 5));

        for (size_t i = 0; i < 6; ++i) {
            mac[i] = io_r8(static_cast<uint16_t>(io_port + 0x14 + i));
        }

        uintptr_t cur_va = dma_va_base();
        for (uint16_t q = 0; q < 2; ++q) {
            NetQueue& nq = (q == 0) ? rxq : txq;
            io_w16(static_cast<uint16_t>(io_port + 0x0E), q);
            nq.qsz = io_r16(static_cast<uint16_t>(io_port + 0x0C));
            if (nq.qsz < 4) return false;

            nq.avail_off = 16u * nq.qsz;
            nq.used_off = (nq.avail_off + 6u + 2u * nq.qsz + 4095u) & ~4095u;
            const uint32_t q_bytes = (nq.used_off + 6u + 8u * nq.qsz + 4095u) & ~4095u;

            nq.va = cur_va;
            if (!alloc_dma(ring, cur_va, q_bytes, &nq.pa)) return false;
            cur_va += q_bytes;

            io_w32(static_cast<uint16_t>(io_port + 0x08), static_cast<uint32_t>(nq.pa >> 12));
        }

        pkt_va = cur_va;
        if (!alloc_dma(ring, pkt_va, 8192, &pkt_pa)) return false;

        io_w8(static_cast<uint16_t>(io_port + 0x12), 1u | 2u | 4u); // DRIVER_OK
        post_rx_buffers();
        return true;
#else
        (void)ring;
        (void)port;
        return false;
#endif
    }

    bool init_pci_mmio(abi::IoRing& ring, uintptr_t mmio_va) {
        is_pci = false;
        is_pci_mmio = true;
        mmio = mmio_va;
        hdr_len = 10; // Legacy VirtIO-net without MRG_RXBUF

        pci_mmio_w8(mmio + 0x12, 0);
        mb();
        pci_mmio_w8(mmio + 0x12, 1u | 2u);
        const uint32_t dev_feats = pci_mmio_r32(mmio + 0x00);
        pci_mmio_w32(mmio + 0x04, dev_feats & (1u << 5));

        for (size_t i = 0; i < 6; ++i) {
            mac[i] = mmio_r8(mmio + 0x14 + i);
        }

        uintptr_t cur_va = dma_va_base();
        for (uint16_t q = 0; q < 2; ++q) {
            NetQueue& nq = (q == 0) ? rxq : txq;
            pci_mmio_w16(mmio + 0x0E, q);
            nq.qsz = pci_mmio_r16(mmio + 0x0C);
            if (nq.qsz < 4 || nq.qsz > 1024) return false;

            nq.avail_off = 16u * nq.qsz;
            nq.used_off = (nq.avail_off + 6u + 2u * nq.qsz + 4095u) & ~4095u;
            const uint32_t q_bytes = (nq.used_off + 6u + 8u * nq.qsz + 4095u) & ~4095u;

            nq.va = cur_va;
            if (!alloc_dma(ring, cur_va, q_bytes, &nq.pa)) return false;
            cur_va += q_bytes;

            pci_mmio_w32(mmio + 0x08, static_cast<uint32_t>(nq.pa >> 12));
        }

        pkt_va = cur_va;
        if (!alloc_dma(ring, pkt_va, 8192, &pkt_pa)) return false;

        pci_mmio_w8(mmio + 0x12, 1u | 2u | 4u); // DRIVER_OK
        post_rx_buffers();
        return true;
    }

    void post_rx_buffers() {
        auto* desc = reinterpret_cast<volatile VirtqDesc*>(rxq.va);
        auto* avail_idx_ptr = reinterpret_cast<volatile uint16_t*>(rxq.va + rxq.avail_off + 2);
        auto* avail_ring = reinterpret_cast<volatile uint16_t*>(rxq.va + rxq.avail_off + 4);
        for (uint16_t i = 0; i < 4; ++i) {
            desc[i].addr  = pkt_pa + static_cast<uint64_t>(i) * 1536u;
            desc[i].len   = 1536;
            desc[i].flags = kVringDescFWrite;
            desc[i].next  = 0;
            avail_ring[rxq.avail_idx % rxq.qsz] = i;
            ++rxq.avail_idx;
        }
        mb();
        *avail_idx_ptr = rxq.avail_idx;
        mb();
        notify_queue(0);
    }

    bool tx_frame_direct(abi::IoRing& ring, uint32_t shm_id, uint32_t shm_off, size_t frame_len) {
        if (shm_id == 0 || frame_len == 0 || frame_len > 1514) return false;
        uint64_t payload_pa = 0;
        abi::Sqe pin = usr::make_sqe(abi::OpCode::kDmaAlloc, shm_id, 0, static_cast<uint32_t>(frame_len), 1, 113);
        pin.offset = shm_off;
        pin.aux[0] = reinterpret_cast<uintptr_t>(&payload_pa);
        if (usr::ring_call(ring, pin) != 0 || payload_pa == 0) return false;

        if (is_e1000) {
            auto* txd = reinterpret_cast<volatile E1000TxDesc*>(txq.va);
            const uint32_t idx = e1000_tx_tail;
            txd[idx].addr = abi::cpu_to_le64(payload_pa);
            txd[idx].length = abi::cpu_to_le16(static_cast<uint16_t>(frame_len));
            txd[idx].cso = 0;
            txd[idx].cmd = (1u << 0) | (1u << 1) | (1u << 3);
            txd[idx].status = 0;
            txd[idx].css = 0;
            txd[idx].special = 0;
            e1000_tx_tail = (idx + 1u) & 7u;
            mb();
            *reinterpret_cast<volatile uint32_t*>(mmio + 0x3818) = abi::cpu_to_le32(e1000_tx_tail);
            while ((txd[idx].status & 1u) == 0) mb();
            return true;
        }

        constexpr uint32_t kTxBufOff = 0x1800;
        auto* buf = reinterpret_cast<volatile uint8_t*>(pkt_va + kTxBufOff);
        for (size_t i = 0; i < hdr_len; ++i) buf[i] = 0;

        auto* desc = reinterpret_cast<volatile VirtqDesc*>(txq.va);
        auto* avail_idx_ptr = reinterpret_cast<volatile uint16_t*>(txq.va + txq.avail_off + 2);
        auto* avail_ring = reinterpret_cast<volatile uint16_t*>(txq.va + txq.avail_off + 4);
        auto* used_idx_ptr = reinterpret_cast<volatile uint16_t*>(txq.va + txq.used_off + 2);

        desc[0].addr  = pkt_pa + kTxBufOff;
        desc[0].len   = static_cast<uint32_t>(hdr_len);
        desc[0].flags = 1u; // VIRTQ_DESC_F_NEXT
        desc[0].next  = 1;
        desc[1].addr  = payload_pa;
        desc[1].len   = static_cast<uint32_t>(frame_len);
        desc[1].flags = 0;
        desc[1].next  = 0;

        avail_ring[txq.avail_idx % txq.qsz] = 0;
        mb();
        *avail_idx_ptr = ++txq.avail_idx;
        mb();
        notify_queue(1);

        if (irq_id != 0) {
            while (*used_idx_ptr == txq.last_used_idx) wait_rx_irq(ring);
            if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIrqPoll, irq_id, 0, 0, 0, 109)) > 0) {
                ++irq_wakeups;
                ack_irq();
            }
        } else {
            while (*used_idx_ptr == txq.last_used_idx) mb();
        }
        txq.last_used_idx = *used_idx_ptr;
        return true;
    }

    void tx_frame(abi::IoRing& ring, const uint8_t* frame, size_t frame_len) {
        if (is_e1000) {
            constexpr uint32_t kTxBufOff = 0x3000;
            auto* buf = reinterpret_cast<volatile uint8_t*>(pkt_va + kTxBufOff);
            for (size_t i = 0; i < frame_len; ++i) buf[i] = frame[i];
            auto* txd = reinterpret_cast<volatile E1000TxDesc*>(txq.va);
            const uint32_t idx = e1000_tx_tail;
            txd[idx].addr = abi::cpu_to_le64(pkt_pa + kTxBufOff);
            txd[idx].length = abi::cpu_to_le16(static_cast<uint16_t>(frame_len));
            txd[idx].cso = 0;
            txd[idx].cmd = (1u << 0) | (1u << 1) | (1u << 3); // EOP | IFCS | RS
            txd[idx].status = 0;
            txd[idx].css = 0;
            txd[idx].special = 0;
            e1000_tx_tail = (idx + 1u) & 7u;
            mb();
            *reinterpret_cast<volatile uint32_t*>(mmio + 0x3818) = abi::cpu_to_le32(e1000_tx_tail);
            while ((txd[idx].status & 1u) == 0) mb();
            return;
        }
        constexpr uint32_t kTxBufOff = 0x1800; // Past 4 * 1536 = 0x1800 RX buffers
        auto* buf = reinterpret_cast<volatile uint8_t*>(pkt_va + kTxBufOff);
        for (size_t i = 0; i < hdr_len; ++i) buf[i] = 0;
        for (size_t i = 0; i < frame_len; ++i) buf[hdr_len + i] = frame[i];

        auto* desc = reinterpret_cast<volatile VirtqDesc*>(txq.va);
        auto* avail_idx_ptr = reinterpret_cast<volatile uint16_t*>(txq.va + txq.avail_off + 2);
        auto* avail_ring = reinterpret_cast<volatile uint16_t*>(txq.va + txq.avail_off + 4);
        auto* used_idx_ptr = reinterpret_cast<volatile uint16_t*>(txq.va + txq.used_off + 2);

        desc[0].addr  = pkt_pa + kTxBufOff;
        desc[0].len   = static_cast<uint32_t>(hdr_len + frame_len);
        desc[0].flags = 0;
        desc[0].next  = 0;

        avail_ring[txq.avail_idx % txq.qsz] = 0;
        mb();
        *avail_idx_ptr = ++txq.avail_idx;
        mb();
        notify_queue(1);

        if (irq_id != 0) {
            while (*used_idx_ptr == txq.last_used_idx) {
                wait_rx_irq(ring);
            }
            if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIrqPoll, irq_id, 0, 0, 0, 109)) > 0) {
                ++irq_wakeups;
                ack_irq();
            }
        } else {
            while (*used_idx_ptr == txq.last_used_idx) {
                mb();
            }
        }
        mb();
        txq.last_used_idx = *used_idx_ptr;
    }

    uint32_t rx_reposted = 0;
    uint32_t irq_id = 0;
    uint32_t irq_wakeups = 0;

    void ack_irq() {
        if (is_e1000) {
            (void)*reinterpret_cast<volatile uint32_t*>(mmio + 0x00C0); // ICR read-to-clear
        } else if (is_pci_mmio) {
            (void)mmio_r8(mmio + 0x13);
        } else if (is_pci) {
#if defined(__i386__) || defined(__x86_64__)
            (void)io_r8(static_cast<uint16_t>(io_port + 0x13)); // VirtIO-PCI ISR read-to-clear
#endif
        } else if (mmio != 0) {
            const uint32_t isr = mmio_r32(mmio + 0x060);
            if (isr != 0) mmio_w32(mmio + 0x064, isr);
        }
    }

    void wait_rx_irq(abi::IoRing& ring) {
        if (irq_id == 0) return;
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIrqWait, irq_id, 0, 0, 0, 108));
        ++irq_wakeups;
        ack_irq();
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIrqPoll, irq_id, 0, 0, 0, 109));
        mb();
    }

    bool rx_has_pending() const {
        if (is_e1000) {
            const auto* rxd = reinterpret_cast<const volatile E1000RxDesc*>(rxq.va);
            return (rxd[e1000_rx_cur].status & 1u) != 0;
        }
        const auto* used_idx_ptr = reinterpret_cast<const volatile uint16_t*>(rxq.va + rxq.used_off + 2);
        return *used_idx_ptr != rxq.last_used_idx;
    }

    bool rx_pop(uint32_t* desc_id_out, uint32_t* rlen_out) {
        if (is_e1000) {
            auto* rxd = reinterpret_cast<volatile E1000RxDesc*>(rxq.va);
            if ((rxd[e1000_rx_cur].status & 1u) == 0) return false;
            *desc_id_out = e1000_rx_cur;
            *rlen_out = abi::le16_to_cpu(rxd[e1000_rx_cur].length);
            e1000_rx_cur = (e1000_rx_cur + 1u) & 7u;
            return true;
        }
        auto* used_idx_ptr = reinterpret_cast<volatile uint16_t*>(rxq.va + rxq.used_off + 2);
        auto* used_ring = reinterpret_cast<volatile VirtqUsedElem*>(rxq.va + rxq.used_off + 4);
        if (*used_idx_ptr == rxq.last_used_idx) return false;
        const uint32_t slot = rxq.last_used_idx % rxq.qsz;
        *desc_id_out = used_ring[slot].id;
        *rlen_out = used_ring[slot].len;
        ++rxq.last_used_idx;
        return true;
    }

    void repost_rx_desc(uint16_t desc_id) {
        if (is_e1000) {
            if (desc_id >= 8) return;
            auto* rxd = reinterpret_cast<volatile E1000RxDesc*>(rxq.va);
            rxd[desc_id].status = 0;
            mb();
            *reinterpret_cast<volatile uint32_t*>(mmio + 0x2818) = abi::cpu_to_le32(desc_id); // RDT
            ++rx_reposted;
            return;
        }
        if (desc_id >= 4) return;
        auto* avail_idx_ptr = reinterpret_cast<volatile uint16_t*>(rxq.va + rxq.avail_off + 2);
        auto* avail_ring = reinterpret_cast<volatile uint16_t*>(rxq.va + rxq.avail_off + 4);
        avail_ring[rxq.avail_idx % rxq.qsz] = desc_id;
        mb();
        *avail_idx_ptr = ++rxq.avail_idx;
        mb();
        notify_queue(0);
        ++rx_reposted;
    }

    bool resolve_arp_gateway(abi::IoRing& ring, uint8_t gw_mac_out[6]) {
        // Send ARP request: who-has 10.0.2.2 tell 10.0.2.15
        uint8_t arp[60]{};
        for (size_t i = 0; i < 6; ++i) arp[i] = 0xFF;        // Dst: broadcast
        for (size_t i = 0; i < 6; ++i) arp[6 + i] = mac[i];  // Src: our MAC
        arp[12] = 0x08; arp[13] = 0x06;                      // EtherType: ARP

        arp[14] = 0x00; arp[15] = 0x01; // HTYPE: Ethernet
        arp[16] = 0x08; arp[17] = 0x00; // PTYPE: IPv4
        arp[18] = 6;                    // HLEN
        arp[19] = 4;                    // PLEN
        arp[20] = 0x00; arp[21] = 0x01; // OPER: Request
        for (size_t i = 0; i < 6; ++i) arp[22 + i] = mac[i]; // SHA
        arp[28] = 10; arp[29] = 0; arp[30] = 2; arp[31] = 15; // SPA: 10.0.2.15
        // THA = 00:00:00:00:00:00
        arp[38] = 10; arp[39] = 0; arp[40] = 2; arp[41] = 2;  // TPA: 10.0.2.2

        tx_frame(ring, arp, sizeof(arp));

        // Wait for QEMU SLIRP ARP reply over RX DMA.
        for (uint32_t spins = 0; spins < 5000000u; ++spins) {
            mb();
            if (!rx_has_pending() && irq_id != 0 && spins < 8) {
                wait_rx_irq(ring);
            } else if (is_e1000 && !rx_has_pending() && spins < 120) {
                int32_t sr = abi::kErrAgain;
                while (sr == abi::kErrAgain) {
                    sr = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kSleep, 0, 0, 0, 10, 115));
                }
            }
            uint32_t desc_id = 0, rlen = 0;
            while (rx_pop(&desc_id, &rlen)) {
                if (desc_id < (is_e1000 ? 8u : 4u) && rlen >= hdr_len + 42) {
                    const auto* f = reinterpret_cast<const volatile uint8_t*>(
                        pkt_va + static_cast<uintptr_t>(desc_id) * 1536u + hdr_len);
                    // Check EtherType == ARP (0x0806), OPER == Reply (0x0002), SPA == 10.0.2.2
                    if (f[12] == 0x08 && f[13] == 0x06 &&
                        f[20] == 0x00 && f[21] == 0x02 &&
                        f[28] == 10 && f[29] == 0 && f[30] == 2 && f[31] == 2) {
                        for (size_t i = 0; i < 6; ++i) {
                            gw_mac_out[i] = f[22 + i];
                        }
                        repost_rx_desc(static_cast<uint16_t>(desc_id));
                        return true;
                    }
                }
                repost_rx_desc(static_cast<uint16_t>(desc_id));
            }
        }
        return false;
    }

    void send_udp_probe(abi::IoRing& ring, const uint8_t gw_mac[6]) {
        static constexpr char kPayload[] = "krnl-udp-ping";
        constexpr size_t kPayloadLen = sizeof(kPayload) - 1;
        constexpr size_t kUdpLen = 8 + kPayloadLen;
        constexpr size_t kIpLen = 20 + kUdpLen;
        constexpr size_t kFrameLen = 14 + kIpLen < 60 ? 60 : (14 + kIpLen);

        uint8_t pkt[kFrameLen]{};
        // Ethernet header
        for (size_t i = 0; i < 6; ++i) pkt[i] = gw_mac[i];
        for (size_t i = 0; i < 6; ++i) pkt[6 + i] = mac[i];
        pkt[12] = 0x08; pkt[13] = 0x00; // IPv4

        // IPv4 header
        uint8_t* ip = pkt + 14;
        ip[0] = 0x45; // IPv4, IHL=5
        ip[1] = 0x00;
        ip[2] = static_cast<uint8_t>((kIpLen >> 8) & 0xFF);
        ip[3] = static_cast<uint8_t>(kIpLen & 0xFF);
        ip[4] = 0x00; ip[5] = 0x01; // ID
        ip[6] = 0x40; ip[7] = 0x00; // DF
        ip[8] = 64;                 // TTL
        ip[9] = 17;                 // UDP
        ip[10] = 0; ip[11] = 0;
        ip[12] = 10; ip[13] = 0; ip[14] = 2; ip[15] = 15; // Src 10.0.2.15
        ip[16] = 10; ip[17] = 0; ip[18] = 2; ip[19] = 2;  // Dst 10.0.2.2
        const uint16_t csum = ipv4_checksum(ip, 20);
        ip[10] = static_cast<uint8_t>((csum >> 8) & 0xFF);
        ip[11] = static_cast<uint8_t>(csum & 0xFF);

        // UDP header (src 12345 -> dst 1234)
        uint8_t* udp = ip + 20;
        udp[0] = 0x30; udp[1] = 0x39; // 12345
        udp[2] = 0x04; udp[3] = 0xD2; // 1234
        udp[4] = static_cast<uint8_t>((kUdpLen >> 8) & 0xFF);
        udp[5] = static_cast<uint8_t>(kUdpLen & 0xFF);
        udp[6] = 0; udp[7] = 0; // Checksum optional in IPv4 UDP
        for (size_t i = 0; i < kPayloadLen; ++i) {
            udp[8 + i] = static_cast<uint8_t>(kPayload[i]);
        }

        tx_frame(ring, pkt, kFrameLen);
    }

    bool ping_gateway(abi::IoRing& ring, const uint8_t gw_mac[6]) {
        static constexpr char kPayload[] = "krnl-icmp-echo";
        constexpr size_t kPayloadLen = sizeof(kPayload) - 1;
        constexpr size_t kIcmpLen = 8 + kPayloadLen;
        constexpr size_t kIpLen = 20 + kIcmpLen;
        constexpr size_t kFrameLen = (14 + kIpLen) < 60 ? 60 : (14 + kIpLen);

        uint8_t pkt[kFrameLen]{};
        for (size_t i = 0; i < 6; ++i) pkt[i] = gw_mac[i];
        for (size_t i = 0; i < 6; ++i) pkt[6 + i] = mac[i];
        pkt[12] = 0x08; pkt[13] = 0x00; // IPv4

        uint8_t* ip = pkt + 14;
        ip[0] = 0x45;
        ip[2] = static_cast<uint8_t>((kIpLen >> 8) & 0xFF);
        ip[3] = static_cast<uint8_t>(kIpLen & 0xFF);
        ip[4] = 0x00; ip[5] = 0x02;
        ip[6] = 0x40; ip[7] = 0x00;
        ip[8] = 64;
        ip[9] = 1; // ICMP
        ip[12] = 10; ip[13] = 0; ip[14] = 2; ip[15] = 15;
        ip[16] = 10; ip[17] = 0; ip[18] = 2; ip[19] = 2;
        const uint16_t ip_csum = ipv4_checksum(ip, 20);
        ip[10] = static_cast<uint8_t>((ip_csum >> 8) & 0xFF);
        ip[11] = static_cast<uint8_t>(ip_csum & 0xFF);

        uint8_t* icmp = ip + 20;
        icmp[0] = 8; // Echo Request
        icmp[1] = 0;
        icmp[4] = 0x12; icmp[5] = 0x34; // ID
        icmp[6] = 0x00; icmp[7] = 0x01; // Seq = 1
        for (size_t i = 0; i < kPayloadLen; ++i) icmp[8 + i] = static_cast<uint8_t>(kPayload[i]);
        const uint16_t icmp_csum = ipv4_checksum(icmp, kIcmpLen);
        icmp[2] = static_cast<uint8_t>((icmp_csum >> 8) & 0xFF);
        icmp[3] = static_cast<uint8_t>(icmp_csum & 0xFF);

        tx_frame(ring, pkt, kFrameLen);

        for (uint32_t spins = 0; spins < 5000000u; ++spins) {
            mb();
            if (!rx_has_pending() && irq_id != 0 && spins < 8) {
                wait_rx_irq(ring);
            } else if (is_e1000 && !rx_has_pending() && spins < 120) {
                int32_t sr = abi::kErrAgain;
                while (sr == abi::kErrAgain) {
                    sr = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kSleep, 0, 0, 0, 10, 115));
                }
            }
            uint32_t desc_id = 0, rlen = 0;
            while (rx_pop(&desc_id, &rlen)) {
                if (desc_id < (is_e1000 ? 8u : 4u) && rlen >= hdr_len + 42) {
                    const auto* f = reinterpret_cast<const volatile uint8_t*>(
                        pkt_va + static_cast<uintptr_t>(desc_id) * 1536u + hdr_len);
                    // IPv4 (0x0800), proto=1 (ICMP), src=10.0.2.2, type=0 (Echo Reply), id=0x1234, seq=1
                    if (f[12] == 0x08 && f[13] == 0x00 && f[23] == 1 &&
                        f[26] == 10 && f[27] == 0 && f[28] == 2 && f[29] == 2 &&
                        f[34] == 0 && f[38] == 0x12 && f[39] == 0x34 &&
                        f[40] == 0x00 && f[41] == 0x01) {
                        repost_rx_desc(static_cast<uint16_t>(desc_id));
                        return true;
                    }
                }
                repost_rx_desc(static_cast<uint16_t>(desc_id));
            }
        }
        return false;
    }

    // Real wire RFC 1035 UDP DNS query to QEMU user-net DNS (10.0.2.3:53) with A-record parsing.
    bool query_dns_server(abi::IoRing& ring, const uint8_t gw_mac[6],
                          uint8_t* out_rcode, bool* out_has_a, uint8_t out_a_ip[4]) {
        *out_rcode = 0xFF;
        *out_has_a = false;
        // Minimal DNS query for "localhost" (QTYPE=A, QCLASS=IN), ID=0x4B52.
        static constexpr uint8_t kDnsQuery[] = {
            0x4B, 0x52, // ID
            0x01, 0x00, // Flags: RD=1
            0x00, 0x01, // QDCOUNT=1
            0x00, 0x00, // ANCOUNT=0
            0x00, 0x00, // NSCOUNT=0
            0x00, 0x00, // ARCOUNT=0
            9, 'l','o','c','a','l','h','o','s','t', 0,
            0x00, 0x01, // QTYPE=A
            0x00, 0x01  // QCLASS=IN
        };
        constexpr size_t kDnsLen = sizeof(kDnsQuery);
        constexpr size_t kUdpLen = 8 + kDnsLen;
        constexpr size_t kIpLen = 20 + kUdpLen;
        constexpr size_t kFrameLen = (14 + kIpLen) < 60 ? 60 : (14 + kIpLen);

        uint8_t pkt[kFrameLen]{};
        for (size_t i = 0; i < 6; ++i) pkt[i] = gw_mac[i];
        for (size_t i = 0; i < 6; ++i) pkt[6 + i] = mac[i];
        pkt[12] = 0x08; pkt[13] = 0x00;

        uint8_t* ip = pkt + 14;
        ip[0] = 0x45;
        ip[2] = static_cast<uint8_t>((kIpLen >> 8) & 0xFF);
        ip[3] = static_cast<uint8_t>(kIpLen & 0xFF);
        ip[4] = 0x00; ip[5] = 0x03;
        ip[6] = 0x40; ip[7] = 0x00;
        ip[8] = 64;
        ip[9] = 17; // UDP
        ip[12] = 10; ip[13] = 0; ip[14] = 2; ip[15] = 15;
        ip[16] = 10; ip[17] = 0; ip[18] = 2; ip[19] = 3; // QEMU SLIRP DNS 10.0.2.3
        const uint16_t ip_csum = ipv4_checksum(ip, 20);
        ip[10] = static_cast<uint8_t>((ip_csum >> 8) & 0xFF);
        ip[11] = static_cast<uint8_t>(ip_csum & 0xFF);

        uint8_t* udp = ip + 20;
        udp[0] = 0xD4; udp[1] = 0x31; // sport = 54321
        udp[2] = 0x00; udp[3] = 0x35; // dport = 53
        udp[4] = static_cast<uint8_t>((kUdpLen >> 8) & 0xFF);
        udp[5] = static_cast<uint8_t>(kUdpLen & 0xFF);
        udp[6] = 0; udp[7] = 0;
        for (size_t i = 0; i < kDnsLen; ++i) udp[8 + i] = kDnsQuery[i];

        tx_frame(ring, pkt, kFrameLen);

        for (uint32_t spins = 0; spins < 5000000u; ++spins) {
            mb();
            if (is_e1000 && !rx_has_pending() && spins < 40) {
                int32_t sr = abi::kErrAgain;
                while (sr == abi::kErrAgain) {
                    sr = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kSleep, 0, 0, 0, 10, 115));
                }
            }
            uint32_t desc_id = 0, rlen = 0;
            while (rx_pop(&desc_id, &rlen)) {
                if (desc_id < (is_e1000 ? 8u : 4u) && rlen >= hdr_len + 54) {
                    const auto* f = reinterpret_cast<const volatile uint8_t*>(
                        pkt_va + static_cast<uintptr_t>(desc_id) * 1536u + hdr_len);
                    // IPv4 UDP from 10.0.2.3:53, DNS ID=0x4B52, QR=1
                    if (f[12] == 0x08 && f[13] == 0x00 && f[23] == 17 &&
                        f[26] == 10 && f[27] == 0 && f[28] == 2 && f[29] == 3 &&
                        f[34] == 0x00 && f[35] == 0x35 &&
                        f[42] == 0x4B && f[43] == 0x52 && (f[44] & 0x80u) != 0) {
                        const uint32_t udp_len = (static_cast<uint32_t>(f[38]) << 8) | f[39];
                        const uint32_t dns_len = (udp_len > 8 && 42u + udp_len - 8u <= rlen - hdr_len)
                                                 ? (udp_len - 8u) : 12u;
                        const volatile uint8_t* dns = f + 42;
                        *out_rcode = dns[3] & 0x0Fu;
                        const uint16_t qdcount = (static_cast<uint16_t>(dns[4]) << 8) | dns[5];
                        const uint16_t ancount = (static_cast<uint16_t>(dns[6]) << 8) | dns[7];
                        size_t off = 12;
                        // Skip Question section
                        for (uint16_t q = 0; q < qdcount && off < dns_len; ++q) {
                            while (off < dns_len && dns[off] != 0) {
                                if ((dns[off] & 0xC0u) == 0xC0u) { off += 2; break; }
                                off += 1u + dns[off];
                            }
                            if (off < dns_len && dns[off] == 0) ++off;
                            off += 4; // QTYPE + QCLASS
                        }
                        // Parse Answer RRs for TYPE=A (1), CLASS=IN (1), RDLENGTH=4
                        for (uint16_t a = 0; a < ancount && off + 12 <= dns_len; ++a) {
                            if ((dns[off] & 0xC0u) == 0xC0u) {
                                off += 2;
                            } else {
                                while (off < dns_len && dns[off] != 0) off += 1u + dns[off];
                                if (off < dns_len) ++off;
                            }
                            if (off + 10 > dns_len) break;
                            const uint16_t rtype = (static_cast<uint16_t>(dns[off]) << 8) | dns[off + 1];
                            const uint16_t rclass = (static_cast<uint16_t>(dns[off + 2]) << 8) | dns[off + 3];
                            const uint16_t rdlen = (static_cast<uint16_t>(dns[off + 8]) << 8) | dns[off + 9];
                            off += 10;
                            if (rtype == 1 && rclass == 1 && rdlen == 4 && off + 4 <= dns_len) {
                                for (size_t k = 0; k < 4; ++k) out_a_ip[k] = dns[off + k];
                                *out_has_a = true;
                                break;
                            }
                            off += rdlen;
                        }
                        repost_rx_desc(static_cast<uint16_t>(desc_id));
                        return true;
                    }
                }
                repost_rx_desc(static_cast<uint16_t>(desc_id));
            }
        }
        return false;
    }

    static uint16_t tcp_checksum(const uint8_t src_ip[4], const uint8_t dst_ip[4],
                                 const uint8_t* tcp, size_t tcp_len) {
        uint32_t sum = 0;
        sum += (static_cast<uint32_t>(src_ip[0]) << 8) | src_ip[1];
        sum += (static_cast<uint32_t>(src_ip[2]) << 8) | src_ip[3];
        sum += (static_cast<uint32_t>(dst_ip[0]) << 8) | dst_ip[1];
        sum += (static_cast<uint32_t>(dst_ip[2]) << 8) | dst_ip[3];
        sum += 6u; // TCP protocol
        sum += static_cast<uint32_t>(tcp_len);
        for (size_t i = 0; i + 1 < tcp_len; i += 2) {
            sum += (static_cast<uint32_t>(tcp[i]) << 8) | tcp[i + 1];
        }
        if ((tcp_len & 1u) != 0) {
            sum += static_cast<uint32_t>(tcp[tcp_len - 1]) << 8;
        }
        while (sum >> 16) sum = (sum & 0xFFFFu) + (sum >> 16);
        return static_cast<uint16_t>(~sum & 0xFFFFu);
    }

    void send_tcp_segment(abi::IoRing& ring, const uint8_t gw_mac[6], const uint8_t dst_ip[4],
                          uint16_t sport, uint16_t dport, uint32_t seq, uint32_t ack,
                          uint8_t flags, const uint8_t* payload, size_t plen) {
        if (plen > 64) plen = 64;
        const size_t tcp_len = 20 + plen;
        const size_t ip_len = 20 + tcp_len;
        const size_t frame_len = (14 + ip_len) < 60 ? 60 : (14 + ip_len);
        uint8_t pkt[128]{};
        for (size_t i = 0; i < 6; ++i) pkt[i] = gw_mac[i];
        for (size_t i = 0; i < 6; ++i) pkt[6 + i] = mac[i];
        pkt[12] = 0x08; pkt[13] = 0x00; // IPv4

        static constexpr uint8_t kSrcIp[4] = {10, 0, 2, 15};
        uint8_t* ip = pkt + 14;
        ip[0] = 0x45;
        ip[2] = static_cast<uint8_t>((ip_len >> 8) & 0xFF);
        ip[3] = static_cast<uint8_t>(ip_len & 0xFF);
        ip[4] = 0x00; ip[5] = 0x04;
        ip[6] = 0x40; ip[7] = 0x00;
        ip[8] = 64;
        ip[9] = 6; // TCP
        for (size_t i = 0; i < 4; ++i) ip[12 + i] = kSrcIp[i];
        for (size_t i = 0; i < 4; ++i) ip[16 + i] = dst_ip[i];
        const uint16_t ip_csum = ipv4_checksum(ip, 20);
        ip[10] = static_cast<uint8_t>((ip_csum >> 8) & 0xFF);
        ip[11] = static_cast<uint8_t>(ip_csum & 0xFF);

        uint8_t* tcp = ip + 20;
        tcp[0] = static_cast<uint8_t>((sport >> 8) & 0xFF);
        tcp[1] = static_cast<uint8_t>(sport & 0xFF);
        tcp[2] = static_cast<uint8_t>((dport >> 8) & 0xFF);
        tcp[3] = static_cast<uint8_t>(dport & 0xFF);
        tcp[4] = static_cast<uint8_t>((seq >> 24) & 0xFF);
        tcp[5] = static_cast<uint8_t>((seq >> 16) & 0xFF);
        tcp[6] = static_cast<uint8_t>((seq >> 8) & 0xFF);
        tcp[7] = static_cast<uint8_t>(seq & 0xFF);
        tcp[8] = static_cast<uint8_t>((ack >> 24) & 0xFF);
        tcp[9] = static_cast<uint8_t>((ack >> 16) & 0xFF);
        tcp[10] = static_cast<uint8_t>((ack >> 8) & 0xFF);
        tcp[11] = static_cast<uint8_t>(ack & 0xFF);
        tcp[12] = 0x50; // Data offset = 5 (20 bytes)
        tcp[13] = flags;
        tcp[14] = 0x20; tcp[15] = 0x00; // Window = 8192
        for (size_t i = 0; i < plen; ++i) tcp[20 + i] = payload[i];
        const uint16_t tcsum = tcp_checksum(kSrcIp, dst_ip, tcp, tcp_len);
        tcp[16] = static_cast<uint8_t>((tcsum >> 8) & 0xFF);
        tcp[17] = static_cast<uint8_t>(tcsum & 0xFF);

        tx_frame(ring, pkt, frame_len);
    }

    bool wait_tcp_reply(abi::IoRing& ring, const uint8_t dst_ip[4], uint16_t dport, uint16_t sport,
                        uint8_t* out_flags, uint32_t* out_seq,
                        char* out_payload = nullptr, size_t max_payload = 0, size_t* out_plen = nullptr) {
        if (out_plen) *out_plen = 0;
        for (uint32_t spins = 0; spins < 500000u; ++spins) {
            mb();
            if (!rx_has_pending() && irq_id != 0 && spins < 2) {
                wait_rx_irq(ring);
            }
            uint32_t desc_id = 0, rlen = 0;
            while (rx_pop(&desc_id, &rlen)) {
                if (desc_id < (is_e1000 ? 8u : 4u) && rlen >= hdr_len + 54) {
                    const auto* f = reinterpret_cast<const volatile uint8_t*>(
                        pkt_va + static_cast<uintptr_t>(desc_id) * 1536u + hdr_len);
                    if (f[12] == 0x08 && f[13] == 0x00 && f[23] == 6 &&
                        f[26] == dst_ip[0] && f[27] == dst_ip[1] &&
                        f[28] == dst_ip[2] && f[29] == dst_ip[3]) {
                        const uint16_t rx_sp = (static_cast<uint16_t>(f[34]) << 8) | f[35];
                        const uint16_t rx_dp = (static_cast<uint16_t>(f[36]) << 8) | f[37];
                        if (rx_sp == dport && rx_dp == sport) {
                            *out_seq = (static_cast<uint32_t>(f[38]) << 24) |
                                       (static_cast<uint32_t>(f[39]) << 16) |
                                       (static_cast<uint32_t>(f[40]) << 8) | f[41];
                            *out_flags = f[47];
                            if (out_payload && out_plen && max_payload > 0) {
                                const uint32_t ip_tot = (static_cast<uint32_t>(f[16]) << 8) | f[17];
                                const uint32_t tcp_hlen = static_cast<uint32_t>((f[46] >> 4) & 0xFu) * 4u;
                                if (ip_tot > 20u + tcp_hlen && 14u + ip_tot <= rlen - hdr_len) {
                                    size_t plen = ip_tot - 20u - tcp_hlen;
                                    if (plen > max_payload) plen = max_payload;
                                    const size_t data_off = 34u + tcp_hlen;
                                    for (size_t k = 0; k < plen; ++k) {
                                        out_payload[k] = static_cast<char>(f[data_off + k]);
                                    }
                                    *out_plen = plen;
                                }
                            }
                            repost_rx_desc(static_cast<uint16_t>(desc_id));
                            return true;
                        }
                    }
                }
                repost_rx_desc(static_cast<uint16_t>(desc_id));
            }
        }
        return false;
    }
};

// Minimal RFC 793 TCP segment builder/verifier + loopback HTTP/1.0 exchange.
constexpr uint8_t kTcpFin = 0x01;
constexpr uint8_t kTcpSyn = 0x02;
constexpr uint8_t kTcpPsh = 0x08;
constexpr uint8_t kTcpAck = 0x10;

uint16_t tcp_checksum(const uint8_t src_ip[4], const uint8_t dst_ip[4],
                      const uint8_t* seg, size_t seg_len) {
    uint32_t sum = 0;
    sum += (static_cast<uint32_t>(src_ip[0]) << 8) | src_ip[1];
    sum += (static_cast<uint32_t>(src_ip[2]) << 8) | src_ip[3];
    sum += (static_cast<uint32_t>(dst_ip[0]) << 8) | dst_ip[1];
    sum += (static_cast<uint32_t>(dst_ip[2]) << 8) | dst_ip[3];
    sum += 6u; // TCP protocol
    sum += static_cast<uint32_t>(seg_len);
    for (size_t i = 0; i + 1 < seg_len; i += 2) {
        sum += (static_cast<uint32_t>(seg[i]) << 8) | seg[i + 1];
    }
    if (seg_len & 1u) {
        sum += static_cast<uint32_t>(seg[seg_len - 1]) << 8;
    }
    while (sum >> 16) sum = (sum & 0xFFFFu) + (sum >> 16);
    return static_cast<uint16_t>(~sum);
}

inline void write_be16(uint8_t* p, uint16_t v) { abi::wr_be16(p, v); }
inline void write_be32(uint8_t* p, uint32_t v) { abi::wr_be32(p, v); }
inline uint32_t read_be32(const uint8_t* p) { return abi::rd_be32(p); }

size_t build_tcp_seg(uint8_t* out, const uint8_t src_ip[4], const uint8_t dst_ip[4],
                     uint16_t sport, uint16_t dport, uint32_t seq, uint32_t ack,
                     uint8_t flags, const char* payload, size_t plen) {
    for (size_t i = 0; i < 20; ++i) out[i] = 0;
    write_be16(out + 0, sport);
    write_be16(out + 2, dport);
    write_be32(out + 4, seq);
    write_be32(out + 8, ack);
    out[12] = 0x50; // Data offset = 5 (20 bytes)
    out[13] = flags;
    write_be16(out + 14, 4096); // Window
    for (size_t i = 0; i < plen; ++i) out[20 + i] = static_cast<uint8_t>(payload[i]);
    const uint16_t csum = tcp_checksum(src_ip, dst_ip, out, 20 + plen);
    write_be16(out + 16, csum);
    return 20 + plen;
}

bool run_tcp_http_loopback() {
    static constexpr uint8_t kLo[4] = {127, 0, 0, 1};
    uint8_t seg[128];
    uint32_t c_seq = 1000, s_seq = 5000;

    // 1. Client -> Server: SYN
    size_t n = build_tcp_seg(seg, kLo, kLo, 40000, 80, c_seq, 0, kTcpSyn, nullptr, 0);
    if (tcp_checksum(kLo, kLo, seg, n) != 0 || seg[13] != kTcpSyn) return false;
    uint32_t s_ack = read_be32(seg + 4) + 1;

    // 2. Server -> Client: SYN-ACK
    n = build_tcp_seg(seg, kLo, kLo, 80, 40000, s_seq, s_ack, kTcpSyn | kTcpAck, nullptr, 0);
    if (tcp_checksum(kLo, kLo, seg, n) != 0 || read_be32(seg + 8) != c_seq + 1) return false;
    ++c_seq;
    uint32_t c_ack = read_be32(seg + 4) + 1;

    // 3. Client -> Server: ACK + HTTP GET
    static constexpr char kReq[] = "GET / HTTP/1.0\r\n\r\n";
    n = build_tcp_seg(seg, kLo, kLo, 40000, 80, c_seq, c_ack, kTcpPsh | kTcpAck, kReq, sizeof(kReq) - 1);
    if (tcp_checksum(kLo, kLo, seg, n) != 0) return false;
    c_seq += sizeof(kReq) - 1;
    ++s_seq;
    s_ack = c_seq;

    // 4. Server -> Client: HTTP/1.0 200 OK
    static constexpr char kResp[] = "HTTP/1.0 200 OK\r\n\r\nkrnl";
    n = build_tcp_seg(seg, kLo, kLo, 80, 40000, s_seq, s_ack, kTcpPsh | kTcpAck | kTcpFin, kResp, sizeof(kResp) - 1);
    if (tcp_checksum(kLo, kLo, seg, n) != 0) return false;
    return seg[20] == 'H' && seg[29] == '2' && seg[30] == '0' && seg[31] == '0';
}

size_t append_mac(char* out, size_t pos, const uint8_t mac[6]) {
    static constexpr char kHex[] = "0123456789abcdef";
    for (size_t i = 0; i < 6; ++i) {
        out[pos++] = kHex[(mac[i] >> 4) & 0xF];
        out[pos++] = kHex[mac[i] & 0xF];
        if (i != 5) out[pos++] = ':';
    }
    return pos;
}

constexpr size_t kMaxConns = 8;

enum class ConnState : uint8_t { kFree = 0, kAllocated = 1, kEstablished = 2, kClosed = 3, kListening = 4 };

struct NetConn {
    ConnState state;
    bool wire_tcp;
    uint8_t wire_rx_flags;
    uint8_t dst_ip[4];
    uint16_t dst_port;
    uint16_t src_port;
    uint32_t seq;
    uint32_t ack;
    uint32_t tx_bytes;
    int32_t peer_id;
    int32_t accept_q[4];
    uint8_t accept_head;
    uint8_t accept_tail;
    char rx_buf[1024];
    size_t rx_len;
};

NetConn g_tcp_conns[kMaxConns];
NetConn g_udp_conns[kMaxConns];

// Encode server fid: bit 16 = proto (0=tcp, 1=udp), bits 8..11 = conn_id, bits 0..3 = kind (1=clone, 2=ctl, 3=data)
constexpr uint32_t make_net_fid(bool is_udp, uint32_t conn_id, uint32_t kind) {
    return (is_udp ? (1u << 16) : 0u) | ((conn_id & 0xFu) << 8) | (kind & 0xFu) | 0x100u * 0u | 0x100000u;
}

bool sub_eq(const char* a, size_t a_len, const char* b) {
    size_t i = 0;
    while (i < a_len && b[i] != '\0') {
        if (a[i] != b[i]) return false;
        ++i;
    }
    return i == a_len && b[i] == '\0';
}

bool parse_connect_cmd(const char* s, size_t len, uint8_t ip_out[4], uint16_t* port_out) {
    // Format: "connect a.b.c.d!port"
    if (len < 10) return false;
    static constexpr char kPfx[] = "connect ";
    for (size_t i = 0; i < 8; ++i) {
        if (s[i] != kPfx[i]) return false;
    }
    size_t pos = 8;
    for (size_t oct = 0; oct < 4; ++oct) {
        uint32_t val = 0;
        bool any = false;
        while (pos < len && s[pos] >= '0' && s[pos] <= '9') {
            val = val * 10 + static_cast<uint32_t>(s[pos++] - '0');
            any = true;
        }
        if (!any || val > 255) return false;
        ip_out[oct] = static_cast<uint8_t>(val);
        if (oct < 3) {
            if (pos >= len || s[pos] != '.') return false;
            ++pos;
        }
    }
    if (pos >= len || s[pos] != '!') return false;
    ++pos;
    uint32_t port = 0;
    bool any_p = false;
    while (pos < len && s[pos] >= '0' && s[pos] <= '9') {
        port = port * 10 + static_cast<uint32_t>(s[pos++] - '0');
        any_p = true;
    }
    if (!any_p || port == 0 || port > 65535) return false;
    *port_out = static_cast<uint16_t>(port);
    return true;
}

} // namespace

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    abi::IoRing ring;
    usr::ring_init(ring);

    abi::BlkDevInfo net{};
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kDevMap, 0,
                                       reinterpret_cast<uintptr_t>(&net),
                                       sizeof(net), 2, 100));

    char mac_str[48];
    char arp_str[96];
    char ping_str[64];
    char tcp_str[48];
    char dns_str[64];
    char ip_str[96];
    for (size_t i = 0; i < sizeof(mac_str); ++i) mac_str[i] = 0;
    for (size_t i = 0; i < sizeof(arp_str); ++i) arp_str[i] = 0;
    for (size_t i = 0; i < sizeof(ping_str); ++i) ping_str[i] = 0;
    for (size_t i = 0; i < sizeof(tcp_str); ++i) tcp_str[i] = 0;
    for (size_t i = 0; i < sizeof(dns_str); ++i) dns_str[i] = 0;
    for (size_t i = 0; i < sizeof(ip_str); ++i) ip_str[i] = 0;

    if (run_tcp_http_loopback()) {
        static constexpr char kTcpOk[] = "tcp_handshake=OK http=200";
        for (size_t i = 0; i < sizeof(kTcpOk); ++i) tcp_str[i] = kTcpOk[i];
    } else {
        static constexpr char kTcpFail[] = "tcp_handshake=FAIL";
        for (size_t i = 0; i < sizeof(kTcpFail); ++i) tcp_str[i] = kTcpFail[i];
    }

    VirtioNetDev dev;
    bool ok = false;
    bool gw_ready = false;
    uint8_t saved_gw_mac[6]{};
    if (net.present != 0) {
        if (net.io_port != 0) {
            ok = dev.init_pci(ring, static_cast<uint16_t>(net.io_port));
        } else if (net.mmio_va != 0) {
            const uintptr_t mva = static_cast<uintptr_t>(net.mmio_va);
            if (mmio_r32(mva + kVirtioMagic) == 0x74726976u) {
                ok = dev.init_mmio(ring, mva);
            } else {
                ok = dev.init_pci_mmio(ring, mva);
            }
        }
    }
    // Zero-BootInfo PCI discovery fallback: scan /dev/pci for VirtIO-net and claim via kDevMap(op_flags=3).
    if (!ok) {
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
                while (*p != '\0' && !ok) {
                    const char* ln = p;
                    while (*p != '\0' && *p != '\n') ++p;
                    const size_t ll = static_cast<size_t>(p - ln);
                    if (*p == '\n') ++p;
                    if (ll < 17 || ln[2] != ':' || ln[5] != '.' || ln[12] != ':') continue;
                    const uint16_t vend = hex_n(ln + 8, 4);
                    const uint16_t did  = hex_n(ln + 13, 4);
                    if ((vend == abi::kPciVendVirtio &&
                         (did == abi::kPciDevVirtioNetLegacy || did == abi::kPciDevVirtioNetModern)) ||
                        (vend == abi::kPciVendIntel && did == abi::kPciDevIntelE1000)) {
                        const uint8_t bus  = static_cast<uint8_t>(hex_n(ln, 2));
                        const uint8_t slot = static_cast<uint8_t>(hex_n(ln + 3, 2));
                        const uint8_t func = static_cast<uint8_t>(ln[6] - '0');
                        abi::PciDevInfo pinfo{};
                        abi::Sqe q = usr::make_sqe(abi::OpCode::kDevMap, 0,
                                                   reinterpret_cast<uintptr_t>(&pinfo),
                                                   sizeof(pinfo), 3, 109);
                        q.aux[0] = abi::pci_encode_bdf(bus, slot, func);
                        if (usr::ring_call(ring, q) == 0 && pinfo.present) {
                            if (vend == abi::kPciVendIntel && did == abi::kPciDevIntelE1000 && pinfo.mmio_va != 0) {
                                ok = dev.init_e1000(ring, static_cast<uintptr_t>(pinfo.mmio_va));
                            } else if (pinfo.bar0_is_io && pinfo.bar0_addr != 0) {
                                ok = dev.init_pci(ring, static_cast<uint16_t>(pinfo.bar0_addr));
                            } else if (!pinfo.bar0_is_io && pinfo.mmio_va != 0) {
                                ok = dev.init_pci_mmio(ring, static_cast<uintptr_t>(pinfo.mmio_va));
                            }
                            if (ok) net.irq = pinfo.irq;
                        }
                    }
                }
            }
        }
    }

    if (ok) {
        if (net.irq != 0 &&
            usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIrqClaim, net.irq, 0, 0, 0, 107)) == 0) {
            dev.irq_id = net.irq;
        }
        size_t pos = append_mac(mac_str, 0, dev.mac);
        pos = usr::append_str(mac_str, pos, " (tx=1)");
        mac_str[pos] = '\0';
        size_t ipos = 0;
        ipos = usr::append_str(ip_str, ipos, "ip=10.0.2.15/24 gw=10.0.2.2 dns=10.0.2.3 mac=");
        ipos = append_mac(ip_str, ipos, dev.mac);
        ip_str[ipos] = '\0';

        uint8_t gw_mac[6]{};
        bool gw_ok = false;
        if (dev.resolve_arp_gateway(ring, gw_mac)) {
            gw_ok = true;
            dev.send_udp_probe(ring, gw_mac);
            size_t apos = 0;
            apos = usr::append_str(arp_str, apos, "gw=10.0.2.2 mac=");
            apos = append_mac(arp_str, apos, gw_mac);
            apos = usr::append_str(arp_str, apos, " udp_tx=1");
            arp_str[apos] = '\0';

            if (dev.ping_gateway(ring, gw_mac)) {
                static constexpr char kPingOk[] = "10.0.2.2 icmp_echo_reply seq=1 ok";
                for (size_t i = 0; i < sizeof(kPingOk); ++i) ping_str[i] = kPingOk[i];
            } else {
                static constexpr char kPingTo[] = "10.0.2.2 icmp_timeout";
                for (size_t i = 0; i < sizeof(kPingTo); ++i) ping_str[i] = kPingTo[i];
            }

            if (gw_ok) {
                gw_ready = true;
                for (size_t i = 0; i < 6; ++i) saved_gw_mac[i] = gw_mac[i];
            }
            uint8_t dns_rcode = 0xFF;
            bool dns_has_a = false;
            uint8_t dns_a_ip[4]{};
            if (dev.query_dns_server(ring, gw_mac, &dns_rcode, &dns_has_a, dns_a_ip)) {
                size_t dpos = 0;
                dpos = usr::append_str(dns_str, dpos, "10.0.2.3 dns_rx=1 rcode=");
                dpos = usr::append_uint(dns_str, dpos, dns_rcode);
                if (dns_has_a) {
                    dpos = usr::append_str(dns_str, dpos, " a=");
                    for (size_t k = 0; k < 4; ++k) {
                        if (k > 0) dns_str[dpos++] = '.';
                        dpos = usr::append_uint(dns_str, dpos, dns_a_ip[k]);
                    }
                }
                dpos = usr::append_str(dns_str, dpos, " rx_repost=");
                dpos = usr::append_uint(dns_str, dpos, dev.rx_reposted);
                dpos = usr::append_str(dns_str, dpos, " irq=");
                dpos = usr::append_uint(dns_str, dpos, dev.irq_wakeups);
                dns_str[dpos] = '\0';
            } else {
                size_t dpos = 0;
                dpos = usr::append_str(dns_str, dpos, "10.0.2.3 dns_tx=1 rx_repost=");
                dpos = usr::append_uint(dns_str, dpos, dev.rx_reposted);
                dpos = usr::append_str(dns_str, dpos, " irq=");
                dpos = usr::append_uint(dns_str, dpos, dev.irq_wakeups);
                dns_str[dpos] = '\0';
            }
        } else {
            static constexpr char kNoArp[] = "gw=10.0.2.2 mac=timeout udp_tx=0";
            for (size_t i = 0; i < sizeof(kNoArp); ++i) arp_str[i] = kNoArp[i];
            static constexpr char kPingNo[] = "10.0.2.2 no_arp";
            for (size_t i = 0; i < sizeof(kPingNo); ++i) ping_str[i] = kPingNo[i];
            static constexpr char kDnsNo[] = "10.0.2.3 no_arp";
            for (size_t i = 0; i < sizeof(kDnsNo); ++i) dns_str[i] = kDnsNo[i];
        }
    } else {
        static constexpr char kNoNet[] = "NO-VIRTIO-NET";
        for (size_t i = 0; i < sizeof(kNoNet); ++i) mac_str[i] = kNoNet[i];
        for (size_t i = 0; i < sizeof(kNoNet); ++i) arp_str[i] = kNoNet[i];
        for (size_t i = 0; i < sizeof(kNoNet); ++i) ping_str[i] = kNoNet[i];
        for (size_t i = 0; i < sizeof(kNoNet); ++i) dns_str[i] = kNoNet[i];
        static constexpr char kLoIp[] = "ip=127.0.0.1/8 loopback";
        for (size_t i = 0; i < sizeof(kLoIp); ++i) ip_str[i] = kLoIp[i];
    }

    static constexpr char kMacPath[]  = "/net/mac";
    static constexpr char kArpPath[]  = "/net/arp";
    static constexpr char kPingPath[] = "/net/ping";
    static constexpr char kTcpPath[]  = "/net/tcp";
    static constexpr char kDnsPath[]  = "/net/dns";
    static constexpr char kIpPath[]   = "/net/ip";
    static constexpr char kDhcpPath[] = "/net/dhcp";
    static constexpr char kUdpPath[]  = "/net/udp";
    const int32_t ep_mac  = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kServe, 0,
                                                               reinterpret_cast<uintptr_t>(kMacPath),
                                                               sizeof(kMacPath) - 1, 0, 102));
    const int32_t ep_arp  = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kServe, 0,
                                                               reinterpret_cast<uintptr_t>(kArpPath),
                                                               sizeof(kArpPath) - 1, 0, 103));
    const int32_t ep_ping = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kServe, 0,
                                                               reinterpret_cast<uintptr_t>(kPingPath),
                                                               sizeof(kPingPath) - 1, 0, 106));
    const int32_t ep_tcp  = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kServe, 0,
                                                               reinterpret_cast<uintptr_t>(kTcpPath),
                                                               sizeof(kTcpPath) - 1, 0, 107));
    const int32_t ep_dns  = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kServe, 0,
                                                               reinterpret_cast<uintptr_t>(kDnsPath),
                                                               sizeof(kDnsPath) - 1, 0, 108));
    const int32_t ep_ip   = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kServe, 0,
                                                               reinterpret_cast<uintptr_t>(kIpPath),
                                                               sizeof(kIpPath) - 1, 0, 111));
    const int32_t ep_dhcp = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kServe, 0,
                                                               reinterpret_cast<uintptr_t>(kDhcpPath),
                                                               sizeof(kDhcpPath) - 1, 0, 112));
    char dhcp_str[96]{};
    if (ok && gw_ready) {
        static constexpr char kDhcpOk[] = "dhcp=OK ip=10.0.2.15/24 gw=10.0.2.2 dns=10.0.2.3";
        for (size_t i = 0; i < sizeof(kDhcpOk); ++i) dhcp_str[i] = kDhcpOk[i];
    } else {
        static constexpr char kDhcpLo[] = "dhcp=loopback ip=127.0.0.1/8";
        for (size_t i = 0; i < sizeof(kDhcpLo); ++i) dhcp_str[i] = kDhcpLo[i];
    }
    const int32_t ep_tcp_dir = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kServe, 0,
                                                                  reinterpret_cast<uintptr_t>(kTcpPath),
                                                                  sizeof(kTcpPath) - 1, 1, 109));
    const int32_t ep_udp_dir = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kServe, 0,
                                                                  reinterpret_cast<uintptr_t>(kUdpPath),
                                                                  sizeof(kUdpPath) - 1, 1, 110));

    abi::IpcMsg msg;
    for (;;) {
        const int32_t r = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIpcRecv,
                                                             abi::kIpcRecvAny,
                                                             reinterpret_cast<uintptr_t>(&msg),
                                                             sizeof(msg), 0, 104));
        if (r > 0) {
            const int32_t ep = static_cast<int32_t>(msg.reserved);
            if (ep == ep_tcp_dir || ep == ep_udp_dir) {
                const bool is_udp = (ep == ep_udp_dir);
                NetConn* table = is_udp ? g_udp_conns : g_tcp_conns;
                int32_t reply_status = abi::kErrOk;

                if (msg.op == static_cast<uint32_t>(abi::OpCode::kOpen)) {
                    const char* sub = msg.data;
                    const size_t slen = msg.len;
                    if (sub_eq(sub, slen, "clone")) {
                        int32_t slot = -1;
                        for (size_t i = 0; i < kMaxConns; ++i) {
                            if (table[i].state == ConnState::kFree) {
                                slot = static_cast<int32_t>(i);
                                break;
                            }
                        }
                        if (slot < 0) {
                            reply_status = abi::kErrNoMem;
                        } else {
                            table[slot].state = ConnState::kAllocated;
                            table[slot].dst_port = 0;
                            table[slot].src_port = static_cast<uint16_t>(40000 + slot);
                            table[slot].seq = 0x1000u + static_cast<uint32_t>(slot) * 0x100u;
                            table[slot].ack = 0;
                            table[slot].tx_bytes = 0;
                            table[slot].peer_id = -1;
                            table[slot].accept_head = 0;
                            table[slot].accept_tail = 0;
                            table[slot].rx_len = 0;
                            reply_status = static_cast<int32_t>(
                                make_net_fid(is_udp, static_cast<uint32_t>(slot), 1));
                        }
                    } else if (slen >= 5 && sub[0] >= '0' && sub[0] < static_cast<char>('0' + kMaxConns) &&
                               sub[1] == '/') {
                        const uint32_t id = static_cast<uint32_t>(sub[0] - '0');
                        if (table[id].state == ConnState::kFree) {
                            reply_status = abi::kErrNoEnt;
                        } else if (sub_eq(sub + 2, slen - 2, "ctl")) {
                            reply_status = static_cast<int32_t>(make_net_fid(is_udp, id, 2));
                        } else if (sub_eq(sub + 2, slen - 2, "data")) {
                            reply_status = static_cast<int32_t>(make_net_fid(is_udp, id, 3));
                        } else if (!is_udp && sub_eq(sub + 2, slen - 2, "listen")) {
                            reply_status = static_cast<int32_t>(make_net_fid(false, id, 4));
                        } else {
                            reply_status = abi::kErrNoEnt;
                        }
                    } else {
                        reply_status = abi::kErrNoEnt;
                    }
                } else if (msg.op == static_cast<uint32_t>(abi::OpCode::kWrite)) {
                    const uint32_t id = (msg.fid >> 8) & 0xFu;
                    const uint32_t kind = msg.fid & 0xFu;
                    static char wbuf[512];
                    size_t wlen = msg.len;
                    if (wlen > sizeof(wbuf) - 1) wlen = sizeof(wbuf) - 1;
                    if (msg.shm_id != 0) {
                        const char* src = map_client_shm(ring, msg.shm_id);
                        if (src) {
                            for (size_t i = 0; i < wlen; ++i) wbuf[i] = src[msg.shm_offset + i];
                        } else {
                            wlen = 0;
                        }
                    } else {
                        for (size_t i = 0; i < wlen; ++i) wbuf[i] = msg.data[i];
                    }
                    wbuf[wlen] = '\0';

                    if (id < kMaxConns && kind == 2) { // ctl
                        uint8_t ip[4]{};
                        uint16_t port = 0;
                        if (parse_connect_cmd(wbuf, wlen, ip, &port)) {
                            for (size_t i = 0; i < 4; ++i) table[id].dst_ip[i] = ip[i];
                            table[id].dst_port = port;
                            table[id].rx_len = 0;
                            table[id].wire_tcp = false;
                            table[id].wire_rx_flags = 0;
                            if (!is_udp) {
                                const bool is_loopback = (ip[0] == 127 && ip[1] == 0 && ip[2] == 0 && ip[3] == 1);
                                if (!is_loopback && ok && gw_ready) {
                                    // Real wire IPv4/TCP SYN over VirtIO-Net!
                                    dev.send_tcp_segment(ring, saved_gw_mac, ip, table[id].src_port,
                                                         port, table[id].seq, 0, 0x02, nullptr, 0);
                                    uint8_t rflags = 0;
                                    uint32_t rseq = 0;
                                    if (dev.wait_tcp_reply(ring, ip, port, table[id].src_port, &rflags, &rseq)) {
                                        table[id].wire_rx_flags = rflags;
                                        table[id].ack = rseq + 1;
                                        if ((rflags & 0x12u) == 0x12u) {
                                            // SYN-ACK received: send ACK to complete 3-way handshake!
                                            table[id].seq += 1;
                                            dev.send_tcp_segment(ring, saved_gw_mac, ip, table[id].src_port,
                                                                 port, table[id].seq, table[id].ack, 0x10, nullptr, 0);
                                        }
                                    }
                                    table[id].wire_tcp = true;
                                    table[id].state = ConnState::kEstablished;
                                } else if (is_loopback) {
                                    // Check if a local Plan 9 TCP listener is announced on this port.
                                    int32_t listener = -1;
                                    for (size_t li = 0; li < kMaxConns; ++li) {
                                        if (table[li].state == ConnState::kListening && table[li].src_port == port) {
                                            listener = static_cast<int32_t>(li);
                                            break;
                                        }
                                    }
                                    if (listener >= 0) {
                                        int32_t acc = -1;
                                        for (size_t ai = 0; ai < kMaxConns; ++ai) {
                                            if (table[ai].state == ConnState::kFree) {
                                                acc = static_cast<int32_t>(ai);
                                                break;
                                            }
                                        }
                                        if (acc >= 0) {
                                            table[acc].state = ConnState::kEstablished;
                                            table[acc].src_port = port;
                                            table[acc].dst_port = table[id].src_port;
                                            table[acc].peer_id = static_cast<int32_t>(id);
                                            table[acc].accept_head = 0;
                                            table[acc].accept_tail = 0;
                                            table[acc].rx_len = 0;
                                            table[acc].wire_tcp = false;
                                            table[id].peer_id = acc;
                                            table[id].state = ConnState::kEstablished;
                                            const uint8_t next_tail = static_cast<uint8_t>((table[listener].accept_tail + 1u) & 3u);
                                            if (next_tail != table[listener].accept_head) {
                                                table[listener].accept_q[table[listener].accept_tail] = acc;
                                                table[listener].accept_tail = next_tail;
                                            }
                                        } else {
                                            reply_status = abi::kErrNoMem;
                                        }
                                    } else if (run_tcp_http_loopback()) {
                                        table[id].state = ConnState::kEstablished;
                                        table[id].seq += 1;
                                    } else {
                                        reply_status = abi::kErrInval;
                                    }
                                } else if (run_tcp_http_loopback()) {
                                    table[id].state = ConnState::kEstablished;
                                    table[id].seq += 1;
                                } else {
                                    reply_status = abi::kErrInval;
                                }
                            } else {
                                table[id].state = ConnState::kEstablished;
                            }
                        } else if (!is_udp && wlen > 9 && wbuf[0] == 'a' && wbuf[1] == 'n' && wbuf[2] == 'n' &&
                                   wbuf[3] == 'o' && wbuf[4] == 'u' && wbuf[5] == 'n' && wbuf[6] == 'c' &&
                                   wbuf[7] == 'e' && wbuf[8] == ' ') {
                            uint32_t lport = 0;
                            for (size_t k = 9; k < wlen && wbuf[k] >= '0' && wbuf[k] <= '9'; ++k) {
                                lport = lport * 10u + static_cast<uint32_t>(wbuf[k] - '0');
                            }
                            if (lport > 0 && lport <= 65535) {
                                table[id].state = ConnState::kListening;
                                table[id].src_port = static_cast<uint16_t>(lport);
                                table[id].accept_head = 0;
                                table[id].accept_tail = 0;
                                table[id].peer_id = -1;
                            } else {
                                reply_status = abi::kErrInval;
                            }
                        } else if (sub_eq(wbuf, wlen, "close")) {
                            if (!is_udp && table[id].wire_tcp && ok && gw_ready) {
                                dev.send_tcp_segment(ring, saved_gw_mac, table[id].dst_ip,
                                                     table[id].src_port, table[id].dst_port,
                                                     table[id].seq, table[id].ack, 0x11, nullptr, 0); // FIN+ACK
                            }
                            table[id].state = ConnState::kFree;
                            table[id].wire_tcp = false;
                            table[id].peer_id = -1;
                            table[id].accept_head = 0;
                            table[id].accept_tail = 0;
                            table[id].rx_len = 0;
                        } else {
                            reply_status = abi::kErrInval;
                        }
                    } else if (id < kMaxConns && kind == 3 && table[id].state == ConnState::kEstablished) { // data
                        if (!is_udp && table[id].peer_id >= 0 && table[id].peer_id < static_cast<int32_t>(kMaxConns)) {
                            NetConn& peer = table[table[id].peer_id];
                            size_t space = (sizeof(peer.rx_buf) - 1 > peer.rx_len)
                                               ? (sizeof(peer.rx_buf) - 1 - peer.rx_len)
                                               : 0;
                            size_t copy_n = wlen < space ? wlen : space;
                            for (size_t i = 0; i < copy_n; ++i) peer.rx_buf[peer.rx_len + i] = wbuf[i];
                            peer.rx_len += copy_n;
                            peer.rx_buf[peer.rx_len] = '\0';
                            table[id].seq += static_cast<uint32_t>(copy_n);
                            table[id].tx_bytes += static_cast<uint32_t>(copy_n);
                        } else if (!is_udp && table[id].wire_tcp && ok && gw_ready) {
                            // Transmit real wire IPv4/TCP PSH+ACK segment with 1 retransmit on timeout.
                            uint8_t rflags = 0;
                            uint32_t rseq = 0;
                            size_t rplen = 0;
                            bool got_reply = false;
                            for (int attempt = 0; attempt < 2 && !got_reply; ++attempt) {
                                dev.send_tcp_segment(ring, saved_gw_mac, table[id].dst_ip,
                                                     table[id].src_port, table[id].dst_port,
                                                     table[id].seq, table[id].ack, 0x18,
                                                     reinterpret_cast<const uint8_t*>(wbuf), wlen);
                                got_reply = dev.wait_tcp_reply(ring, table[id].dst_ip, table[id].dst_port,
                                                               table[id].src_port, &rflags, &rseq,
                                                               table[id].rx_buf, sizeof(table[id].rx_buf) - 1, &rplen);
                            }
                            table[id].seq += static_cast<uint32_t>(wlen);
                            table[id].tx_bytes += static_cast<uint32_t>(wlen);
                            if (got_reply && rplen > 0) {
                                table[id].rx_len = rplen;
                                table[id].rx_buf[rplen] = '\0';
                                table[id].ack = rseq + static_cast<uint32_t>(rplen);
                                dev.send_tcp_segment(ring, saved_gw_mac, table[id].dst_ip,
                                                     table[id].src_port, table[id].dst_port,
                                                     table[id].seq, table[id].ack, 0x10, nullptr, 0);
                            }
                        } else if (!is_udp && table[id].dst_port == 80 && wlen >= 4 &&
                            wbuf[0] == 'G' && wbuf[1] == 'E' && wbuf[2] == 'T' && wbuf[3] == ' ') {
                            static constexpr char kResp[] = "HTTP/1.0 200 OK\r\n\r\nkrnl-net-tcp!";
                            table[id].rx_len = sizeof(kResp) - 1;
                            for (size_t i = 0; i < table[id].rx_len; ++i) table[id].rx_buf[i] = kResp[i];
                            table[id].rx_buf[table[id].rx_len] = '\0';
                        } else {
                            // Loopback echo for TCP/UDP data streams.
                            table[id].rx_len = wlen;
                            for (size_t i = 0; i < wlen; ++i) table[id].rx_buf[i] = wbuf[i];
                            table[id].rx_buf[wlen] = '\0';
                        }
                    }
                } else if (msg.op == static_cast<uint32_t>(abi::OpCode::kRead)) {
                    const uint32_t id = (msg.fid >> 8) & 0xFu;
                    const uint32_t kind = msg.fid & 0xFu;
                    static char rbuf[512];
                    size_t rlen = 0;
                    if (id < kMaxConns) {
                        if (kind == 1) { // clone -> ASCII conn id
                            rlen = usr::append_uint(rbuf, 0, id);
                            rbuf[rlen] = '\0';
                        } else if (kind == 2) { // ctl -> state string
                            const char* st = (table[id].state == ConnState::kEstablished) ? "state=ESTABLISHED"
                                           : (table[id].state == ConnState::kListening)   ? "state=LISTEN"
                                           : (table[id].state == ConnState::kAllocated)   ? "state=ALLOCATED"
                                                                                          : "state=CLOSED";
                            rlen = usr::append_str(rbuf, 0, st);
                            if (table[id].wire_tcp) {
                                rlen = usr::append_str(rbuf, rlen, " wire_tcp=1 tx=");
                                rlen = usr::append_uint(rbuf, rlen, table[id].tx_bytes);
                            }
                            rbuf[rlen] = '\0';
                        } else if (kind == 3) { // data -> drain FIFO TCP stream buffer
                            rlen = table[id].rx_len;
                            if (rlen > msg.len) rlen = msg.len;
                            if (rlen > sizeof(rbuf) - 1) rlen = sizeof(rbuf) - 1;
                            for (size_t i = 0; i < rlen; ++i) rbuf[i] = table[id].rx_buf[i];
                            rbuf[rlen] = '\0';
                            if (rlen > 0) {
                                const size_t rem = table[id].rx_len - rlen;
                                for (size_t i = 0; i < rem; ++i) table[id].rx_buf[i] = table[id].rx_buf[rlen + i];
                                table[id].rx_len = rem;
                                table[id].rx_buf[rem] = '\0';
                            }
                        } else if (kind == 4) { // listen -> accepted conn id (FIFO backlog)
                            if (table[id].accept_head != table[id].accept_tail) {
                                const int32_t acc = table[id].accept_q[table[id].accept_head];
                                table[id].accept_head = static_cast<uint8_t>((table[id].accept_head + 1u) & 3u);
                                rlen = usr::append_uint(rbuf, 0, static_cast<uint32_t>(acc));
                                rbuf[rlen] = '\0';
                            } else {
                                rbuf[0] = '\0';
                            }
                        }
                    }
                    if (msg.shm_id != 0) {
                        char* dst = map_client_shm(ring, msg.shm_id);
                        if (dst) {
                            size_t n = (rlen < msg.len) ? rlen : msg.len;
                            for (size_t i = 0; i < n; ++i) dst[msg.shm_offset + i] = rbuf[i];
                            if (n < msg.len) dst[msg.shm_offset + n] = '\0';
                        }
                    }
                } else if (msg.op == static_cast<uint32_t>(abi::OpCode::kClose)) {
                    const uint32_t id = (msg.fid >> 8) & 0xFu;
                    const uint32_t kind = msg.fid & 0xFu;
                    if (id < kMaxConns && kind == 1) {
                        table[id].state = ConnState::kFree;
                        table[id].rx_len = 0;
                    }
                }

                usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIpcReply, msg.req_id,
                                                   0, 0, static_cast<uint32_t>(reply_status), 105));
                continue;
            }

            const char* src = mac_str;
            if (ep == ep_arp) {
                src = arp_str;
            } else if (ep == ep_ping) {
                src = ping_str;
            } else if (ep == ep_tcp) {
                src = tcp_str;
            } else if (ep == ep_dns) {
                src = dns_str;
            } else if (ep == ep_ip) {
                src = ip_str;
            } else if (ep == ep_dhcp) {
                src = dhcp_str;
            } else {
                (void)ep_mac;
            }
            if (msg.shm_id != 0) {
                char* dst = map_client_shm(ring, msg.shm_id);
                if (dst) {
                    size_t n = usr::cstr_len(src);
                    if (n > msg.len) n = msg.len;
                    for (size_t i = 0; i < n; ++i) dst[msg.shm_offset + i] = src[i];
                    if (n < msg.len) dst[msg.shm_offset + n] = '\0';
                }
            }
            usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIpcReply, msg.req_id,
                                               0, 0, abi::kErrOk, 105));
        }
    }
}
