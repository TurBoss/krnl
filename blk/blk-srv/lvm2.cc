// LVM2 physical volume discovery, VG metadata parser, and virtual logical volume BlkDevs
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "blk-srv/lvm2.h"

#include "abi/endian.h"
#include "common/klog.h"
#include "common/mem.h"
#include "common/ring_client.h"
#include "common/vec.h"

namespace blk {
namespace {

constexpr uint32_t kLvmSectorSize = 512u;
constexpr uint32_t kInitialCrc    = 0xf597a6cfu;
constexpr uint32_t kMissingPv     = ~0u;
constexpr uint64_t kMaxMdaRead    = 4u * 1024u * 1024u; // 4 MiB safety cap on VG metadata text
constexpr uint32_t kRawLocnIgnored = 1u;

// --- Small freestanding helpers ---

uint32_t lvm_crc32(uint32_t initial, const uint8_t* buf, size_t size) {
    static constexpr uint32_t kCrcTab[16] = {
        0x00000000u, 0x1db71064u, 0x3b6e20c8u, 0x26d930acu,
        0x76dc4190u, 0x6b6b51f4u, 0x4db26158u, 0x5005713cu,
        0xedb88320u, 0xf00f9344u, 0xd6d6a3e8u, 0xcb61b38cu,
        0x9b64c2b0u, 0x86d3d2d4u, 0xa00ae278u, 0xbdbdf21cu,
    };
    uint32_t crc = initial;
    for (size_t i = 0; i < size; ++i) {
        crc ^= buf[i];
        crc = (crc >> 4) ^ kCrcTab[crc & 0xfu];
        crc = (crc >> 4) ^ kCrcTab[crc & 0xfu];
    }
    return crc;
}

bool str_eq(const char* a, const char* b) {
    size_t i = 0;
    while (a[i] && b[i]) {
        if (a[i] != b[i]) return false;
        ++i;
    }
    return a[i] == b[i];
}

bool str_contains(const char* haystack, const char* needle) {
    const size_t nlen = usr::cstr_len(needle);
    if (nlen == 0) return true;
    const size_t hlen = usr::cstr_len(haystack);
    if (hlen < nlen) return false;
    for (size_t i = 0; i + nlen <= hlen; ++i) {
        if (__builtin_memcmp(haystack + i, needle, nlen) == 0) return true;
    }
    return false;
}

void copy_str(char* dst, size_t cap, const char* src, size_t len) {
    if (!cap) return;
    const size_t n = len < cap - 1u ? len : cap - 1u;
    if (n) __builtin_memcpy(dst, src, n);
    dst[n] = '\0';
}

// Strip hyphens from a PV UUID (binary header stores 32 raw chars; text metadata uses 6-4-4-4-4-4-6).
void normalize_uuid(const char* in, size_t in_len, char (&out)[33]) {
    size_t k = 0;
    for (size_t i = 0; i < in_len && k < 32u; ++i) {
        if (in[i] == '-') continue;
        out[k++] = in[i];
    }
    out[k] = '\0';
}

uint32_t pv_sector_size(const PvSource& pv) {
    uint32_t ss = pv.sector_size ? pv.sector_size : (pv.dev ? pv.dev->sector_size : 512u);
    if (ss != 512u && ss != 1024u && ss != 2048u && ss != 4096u) ss = 512u;
    return ss;
}

// Byte-addressed read/write over a PvSource (handles 512B, 2048B, and 4096B native sectors).
bool pv_io_bytes(abi::IoRing& ring, const PvSource& pv, bool write, uint64_t byte_off, uint8_t* buf, size_t len) {
    if (!pv.dev || !pv.dev->read_sector) return false;
    if (write && !pv.dev->write_sector) return false;
    if (len == 0) return true;

    const uint32_t ss = pv_sector_size(pv);
    const uint64_t total_bytes = pv.sector_count * ss;
    if (byte_off > total_bytes || len > total_bytes - byte_off) return false;

    const uint32_t max_copy = pv.dev->max_copy_bytes >= ss ? (pv.dev->max_copy_bytes & ~(ss - 1u)) : ss;
    uint8_t sec_buf[4096];

    size_t done = 0;
    while (done < len) {
        const uint64_t cur = byte_off + done;
        const uint64_t lba = pv.start_lba + cur / ss;
        const uint32_t off = static_cast<uint32_t>(cur % ss);
        const size_t left = len - done;

        // Aligned multi-sector fast path.
        if (off == 0 && left >= ss) {
            size_t chunk = left & ~static_cast<size_t>(ss - 1u);
            if (chunk > max_copy) chunk = max_copy;
            const bool ok = write
                ? pv.dev->write_sector(pv.dev, ring, lba, reinterpret_cast<const char*>(buf + done), chunk)
                : pv.dev->read_sector(pv.dev, ring, lba, reinterpret_cast<char*>(buf + done), chunk);
            if (!ok) return false;
            done += chunk;
            continue;
        }

        // Unaligned or partial native sector bounce path.
        const size_t take = (ss - off < left) ? static_cast<size_t>(ss - off) : left;
        if (!write || off != 0 || take < ss) {
            if (!pv.dev->read_sector(pv.dev, ring, lba, reinterpret_cast<char*>(sec_buf), ss)) return false;
        }
        if (write) {
            __builtin_memcpy(sec_buf + off, buf + done, take);
            if (!pv.dev->write_sector(pv.dev, ring, lba, reinterpret_cast<const char*>(sec_buf), ss)) return false;
        } else {
            __builtin_memcpy(buf + done, sec_buf + off, take);
        }
        done += take;
    }
    return true;
}

// --- On-disk PV / MDA discovery ---

struct MdaDesc {
    uint64_t offset = 0;
    uint64_t size = 0;
};

struct DiscoveredPv {
    PvSource src{};
    char     uuid[33]{};
    uint64_t device_size = 0;
    uint64_t pe_start = 0; // in 512-byte sectors (from data_area[0].offset / 512)
    MdaDesc  mdas[2]{};
    uint32_t mda_count = 0;
};

bool probe_pv_label(abi::IoRing& ring, const PvSource& src, DiscoveredPv& out) {
    uint8_t sec[kLvmSectorSize];
    for (uint64_t s = 0; s < 4u; ++s) {
        if (!pv_io_bytes(ring, src, false, s * kLvmSectorSize, sec, kLvmSectorSize)) continue;
        if (__builtin_memcmp(sec, "LABELONE", 8) != 0) continue;
        if (abi::rd_le64(sec + 8) != s) continue;
        const uint32_t crc = abi::rd_le32(sec + 16);
        if (lvm_crc32(kInitialCrc, sec + 20, kLvmSectorSize - 20u) != crc) continue;
        const uint32_t pv_off = abi::rd_le32(sec + 20);
        if (__builtin_memcmp(sec + 24, "LVM2 001", 8) != 0) continue;
        if (pv_off < 32u || pv_off + 40u > kLvmSectorSize) continue;

        out = DiscoveredPv{};
        out.src = src;
        normalize_uuid(reinterpret_cast<const char*>(sec + pv_off), 32u, out.uuid);
        out.device_size = abi::rd_le64(sec + pv_off + 32u);

        // Parse null-terminated data_areas[] list of {offset, size} pairs.
        uint32_t pos = pv_off + 40u;
        bool got_data = false;
        while (pos + 16u <= kLvmSectorSize) {
            const uint64_t off = abi::rd_le64(sec + pos);
            const uint64_t sz  = abi::rd_le64(sec + pos + 8u);
            pos += 16u;
            if (off == 0 && sz == 0) break;
            if (!got_data) {
                out.pe_start = off / kLvmSectorSize;
                got_data = true;
            }
        }

        // Parse null-terminated metadata_areas[] list of {offset, size} pairs.
        while (pos + 16u <= kLvmSectorSize) {
            const uint64_t off = abi::rd_le64(sec + pos);
            const uint64_t sz  = abi::rd_le64(sec + pos + 8u);
            pos += 16u;
            if (off == 0 && sz == 0) break;
            if (out.mda_count < 2u && sz >= kLvmSectorSize) {
                out.mdas[out.mda_count++] = MdaDesc{off, sz};
            }
        }
        return true;
    }
    return false;
}

bool read_mda_text(abi::IoRing& ring, const PvSource& src, const MdaDesc& mda, usr::Vec<char>& out_text) {
    static constexpr uint8_t kMdaMagic[16] = {
        0x20, 'L', 'V', 'M', '2', 0x20, 'x', '[', '5', 'A', '%', 'r', '0', 'N', '*', '>'
    };

    uint8_t hdr[kLvmSectorSize];
    if (!pv_io_bytes(ring, src, false, mda.offset, hdr, kLvmSectorSize)) return false;
    const uint32_t hdr_crc = abi::rd_le32(hdr);
    if (lvm_crc32(kInitialCrc, hdr + 4, kLvmSectorSize - 4u) != hdr_crc) return false;
    if (__builtin_memcmp(hdr + 4, kMdaMagic, 16) != 0) return false;
    if (abi::rd_le32(hdr + 20) != 1u) return false;

    const uint64_t mda_size = abi::rd_le64(hdr + 32);
    if (mda_size < kLvmSectorSize * 2u) return false;

    // Scan raw_locns[] (24 bytes each, starting at offset 40) for the first active, valid metadata entry.
    for (uint32_t pos = 40u; pos + 24u <= kLvmSectorSize; pos += 24u) {
        const uint64_t r_off  = abi::rd_le64(hdr + pos);
        const uint64_t r_size = abi::rd_le64(hdr + pos + 8u);
        const uint32_t r_crc  = abi::rd_le32(hdr + pos + 16u);
        const uint32_t r_flg  = abi::rd_le32(hdr + pos + 20u);
        if (r_off == 0 && r_size == 0) break;
        if ((r_flg & kRawLocnIgnored) != 0) continue;
        if (r_off < kLvmSectorSize || r_off >= mda_size) continue;
        if (r_size == 0 || r_size > mda_size - kLvmSectorSize || r_size > kMaxMdaRead) continue;

        out_text.clear();
        if (!out_text.resize(static_cast<size_t>(r_size) + 1u)) return false;
        auto* dst = reinterpret_cast<uint8_t*>(out_text.data());

        if (r_off + r_size <= mda_size) {
            if (!pv_io_bytes(ring, src, false, mda.offset + r_off, dst, static_cast<size_t>(r_size))) continue;
        } else {
            // Circular wrap-around back to byte 512 of the MDA.
            const size_t part1 = static_cast<size_t>(mda_size - r_off);
            const size_t part2 = static_cast<size_t>(r_size) - part1;
            if (!pv_io_bytes(ring, src, false, mda.offset + r_off, dst, part1)) continue;
            if (!pv_io_bytes(ring, src, false, mda.offset + kLvmSectorSize, dst + part1, part2)) continue;
        }
        out_text[static_cast<size_t>(r_size)] = '\0';

        if (lvm_crc32(kInitialCrc, dst, static_cast<size_t>(r_size)) != r_crc) continue;
        return true;
    }
    return false;
}

// --- LVM2 text metadata recursive-descent parser ---

enum class SegType : uint8_t {
    Linear,
    Striped,
    Raid0,
    Raid1,
    Raid5,
};

enum class Raid5Layout : uint8_t {
    LeftSymmetric,   // raid5, raid5_ls (default)
    LeftAsymmetric,  // raid5_la
    RightSymmetric,  // raid5_rs
    RightAsymmetric, // raid5_ra
};

struct ParsedPv {
    char     name[48]{};
    char     uuid[33]{};
    uint64_t pe_start = 0;
    uint64_t pe_count = 0;
    bool     has_pe_start = false;
};

struct ParsedLegRef {
    char     target[64]{};
    uint64_t offset = 0;
};

struct ParsedSeg {
    uint64_t    start_extent = 0;
    uint64_t    extent_count = 0;
    SegType     type = SegType::Linear;
    Raid5Layout raid5_layout = Raid5Layout::LeftSymmetric;
    uint32_t    stripe_count = 0;
    uint32_t    stripe_size = 0;
    uint32_t    device_count = 0;
    uint32_t    leg_off = 0;
    uint32_t    leg_cnt = 0;
    bool        supported = false;
};

struct ParsedLv {
    char     name[64]{};
    uint32_t seg_off = 0;
    uint32_t seg_cnt = 0;
    bool     has_status = false;
    bool     visible = true;
};

struct ParsedVg {
    char     name[48]{};
    char     id[48]{};
    uint64_t seqno = 0;
    uint64_t extent_size = 0;
    usr::Vec<ParsedPv>     pvs{};
    usr::Vec<ParsedLv>     lvs{};
    usr::Vec<ParsedSeg>    segs{};
    usr::Vec<ParsedLegRef> leg_refs{};
};

enum class TokKind : uint8_t {
    Eof,
    Ident,
    String,
    Int,
    LBrace,
    RBrace,
    LBracket,
    RBracket,
    Equal,
    Comma,
};

struct Token {
    TokKind     kind = TokKind::Eof;
    const char* ptr = nullptr;
    size_t      len = 0;
    uint64_t    num = 0;
};

class Parser {
public:
    Parser(const char* text, size_t len) : s_(text), len_(len) { advance(); }

    bool parse_vg(ParsedVg& vg) {
        // Locate the top-level `<vg_name> { ... }` block, skipping any top-level scalars.
        while (tok_.kind != TokKind::Eof) {
            if (tok_.kind != TokKind::Ident) {
                advance();
                continue;
            }
            const Token name_tok = tok_;
            advance();
            if (tok_.kind == TokKind::LBrace) {
                copy_str(vg.name, sizeof(vg.name), name_tok.ptr, name_tok.len);
                advance(); // '{'
                return parse_vg_body(vg);
            }
            if (tok_.kind == TokKind::Equal) {
                advance();
                skip_value();
            }
        }
        return false;
    }

private:
    static bool is_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
    static bool is_digit(char c) { return c >= '0' && c <= '9'; }
    static bool is_ident_char(char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
               (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.' || c == '+';
    }

    bool tok_eq(const char* lit) const {
        const size_t n = usr::cstr_len(lit);
        return tok_.len == n && __builtin_memcmp(tok_.ptr, lit, n) == 0;
    }

    void advance() {
        // Skip whitespace and `# ...` comments.
        while (pos_ < len_) {
            if (is_space(s_[pos_])) {
                ++pos_;
            } else if (s_[pos_] == '#') {
                while (pos_ < len_ && s_[pos_] != '\n') ++pos_;
            } else {
                break;
            }
        }
        if (pos_ >= len_ || s_[pos_] == '\0') {
            tok_ = Token{TokKind::Eof, s_ + pos_, 0, 0};
            return;
        }
        const char c = s_[pos_];
        switch (c) {
        case '{': tok_ = Token{TokKind::LBrace,   s_ + pos_, 1, 0}; ++pos_; return;
        case '}': tok_ = Token{TokKind::RBrace,   s_ + pos_, 1, 0}; ++pos_; return;
        case '[': tok_ = Token{TokKind::LBracket, s_ + pos_, 1, 0}; ++pos_; return;
        case ']': tok_ = Token{TokKind::RBracket, s_ + pos_, 1, 0}; ++pos_; return;
        case '=': tok_ = Token{TokKind::Equal,    s_ + pos_, 1, 0}; ++pos_; return;
        case ',': tok_ = Token{TokKind::Comma,    s_ + pos_, 1, 0}; ++pos_; return;
        default: break;
        }
        if (c == '"') {
            ++pos_;
            const size_t start = pos_;
            while (pos_ < len_ && s_[pos_] != '"' && s_[pos_] != '\0') {
                if (s_[pos_] == '\\' && pos_ + 1u < len_) pos_ += 2u;
                else ++pos_;
            }
            const size_t slen = pos_ - start;
            if (pos_ < len_ && s_[pos_] == '"') ++pos_;
            tok_ = Token{TokKind::String, s_ + start, slen, 0};
            return;
        }
        if (is_ident_char(c)) {
            const size_t start = pos_;
            while (pos_ < len_ && is_ident_char(s_[pos_])) ++pos_;
            const size_t tlen = pos_ - start;
            // Pure unsigned decimal integer -> TokKind::Int.
            bool all_digits = true;
            uint64_t val = 0;
            for (size_t i = 0; i < tlen; ++i) {
                const char ch = s_[start + i];
                if (!is_digit(ch)) {
                    all_digits = false;
                    break;
                }
                val = val * 10u + static_cast<uint64_t>(ch - '0');
            }
            if (all_digits && tlen > 0) {
                tok_ = Token{TokKind::Int, s_ + start, tlen, val};
            } else {
                tok_ = Token{TokKind::Ident, s_ + start, tlen, 0};
            }
            return;
        }
        // Unexpected character: skip and try next.
        ++pos_;
        advance();
    }

    void skip_block() {
        if (tok_.kind != TokKind::LBrace) return;
        int depth = 1;
        advance();
        while (tok_.kind != TokKind::Eof && depth > 0) {
            if (tok_.kind == TokKind::LBrace) ++depth;
            else if (tok_.kind == TokKind::RBrace) --depth;
            advance();
        }
    }

    void skip_list() {
        if (tok_.kind != TokKind::LBracket) return;
        int depth = 1;
        advance();
        while (tok_.kind != TokKind::Eof && depth > 0) {
            if (tok_.kind == TokKind::LBracket) ++depth;
            else if (tok_.kind == TokKind::RBracket) --depth;
            advance();
        }
    }

    void skip_value() {
        if (tok_.kind == TokKind::LBracket) skip_list();
        else if (tok_.kind == TokKind::LBrace) skip_block();
        else if (tok_.kind != TokKind::Eof) advance();
    }

    bool parse_vg_body(ParsedVg& vg) {
        while (tok_.kind != TokKind::Eof && tok_.kind != TokKind::RBrace) {
            if (tok_.kind != TokKind::Ident) {
                advance();
                continue;
            }
            if (tok_eq("id")) {
                advance();
                if (tok_.kind == TokKind::Equal) {
                    advance();
                    if (tok_.kind == TokKind::String) {
                        copy_str(vg.id, sizeof(vg.id), tok_.ptr, tok_.len);
                        advance();
                    } else {
                        skip_value();
                    }
                }
            } else if (tok_eq("seqno")) {
                advance();
                if (tok_.kind == TokKind::Equal) {
                    advance();
                    if (tok_.kind == TokKind::Int) { vg.seqno = tok_.num; advance(); }
                    else skip_value();
                }
            } else if (tok_eq("extent_size")) {
                advance();
                if (tok_.kind == TokKind::Equal) {
                    advance();
                    if (tok_.kind == TokKind::Int) { vg.extent_size = tok_.num; advance(); }
                    else skip_value();
                }
            } else if (tok_eq("physical_volumes")) {
                advance();
                if (tok_.kind == TokKind::LBrace) {
                    advance();
                    parse_physical_volumes(vg);
                }
            } else if (tok_eq("logical_volumes")) {
                advance();
                if (tok_.kind == TokKind::LBrace) {
                    advance();
                    parse_logical_volumes(vg);
                }
            } else {
                advance();
                if (tok_.kind == TokKind::Equal) {
                    advance();
                    skip_value();
                } else if (tok_.kind == TokKind::LBrace) {
                    skip_block();
                }
            }
        }
        if (tok_.kind == TokKind::RBrace) advance();
        return vg.name[0] != '\0' && vg.extent_size > 0;
    }

    void parse_physical_volumes(ParsedVg& vg) {
        while (tok_.kind != TokKind::Eof && tok_.kind != TokKind::RBrace) {
            if (tok_.kind != TokKind::Ident) {
                advance();
                continue;
            }
            ParsedPv pv{};
            copy_str(pv.name, sizeof(pv.name), tok_.ptr, tok_.len);
            advance();
            if (tok_.kind != TokKind::LBrace) {
                if (tok_.kind == TokKind::Equal) { advance(); skip_value(); }
                continue;
            }
            advance(); // '{'
            while (tok_.kind != TokKind::Eof && tok_.kind != TokKind::RBrace) {
                if (tok_.kind != TokKind::Ident) { advance(); continue; }
                if (tok_eq("id")) {
                    advance();
                    if (tok_.kind == TokKind::Equal) {
                        advance();
                        if (tok_.kind == TokKind::String) {
                            normalize_uuid(tok_.ptr, tok_.len, pv.uuid);
                            advance();
                        } else {
                            skip_value();
                        }
                    }
                } else if (tok_eq("pe_start")) {
                    advance();
                    if (tok_.kind == TokKind::Equal) {
                        advance();
                        if (tok_.kind == TokKind::Int) {
                            pv.pe_start = tok_.num;
                            pv.has_pe_start = true;
                            advance();
                        } else {
                            skip_value();
                        }
                    }
                } else if (tok_eq("pe_count")) {
                    advance();
                    if (tok_.kind == TokKind::Equal) {
                        advance();
                        if (tok_.kind == TokKind::Int) { pv.pe_count = tok_.num; advance(); }
                        else skip_value();
                    }
                } else {
                    advance();
                    if (tok_.kind == TokKind::Equal) { advance(); skip_value(); }
                    else if (tok_.kind == TokKind::LBrace) skip_block();
                }
            }
            if (tok_.kind == TokKind::RBrace) advance();
            if (pv.name[0] && pv.uuid[0]) (void)vg.pvs.push(pv);
        }
        if (tok_.kind == TokKind::RBrace) advance();
    }

    void parse_logical_volumes(ParsedVg& vg) {
        while (tok_.kind != TokKind::Eof && tok_.kind != TokKind::RBrace) {
            if (tok_.kind != TokKind::Ident) {
                advance();
                continue;
            }
            ParsedLv lv{};
            copy_str(lv.name, sizeof(lv.name), tok_.ptr, tok_.len);
            lv.seg_off = static_cast<uint32_t>(vg.segs.size());
            advance();
            if (tok_.kind != TokKind::LBrace) {
                if (tok_.kind == TokKind::Equal) { advance(); skip_value(); }
                continue;
            }
            advance(); // '{'
            while (tok_.kind != TokKind::Eof && tok_.kind != TokKind::RBrace) {
                if (tok_.kind != TokKind::Ident) { advance(); continue; }
                if (tok_eq("status")) {
                    advance();
                    if (tok_.kind == TokKind::Equal) {
                        advance();
                        if (tok_.kind == TokKind::LBracket) {
                            lv.has_status = true;
                            lv.visible = false;
                            advance();
                            while (tok_.kind != TokKind::Eof && tok_.kind != TokKind::RBracket) {
                                if (tok_.kind == TokKind::String && tok_eq("VISIBLE")) lv.visible = true;
                                advance();
                            }
                            if (tok_.kind == TokKind::RBracket) advance();
                        } else {
                            skip_value();
                        }
                    }
                } else if (tok_.len >= 7u && __builtin_memcmp(tok_.ptr, "segment", 7) == 0 &&
                           !tok_eq("segment_count")) {
                    advance();
                    if (tok_.kind == TokKind::LBrace) {
                        advance();
                        ParsedSeg seg{};
                        parse_segment(vg, seg);
                        (void)vg.segs.push(seg);
                    } else if (tok_.kind == TokKind::Equal) {
                        advance();
                        skip_value();
                    }
                } else {
                    advance();
                    if (tok_.kind == TokKind::Equal) { advance(); skip_value(); }
                    else if (tok_.kind == TokKind::LBrace) skip_block();
                }
            }
            if (tok_.kind == TokKind::RBrace) advance();
            lv.seg_cnt = static_cast<uint32_t>(vg.segs.size()) - lv.seg_off;
            if (lv.name[0]) (void)vg.lvs.push(lv);
        }
        if (tok_.kind == TokKind::RBrace) advance();
    }

    void parse_leg_list(ParsedVg& vg, bool skip_rmeta) {
        if (tok_.kind != TokKind::LBracket) {
            skip_value();
            return;
        }
        advance(); // '['
        while (tok_.kind != TokKind::Eof && tok_.kind != TokKind::RBracket) {
            if (tok_.kind == TokKind::Comma) {
                advance();
                continue;
            }
            if (tok_.kind == TokKind::String) {
                ParsedLegRef ref{};
                copy_str(ref.target, sizeof(ref.target), tok_.ptr, tok_.len);
                advance();
                if (tok_.kind == TokKind::Comma) advance();
                if (tok_.kind == TokKind::Int) {
                    ref.offset = tok_.num;
                    advance();
                }
                if (ref.target[0] != '\0' && !(skip_rmeta && str_contains(ref.target, "_rmeta_"))) {
                    (void)vg.leg_refs.push(ref);
                }
            } else {
                advance();
            }
        }
        if (tok_.kind == TokKind::RBracket) advance();
    }

    void parse_segment(ParsedVg& vg, ParsedSeg& seg) {
        seg.leg_off = static_cast<uint32_t>(vg.leg_refs.size());
        char type_str[32]{};

        while (tok_.kind != TokKind::Eof && tok_.kind != TokKind::RBrace) {
            if (tok_.kind != TokKind::Ident) { advance(); continue; }
            if (tok_eq("start_extent")) {
                advance();
                if (tok_.kind == TokKind::Equal) {
                    advance();
                    if (tok_.kind == TokKind::Int) { seg.start_extent = tok_.num; advance(); }
                    else skip_value();
                }
            } else if (tok_eq("extent_count")) {
                advance();
                if (tok_.kind == TokKind::Equal) {
                    advance();
                    if (tok_.kind == TokKind::Int) { seg.extent_count = tok_.num; advance(); }
                    else skip_value();
                }
            } else if (tok_eq("type")) {
                advance();
                if (tok_.kind == TokKind::Equal) {
                    advance();
                    if (tok_.kind == TokKind::String) {
                        copy_str(type_str, sizeof(type_str), tok_.ptr, tok_.len);
                        advance();
                    } else {
                        skip_value();
                    }
                }
            } else if (tok_eq("stripe_count")) {
                advance();
                if (tok_.kind == TokKind::Equal) {
                    advance();
                    if (tok_.kind == TokKind::Int) { seg.stripe_count = static_cast<uint32_t>(tok_.num); advance(); }
                    else skip_value();
                }
            } else if (tok_eq("stripe_size")) {
                advance();
                if (tok_.kind == TokKind::Equal) {
                    advance();
                    if (tok_.kind == TokKind::Int) { seg.stripe_size = static_cast<uint32_t>(tok_.num); advance(); }
                    else skip_value();
                }
            } else if (tok_eq("device_count") || tok_eq("mirror_count")) {
                advance();
                if (tok_.kind == TokKind::Equal) {
                    advance();
                    if (tok_.kind == TokKind::Int) { seg.device_count = static_cast<uint32_t>(tok_.num); advance(); }
                    else skip_value();
                }
            } else if (tok_eq("stripes") || tok_eq("mirrors")) {
                advance();
                if (tok_.kind == TokKind::Equal) {
                    advance();
                    parse_leg_list(vg, false);
                }
            } else if (tok_eq("raids")) {
                advance();
                if (tok_.kind == TokKind::Equal) {
                    advance();
                    parse_leg_list(vg, true);
                }
            } else {
                advance();
                if (tok_.kind == TokKind::Equal) { advance(); skip_value(); }
                else if (tok_.kind == TokKind::LBrace) skip_block();
            }
        }
        if (tok_.kind == TokKind::RBrace) advance();
        seg.leg_cnt = static_cast<uint32_t>(vg.leg_refs.size()) - seg.leg_off;

        if (str_eq(type_str, "linear")) {
            seg.type = SegType::Linear;
            seg.stripe_count = 1u;
            seg.supported = true;
        } else if (str_eq(type_str, "striped")) {
            if (seg.stripe_count <= 1u && seg.leg_cnt == 1u) {
                seg.type = SegType::Linear;
                seg.stripe_count = 1u;
            } else {
                seg.type = SegType::Striped;
                if (seg.stripe_count == 0) seg.stripe_count = seg.leg_cnt;
            }
            seg.supported = true;
        } else if (str_eq(type_str, "raid0") || str_eq(type_str, "raid0_meta")) {
            seg.type = SegType::Raid0;
            if (seg.stripe_count == 0) seg.stripe_count = seg.device_count ? seg.device_count : seg.leg_cnt;
            seg.supported = true;
        } else if (str_eq(type_str, "raid1") || str_eq(type_str, "mirror")) {
            seg.type = SegType::Raid1;
            seg.stripe_count = seg.device_count ? seg.device_count : seg.leg_cnt;
            seg.supported = true;
        } else if (str_eq(type_str, "raid5") || str_eq(type_str, "raid5_ls") ||
                   str_eq(type_str, "raid5_la") || str_eq(type_str, "raid5_rs") ||
                   str_eq(type_str, "raid5_ra")) {
            seg.type = SegType::Raid5;
            if (str_eq(type_str, "raid5_la"))      seg.raid5_layout = Raid5Layout::LeftAsymmetric;
            else if (str_eq(type_str, "raid5_rs")) seg.raid5_layout = Raid5Layout::RightSymmetric;
            else if (str_eq(type_str, "raid5_ra")) seg.raid5_layout = Raid5Layout::RightAsymmetric;
            else                                   seg.raid5_layout = Raid5Layout::LeftSymmetric;
            if (seg.stripe_count == 0) seg.stripe_count = seg.device_count ? seg.device_count : seg.leg_cnt;
            seg.supported = true;
        }
    }

    const char* s_;
    size_t len_;
    size_t pos_ = 0;
    Token tok_{};
};

// --- Runtime virtual LV BlkDev ---

struct ExtRun {
    uint64_t start_ext = 0; // extent offset within leg
    uint64_t ext_count = 0;
    uint32_t pv_idx = kMissingPv;
    uint64_t pv_pe = 0;     // starting physical extent on PV
};

struct Leg {
    uint32_t run_off = 0;
    uint32_t run_cnt = 0;
};

struct Segment {
    uint64_t    start_extent = 0;
    uint64_t    extent_count = 0;
    SegType     type = SegType::Linear;
    Raid5Layout raid5_layout = Raid5Layout::LeftSymmetric;
    uint32_t    stripe_count = 1u;
    uint32_t    stripe_size = 0; // in 512-byte sectors
    uint32_t    leg_off = 0;
    uint32_t    leg_cnt = 0;
};

struct BoundPv {
    PvSource src{};
    uint64_t pe_start = 0; // in 512-byte sectors
    bool     present = false;
};

struct LvmDev {
    BlkDev dev{};
    char vg_name[48]{};
    char lv_name[48]{};
    char name_buf[104]{};
    uint64_t extent_size = 0; // in 512-byte sectors
    bool degraded = false;
    usr::Vec<BoundPv> pvs{};
    usr::Vec<Segment> segs{};
    usr::Vec<Leg>     legs{};
    usr::Vec<ExtRun>  runs{};
};

const Segment* find_segment(const LvmDev& lv, uint64_t le) {
    for (size_t i = 0; i < lv.segs.size(); ++i) {
        const Segment& s = lv.segs[i];
        if (le >= s.start_extent && le < s.start_extent + s.extent_count) return &s;
    }
    return nullptr;
}

// Resolve a leg-relative 512-byte sector to a PV index, PV 512-byte sector, and max contiguous
// 512-byte sectors remaining in the same physical extent run.
bool map_leg_sector(const LvmDev& lv, uint32_t leg_index, uint64_t leg_lba,
                    uint32_t& out_pv_idx, uint64_t& out_pv_sec512, uint64_t& out_avail_secs) {
    if (leg_index >= lv.legs.size()) return false;
    const Leg& leg = lv.legs[leg_index];
    const uint64_t leg_ext = leg_lba / lv.extent_size;
    const uint64_t in_ext  = leg_lba % lv.extent_size;

    for (uint32_t i = 0; i < leg.run_cnt; ++i) {
        const ExtRun& r = lv.runs[leg.run_off + i];
        if (leg_ext >= r.start_ext && leg_ext < r.start_ext + r.ext_count) {
            if (r.pv_idx >= lv.pvs.size() || !lv.pvs[r.pv_idx].present) return false;
            const BoundPv& pv = lv.pvs[r.pv_idx];
            const uint64_t ext_in_run = leg_ext - r.start_ext;
            out_pv_idx = r.pv_idx;
            out_pv_sec512 = pv.pe_start + (r.pv_pe + ext_in_run) * lv.extent_size + in_ext;
            out_avail_secs = (r.ext_count - ext_in_run) * lv.extent_size - in_ext;
            return true;
        }
    }
    return false;
}

constexpr size_t kRaidXorBuf = 4096u;

void xor_bytes(uint8_t* dst, const uint8_t* src, size_t len) {
    size_t i = 0;
    if (((reinterpret_cast<uintptr_t>(dst) | reinterpret_cast<uintptr_t>(src)) & 7u) == 0) {
        auto* d64 = reinterpret_cast<uint64_t*>(dst);
        const auto* s64 = reinterpret_cast<const uint64_t*>(src);
        const size_t words = len >> 3;
        for (size_t w = 0; w < words; ++w) d64[w] ^= s64[w];
        i = words << 3;
    }
    for (; i < len; ++i) dst[i] ^= src[i];
}

uint32_t raid5_parity_disk(Raid5Layout layout, uint32_t n_disks, uint64_t stripe_row) {
    const uint32_t r = static_cast<uint32_t>(stripe_row % n_disks);
    if (layout == Raid5Layout::LeftSymmetric || layout == Raid5Layout::LeftAsymmetric) {
        return (n_disks - 1u) - r;
    }
    return r;
}

void raid5_map_row(Raid5Layout layout, uint32_t n_disks, uint64_t stripe_row,
                   uint32_t data_col, uint32_t& out_parity_disk, uint32_t& out_data_disk) {
    out_parity_disk = raid5_parity_disk(layout, n_disks, stripe_row);
    if (layout == Raid5Layout::LeftSymmetric || layout == Raid5Layout::RightSymmetric) {
        out_data_disk = (out_parity_disk + 1u + data_col) % n_disks;
    } else {
        out_data_disk = (data_col < out_parity_disk) ? data_col : (data_col + 1u);
    }
}

bool leg_io_bytes(const LvmDev& lv, abi::IoRing& ring, uint32_t leg_index,
                  bool write, uint64_t leg_lba, uint32_t sec_off, uint8_t* buf, size_t len) {
    uint32_t pv_idx = kMissingPv;
    uint64_t pv_sec = 0;
    uint64_t run_secs = 0;
    if (!map_leg_sector(lv, leg_index, leg_lba, pv_idx, pv_sec, run_secs)) return false;
    if (run_secs * kLvmSectorSize < sec_off + len) return false;
    return pv_io_bytes(ring, lv.pvs[pv_idx].src, write, pv_sec * kLvmSectorSize + sec_off, buf, len);
}

bool lvm_io_span(LvmDev* lv, abi::IoRing& ring, bool write, uint64_t sector, uint8_t* buf, size_t len) {
    if (len == 0) return true;
    if (sector >= lv->dev.sectors) return false;
    const uint64_t max_bytes = (lv->dev.sectors - sector) * kLvmSectorSize;
    if (len > max_bytes) return false;

    size_t done = 0;
    while (done < len) {
        const uint64_t cur_byte = sector * kLvmSectorSize + done;
        const uint64_t lba      = cur_byte / kLvmSectorSize;
        const uint32_t sec_off  = static_cast<uint32_t>(cur_byte % kLvmSectorSize);
        const uint64_t le       = lba / lv->extent_size;

        const Segment* seg = find_segment(*lv, le);
        if (!seg || seg->leg_cnt == 0) return false;

        const uint64_t seg_start_lba = seg->start_extent * lv->extent_size;
        const uint64_t seg_end_lba   = (seg->start_extent + seg->extent_count) * lv->extent_size;
        const uint64_t seg_lba       = lba - seg_start_lba;
        const uint64_t seg_rem_secs  = seg_end_lba - lba;

        if (seg->type == SegType::Linear) {
            uint32_t pv_idx = kMissingPv;
            uint64_t pv_sec = 0;
            uint64_t run_secs = 0;
            if (!map_leg_sector(*lv, seg->leg_off, seg_lba, pv_idx, pv_sec, run_secs)) return false;

            const uint64_t take_secs = run_secs < seg_rem_secs ? run_secs : seg_rem_secs;
            const uint64_t avail_bytes = take_secs * kLvmSectorSize - sec_off;
            const size_t chunk = (len - done) < avail_bytes ? (len - done) : static_cast<size_t>(avail_bytes);
            if (!pv_io_bytes(ring, lv->pvs[pv_idx].src, write, pv_sec * kLvmSectorSize + sec_off, buf + done, chunk)) {
                return false;
            }
            done += chunk;
        } else if (seg->type == SegType::Striped || seg->type == SegType::Raid0) {
            const uint64_t sc = seg->stripe_count;
            const uint64_t ss = seg->stripe_size;
            if (sc == 0 || ss == 0 || sc > seg->leg_cnt) return false;

            const uint64_t stripe_num = seg_lba / ss;
            const uint64_t in_stripe  = seg_lba % ss;
            const uint32_t stripe_idx = static_cast<uint32_t>(stripe_num % sc);
            const uint64_t stripe_row = stripe_num / sc;
            const uint64_t leg_lba    = stripe_row * ss + in_stripe;

            uint32_t pv_idx = kMissingPv;
            uint64_t pv_sec = 0;
            uint64_t run_secs = 0;
            if (!map_leg_sector(*lv, seg->leg_off + stripe_idx, leg_lba, pv_idx, pv_sec, run_secs)) return false;

            uint64_t take_secs = ss - in_stripe;
            if (run_secs < take_secs) take_secs = run_secs;
            if (seg_rem_secs < take_secs) take_secs = seg_rem_secs;
            const uint64_t avail_bytes = take_secs * kLvmSectorSize - sec_off;
            const size_t chunk = (len - done) < avail_bytes ? (len - done) : static_cast<size_t>(avail_bytes);
            if (!pv_io_bytes(ring, lv->pvs[pv_idx].src, write, pv_sec * kLvmSectorSize + sec_off, buf + done, chunk)) {
                return false;
            }
            done += chunk;
        } else if (seg->type == SegType::Raid1) {
            // Cap chunk to the current extent boundary so each leg maps cleanly in one call.
            const uint64_t in_ext = seg_lba % lv->extent_size;
            uint64_t take_secs = lv->extent_size - in_ext;
            if (seg_rem_secs < take_secs) take_secs = seg_rem_secs;
            const uint64_t avail_bytes = take_secs * kLvmSectorSize - sec_off;
            const size_t chunk = (len - done) < avail_bytes ? (len - done) : static_cast<size_t>(avail_bytes);

            if (!write) {
                bool ok = false;
                for (uint32_t i = 0; i < seg->leg_cnt; ++i) {
                    if (leg_io_bytes(*lv, ring, seg->leg_off + i, false, seg_lba, sec_off, buf + done, chunk)) {
                        ok = true;
                        break;
                    }
                }
                if (!ok) return false;
            } else {
                uint32_t written_legs = 0;
                for (uint32_t i = 0; i < seg->leg_cnt; ++i) {
                    if (leg_io_bytes(*lv, ring, seg->leg_off + i, true, seg_lba, sec_off, buf + done, chunk)) {
                        ++written_legs;
                    }
                }
                if (written_legs == 0) return false;
            }
            done += chunk;
        } else { // SegType::Raid5
            const uint32_t n_disks = seg->stripe_count;
            const uint64_t ss = seg->stripe_size;
            if (n_disks < 3u || ss == 0 || n_disks > seg->leg_cnt) return false;
            const uint32_t data_disks = n_disks - 1u;

            const uint64_t stripe_num = seg_lba / ss;
            const uint64_t in_stripe  = seg_lba % ss;
            const uint64_t stripe_row = stripe_num / data_disks;
            const uint32_t data_col   = static_cast<uint32_t>(stripe_num % data_disks);
            const uint64_t leg_lba    = stripe_row * ss + in_stripe;

            uint32_t parity_disk = 0;
            uint32_t data_disk   = 0;
            raid5_map_row(seg->raid5_layout, n_disks, stripe_row, data_col, parity_disk, data_disk);

            uint64_t take_secs = ss - in_stripe;
            const uint64_t leg_ext_rem = lv->extent_size - (leg_lba % lv->extent_size);
            if (leg_ext_rem < take_secs) take_secs = leg_ext_rem;
            if (seg_rem_secs < take_secs) take_secs = seg_rem_secs;
            const uint64_t avail_bytes = take_secs * kLvmSectorSize - sec_off;
            size_t chunk = (len - done) < avail_bytes ? (len - done) : static_cast<size_t>(avail_bytes);

            if (!write) {
                // Fast path: direct read from mapped data leg.
                if (leg_io_bytes(*lv, ring, seg->leg_off + data_disk, false, leg_lba, sec_off, buf + done, chunk)) {
                    done += chunk;
                    continue;
                }
                // Degraded read: reconstruct from the other N-1 legs via XOR.
                if (chunk > kRaidXorBuf) chunk = kRaidXorBuf;
                uint8_t xor_tmp[kRaidXorBuf];
                __builtin_memset(buf + done, 0, chunk);
                for (uint32_t i = 0; i < n_disks; ++i) {
                    if (i == data_disk) continue;
                    if (!leg_io_bytes(*lv, ring, seg->leg_off + i, false, leg_lba, sec_off, xor_tmp, chunk)) {
                        return false;
                    }
                    xor_bytes(buf + done, xor_tmp, chunk);
                }
                done += chunk;
            } else {
                if (chunk > kRaidXorBuf) chunk = kRaidXorBuf;
                uint8_t parity_buf[kRaidXorBuf];
                uint8_t xor_tmp[kRaidXorBuf];

                // Try full-stripe parity recomputation: new_data XOR (other N-2 data legs).
                __builtin_memcpy(parity_buf, buf + done, chunk);
                bool full_stripe_ok = true;
                for (uint32_t i = 0; i < n_disks; ++i) {
                    if (i == data_disk || i == parity_disk) continue;
                    if (!leg_io_bytes(*lv, ring, seg->leg_off + i, false, leg_lba, sec_off, xor_tmp, chunk)) {
                        full_stripe_ok = false;
                        break;
                    }
                    xor_bytes(parity_buf, xor_tmp, chunk);
                }

                if (full_stripe_ok) {
                    const bool data_ok   = leg_io_bytes(*lv, ring, seg->leg_off + data_disk, true, leg_lba, sec_off, buf + done, chunk);
                    const bool parity_ok = leg_io_bytes(*lv, ring, seg->leg_off + parity_disk, true, leg_lba, sec_off, parity_buf, chunk);
                    if (!data_ok && !parity_ok) return false;
                } else {
                    // Another data leg is missing/unreadable -> Read-Modify-Write using old data + old parity.
                    if (!leg_io_bytes(*lv, ring, seg->leg_off + data_disk, false, leg_lba, sec_off, xor_tmp, chunk)) {
                        return false;
                    }
                    if (!leg_io_bytes(*lv, ring, seg->leg_off + parity_disk, false, leg_lba, sec_off, parity_buf, chunk)) {
                        return false;
                    }
                    xor_bytes(parity_buf, xor_tmp, chunk);
                    xor_bytes(parity_buf, buf + done, chunk);
                    if (!leg_io_bytes(*lv, ring, seg->leg_off + data_disk, true, leg_lba, sec_off, buf + done, chunk)) {
                        return false;
                    }
                    if (!leg_io_bytes(*lv, ring, seg->leg_off + parity_disk, true, leg_lba, sec_off, parity_buf, chunk)) {
                        return false;
                    }
                }
                done += chunk;
            }
        }
    }
    return true;
}

bool lvm_read_sector(BlkDev* self, abi::IoRing& ring, uint64_t sector, char* out_buf, size_t len) {
    return lvm_io_span(reinterpret_cast<LvmDev*>(self), ring, false, sector, reinterpret_cast<uint8_t*>(out_buf), len);
}

bool lvm_write_sector(BlkDev* self, abi::IoRing& ring, uint64_t sector, const char* in_buf, size_t len) {
    return lvm_io_span(reinterpret_cast<LvmDev*>(self), ring, true, sector,
                       const_cast<uint8_t*>(reinterpret_cast<const uint8_t*>(in_buf)), len);
}

size_t slice_sg(const SgSeg* src, size_t src_n, size_t byte_off, size_t byte_len, SgSeg* dst, size_t max_dst) {
    size_t out_n = 0;
    size_t pos = 0;
    size_t rem = byte_len;
    for (size_t i = 0; i < src_n && rem > 0; ++i) {
        const size_t seg_end = pos + src[i].byte_len;
        if (seg_end > byte_off) {
            const size_t in_seg = (byte_off > pos) ? (byte_off - pos) : 0u;
            const size_t avail = src[i].byte_len - in_seg;
            const size_t take = (rem < avail) ? rem : avail;
            if (out_n >= max_dst) return 0;
            dst[out_n++] = SgSeg{src[i].phys_addr + in_seg, static_cast<uint32_t>(take)};
            rem -= take;
        }
        pos = seg_end;
    }
    return rem == 0 ? out_n : 0u;
}

bool pv_direct_sg(abi::IoRing& ring, const PvSource& pv, bool write, uint64_t pv_sec512,
                  const SgSeg* segs, size_t seg_n, size_t total_bytes) {
    if (!pv.dev || !pv.dev->io_direct_sg || (write && !pv.dev->write_sector)) return false;
    const uint32_t ss = pv_sector_size(pv);
    const uint64_t byte_off = pv_sec512 * kLvmSectorSize;
    const uint64_t total_pv_bytes = pv.sector_count * ss;
    if ((byte_off & (ss - 1u)) != 0 || (total_bytes & (ss - 1u)) != 0) return false;
    if (byte_off > total_pv_bytes || total_bytes > total_pv_bytes - byte_off) return false;
    if (pv.dev->dma32) {
        for (size_t i = 0; i < seg_n; ++i) {
            if (segs[i].phys_addr + segs[i].byte_len > kDma32) return false;
        }
    }
    return pv.dev->io_direct_sg(pv.dev, ring, write, pv.start_lba + byte_off / ss, segs, seg_n);
}

bool pv_direct_shm(abi::IoRing& ring, const PvSource& pv, bool write, uint64_t pv_sec512,
                   uint32_t shm_id, uint32_t shm_off, uint32_t byte_len) {
    if (!pv.dev || !pv.dev->io_direct_shm || (write && !pv.dev->write_sector)) return false;
    const uint32_t ss = pv_sector_size(pv);
    const uint64_t byte_off = pv_sec512 * kLvmSectorSize;
    const uint64_t total_pv_bytes = pv.sector_count * ss;
    if ((byte_off & (ss - 1u)) != 0 || (byte_len & (ss - 1u)) != 0) return false;
    if (byte_off > total_pv_bytes || byte_len > total_pv_bytes - byte_off) return false;
    return pv.dev->io_direct_shm(pv.dev, ring, write, pv.start_lba + byte_off / ss, shm_id, shm_off, byte_len);
}

bool lvm_io_direct_sg(BlkDev* self, abi::IoRing& ring, bool write, uint64_t sector,
                      const SgSeg* segs, size_t seg_count) {
    auto* lv = reinterpret_cast<LvmDev*>(self);
    if (!segs || seg_count == 0 || sector >= lv->dev.sectors) return false;
    size_t len = 0;
    for (size_t i = 0; i < seg_count; ++i) len += segs[i].byte_len;
    if (len == 0 || (len & (kLvmSectorSize - 1u)) != 0) return false;
    if (len > (lv->dev.sectors - sector) * kLvmSectorSize) return false;

    SgSeg sub[16]{};
    size_t done = 0;
    while (done < len) {
        const uint64_t lba = sector + done / kLvmSectorSize;
        const uint64_t le  = lba / lv->extent_size;
        const Segment* seg = find_segment(*lv, le);
        if (!seg || seg->leg_cnt == 0 || seg->type == SegType::Raid5) return false;

        const uint64_t seg_start_lba = seg->start_extent * lv->extent_size;
        const uint64_t seg_end_lba   = (seg->start_extent + seg->extent_count) * lv->extent_size;
        const uint64_t seg_lba       = lba - seg_start_lba;
        const uint64_t seg_rem_secs  = seg_end_lba - lba;

        if (seg->type == SegType::Linear) {
            uint32_t pv_idx = kMissingPv;
            uint64_t pv_sec = 0, run_secs = 0;
            if (!map_leg_sector(*lv, seg->leg_off, seg_lba, pv_idx, pv_sec, run_secs)) return false;
            const uint64_t take_secs = run_secs < seg_rem_secs ? run_secs : seg_rem_secs;
            const size_t chunk = (len - done) < take_secs * kLvmSectorSize
                ? (len - done) : static_cast<size_t>(take_secs * kLvmSectorSize);
            const size_t sub_n = slice_sg(segs, seg_count, done, chunk, sub, 16u);
            if (!sub_n || !pv_direct_sg(ring, lv->pvs[pv_idx].src, write, pv_sec, sub, sub_n, chunk)) return false;
            done += chunk;
        } else if (seg->type == SegType::Striped || seg->type == SegType::Raid0) {
            const uint64_t sc = seg->stripe_count, ss = seg->stripe_size;
            if (sc == 0 || ss == 0 || sc > seg->leg_cnt) return false;
            const uint64_t stripe_num = seg_lba / ss;
            const uint64_t in_stripe  = seg_lba % ss;
            const uint32_t stripe_idx = static_cast<uint32_t>(stripe_num % sc);
            const uint64_t leg_lba    = (stripe_num / sc) * ss + in_stripe;
            uint32_t pv_idx = kMissingPv;
            uint64_t pv_sec = 0, run_secs = 0;
            if (!map_leg_sector(*lv, seg->leg_off + stripe_idx, leg_lba, pv_idx, pv_sec, run_secs)) return false;
            uint64_t take_secs = ss - in_stripe;
            if (run_secs < take_secs) take_secs = run_secs;
            if (seg_rem_secs < take_secs) take_secs = seg_rem_secs;
            const size_t chunk = (len - done) < take_secs * kLvmSectorSize
                ? (len - done) : static_cast<size_t>(take_secs * kLvmSectorSize);
            const size_t sub_n = slice_sg(segs, seg_count, done, chunk, sub, 16u);
            if (!sub_n || !pv_direct_sg(ring, lv->pvs[pv_idx].src, write, pv_sec, sub, sub_n, chunk)) return false;
            done += chunk;
        } else if (seg->type == SegType::Raid1) {
            const uint64_t in_ext = seg_lba % lv->extent_size;
            uint64_t take_secs = lv->extent_size - in_ext;
            if (seg_rem_secs < take_secs) take_secs = seg_rem_secs;
            const size_t chunk = (len - done) < take_secs * kLvmSectorSize
                ? (len - done) : static_cast<size_t>(take_secs * kLvmSectorSize);
            const size_t sub_n = slice_sg(segs, seg_count, done, chunk, sub, 16u);
            if (!sub_n) return false;
            if (!write) {
                bool ok = false;
                for (uint32_t i = 0; i < seg->leg_cnt; ++i) {
                    uint32_t pv_idx = kMissingPv;
                    uint64_t pv_sec = 0, run_secs = 0;
                    if (map_leg_sector(*lv, seg->leg_off + i, seg_lba, pv_idx, pv_sec, run_secs) &&
                        run_secs * kLvmSectorSize >= chunk &&
                        pv_direct_sg(ring, lv->pvs[pv_idx].src, false, pv_sec, sub, sub_n, chunk)) {
                        ok = true;
                        break;
                    }
                }
                if (!ok) return false;
            } else {
                uint32_t written = 0;
                for (uint32_t i = 0; i < seg->leg_cnt; ++i) {
                    uint32_t pv_idx = kMissingPv;
                    uint64_t pv_sec = 0, run_secs = 0;
                    if (map_leg_sector(*lv, seg->leg_off + i, seg_lba, pv_idx, pv_sec, run_secs) &&
                        run_secs * kLvmSectorSize >= chunk &&
                        pv_direct_sg(ring, lv->pvs[pv_idx].src, true, pv_sec, sub, sub_n, chunk)) {
                        ++written;
                    }
                }
                if (written == 0) return false;
            }
            done += chunk;
        } else {
            return false;
        }
    }
    return true;
}

bool lvm_io_direct_shm(BlkDev* self, abi::IoRing& ring, bool write, uint64_t sector,
                       uint32_t shm_id, uint32_t shm_offset, uint32_t byte_len) {
    auto* lv = reinterpret_cast<LvmDev*>(self);
    if (!shm_id || !byte_len || (byte_len & (kLvmSectorSize - 1u)) != 0 || sector >= lv->dev.sectors) return false;
    if (byte_len > (lv->dev.sectors - sector) * kLvmSectorSize) return false;

    uint32_t done = 0;
    while (done < byte_len) {
        const uint64_t lba = sector + done / kLvmSectorSize;
        const uint64_t le  = lba / lv->extent_size;
        const Segment* seg = find_segment(*lv, le);
        if (!seg || seg->leg_cnt == 0 || seg->type == SegType::Raid5) return false;

        const uint64_t seg_start_lba = seg->start_extent * lv->extent_size;
        const uint64_t seg_end_lba   = (seg->start_extent + seg->extent_count) * lv->extent_size;
        const uint64_t seg_lba       = lba - seg_start_lba;
        const uint64_t seg_rem_secs  = seg_end_lba - lba;

        if (seg->type == SegType::Linear) {
            uint32_t pv_idx = kMissingPv;
            uint64_t pv_sec = 0, run_secs = 0;
            if (!map_leg_sector(*lv, seg->leg_off, seg_lba, pv_idx, pv_sec, run_secs)) return false;
            const uint64_t take_secs = run_secs < seg_rem_secs ? run_secs : seg_rem_secs;
            const uint32_t chunk = (byte_len - done) < take_secs * kLvmSectorSize
                ? (byte_len - done) : static_cast<uint32_t>(take_secs * kLvmSectorSize);
            if (!pv_direct_shm(ring, lv->pvs[pv_idx].src, write, pv_sec, shm_id, shm_offset + done, chunk)) return false;
            done += chunk;
        } else if (seg->type == SegType::Striped || seg->type == SegType::Raid0) {
            const uint64_t sc = seg->stripe_count, ss = seg->stripe_size;
            if (sc == 0 || ss == 0 || sc > seg->leg_cnt) return false;
            const uint64_t stripe_num = seg_lba / ss;
            const uint64_t in_stripe  = seg_lba % ss;
            const uint32_t stripe_idx = static_cast<uint32_t>(stripe_num % sc);
            const uint64_t leg_lba    = (stripe_num / sc) * ss + in_stripe;
            uint32_t pv_idx = kMissingPv;
            uint64_t pv_sec = 0, run_secs = 0;
            if (!map_leg_sector(*lv, seg->leg_off + stripe_idx, leg_lba, pv_idx, pv_sec, run_secs)) return false;
            uint64_t take_secs = ss - in_stripe;
            if (run_secs < take_secs) take_secs = run_secs;
            if (seg_rem_secs < take_secs) take_secs = seg_rem_secs;
            const uint32_t chunk = (byte_len - done) < take_secs * kLvmSectorSize
                ? (byte_len - done) : static_cast<uint32_t>(take_secs * kLvmSectorSize);
            if (!pv_direct_shm(ring, lv->pvs[pv_idx].src, write, pv_sec, shm_id, shm_offset + done, chunk)) return false;
            done += chunk;
        } else if (seg->type == SegType::Raid1) {
            const uint64_t in_ext = seg_lba % lv->extent_size;
            uint64_t take_secs = lv->extent_size - in_ext;
            if (seg_rem_secs < take_secs) take_secs = seg_rem_secs;
            const uint32_t chunk = (byte_len - done) < take_secs * kLvmSectorSize
                ? (byte_len - done) : static_cast<uint32_t>(take_secs * kLvmSectorSize);
            if (!write) {
                bool ok = false;
                for (uint32_t i = 0; i < seg->leg_cnt; ++i) {
                    uint32_t pv_idx = kMissingPv;
                    uint64_t pv_sec = 0, run_secs = 0;
                    if (map_leg_sector(*lv, seg->leg_off + i, seg_lba, pv_idx, pv_sec, run_secs) &&
                        run_secs * kLvmSectorSize >= chunk &&
                        pv_direct_shm(ring, lv->pvs[pv_idx].src, false, pv_sec, shm_id, shm_offset + done, chunk)) {
                        ok = true;
                        break;
                    }
                }
                if (!ok) return false;
            } else {
                uint32_t written = 0;
                for (uint32_t i = 0; i < seg->leg_cnt; ++i) {
                    uint32_t pv_idx = kMissingPv;
                    uint64_t pv_sec = 0, run_secs = 0;
                    if (map_leg_sector(*lv, seg->leg_off + i, seg_lba, pv_idx, pv_sec, run_secs) &&
                        run_secs * kLvmSectorSize >= chunk &&
                        pv_direct_shm(ring, lv->pvs[pv_idx].src, true, pv_sec, shm_id, shm_offset + done, chunk)) {
                        ++written;
                    }
                }
                if (written == 0) return false;
            }
            done += chunk;
        } else {
            return false;
        }
    }
    return true;
}

bool lvm_sync(BlkDev* self, abi::IoRing& ring) {
    auto* lv = reinterpret_cast<LvmDev*>(self);
    bool ok = true;
    for (size_t i = 0; i < lv->pvs.size(); ++i) {
        if (!lv->pvs[i].present) continue;
        BlkDev* d = lv->pvs[i].src.dev;
        if (d && d->sync && !d->sync(d, ring)) ok = false;
    }
    return ok;
}

void lvm_release(BlkDev* self, abi::IoRing&) {
    usr::destroy(reinterpret_cast<LvmDev*>(self));
}

// --- VG Assembly ---

bool is_internal_lv(const ParsedLv& lv) {
    if (str_contains(lv.name, "_rmeta_") || str_contains(lv.name, "_rimage_") ||
        str_contains(lv.name, "_mimage_") || str_contains(lv.name, "_mlog")) {
        return true;
    }
    return lv.has_status && !lv.visible;
}

int32_t find_parsed_pv(const ParsedVg& vg, const char* name) {
    for (size_t i = 0; i < vg.pvs.size(); ++i) {
        if (str_eq(vg.pvs[i].name, name)) return static_cast<int32_t>(i);
    }
    return -1;
}

const ParsedLv* find_parsed_lv(const ParsedVg& vg, const char* name) {
    for (size_t i = 0; i < vg.lvs.size(); ++i) {
        if (str_eq(vg.lvs[i].name, name)) return &vg.lvs[i];
    }
    return nullptr;
}

// Populate `lv.runs` for a single leg reference (either a direct PV name or a linear sub-LV like `<lv>_rimage_0`).
// Returns true if at least one extent run backed by a present PV was added.
bool resolve_leg_runs(const ParsedVg& vg, LvmDev& lv, const ParsedLegRef& ref, uint64_t leg_extents, bool& all_present) {
    const int32_t pv_idx = find_parsed_pv(vg, ref.target);
    if (pv_idx >= 0) {
        const uint32_t idx = static_cast<uint32_t>(pv_idx);
        const bool present = idx < lv.pvs.size() && lv.pvs[idx].present;
        if (!present) all_present = false;
        return lv.runs.push(ExtRun{0, leg_extents, idx, ref.offset}) && present;
    }

    const ParsedLv* sub = find_parsed_lv(vg, ref.target);
    if (!sub || sub->seg_cnt == 0) {
        all_present = false;
        return false;
    }

    bool any_present = false;
    for (uint32_t s = 0; s < sub->seg_cnt; ++s) {
        const ParsedSeg& sseg = vg.segs[sub->seg_off + s];
        if (!sseg.supported || sseg.type != SegType::Linear || sseg.leg_cnt == 0) {
            all_present = false;
            return false;
        }
        const ParsedLegRef& sref = vg.leg_refs[sseg.leg_off];
        const int32_t spv = find_parsed_pv(vg, sref.target);
        if (spv < 0) {
            all_present = false;
            return false;
        }
        if (sseg.start_extent + sseg.extent_count <= ref.offset) continue;
        const uint64_t clip = (sseg.start_extent < ref.offset) ? (ref.offset - sseg.start_extent) : 0;
        const uint64_t start_e = (sseg.start_extent + clip) - ref.offset;
        const uint64_t count_e = sseg.extent_count - clip;
        const uint32_t idx = static_cast<uint32_t>(spv);
        const bool present = idx < lv.pvs.size() && lv.pvs[idx].present;
        if (present) any_present = true;
        else all_present = false;
        if (!lv.runs.push(ExtRun{start_e, count_e, idx, sref.offset + clip})) return false;
    }
    return any_present;
}

const char* seg_type_name(SegType t) {
    switch (t) {
    case SegType::Linear:  return "linear";
    case SegType::Striped: return "striped";
    case SegType::Raid0:   return "raid0";
    case SegType::Raid1:   return "raid1";
    case SegType::Raid5:   return "raid5";
    }
    return "unknown";
}

LvmDev* assemble_lv(const ParsedVg& vg, const ParsedLv& plv, const usr::Vec<DiscoveredPv>& found_pvs) {
    if (plv.seg_cnt == 0) return nullptr;

    LvmDev* lv = usr::make<LvmDev>();
    if (!lv) return nullptr;

    copy_str(lv->vg_name, sizeof(lv->vg_name), vg.name, usr::cstr_len(vg.name));
    copy_str(lv->lv_name, sizeof(lv->lv_name), plv.name, usr::cstr_len(plv.name));
    (void)usr::fmt_buf(lv->name_buf, "lvm:%s-%s", lv->vg_name, lv->lv_name);
    lv->extent_size = vg.extent_size;

    // Bind VG physical volumes to discovered PvSources by normalized UUID.
    bool any_writable = false;
    for (size_t i = 0; i < vg.pvs.size(); ++i) {
        BoundPv bpv{};
        for (size_t j = 0; j < found_pvs.size(); ++j) {
            if (str_eq(vg.pvs[i].uuid, found_pvs[j].uuid)) {
                bpv.src = found_pvs[j].src;
                bpv.pe_start = vg.pvs[i].has_pe_start ? vg.pvs[i].pe_start : found_pvs[j].pe_start;
                bpv.present = true;
                if (bpv.src.dev && bpv.src.dev->write_sector) any_writable = true;
                break;
            }
        }
        if (!lv->pvs.push(bpv)) {
            usr::destroy(lv);
            return nullptr;
        }
    }

    uint64_t total_extents = 0;
    for (uint32_t s = 0; s < plv.seg_cnt; ++s) {
        const ParsedSeg& ps = vg.segs[plv.seg_off + s];
        if (!ps.supported || ps.extent_count == 0 || ps.leg_cnt == 0) {
            usr::destroy(lv);
            return nullptr;
        }

        Segment seg{};
        seg.start_extent = ps.start_extent;
        seg.extent_count = ps.extent_count;
        seg.type         = ps.type;
        seg.raid5_layout = ps.raid5_layout;
        seg.stripe_count = ps.stripe_count ? ps.stripe_count : ps.leg_cnt;
        seg.stripe_size  = ps.stripe_size;
        seg.leg_off      = static_cast<uint32_t>(lv->legs.size());

        if ((seg.type == SegType::Striped || seg.type == SegType::Raid0) &&
            (seg.stripe_size == 0 || seg.stripe_count == 0 || seg.stripe_count > ps.leg_cnt)) {
            usr::destroy(lv);
            return nullptr;
        }
        if (seg.type == SegType::Raid5 &&
            (seg.stripe_size == 0 || seg.stripe_count < 3u || seg.stripe_count > ps.leg_cnt)) {
            usr::destroy(lv);
            return nullptr;
        }

        uint64_t leg_extents = seg.extent_count;
        if (seg.type == SegType::Striped || seg.type == SegType::Raid0) {
            leg_extents = (seg.extent_count + seg.stripe_count - 1u) / seg.stripe_count;
        } else if (seg.type == SegType::Raid5) {
            const uint64_t data_disks = seg.stripe_count - 1u;
            leg_extents = (seg.extent_count + data_disks - 1u) / data_disks;
        }

        uint32_t healthy_legs = 0;
        bool all_legs_present = true;
        for (uint32_t l = 0; l < ps.leg_cnt; ++l) {
            Leg leg{};
            leg.run_off = static_cast<uint32_t>(lv->runs.size());
            bool leg_all_present = true;
            if (resolve_leg_runs(vg, *lv, vg.leg_refs[ps.leg_off + l], leg_extents, leg_all_present) && leg_all_present) {
                ++healthy_legs;
            } else {
                all_legs_present = false;
            }
            leg.run_cnt = static_cast<uint32_t>(lv->runs.size()) - leg.run_off;
            if (!lv->legs.push(leg)) {
                usr::destroy(lv);
                return nullptr;
            }
        }
        seg.leg_cnt = static_cast<uint32_t>(lv->legs.size()) - seg.leg_off;

        // Linear, striped, and raid0 require all legs; raid1 needs >= 1 healthy leg;
        // raid5 tolerates at most 1 missing leg.
        bool seg_ok = false;
        if (seg.type == SegType::Raid1) {
            seg_ok = (healthy_legs >= 1u);
        } else if (seg.type == SegType::Raid5) {
            seg_ok = (healthy_legs + 1u >= seg.stripe_count);
        } else {
            seg_ok = all_legs_present;
        }
        if (!seg_ok) {
            usr::destroy(lv);
            return nullptr;
        }
        if (!all_legs_present) lv->degraded = true;

        if (!lv->segs.push(seg)) {
            usr::destroy(lv);
            return nullptr;
        }
        if (seg.start_extent + seg.extent_count > total_extents) {
            total_extents = seg.start_extent + seg.extent_count;
        }
    }

    if (total_extents == 0) {
        usr::destroy(lv);
        return nullptr;
    }

    bool has_raid5 = false;
    for (size_t i = 0; i < lv->segs.size(); ++i) {
        if (lv->segs[i].type == SegType::Raid5) has_raid5 = true;
    }
    bool all_pvs_sg = !has_raid5;
    bool all_pvs_shm = !has_raid5;
    bool any_pv_dma32 = false;
    bool any_pv_present = false;
    for (size_t i = 0; i < lv->pvs.size(); ++i) {
        if (!lv->pvs[i].present || !lv->pvs[i].src.dev) continue;
        any_pv_present = true;
        if (!lv->pvs[i].src.dev->io_direct_sg) all_pvs_sg = false;
        if (!lv->pvs[i].src.dev->io_direct_shm) all_pvs_shm = false;
        if (lv->pvs[i].src.dev->dma32) any_pv_dma32 = true;
    }

    lv->dev.name           = lv->name_buf;
    lv->dev.sector_size    = kLvmSectorSize;
    lv->dev.max_copy_bytes = 65536u;
    lv->dev.max_dma_bytes  = 65536u;
    lv->dev.dma32          = any_pv_dma32;
    lv->dev.sectors        = total_extents * lv->extent_size;
    lv->dev.read_sector    = lvm_read_sector;
    lv->dev.write_sector   = any_writable ? lvm_write_sector : nullptr;
    lv->dev.io_direct_sg   = (any_pv_present && all_pvs_sg) ? lvm_io_direct_sg : nullptr;
    lv->dev.io_direct_shm  = (any_pv_present && all_pvs_shm) ? lvm_io_direct_shm : nullptr;
    lv->dev.sync           = lvm_sync;
    lv->dev.release        = lvm_release;
    return lv;
}

} // namespace

size_t discover_lvm2(abi::IoRing& ring, const PvSource* pvs, size_t pv_count,
                     usr::Vec<BlkDev*>& out_lvs,
                     const char* const* existing_names, size_t existing_count) {
    if (!pvs || pv_count == 0) return 0;

    usr::Vec<DiscoveredPv> found_pvs;
    for (size_t i = 0; i < pv_count; ++i) {
        if (!pvs[i].dev || pvs[i].sector_count == 0) continue;
        DiscoveredPv dpv{};
        if (!probe_pv_label(ring, pvs[i], dpv)) continue;

        bool dup = false;
        for (size_t j = 0; j < found_pvs.size(); ++j) {
            if (str_eq(found_pvs[j].uuid, dpv.uuid)) {
                dup = true;
                break;
            }
        }
        if (!dup) (void)found_pvs.push(dpv);
    }
    if (found_pvs.empty()) return 0;

    // Parse VG metadata from each PV's MDA(s), retaining the highest seqno per VG.
    usr::Vec<ParsedVg*> vgs;
    usr::Vec<char> mda_text;
    for (size_t i = 0; i < found_pvs.size(); ++i) {
        const DiscoveredPv& dpv = found_pvs[i];
        for (uint32_t m = 0; m < dpv.mda_count; ++m) {
            if (!read_mda_text(ring, dpv.src, dpv.mdas[m], mda_text)) continue;

            ParsedVg* parsed = usr::make<ParsedVg>();
            if (!parsed) continue;
            Parser parser(mda_text.data(), mda_text.size());
            if (!parser.parse_vg(*parsed)) {
                usr::destroy(parsed);
                continue;
            }

            // Deduplicate by VG name/id, keeping the highest seqno.
            size_t existing = vgs.size();
            for (size_t k = 0; k < vgs.size(); ++k) {
                const bool same_id = parsed->id[0] && vgs[k]->id[0] && str_eq(vgs[k]->id, parsed->id);
                if (same_id || str_eq(vgs[k]->name, parsed->name)) {
                    existing = k;
                    break;
                }
            }
            if (existing < vgs.size()) {
                if (parsed->seqno > vgs[existing]->seqno) {
                    usr::destroy(vgs[existing]);
                    vgs[existing] = parsed;
                } else {
                    usr::destroy(parsed);
                }
            } else {
                if (!vgs.push(parsed)) usr::destroy(parsed);
            }
        }
    }

    size_t added = 0;
    for (size_t v = 0; v < vgs.size(); ++v) {
        const ParsedVg& vg = *vgs[v];
        for (size_t l = 0; l < vg.lvs.size(); ++l) {
            const ParsedLv& plv = vg.lvs[l];
            if (is_internal_lv(plv)) continue;

            // Skip LVs that are already registered (e.g. during hot-plug rescans).
            char cand_name[104]{};
            (void)usr::fmt_buf(cand_name, "lvm:%s-%s", vg.name, plv.name);
            bool already_exists = false;
            for (size_t e = 0; e < existing_count && existing_names; ++e) {
                if (existing_names[e] && str_eq(existing_names[e], cand_name)) {
                    already_exists = true;
                    break;
                }
            }
            if (!already_exists) {
                for (size_t e = 0; e < out_lvs.size(); ++e) {
                    if (out_lvs[e] && out_lvs[e]->name && str_eq(out_lvs[e]->name, cand_name)) {
                        already_exists = true;
                        break;
                    }
                }
            }
            if (already_exists) continue;

            LvmDev* lv = assemble_lv(vg, plv, found_pvs);
            if (!lv) continue;

            if (!out_lvs.push(&lv->dev)) {
                usr::destroy(lv);
                continue;
            }
            ++added;
            const uint32_t mb = static_cast<uint32_t>((lv->dev.sectors * kLvmSectorSize) / (1024u * 1024u));
            usr::KlogLine log(ring);
            log.s("lvm2: ").s(lv->name_buf).s(" (").s(seg_type_name(lv->segs[0].type))
               .s(", ").u(mb).s(" MiB)");
            if (lv->degraded) log.s(" (degraded)");
        }
    }

    for (size_t v = 0; v < vgs.size(); ++v) usr::destroy(vgs[v]);
    return added;
}

bool is_lvm_dev(const BlkDev* dev) {
    return dev && dev->read_sector == lvm_read_sector;
}

bool lvm_uses(const BlkDev* dev, const BlkDev* pv) {
    if (!is_lvm_dev(dev)) return false;
    for (const BoundPv& p : reinterpret_cast<const LvmDev*>(dev)->pvs) if (p.present && p.src.dev == pv) return true;
    return false;
}

bool resync_lvm_lv(BlkDev* dev, abi::IoRing& ring) {
    if (!is_lvm_dev(dev)) return false;
    auto* lv = reinterpret_cast<LvmDev*>(dev);

    uint8_t buf[kLvmSectorSize];
    uint8_t xor_tmp[kLvmSectorSize];

    for (size_t s = 0; s < lv->segs.size(); ++s) {
        const Segment& seg = lv->segs[s];
        const uint64_t seg_secs = seg.extent_count * lv->extent_size;

        if (seg.type == SegType::Raid1) {
            for (uint64_t sec = 0; sec < seg_secs; ++sec) {
                uint32_t src_leg = seg.leg_cnt;
                for (uint32_t i = 0; i < seg.leg_cnt; ++i) {
                    if (leg_io_bytes(*lv, ring, seg.leg_off + i, false, sec, 0, buf, kLvmSectorSize)) {
                        src_leg = i;
                        break;
                    }
                }
                if (src_leg == seg.leg_cnt) return false;

                for (uint32_t i = 0; i < seg.leg_cnt; ++i) {
                    if (i == src_leg) continue;
                    uint32_t pv_idx = kMissingPv;
                    uint64_t pv_sec = 0;
                    uint64_t run_secs = 0;
                    if (!map_leg_sector(*lv, seg.leg_off + i, sec, pv_idx, pv_sec, run_secs)) continue;
                    if (!pv_io_bytes(ring, lv->pvs[pv_idx].src, true, pv_sec * kLvmSectorSize, buf, kLvmSectorSize)) {
                        return false;
                    }
                }
            }
        } else if (seg.type == SegType::Raid5) {
            const uint32_t n_disks = seg.stripe_count;
            const uint64_t ss = seg.stripe_size;
            if (n_disks < 3u || ss == 0 || n_disks > seg.leg_cnt) return false;
            const uint32_t data_disks = n_disks - 1u;
            const uint64_t leg_secs = (seg_secs + data_disks - 1u) / data_disks;

            for (uint64_t leg_lba = 0; leg_lba < leg_secs; ++leg_lba) {
                const uint64_t stripe_row = leg_lba / ss;
                const uint32_t parity_disk = raid5_parity_disk(seg.raid5_layout, n_disks, stripe_row);

                // Read all N-1 data legs; if one data leg fails to read, reconstruct it from the other N-1 legs.
                __builtin_memset(buf, 0, kLvmSectorSize);
                uint32_t failed_data_leg = n_disks;
                uint32_t failed_count = 0;
                for (uint32_t i = 0; i < n_disks; ++i) {
                    if (i == parity_disk) continue;
                    if (leg_io_bytes(*lv, ring, seg.leg_off + i, false, leg_lba, 0, xor_tmp, kLvmSectorSize)) {
                        xor_bytes(buf, xor_tmp, kLvmSectorSize);
                    } else {
                        failed_data_leg = i;
                        ++failed_count;
                    }
                }

                if (failed_count == 0) {
                    // All data legs readable: write recomputed parity to the parity leg if present.
                    uint32_t pv_idx = kMissingPv;
                    uint64_t pv_sec = 0;
                    uint64_t run_secs = 0;
                    if (map_leg_sector(*lv, seg.leg_off + parity_disk, leg_lba, pv_idx, pv_sec, run_secs)) {
                        if (!pv_io_bytes(ring, lv->pvs[pv_idx].src, true, pv_sec * kLvmSectorSize, buf, kLvmSectorSize)) {
                            return false;
                        }
                    }
                } else if (failed_count == 1u) {
                    // Single data leg unreadable: XOR in parity to reconstruct it, then write back if present.
                    if (!leg_io_bytes(*lv, ring, seg.leg_off + parity_disk, false, leg_lba, 0, xor_tmp, kLvmSectorSize)) {
                        return false;
                    }
                    xor_bytes(buf, xor_tmp, kLvmSectorSize);
                    uint32_t pv_idx = kMissingPv;
                    uint64_t pv_sec = 0;
                    uint64_t run_secs = 0;
                    if (map_leg_sector(*lv, seg.leg_off + failed_data_leg, leg_lba, pv_idx, pv_sec, run_secs)) {
                        if (!pv_io_bytes(ring, lv->pvs[pv_idx].src, true, pv_sec * kLvmSectorSize, buf, kLvmSectorSize)) {
                            return false;
                        }
                    }
                } else {
                    return false;
                }
            }
        }
    }

    return lvm_sync(dev, ring);
}

} // namespace blk
