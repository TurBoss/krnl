#include "../common/ring_client.hpp"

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

struct VirtioNetDev {
    bool is_pci = false;
    uintptr_t mmio = 0;
    uint16_t io_port = 0;
    size_t hdr_len = 12;
    uint8_t mac[6]{};

    NetQueue rxq;
    NetQueue txq;
    uintptr_t pkt_va = 0;
    uint64_t pkt_pa = 0;

    void notify_queue(uint16_t qidx) {
        if (is_pci) {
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

    void tx_frame(const uint8_t* frame, size_t frame_len) {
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

        while (*used_idx_ptr == txq.last_used_idx) {
            mb();
        }
        mb();
        txq.last_used_idx = *used_idx_ptr;
    }

    bool resolve_arp_gateway(uint8_t gw_mac_out[6]) {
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

        tx_frame(arp, sizeof(arp));

        // Wait for QEMU SLIRP ARP reply over RX DMA.
        auto* used_idx_ptr = reinterpret_cast<volatile uint16_t*>(rxq.va + rxq.used_off + 2);
        auto* used_ring = reinterpret_cast<volatile VirtqUsedElem*>(rxq.va + rxq.used_off + 4);

        for (uint32_t spins = 0; spins < 5000000u; ++spins) {
            mb();
            while (*used_idx_ptr != rxq.last_used_idx) {
                const uint32_t slot = rxq.last_used_idx % rxq.qsz;
                const uint32_t desc_id = used_ring[slot].id;
                const uint32_t rlen = used_ring[slot].len;
                ++rxq.last_used_idx;

                if (desc_id < 4 && rlen >= hdr_len + 42) {
                    const auto* f = reinterpret_cast<const volatile uint8_t*>(
                        pkt_va + static_cast<uintptr_t>(desc_id) * 1536u + hdr_len);
                    // Check EtherType == ARP (0x0806), OPER == Reply (0x0002), SPA == 10.0.2.2
                    if (f[12] == 0x08 && f[13] == 0x06 &&
                        f[20] == 0x00 && f[21] == 0x02 &&
                        f[28] == 10 && f[29] == 0 && f[30] == 2 && f[31] == 2) {
                        for (size_t i = 0; i < 6; ++i) {
                            gw_mac_out[i] = f[22 + i];
                        }
                        return true;
                    }
                }
            }
        }
        return false;
    }

    void send_udp_probe(const uint8_t gw_mac[6]) {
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

        tx_frame(pkt, kFrameLen);
    }
};

size_t append_mac(char* out, size_t pos, const uint8_t mac[6]) {
    static constexpr char kHex[] = "0123456789abcdef";
    for (size_t i = 0; i < 6; ++i) {
        out[pos++] = kHex[(mac[i] >> 4) & 0xF];
        out[pos++] = kHex[mac[i] & 0xF];
        if (i != 5) out[pos++] = ':';
    }
    return pos;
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
    for (size_t i = 0; i < sizeof(mac_str); ++i) mac_str[i] = 0;
    for (size_t i = 0; i < sizeof(arp_str); ++i) arp_str[i] = 0;

    VirtioNetDev dev;
    bool ok = false;
    if (net.present != 0) {
        if (net.io_port != 0) {
            ok = dev.init_pci(ring, static_cast<uint16_t>(net.io_port));
        } else if (net.mmio_va != 0) {
            ok = dev.init_mmio(ring, static_cast<uintptr_t>(net.mmio_va));
        }
    }

    if (ok) {
        size_t pos = append_mac(mac_str, 0, dev.mac);
        pos = usr::append_str(mac_str, pos, " (tx=1)");
        mac_str[pos] = '\0';

        uint8_t gw_mac[6]{};
        if (dev.resolve_arp_gateway(gw_mac)) {
            dev.send_udp_probe(gw_mac);
            size_t apos = 0;
            apos = usr::append_str(arp_str, apos, "gw=10.0.2.2 mac=");
            apos = append_mac(arp_str, apos, gw_mac);
            apos = usr::append_str(arp_str, apos, " udp_tx=1");
            arp_str[apos] = '\0';
        } else {
            static constexpr char kNoArp[] = "gw=10.0.2.2 mac=timeout udp_tx=0";
            for (size_t i = 0; i < sizeof(kNoArp); ++i) arp_str[i] = kNoArp[i];
        }
    } else {
        static constexpr char kNoNet[] = "NO-VIRTIO-NET";
        for (size_t i = 0; i < sizeof(kNoNet); ++i) mac_str[i] = kNoNet[i];
        for (size_t i = 0; i < sizeof(kNoNet); ++i) arp_str[i] = kNoNet[i];
    }

    static constexpr char kMacPath[] = "/net/mac";
    static constexpr char kArpPath[] = "/net/arp";
    const int32_t ep_mac = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kServe, 0,
                                                              reinterpret_cast<uintptr_t>(kMacPath),
                                                              sizeof(kMacPath) - 1, 0, 102));
    const int32_t ep_arp = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kServe, 0,
                                                              reinterpret_cast<uintptr_t>(kArpPath),
                                                              sizeof(kArpPath) - 1, 0, 103));

    abi::IpcMsg msg;
    for (;;) {
        const int32_t r = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIpcRecv,
                                                             abi::kIpcRecvAny,
                                                             reinterpret_cast<uintptr_t>(&msg),
                                                             sizeof(msg), 0, 104));
        if (r > 0) {
            const char* src = (static_cast<int32_t>(msg.reserved) == ep_arp) ? arp_str : mac_str;
            (void)ep_mac;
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
