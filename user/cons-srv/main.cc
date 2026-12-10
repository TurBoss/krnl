#include "../common/ring_client.h"

namespace {

// Direct user-space hardware UART driver (no kernel console syscalls!).
void hw_putc_raw(const abi::ConsoleDevInfo& dev, char c) {
    if (dev.kind == abi::kConsole16550Mmio) {
        const auto base = static_cast<uintptr_t>(dev.mmio_va);
        while ((*reinterpret_cast<volatile uint8_t*>(base + 5) & (1u << 5)) == 0) {}
        *reinterpret_cast<volatile uint8_t*>(base + 0) = static_cast<uint8_t>(c);
    } else if (dev.kind == abi::kConsolePl011Mmio) {
        const auto base = static_cast<uintptr_t>(dev.mmio_va);
        while ((*reinterpret_cast<volatile uint32_t*>(base + 0x18) & (1u << 5)) != 0) {}
        *reinterpret_cast<volatile uint32_t*>(base + 0x00) = static_cast<uint32_t>(static_cast<uint8_t>(c));
    } else if (dev.kind == abi::kConsoleEsccMmio) {
        const auto base = static_cast<uintptr_t>(dev.mmio_va);
        while ((*reinterpret_cast<volatile uint8_t*>(base + 0x20) & 0x04u) == 0) {}
        *reinterpret_cast<volatile uint8_t*>(base + 0x30) = static_cast<uint8_t>(c);
    } else if (dev.kind == abi::kConsole16550Stride256) {
        const auto base = static_cast<uintptr_t>(dev.mmio_va);
        while ((*reinterpret_cast<volatile uint8_t*>(base + 0x500) & (1u << 5)) == 0) {}
        *reinterpret_cast<volatile uint8_t*>(base + 0x000) = static_cast<uint8_t>(c);
    }
#if defined(__i386__) || defined(__x86_64__)
    else if (dev.kind == abi::kConsoleCom1Io) {
        const uint16_t port = static_cast<uint16_t>(dev.io_port);
        uint8_t lsr = 0;
        do {
            asm volatile("inb %1, %0" : "=a"(lsr) : "Nd"(static_cast<uint16_t>(port + 5)));
        } while ((lsr & 0x20) == 0);
        asm volatile("outb %0, %1" : : "a"(static_cast<uint8_t>(c)), "Nd"(port));
    }
#endif
}

void hw_write(const abi::ConsoleDevInfo& dev, const char* s, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        if (s[i] == '\n') hw_putc_raw(dev, '\r');
        hw_putc_raw(dev, s[i]);
    }
}

bool hw_getc_nonblock(const abi::ConsoleDevInfo& dev, char* out) {
    if (dev.kind == abi::kConsole16550Mmio) {
        const auto base = static_cast<uintptr_t>(dev.mmio_va);
        if ((*reinterpret_cast<volatile uint8_t*>(base + 5) & 0x01u) != 0) {
            *out = static_cast<char>(*reinterpret_cast<volatile uint8_t*>(base + 0));
            return true;
        }
    } else if (dev.kind == abi::kConsolePl011Mmio) {
        const auto base = static_cast<uintptr_t>(dev.mmio_va);
        if ((*reinterpret_cast<volatile uint32_t*>(base + 0x18) & (1u << 4)) == 0) {
            *out = static_cast<char>(*reinterpret_cast<volatile uint32_t*>(base + 0x00) & 0xFFu);
            return true;
        }
    } else if (dev.kind == abi::kConsoleEsccMmio) {
        const auto base = static_cast<uintptr_t>(dev.mmio_va);
        if ((*reinterpret_cast<volatile uint8_t*>(base + 0x20) & 0x01u) != 0) {
            *out = static_cast<char>(*reinterpret_cast<volatile uint8_t*>(base + 0x30));
            return true;
        }
    } else if (dev.kind == abi::kConsole16550Stride256) {
        const auto base = static_cast<uintptr_t>(dev.mmio_va);
        if ((*reinterpret_cast<volatile uint8_t*>(base + 0x500) & 0x01u) != 0) {
            *out = static_cast<char>(*reinterpret_cast<volatile uint8_t*>(base + 0x000));
            return true;
        }
    }
#if defined(__i386__) || defined(__x86_64__)
    else if (dev.kind == abi::kConsoleCom1Io) {
        const uint16_t port = static_cast<uint16_t>(dev.io_port);
        uint8_t lsr = 0;
        asm volatile("inb %1, %0" : "=a"(lsr) : "Nd"(static_cast<uint16_t>(port + 5)));
        if ((lsr & 0x01u) != 0) {
            uint8_t ch = 0;
            asm volatile("inb %1, %0" : "=a"(ch) : "Nd"(port));
            *out = static_cast<char>(ch);
            return true;
        }
    }
#endif
    return false;
}

// Per-shm_id zero-copy mapping cache inside cons-srv's private address space.
constexpr size_t kMaxMappedShm = 16;
uintptr_t g_shm_va[kMaxMappedShm];

uintptr_t shm_base_va() {
#if __SIZEOF_POINTER__ == 8
    return 0x0000001000120000ULL;
#else
    return 0x10120000U;
#endif
}

char* map_client_shm(abi::IoRing& ring, uint32_t shm_id) {
    if (shm_id == 0 || shm_id >= kMaxMappedShm) return nullptr;
    if (g_shm_va[shm_id] == 0) {
        const uintptr_t va = shm_base_va() + static_cast<uintptr_t>(shm_id) * 4096;
        if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmMap, shm_id, va, 4096, 0, 200)) != 0) {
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

    // Claim direct hardware UART capability + console IRQ delegation.
    abi::ConsoleDevInfo dev{};
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kDevMap, 0,
                                       reinterpret_cast<uintptr_t>(&dev),
                                       sizeof(dev), 0, 100));
    const int32_t irq_ok = (dev.irq != 0)
        ? usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIrqClaim, dev.irq, 0, 0, 0, 106))
        : -1;

    static constexpr char kPath[] = "/dev/cons";
    const int32_t ep = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kServe, 0,
                                                          reinterpret_cast<uintptr_t>(kPath),
                                                          sizeof(kPath) - 1, 0, 101));

    if (irq_ok == 0) {
        static constexpr char kReady[] = "[cons-srv] driving UART directly from U-mode (zero-copy SHM + IRQ delegated)\n";
        hw_write(dev, kReady, sizeof(kReady) - 1);
    } else {
        static constexpr char kReady[] = "[cons-srv] driving UART directly from U-mode (zero-copy SHM ready)\n";
        hw_write(dev, kReady, sizeof(kReady) - 1);
    }

    abi::IpcMsg msg;
    for (;;) {
        const int32_t r = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIpcRecv,
                                                             static_cast<uint32_t>(ep),
                                                             reinterpret_cast<uintptr_t>(&msg),
                                                             sizeof(msg), 0, 102));
        if (r > 0) {
            uint32_t reply_status = abi::kErrOk;
            if (msg.op == static_cast<uint32_t>(abi::OpCode::kRead)) {
                size_t got = 0;
                if (msg.shm_id != 0) {
                    char* base = map_client_shm(ring, msg.shm_id);
                    if (base) {
                        char ch = 0;
                        while (got < msg.len && hw_getc_nonblock(dev, &ch)) {
                            base[msg.shm_offset + got] = ch;
                            ++got;
                        }
                        if (got < msg.len) {
                            base[msg.shm_offset + got] = '\0';
                        }
                    }
                }
                reply_status = static_cast<uint32_t>(got);
            } else {
                if (msg.shm_id != 0) {
                    const char* base = map_client_shm(ring, msg.shm_id);
                    if (base) {
                        hw_write(dev, base + msg.shm_offset, msg.len);
                    }
                } else {
                    hw_write(dev, msg.data, msg.len);
                }
            }
            usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIpcReply, msg.req_id,
                                               0, 0, reply_status, 104));
        }
    }
}
