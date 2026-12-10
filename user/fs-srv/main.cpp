#include "../common/ring_client.hpp"

namespace {

// Minimal USTAR (POSIX tar) header parser in user space.
// Reads 512-byte sectors from /dev/blk0 (blk-srv) via zero-copy SHM IPC.
struct UstarHeader {
    char name[100];
    char mode[8];
    char uid[8];
    char gid[8];
    char size[12];
    char mtime[12];
    char chksum[8];
    char typeflag;
    char linkname[100];
    char magic[6];
    char version[2];
};

uint32_t parse_octal(const char* s, size_t n) {
    uint32_t val = 0;
    for (size_t i = 0; i < n && s[i] != '\0' && s[i] != ' '; ++i) {
        if (s[i] >= '0' && s[i] <= '7') {
            val = (val << 3) | static_cast<uint32_t>(s[i] - '0');
        }
    }
    return val;
}

bool name_matches(const char* tar_name, const char* target) {
    // Allow optional leading "./" in tar archive paths.
    if (tar_name[0] == '.' && tar_name[1] == '/') {
        tar_name += 2;
    }
    while (*tar_name != '\0' && *target != '\0') {
        if (*tar_name++ != *target++) return false;
    }
    return *tar_name == '\0' && *target == '\0';
}

uintptr_t fs_shm_va() {
#if __SIZEOF_POINTER__ == 8
    return 0x0000001000100000ULL;
#else
    return 0x10100000U;
#endif
}

uintptr_t client_shm_base_va() {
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
        const uintptr_t va = client_shm_base_va() + static_cast<uintptr_t>(shm_id) * 4096;
        if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmMap, shm_id, va, 4096, 0, 200)) != 0) {
            return nullptr;
        }
        g_shm_va[shm_id] = va;
    }
    return reinterpret_cast<char*>(g_shm_va[shm_id]);
}

bool read_blk_sector(abi::IoRing& ring, int32_t blk_fd, int32_t ticks_fd,
                     uint32_t shm_id, char* shm_buf, uint32_t sector) {
    // Use byte 511 + sentinel byte 512 to detect completion.
    volatile char* done_flag = reinterpret_cast<volatile char*>(shm_buf + 512);
    *done_flag = 0;

    abi::Sqe rd = usr::make_sqe(abi::OpCode::kRead, static_cast<uint32_t>(blk_fd),
                                0, 512, 0, 300);
    rd.flags = abi::kSqeFlagShm;
    rd.aux[0] = shm_id;
    rd.offset = 0;
    rd.aux[1] = sector; // Sector index passed via file_offset
    if (usr::ring_call(ring, rd) < 0) {
        return false;
    }

    uint64_t ticks = 0;
    while (*done_flag == 0) {
        usr::p9_read(ring, ticks_fd, &ticks, sizeof(ticks));
    }
    return true;
}

} // namespace

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    abi::IoRing ring;
    usr::ring_init(ring);

    const int32_t ticks_fd = usr::p9_open(ring, "/dev/ticks", abi::kOpenRead);
    int32_t blk_fd = abi::kErrNoEnt;
    while (blk_fd < 0) {
        blk_fd = usr::p9_open(ring, "/dev/blk0", abi::kOpenRead);
    }

    const int32_t shm_id = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, 0, 0, 10));
    const uintptr_t shm_va = fs_shm_va();
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmMap, static_cast<uint32_t>(shm_id), shm_va, 4096, 0, 11));
    char* shm_buf = reinterpret_cast<char*>(shm_va);

    // Scan USTAR archive on /dev/blk0 for "etc/motd".
    char motd[128];
    size_t motd_len = 0;
    for (size_t i = 0; i < sizeof(motd); ++i) motd[i] = 0;

    uint32_t sector = 0;
    for (uint32_t entries = 0; entries < 16; ++entries) {
        if (!read_blk_sector(ring, blk_fd, ticks_fd, static_cast<uint32_t>(shm_id), shm_buf, sector)) {
            break;
        }
        const auto* hdr = reinterpret_cast<const UstarHeader*>(shm_buf);
        if (hdr->name[0] == '\0') {
            break;
        }
        const uint32_t fsize = parse_octal(hdr->size, sizeof(hdr->size));
        const uint32_t data_sectors = (fsize + 511) / 512;

        if (name_matches(hdr->name, "etc/motd") && fsize > 0) {
            if (read_blk_sector(ring, blk_fd, ticks_fd, static_cast<uint32_t>(shm_id), shm_buf, sector + 1)) {
                motd_len = fsize < (sizeof(motd) - 1) ? fsize : (sizeof(motd) - 1);
                for (size_t i = 0; i < motd_len; ++i) {
                    if (shm_buf[i] == '\n' || shm_buf[i] == '\r') {
                        motd_len = i;
                        break;
                    }
                    motd[i] = shm_buf[i];
                }
                motd[motd_len] = '\0';
            }
            break;
        }
        sector += 1 + data_sectors;
    }

    if (motd_len == 0) {
        static constexpr char kDefault[] = "KRNL-USTAR-FALLBACK";
        motd_len = sizeof(kDefault) - 1;
        for (size_t i = 0; i < motd_len; ++i) motd[i] = kDefault[i];
        motd[motd_len] = '\0';
    }

    // Serve /etc/motd to clients via Plan 9 IPC.
    static constexpr char kMotdPath[] = "/etc/motd";
    const int32_t ep = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kServe, 0,
                                                          reinterpret_cast<uintptr_t>(kMotdPath),
                                                          sizeof(kMotdPath) - 1, 0, 102));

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
                    size_t n = motd_len < msg.len ? motd_len : msg.len;
                    for (size_t i = 0; i < n; ++i) {
                        dst[msg.shm_offset + i] = motd[i];
                    }
                    if (n < msg.len) dst[msg.shm_offset + n] = '\0';
                }
            }
            usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIpcReply, msg.req_id,
                                               0, 0, abi::kErrOk, 105));
        }
    }
}
