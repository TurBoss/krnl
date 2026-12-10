#include "../common/ring_client.hpp"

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

struct VirtqDesc {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
};

inline uint32_t mmio_r32(uintptr_t addr) { return *reinterpret_cast<volatile uint32_t*>(addr); }
inline void mmio_w32(uintptr_t addr, uint32_t val) { *reinterpret_cast<volatile uint32_t*>(addr) = val; }
inline uint8_t mmio_r8(uintptr_t addr) { return *reinterpret_cast<volatile uint8_t*>(addr); }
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

bool init_virtio_net_mmio_and_tx(uintptr_t mmio, uintptr_t dma_va, uint64_t dma_pa, uint8_t mac_out[6]) {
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
    mmio_w32(mmio + kVirtioStatus, 1u | 2u | 8u);
    if ((mmio_r32(mmio + kVirtioStatus) & 8u) == 0) return false;

    for (size_t i = 0; i < 6; ++i) {
        mac_out[i] = mmio_r8(mmio + kVirtioConfig + i);
    }

    // Configure TX Virtqueue (queue 1).
    mmio_w32(mmio + kVirtioQueueSel, 1);
    if (mmio_r32(mmio + kVirtioQueueNumMax) < 8) return false;
    mmio_w32(mmio + kVirtioQueueNum, 8);

    const uint64_t desc_pa  = dma_pa + 0x000;
    const uint64_t avail_pa = dma_pa + 0x100;
    const uint64_t used_pa  = dma_pa + 0x200;
    const uint64_t pkt_pa   = dma_pa + 0x400;

    mmio_w32(mmio + kVirtioQueueDescLow,  static_cast<uint32_t>(desc_pa));
    mmio_w32(mmio + kVirtioQueueDescHigh, static_cast<uint32_t>(desc_pa >> 32));
    mmio_w32(mmio + kVirtioQueueDrvLow,   static_cast<uint32_t>(avail_pa));
    mmio_w32(mmio + kVirtioQueueDrvHigh,  static_cast<uint32_t>(avail_pa >> 32));
    mmio_w32(mmio + kVirtioQueueDevLow,   static_cast<uint32_t>(used_pa));
    mmio_w32(mmio + kVirtioQueueDevHigh,  static_cast<uint32_t>(used_pa >> 32));
    mmio_w32(mmio + kVirtioQueueReady, 1);
    mmio_w32(mmio + kVirtioStatus, 1u | 2u | 8u | 4u); // DRIVER_OK

    auto* pkt = reinterpret_cast<volatile uint8_t*>(dma_va + 0x400);
    for (size_t i = 0; i < 12 + 60; ++i) pkt[i] = 0;
    for (size_t i = 0; i < 6; ++i) pkt[12 + i] = 0xFF;
    for (size_t i = 0; i < 6; ++i) pkt[12 + 6 + i] = mac_out[i];
    pkt[12 + 12] = 0x08;
    pkt[12 + 13] = 0x06;

    auto* desc = reinterpret_cast<volatile VirtqDesc*>(dma_va + 0x000);
    auto* avail_idx_ptr = reinterpret_cast<volatile uint16_t*>(dma_va + 0x100 + 2);
    auto* avail_ring = reinterpret_cast<volatile uint16_t*>(dma_va + 0x100 + 4);
    auto* used_idx_ptr = reinterpret_cast<volatile uint16_t*>(dma_va + 0x200 + 2);

    desc[0].addr  = pkt_pa;
    desc[0].len   = 12 + 60;
    desc[0].flags = 0;
    desc[0].next  = 0;

    avail_ring[0] = 0;
    mb();
    *avail_idx_ptr = 1;
    mb();
    mmio_w32(mmio + kVirtioQueueNotify, 1);

    while (*used_idx_ptr == 0) {
        mb();
    }
    return true;
}

bool init_virtio_net_pci_and_tx(abi::IoRing& ring, uint16_t io_port, uintptr_t dma_va, uint8_t mac_out[6]) {
#if defined(__i386__) || defined(__x86_64__)
    io_w8(static_cast<uint16_t>(io_port + 0x12), 0); // Reset
    mb();
    io_w8(static_cast<uint16_t>(io_port + 0x12), 1u | 2u); // ACK | DRIVER
    const uint32_t dev_feats = io_r32(static_cast<uint16_t>(io_port + 0x00));
    io_w32(static_cast<uint16_t>(io_port + 0x04), dev_feats & (1u << 5)); // VIRTIO_NET_F_MAC

    for (size_t i = 0; i < 6; ++i) {
        mac_out[i] = io_r8(static_cast<uint16_t>(io_port + 0x14 + i));
    }

    // Configure TX Virtqueue (queue 1).
    io_w16(static_cast<uint16_t>(io_port + 0x0E), 1);
    const uint16_t qsz = io_r16(static_cast<uint16_t>(io_port + 0x0C));
    if (qsz < 4) return false;

    const uint32_t avail_off = 16u * qsz;
    const uint32_t used_off = (avail_off + 6u + 2u * qsz + 4095u) & ~4095u;
    const uint32_t buf_off = (used_off + 6u + 8u * qsz + 4095u) & ~4095u;
    const uint32_t total_dma = buf_off + 4096u;

    uint64_t dma_pa = 0;
    abi::Sqe dma_sqe = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, dma_va, total_dma, 0, 101);
    dma_sqe.aux[0] = reinterpret_cast<uintptr_t>(&dma_pa);
    if (usr::ring_call(ring, dma_sqe) != 0 || dma_pa == 0) {
        return false;
    }

    io_w32(static_cast<uint16_t>(io_port + 0x08), static_cast<uint32_t>(dma_pa >> 12));
    io_w8(static_cast<uint16_t>(io_port + 0x12), 1u | 2u | 4u); // DRIVER_OK

    // Legacy VirtIO-net uses a 10-byte header when MRG_RXBUF is not negotiated.
    constexpr size_t kHdrLen = 10;
    auto* pkt = reinterpret_cast<volatile uint8_t*>(dma_va + buf_off);
    for (size_t i = 0; i < kHdrLen + 60; ++i) pkt[i] = 0;
    for (size_t i = 0; i < 6; ++i) pkt[kHdrLen + i] = 0xFF;
    for (size_t i = 0; i < 6; ++i) pkt[kHdrLen + 6 + i] = mac_out[i];
    pkt[kHdrLen + 12] = 0x08;
    pkt[kHdrLen + 13] = 0x06;

    auto* desc = reinterpret_cast<volatile VirtqDesc*>(dma_va + 0x000);
    auto* avail_idx_ptr = reinterpret_cast<volatile uint16_t*>(dma_va + avail_off + 2);
    auto* avail_ring = reinterpret_cast<volatile uint16_t*>(dma_va + avail_off + 4);
    auto* used_idx_ptr = reinterpret_cast<volatile uint16_t*>(dma_va + used_off + 2);

    desc[0].addr  = dma_pa + buf_off;
    desc[0].len   = kHdrLen + 60;
    desc[0].flags = 0;
    desc[0].next  = 0;

    avail_ring[0] = 0;
    mb();
    *avail_idx_ptr = 1;
    mb();
    io_w16(static_cast<uint16_t>(io_port + 0x10), 1);

    while (*used_idx_ptr == 0) {
        mb();
    }
    return true;
#else
    (void)ring;
    (void)io_port;
    (void)dma_va;
    (void)mac_out;
    return false;
#endif
}

void format_mac(char* out, const uint8_t mac[6]) {
    static constexpr char kHex[] = "0123456789abcdef";
    size_t pos = 0;
    for (size_t i = 0; i < 6; ++i) {
        out[pos++] = kHex[(mac[i] >> 4) & 0xF];
        out[pos++] = kHex[mac[i] & 0xF];
        if (i != 5) out[pos++] = ':';
    }
    pos = usr::append_str(out, pos, " (tx=1)");
    out[pos] = '\0';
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
    for (size_t i = 0; i < sizeof(mac_str); ++i) mac_str[i] = 0;
    bool ok = false;

    if (net.present != 0) {
        uint8_t mac[6] = {};
        if (net.io_port != 0) {
            if (init_virtio_net_pci_and_tx(ring, static_cast<uint16_t>(net.io_port), dma_va_base(), mac)) {
                format_mac(mac_str, mac);
                ok = true;
            }
        } else if (net.mmio_va != 0) {
            uint64_t dma_pa = 0;
            abi::Sqe dma_sqe = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, dma_va_base(), 4096, 0, 101);
            dma_sqe.aux[0] = reinterpret_cast<uintptr_t>(&dma_pa);
            if (usr::ring_call(ring, dma_sqe) == 0 && dma_pa != 0) {
                if (init_virtio_net_mmio_and_tx(static_cast<uintptr_t>(net.mmio_va), dma_va_base(), dma_pa, mac)) {
                    format_mac(mac_str, mac);
                    ok = true;
                }
            }
        }
    }

    if (!ok) {
        static constexpr char kNoNet[] = "NO-VIRTIO-NET";
        for (size_t i = 0; i < sizeof(kNoNet); ++i) mac_str[i] = kNoNet[i];
    }

    static constexpr char kNetPath[] = "/net/mac";
    const int32_t ep = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kServe, 0,
                                                          reinterpret_cast<uintptr_t>(kNetPath),
                                                          sizeof(kNetPath) - 1, 0, 102));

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
                    size_t n = usr::cstr_len(mac_str);
                    if (n > msg.len) n = msg.len;
                    for (size_t i = 0; i < n; ++i) dst[msg.shm_offset + i] = mac_str[i];
                    if (n < msg.len) dst[msg.shm_offset + n] = '\0';
                }
            }
            usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIpcReply, msg.req_id,
                                               0, 0, abi::kErrOk, 105));
        }
    }
}
