#include "../common/ring_client.h"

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
    if (tar_name[0] == '.' && tar_name[1] == '/') {
        tar_name += 2;
    }
    while (*tar_name != '\0' && *target != '\0') {
        if (*tar_name++ != *target++) return false;
    }
    return *tar_name == '\0' && *target == '\0';
}

void copy_line(char* dst, size_t dst_cap, size_t* out_len, const char* src, uint32_t fsize) {
    size_t n = fsize < (dst_cap - 1) ? fsize : (dst_cap - 1);
    for (size_t i = 0; i < n; ++i) {
        if (src[i] == '\n' || src[i] == '\r') {
            n = i;
            break;
        }
        dst[i] = src[i];
    }
    dst[n] = '\0';
    *out_len = n;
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

bool read_blk_sector(abi::IoRing& ring, int32_t blk_fd, uint32_t shm_id, uint32_t sector) {
    abi::Sqe rd = usr::make_sqe(abi::OpCode::kRead, static_cast<uint32_t>(blk_fd),
                                0, 512, 0, 300);
    rd.flags = abi::kSqeFlagShm;
    rd.aux[0] = shm_id;
    rd.offset = 0;
    rd.aux[1] = sector;
    return usr::ring_call(ring, rd) >= 0;
}

bool write_blk_sector(abi::IoRing& ring, int32_t blk_fd, uint32_t shm_id, uint32_t sector) {
    abi::Sqe wr = usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(blk_fd),
                                0, 512, 0, 301);
    wr.flags = abi::kSqeFlagShm;
    wr.aux[0] = shm_id;
    wr.offset = 0;
    wr.aux[1] = sector;
    return usr::ring_call(ring, wr) >= 0;
}

} // namespace

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    abi::IoRing ring;
    usr::ring_init(ring);

    int32_t blk_fd = abi::kErrNoEnt;
    while (blk_fd < 0) {
        blk_fd = usr::p9_open(ring, "/dev/blk0", abi::kOpenRead | abi::kOpenWrite);
    }

    const int32_t shm_id = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, 0, 0, 10));
    const uintptr_t shm_va = fs_shm_va();
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmMap, static_cast<uint32_t>(shm_id), shm_va, 4096, 0, 11));
    char* shm_buf = reinterpret_cast<char*>(shm_va);

    char motd[128];
    size_t motd_len = 0;
    char version[128];
    size_t version_len = 0;
    char ls_buf[192];
    size_t ls_len = 0;
    for (size_t i = 0; i < sizeof(motd); ++i) motd[i] = 0;
    for (size_t i = 0; i < sizeof(version); ++i) version[i] = 0;
    for (size_t i = 0; i < sizeof(ls_buf); ++i) ls_buf[i] = 0;

    // Scan multi-sector USTAR archive on /dev/blk0.
    uint32_t sector = 0;
    for (uint32_t entries = 0; entries < 16; ++entries) {
        if (!read_blk_sector(ring, blk_fd, static_cast<uint32_t>(shm_id), sector)) {
            break;
        }
        const auto* hdr = reinterpret_cast<const UstarHeader*>(shm_buf);
        if (hdr->name[0] == '\0') {
            break;
        }
        char entry_name[64];
        size_t en = 0;
        const char* raw_name = hdr->name;
        if (raw_name[0] == '.' && raw_name[1] == '/') raw_name += 2;
        while (en < sizeof(entry_name) - 1 && raw_name[en] != '\0') {
            entry_name[en] = raw_name[en];
            ++en;
        }
        entry_name[en] = '\0';

        const uint32_t fsize = parse_octal(hdr->size, sizeof(hdr->size));
        const uint32_t data_sectors = (fsize + 511) / 512;

        // Append filename to /fs/ls listing.
        if (en > 0 && ls_len + en + 2 < sizeof(ls_buf)) {
            if (ls_len > 0) ls_buf[ls_len++] = ' ';
            for (size_t i = 0; i < en; ++i) ls_buf[ls_len++] = entry_name[i];
            ls_buf[ls_len] = '\0';
        }

        if (name_matches(entry_name, "etc/motd") && fsize > 0) {
            if (read_blk_sector(ring, blk_fd, static_cast<uint32_t>(shm_id), sector + 1)) {
                copy_line(motd, sizeof(motd), &motd_len, shm_buf, fsize);
            }
        } else if (name_matches(entry_name, "etc/version") && fsize > 0) {
            if (read_blk_sector(ring, blk_fd, static_cast<uint32_t>(shm_id), sector + 1)) {
                copy_line(version, sizeof(version), &version_len, shm_buf, fsize);
            }
        }
        sector += 1 + data_sectors;
    }

    if (motd_len == 0) {
        static constexpr char kDefault[] = "KRNL-USTAR-FALLBACK";
        motd_len = sizeof(kDefault) - 1;
        for (size_t i = 0; i < motd_len; ++i) motd[i] = kDefault[i];
        motd[motd_len] = '\0';
    }
    if (version_len == 0) {
        static constexpr char kDefVer[] = "krnl-fallback";
        version_len = sizeof(kDefVer) - 1;
        for (size_t i = 0; i < version_len; ++i) version[i] = kDefVer[i];
        version[version_len] = '\0';
    }
    if (ls_len == 0) {
        static constexpr char kDefLs[] = "etc/motd etc/version (fallback)";
        ls_len = sizeof(kDefLs) - 1;
        for (size_t i = 0; i < ls_len; ++i) ls_buf[i] = kDefLs[i];
        ls_buf[ls_len] = '\0';
    }

    static constexpr char kMotdPath[]    = "/etc/motd";
    static constexpr char kVerPath[]     = "/etc/version";
    static constexpr char kLsPath[]      = "/fs/ls";
    static constexpr char kPersistPath[] = "/fs/persist";
    const int32_t ep_motd    = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kServe, 0,
                                                                  reinterpret_cast<uintptr_t>(kMotdPath),
                                                                  sizeof(kMotdPath) - 1, 0, 102));
    const int32_t ep_ver     = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kServe, 0,
                                                                  reinterpret_cast<uintptr_t>(kVerPath),
                                                                  sizeof(kVerPath) - 1, 0, 103));
    const int32_t ep_ls      = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kServe, 0,
                                                                  reinterpret_cast<uintptr_t>(kLsPath),
                                                                  sizeof(kLsPath) - 1, 0, 104));
    const int32_t ep_persist = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kServe, 0,
                                                                  reinterpret_cast<uintptr_t>(kPersistPath),
                                                                  sizeof(kPersistPath) - 1, 0, 107));

    constexpr uint32_t kPersistSector = 64; // Offset 32 KiB on disk.img
    char persist_cache[128];
    size_t persist_len = 0;
    for (size_t i = 0; i < sizeof(persist_cache); ++i) persist_cache[i] = 0;

    abi::IpcMsg msg;
    for (;;) {
        const int32_t r = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIpcRecv,
                                                             abi::kIpcRecvAny,
                                                             reinterpret_cast<uintptr_t>(&msg),
                                                             sizeof(msg), 0, 105));
        if (r > 0) {
            if (static_cast<int32_t>(msg.reserved) == ep_persist) {
                if (msg.op == static_cast<uint32_t>(abi::OpCode::kWrite)) {
                    const char* wsrc = msg.data;
                    size_t wlen = msg.len;
                    if (msg.shm_id != 0) {
                        const char* cbuf = map_client_shm(ring, msg.shm_id);
                        if (cbuf) wsrc = cbuf + msg.shm_offset;
                    }
                    if (wlen >= sizeof(persist_cache)) wlen = sizeof(persist_cache) - 1;
                    for (size_t i = 0; i < wlen; ++i) persist_cache[i] = wsrc[i];
                    persist_cache[wlen] = '\0';
                    persist_len = wlen;

                    // Format 512-byte KPFS sector record and write via blk-srv DMA.
                    for (size_t i = 0; i < 512; ++i) shm_buf[i] = 0;
                    shm_buf[0] = 'K'; shm_buf[1] = 'P'; shm_buf[2] = 'F'; shm_buf[3] = 'S';
                    shm_buf[4] = static_cast<char>(wlen & 0xFFu);
                    for (size_t i = 0; i < wlen; ++i) shm_buf[8 + i] = wsrc[i];
                    write_blk_sector(ring, blk_fd, static_cast<uint32_t>(shm_id), kPersistSector);
                } else if (msg.shm_id != 0) {
                    // Read back directly from disk sector 64 via blk-srv DMA (or fallback cache if no disk).
                    const char* rsrc = persist_cache;
                    size_t rlen = persist_len;
                    if (read_blk_sector(ring, blk_fd, static_cast<uint32_t>(shm_id), kPersistSector) &&
                        shm_buf[0] == 'K' && shm_buf[1] == 'P' && shm_buf[2] == 'F' && shm_buf[3] == 'S') {
                        rlen = static_cast<uint8_t>(shm_buf[4]);
                        if (rlen > 127) rlen = 127;
                        rsrc = shm_buf + 8;
                    }
                    char* dst = map_client_shm(ring, msg.shm_id);
                    if (dst) {
                        const size_t n = rlen < msg.len ? rlen : msg.len;
                        for (size_t i = 0; i < n; ++i) dst[msg.shm_offset + i] = rsrc[i];
                        if (n < msg.len) dst[msg.shm_offset + n] = '\0';
                    }
                }
                usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIpcReply, msg.req_id,
                                                   0, 0, abi::kErrOk, 106));
                continue;
            }

            const char* src = motd;
            size_t src_len = motd_len;
            if (static_cast<int32_t>(msg.reserved) == ep_ver) {
                src = version;
                src_len = version_len;
            } else if (static_cast<int32_t>(msg.reserved) == ep_ls) {
                src = ls_buf;
                src_len = ls_len;
            } else {
                (void)ep_motd;
            }

            if (msg.shm_id != 0) {
                char* dst = map_client_shm(ring, msg.shm_id);
                if (dst) {
                    size_t n = src_len < msg.len ? src_len : msg.len;
                    for (size_t i = 0; i < n; ++i) {
                        dst[msg.shm_offset + i] = src[i];
                    }
                    if (n < msg.len) dst[msg.shm_offset + n] = '\0';
                }
            }
            usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIpcReply, msg.req_id,
                                               0, 0, abi::kErrOk, 106));
        }
    }
}
