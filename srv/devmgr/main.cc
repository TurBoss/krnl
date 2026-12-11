#include "abi/pci.h"
#include "common/ring_client.h"

namespace {

uintptr_t devmgr_shm_va() {
#if __SIZEOF_POINTER__ == 8
    return 0x0000001000160000ULL;
#else
    return 0x10160000U;
#endif
}

struct DriverRule {
    uint16_t    vendor;   // 0 = wildcard (class match)
    uint16_t    device;   // 0 = wildcard
    uint8_t     cls;      // used when vendor == 0
    uint8_t     bind_now; // 1 = bind & enable bus master, 0 = available/unloaded
    const char* driver;
    const char* role;
};

constexpr DriverRule kDriverTable[] = {
    // Exact QEMU / VirtIO / PC / PowerMac PCI IDs
    {abi::kPciVendVirtio,  abi::kPciDevVirtioBlkLegacy, 0, 1, "blk-srv",  "blk"},
    {abi::kPciVendVirtio,  abi::kPciDevVirtioBlkModern, 0, 1, "blk-srv",  "blk"},
    {abi::kPciVendVirtio,  abi::kPciDevVirtioNetLegacy, 0, 1, "net-srv",  "net"},
    {abi::kPciVendVirtio,  abi::kPciDevVirtioNetModern, 0, 1, "net-srv",  "net"},
    {abi::kPciVendIntel,   abi::kPciDevIntelE1000,      0, 1, "net-srv",  "net"},
    {abi::kPciVendIntel,   abi::kPciDevIntelE1000e,     0, 1, "net-srv",  "net"},
    {abi::kPciVendRealtek, abi::kPciDevRealtek8139,     0, 1, "net-srv",  "net"},
    {abi::kPciVendRealtek, abi::kPciDevRealtek8168,     0, 1, "net-srv",  "net"},
    {abi::kPciVendApple,   abi::kPciDevAppleSungem,     0, 1, "net-srv",  "net"},
    {abi::kPciVendIntel,   abi::kPciDevIntelPiix3Ide,   0, 1, "blk-srv",  "blk"},
    {abi::kPciVendIntel,   abi::kPciDevIntelIch9Ahci,   0, 1, "blk-srv",  "blk"},
    {abi::kPciVendQemu,    abi::kPciDevQemuNvme,        0, 1, "blk-srv",  "blk"},
    {abi::kPciVendApple,   abi::kPciDevAppleKeyLargo,   0, 1, "macio",    "bus"},
    {abi::kPciVendBochs,   abi::kPciDevBochsVga,        0, 0, "fb-srv",   "gpu"},
    {abi::kPciVendVirtio,  abi::kPciDevVirtioGpuModern, 0, 0, "fb-srv",   "gpu"},
    {abi::kPciVendQemu,    abi::kPciDevQemuXhci,        0, 0, "usb-srv",  "usb"},
    {abi::kPciVendApple,   abi::kPciDevAppleOhciUsb,    0, 0, "usb-srv",  "usb"},
    {abi::kPciVendApple,   abi::kPciDevAppleOhciUsb2,   0, 0, "usb-srv",  "usb"},
    // Class-based fallbacks
    {0, 0, abi::kPciClassStorage, 1, "blk-srv",  "blk"},
    {0, 0, abi::kPciClassNetwork, 1, "net-srv",  "net"},
    {0, 0, abi::kPciClassDisplay, 0, "fb-srv",   "gpu"},
    {0, 0, abi::kPciClassBridge,  1, "pci-host", "bridge"},
};

bool parse_hex_u16(const char* s, int digits, uint16_t& out) {
    uint16_t v = 0;
    for (int i = 0; i < digits; ++i) {
        const char c = s[i];
        uint16_t d = 0;
        if (c >= '0' && c <= '9') d = static_cast<uint16_t>(c - '0');
        else if (c >= 'a' && c <= 'f') d = static_cast<uint16_t>(10 + c - 'a');
        else if (c >= 'A' && c <= 'F') d = static_cast<uint16_t>(10 + c - 'A');
        else return false;
        v = static_cast<uint16_t>((v << 4) | d);
    }
    out = v;
    return true;
}

const DriverRule* match_driver(uint16_t vendor, uint16_t device, uint8_t cls) {
    for (size_t i = 0; i < sizeof(kDriverTable) / sizeof(kDriverTable[0]); ++i) {
        const DriverRule& r = kDriverTable[i];
        if (r.vendor != 0 && r.vendor == vendor && r.device == device) return &r;
    }
    for (size_t i = 0; i < sizeof(kDriverTable) / sizeof(kDriverTable[0]); ++i) {
        const DriverRule& r = kDriverTable[i];
        if (r.vendor == 0 && r.cls == cls) return &r;
    }
    return nullptr;
}

int32_t find_driver_pid(abi::IoRing& ring, const char* name) {
    const int32_t pfd = usr::p9_open(ring, "/proc/ps", abi::kOpenRead);
    if (pfd < 0) return -1;
    char buf[512]{};
    const int32_t n = usr::p9_read(ring, pfd, buf, sizeof(buf) - 1);
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(pfd), 0, 0, 0, 57));
    if (n <= 0) return -1;
    buf[n] = '\0';
    int32_t found = -1;
    for (int32_t i = 0; i < n; ++i) {
        if (buf[i] != '#') continue;
        ++i;
        int32_t id = 0;
        while (i < n && buf[i] >= '0' && buf[i] <= '9') {
            id = id * 10 + (buf[i++] - '0');
        }
        while (i < n && buf[i] == ' ') ++i;
        size_t j = 0;
        while (name[j] != '\0' && i + static_cast<int32_t>(j) < n &&
               buf[i + static_cast<int32_t>(j)] == name[j]) {
            ++j;
        }
        if (name[j] == '\0' && i + static_cast<int32_t>(j) < n &&
            buf[i + static_cast<int32_t>(j)] == ' ') {
            const char st = (i + static_cast<int32_t>(j) + 1 < n)
                ? buf[i + static_cast<int32_t>(j) + 1] : 'Z';
            if (st != 'Z') found = id;
        }
    }
    return found;
}

void scan_and_bind(abi::IoRing& ring, char* report, size_t report_cap, size_t& report_len) {
    report_len = 0;
    report[0] = '\0';

    const int32_t fd = usr::p9_open(ring, "/dev/pci", abi::kOpenRead);
    if (fd < 0) {
        report_len = usr::append_str(report, 0, "none\n");
        report[report_len] = '\0';
        return;
    }
    char pci_buf[1024]{};
    const int32_t n = usr::p9_read(ring, fd, pci_buf, sizeof(pci_buf) - 1);
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(fd), 0, 0, 0, 58));
    if (n <= 0) {
        report_len = usr::append_str(report, 0, "none\n");
        report[report_len] = '\0';
        return;
    }
    pci_buf[n] = '\0';

    if (pci_buf[0] == 'n' && pci_buf[1] == 'o' && pci_buf[2] == 'n' && pci_buf[3] == 'e') {
        report_len = usr::append_str(report, 0, "none\n");
        report[report_len] = '\0';
        return;
    }

    const int32_t wfd = usr::p9_open(ring, "/dev/pci", abi::kOpenWrite);
    size_t pos = 0;
    const char* p = pci_buf;
    while (*p != '\0') {
        const char* line = p;
        while (*p != '\0' && *p != '\n') ++p;
        const size_t llen = static_cast<size_t>(p - line);
        if (*p == '\n') ++p;

        // Expected prefix: "BB:SS.F VVVV:DDDD cls=CC:SS ..."
        if (llen < 27) continue;
        uint16_t vend = 0, dev = 0, cls16 = 0, sub16 = 0;
        if (!parse_hex_u16(line + 8, 4, vend) || line[12] != ':' ||
            !parse_hex_u16(line + 13, 4, dev)) {
            continue;
        }
        if (line[18] == 'c' && line[19] == 'l' && line[20] == 's' && line[21] == '=') {
            parse_hex_u16(line + 22, 2, cls16);
            parse_hex_u16(line + 25, 2, sub16);
        }
        const uint8_t cls = static_cast<uint8_t>(cls16);
        const uint8_t sub = static_cast<uint8_t>(sub16);
        const DriverRule* rule = match_driver(vend, dev, cls);

        bool bound = false;
        int32_t drv_pid = -1;
        if (rule && rule->bind_now && wfd >= 0) {
            drv_pid = find_driver_pid(ring, rule->driver);
            char bcmd[64];
            size_t bpos = 0;
            bpos = usr::append_str(bcmd, bpos, "bind ");
            for (size_t k = 0; k < 7; ++k) bcmd[bpos++] = line[k];
            bcmd[bpos++] = ' ';
            bpos = usr::append_str(bcmd, bpos, rule->driver);
            if (drv_pid > 0) {
                bcmd[bpos++] = ' ';
                bpos = usr::append_uint(bcmd, bpos, static_cast<uint32_t>(drv_pid));
            }
            bcmd[bpos++] = '\n';
            bcmd[bpos] = '\0';
            if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(wfd),
                                                   reinterpret_cast<uintptr_t>(bcmd),
                                                   static_cast<uint32_t>(bpos), 0, 60)) > 0) {
                bound = true;
            }
        }

        if (pos + 96 < report_cap) {
            for (size_t k = 0; k < 7; ++k) report[pos++] = line[k];
            report[pos++] = ' ';
            pos = usr::append_str(report, pos, abi::pci_device_name(vend, dev, cls, sub));
            pos = usr::append_str(report, pos, " drv=");
            pos = usr::append_str(report, pos, rule ? rule->driver : "none");
            if (drv_pid > 0) {
                pos = usr::append_str(report, pos, " pid=");
                pos = usr::append_uint(report, pos, static_cast<uint32_t>(drv_pid));
            }
            pos = usr::append_str(report, pos, " role=");
            pos = usr::append_str(report, pos, rule ? rule->role : "other");
            pos = usr::append_str(report, pos, " state=");
            pos = usr::append_str(report, pos, bound ? "bound" : (rule ? "avail" : "unmatched"));
            report[pos++] = '\n';
        }
    }
    if (wfd >= 0) {
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(wfd), 0, 0, 0, 61));
    }
    if (pos == 0) pos = usr::append_str(report, 0, "none\n");
    report[pos] = '\0';
    report_len = pos;
}

} // namespace

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    abi::IoRing ring;
    usr::ring_init(ring);

    static char report[1024];
    size_t report_len = 0;
    scan_and_bind(ring, report, sizeof(report), report_len);

    static constexpr char kPath[] = "/dev/drivers";
    const int32_t ep = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kServe, 0,
                                                          reinterpret_cast<uintptr_t>(kPath),
                                                          sizeof(kPath) - 1, 0, 101));
    if (ep < 0) {
        usr::queue_exit(ring, 1);
        abi::sys_ring_enter(&ring, 0);
        for (;;) {}
    }

    abi::IpcMsg msg{};
    for (;;) {
        const int32_t r = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIpcRecv,
                                                             static_cast<uint32_t>(ep),
                                                             reinterpret_cast<uintptr_t>(&msg),
                                                             sizeof(msg), 0, 102));
        if (r <= 0) continue;

        if (msg.op == static_cast<uint32_t>(abi::OpCode::kRead)) {
            if (msg.shm_id != 0) {
                const uintptr_t va = devmgr_shm_va();
                size_t n = 0;
                if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmMap, msg.shm_id, va, 4096, 0, 103)) == 0) {
                    char* dst = reinterpret_cast<char*>(va) + msg.shm_offset;
                    n = report_len < msg.len ? report_len : msg.len;
                    for (size_t i = 0; i < n; ++i) dst[i] = report[i];
                    if (n < msg.len) dst[n] = '\0';
                    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmUnmap, msg.shm_id, va, 4096, 0, 104));
                }
                usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIpcReply, msg.req_id, 0, 0,
                                                   static_cast<uint32_t>(n), 105));
            } else {
                const size_t n = report_len < msg.len ? report_len : msg.len;
                usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIpcReply, msg.req_id,
                                                   reinterpret_cast<uintptr_t>(report),
                                                   static_cast<uint32_t>(n),
                                                   static_cast<uint32_t>(n), 105));
            }
        } else if (msg.op == static_cast<uint32_t>(abi::OpCode::kWrite)) {
            char cmd[96]{};
            size_t clen = 0;
            if (msg.shm_id != 0 && msg.len > 0) {
                const uintptr_t va = devmgr_shm_va();
                if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmMap, msg.shm_id, va, 4096, 0, 103)) == 0) {
                    const char* src = reinterpret_cast<const char*>(va) + msg.shm_offset;
                    clen = (msg.len < sizeof(cmd) - 1) ? msg.len : (sizeof(cmd) - 1);
                    for (size_t i = 0; i < clen; ++i) cmd[i] = src[i];
                    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmUnmap, msg.shm_id, va, 4096, 0, 104));
                }
            } else if (msg.len > 0) {
                clen = (msg.len < sizeof(cmd) - 1) ? msg.len : (sizeof(cmd) - 1);
                for (size_t i = 0; i < clen; ++i) cmd[i] = msg.data[i];
            }
            cmd[clen] = '\0';

            int32_t reply_rc = static_cast<int32_t>(msg.len);
            if (clen >= 15 && cmd[0] == 's' && cmd[1] == 'p' && cmd[2] == 'a' &&
                cmd[3] == 'w' && cmd[4] == 'n' && cmd[5] == ' ' &&
                cmd[8] == ':' && cmd[11] == '.' && cmd[13] == ' ') {
                // Dynamic driver spawn: "spawn BB:SS.F <mod> [mode]"
                char bdf_str[8];
                for (size_t k = 0; k < 7; ++k) bdf_str[k] = cmd[6 + k];
                bdf_str[7] = '\0';
                const char* mp = cmd + 14;
                char mod[24]{};
                size_t ml = 0;
                while (mp[ml] != '\0' && mp[ml] != ' ' && mp[ml] != '\n' && ml + 1 < sizeof(mod)) {
                    mod[ml] = mp[ml];
                    ++ml;
                }
                mod[ml] = '\0';
                uint32_t smode = 0;
                const char* modep = mp + ml;
                while (*modep == ' ') ++modep;
                const bool as_srv = (modep[0] == 's' && modep[1] == 'r' && modep[2] == 'v' &&
                                     (modep[3] == '\0' || modep[3] == ' ' || modep[3] == '\n'));
                if (!as_srv) {
                    while (*modep >= '0' && *modep <= '9') {
                        smode = smode * 10u + static_cast<uint32_t>(*modep - '0');
                        ++modep;
                    }
                }
                char args[16];
                args[0] = 'p'; args[1] = 'c'; args[2] = 'i'; args[3] = '=';
                for (size_t k = 0; k < 7; ++k) args[4 + k] = bdf_str[k];
                args[11] = '\0';

                abi::Sqe sp = as_srv
                    ? usr::make_sqe(abi::OpCode::kSpawn, abi::kCapServer,
                                    reinterpret_cast<uintptr_t>(mod),
                                    static_cast<uint32_t>(ml),
                                    abi::kSpawnServer, 108)
                    : usr::make_sqe(abi::OpCode::kSpawn, 0,
                                    reinterpret_cast<uintptr_t>(mod),
                                    static_cast<uint32_t>(ml),
                                    (smode & 0xFFu) | abi::kSpawnNoCaps, 108);
                sp.aux[0] = reinterpret_cast<uintptr_t>(args);
                sp.aux[1] = 11;
                const int32_t child_pid = usr::ring_call(ring, sp);
                if (child_pid > 0) {
                    const int32_t wfd = usr::p9_open(ring, "/dev/pci", abi::kOpenWrite);
                    if (wfd >= 0) {
                        char bcmd[64];
                        size_t bp = 0;
                        bp = usr::append_str(bcmd, bp, "bind ");
                        bp = usr::append_str(bcmd, bp, bdf_str);
                        bcmd[bp++] = ' ';
                        bp = usr::append_str(bcmd, bp, mod);
                        bcmd[bp++] = ' ';
                        bp = usr::append_uint(bcmd, bp, static_cast<uint32_t>(child_pid));
                        bcmd[bp++] = '\n';
                        bcmd[bp] = '\0';
                        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(wfd),
                                                           reinterpret_cast<uintptr_t>(bcmd),
                                                           static_cast<uint32_t>(bp), 0, 109));
                        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(wfd), 0, 0, 0, 110));
                    }
                    // Record spawned PID in report so synchronous readers get it in FIFO order.
                    size_t rp = 0;
                    rp = usr::append_str(report, rp, "spawn_pid=");
                    rp = usr::append_uint(report, rp, static_cast<uint32_t>(child_pid));
                    report[rp++] = '\n';
                    report[rp] = '\0';
                    report_len = rp;
                }
                reply_rc = child_pid;
            } else {
                scan_and_bind(ring, report, sizeof(report), report_len);
            }
            usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIpcReply, msg.req_id, 0, 0,
                                               static_cast<uint32_t>(reply_rc), 106));
        } else {
            usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIpcReply, msg.req_id, 0, 0,
                                               abi::kErrOk, 107));
        }
    }
}
