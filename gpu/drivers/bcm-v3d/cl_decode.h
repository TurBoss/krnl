// Broadcom V3D 4.2 and 7.1 control list decoder, dumper and validator
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "cl.h"
#include "core/vec.h"

namespace fb::v3d::cl {

// Little-endian bit field of a packet payload (the bytes after the opcode)
constexpr uint64_t get_bits(const uint8_t* b, uint32_t at, uint32_t width) {
    uint64_t v = 0;
    for (uint32_t i = 0; i < width;) {
        const uint32_t bit = at + i, sh = bit % 8;
        const uint32_t take = width - i < 8 - sh ? width - i : 8 - sh;
        v |= uint64_t{(b[bit / 8] >> sh) & ((1u << take) - 1)} << i;
        i += take;
    }
    return v;
}

// One packet of a list: at is its offset, p its opcode byte
struct Packet {
    uint32_t at = 0, len = 0;
    uint8_t op = 0;
    const uint8_t* p = nullptr;
    uint64_t get(uint32_t start, uint32_t width) const { return get_bits(p + 1, start, width); }
};

enum class WalkStatus : uint8_t { kEnd, kStopped, kUnknownOp, kTruncated };
struct WalkResult {
    WalkStatus status = WalkStatus::kEnd;
    uint32_t at = 0; // offset of the packet that ended the walk, or n
};

// Calls visit(const Packet&) for every packet of bytes[0, n); visit returns false to stop
template <class Visit> WalkResult walk(uint32_t ver, const uint8_t* bytes, size_t n, Visit&& visit) {
    for (size_t at = 0; at < n;) {
        Packet pk;
        pk.at = static_cast<uint32_t>(at), pk.op = bytes[at], pk.p = bytes + at, pk.len = length(ver, pk.op);
        if (!pk.len) return {WalkStatus::kUnknownOp, pk.at};
        if (n - at < pk.len) return {WalkStatus::kTruncated, pk.at};
        if (!visit(static_cast<const Packet&>(pk))) return {WalkStatus::kStopped, pk.at};
        at += pk.len;
    }
    return {WalkStatus::kEnd, static_cast<uint32_t>(n)};
}

// Field kinds of the packet descriptions
enum class Kind : uint8_t {
    kUint, kBool, kInt, kAddr, kFloat, kF187,
    kMinus1, // stored value plus one
    kFix8,   // unsigned fixed point, 8 fraction bits
};
struct FieldDesc {
    const char* name;
    uint8_t start, width;
    Kind kind;
};
struct PacketDesc {
    uint8_t op, min_ver, max_ver; // versions 0..255 when unbounded
    int8_t sub;                   // sub-id of Tile Rendering Mode Cfg, -1 otherwise
    char cl;                      // 'B' binning only, 'R' rendering only, 0 both
    const char* name;
    const FieldDesc* fields;
    uint8_t nfields;
};

// Tile Rendering Mode Cfg variants
enum class RenderSub : uint8_t { kCommon, kColor42, kZsClear, kRtPart1, kRtPart2, kRtPart3, kInvalid };
RenderSub render_sub(uint32_t ver, const uint8_t* pkt);

// Description of the packet at pkt, nullptr for unknown opcodes and sub-ids
const PacketDesc* describe(uint32_t ver, const uint8_t* pkt);
// All descriptions, sorted by opcode
const PacketDesc* packet_descs(size_t* n);
const char* packet_name(uint32_t ver, const uint8_t* pkt);

// Decoded value of a named field: integer kinds in u (kInt sign-extended, kAddr the full address), floats in f
struct FieldValue {
    uint64_t u = 0;
    float f = 0;
    Kind kind = Kind::kUint;
};
bool field(uint32_t ver, const uint8_t* pkt, const char* name, FieldValue& v);

// Bytes per pixel of an Output Image Format in memory, 0 when not known
uint32_t image_format_bytes(uint32_t ver, uint32_t format);

// Decoders into the encoder structs; false when pkt is not that packet. Fields the version lacks are left alone.
bool decode(uint32_t ver, const uint8_t* pkt, BinCfg& c);
bool decode(uint32_t ver, const uint8_t* pkt, RenderCfg& c);
bool decode(uint32_t ver, const uint8_t* pkt, SupertileCfg& c);
bool decode(uint32_t ver, const uint8_t* pkt, TileIo& t, bool* store = nullptr);
bool decode(uint32_t ver, const uint8_t* pkt, CfgBits& c);
bool decode(uint32_t ver, const uint8_t* pkt, Blend& b);
bool decode(uint32_t ver, const uint8_t* pkt, Stencil& s);
// 4.2 render target formats (sub-id 1) into rt[0..3]
bool decode_color42(const uint8_t* pkt, RtCfg rt[4]);
// One render target or clear colour part into rt; index receives its render target number
bool decode_rt(uint32_t ver, const uint8_t* pkt, uint32_t& index, RtCfg& rt);

struct ZsClear { float z = 0; uint32_t stencil = 0; };
struct InitialBlock { uint32_t size = 0; bool chained = false; };
struct TileListBase { uint32_t addr = 0, set = 0; };
struct Coords { uint32_t x = 0, y = 0; }; // Tile Coordinates and Supertile Coordinates
struct GenericTileList { uint32_t start = 0, end = 0; };
struct PrimListFormat { uint32_t type = 0; bool strip_fan = false; };
struct ClearTiles { bool rts = false, zs = false; }; // 7.1: render targets only
struct ViewportOffset { float x = 0, y = 0; };       // pixels
struct ClipperXy { float half_w = 0, half_h = 0; };  // pixels
struct ClipperZ { float scale = 0, offset = 0; bool no_guardband = false; };
struct ZMinMax { float min = 0, max = 0; };
struct ClipWindow { uint32_t x = 0, y = 0, w = 0, h = 0; };
struct DepthOffset { float factor = 0, units = 0, limit = 0; };
struct VaryingFlags { uint32_t offset = 0, lower = 0, higher = 0, flags = 0; };
struct SampleState { uint32_t mask = 0; float coverage = 0; };
struct VcmCacheSize { uint32_t bin = 0, render = 0; };
struct ShaderState { uint32_t addr = 0, attrs = 0; };
struct Draw {
    uint32_t mode = 0, index_type = 0, count = 0, instances = 1;
    uint32_t first = 0; // first vertex, or byte offset into the index buffer
    uint32_t instance_id = 0;
    bool indexed = false, restart = false;
};
struct IndexBuffer { uint32_t addr = 0, size = 0; };
struct BaseVertex { uint32_t base_vertex = 0, base_instance = 0; };

bool decode(uint32_t ver, const uint8_t* pkt, ZsClear& v);
bool decode(uint32_t ver, const uint8_t* pkt, InitialBlock& v);
bool decode(uint32_t ver, const uint8_t* pkt, TileListBase& v);
bool decode(uint32_t ver, const uint8_t* pkt, Coords& v);
bool decode(uint32_t ver, const uint8_t* pkt, GenericTileList& v);
bool decode(uint32_t ver, const uint8_t* pkt, PrimListFormat& v);
bool decode(uint32_t ver, const uint8_t* pkt, ClearTiles& v);
bool decode(uint32_t ver, const uint8_t* pkt, ViewportOffset& v);
bool decode(uint32_t ver, const uint8_t* pkt, ClipperXy& v);
bool decode(uint32_t ver, const uint8_t* pkt, ClipperZ& v);
bool decode(uint32_t ver, const uint8_t* pkt, ZMinMax& v);
bool decode(uint32_t ver, const uint8_t* pkt, ClipWindow& v);
bool decode(uint32_t ver, const uint8_t* pkt, DepthOffset& v);
bool decode(uint32_t ver, const uint8_t* pkt, VaryingFlags& v);
bool decode(uint32_t ver, const uint8_t* pkt, SampleState& v);
bool decode(uint32_t ver, const uint8_t* pkt, VcmCacheSize& v);
bool decode(uint32_t ver, const uint8_t* pkt, ShaderState& v);
bool decode(uint32_t ver, const uint8_t* pkt, Draw& v);
bool decode(uint32_t ver, const uint8_t* pkt, IndexBuffer& v);
bool decode(uint32_t ver, const uint8_t* pkt, BaseVertex& v);

// Text listing of bytes[0, n), one packet per line at gpu + offset; returns the length written to out
size_t dump(uint32_t ver, const uint8_t* bytes, size_t n, char* out, size_t cap, uint32_t gpu = 0);
// One packet without line end
size_t dump_packet(uint32_t ver, const uint8_t* pkt, char* out, size_t cap);

// Validator checks; rule_info() tells whether a rule is an error or a warning
enum class Rule : uint8_t {
    kUnknownOp, kTruncated, kBadSubId, kBadValue, kUnmapped, kUnreadable, kNoEnd, kAfterEnd, kBranchLoop,
    kNotFollowed, kWrongList, kReturnOutside, kSizeUnknown, kTileListEnd,
    kBinNoCfg, kBinLayersLate, kBinNoStart, kBinCfgLate, kDrawNoShader, kDrawNoIndexBuffer, kIndexRange,
    kRcfgCommonFirst, kRcfgAfterZs, kRcfgNoZs, kRcfgLate, kRtRange,
    kNoInitialBlock, kNoSupertileCfg, kNoTileListBase, kNoGenericTileList, kBaseOrder,
    kTileOutside, kLoadAfterEol, kStoreBeforeEol, kTileNotEnded, kGfxh1742,
    kSupertileLimit, kSupertileRange, kSupertileCfg,
    kBlockSizeMismatch, kFrameMismatch,
    kCount
};
struct RuleInfo {
    bool error;
    const char* text;
};
const RuleInfo& rule_info(Rule r);

struct Issue {
    uint32_t at = 0;            // GPU address of the packet, or of the list's last packet
    uint8_t op = 0;
    bool list = false;          // the issue concerns the whole list, not packet op
    Rule rule = Rule::kCount;
    uint32_t addr = 0, bytes = 0; // memory range of kUnmapped, else a detail value in addr
};
struct Report {
    gpu::Vec<Issue> issues;
    uint32_t errors = 0, warnings = 0;
    bool oom = false;
    bool has(Rule r) const;
    void clear() { issues.clear(), errors = warnings = 0, oom = false; }
};
size_t format(const Issue& i, char* out, size_t cap);

// GPU memory as the job sees it. mapped() decides the address checks (all mapped when null); read() is optional
// and lets the validator follow branches, sub-lists, the generic tile list and the shader state records.
struct Memory {
    void* ctx = nullptr;
    bool (*mapped)(void* ctx, uint32_t addr, uint32_t bytes, bool write) = nullptr;
    // CPU view of addr and the bytes readable there, nullptr if none
    const uint8_t* (*read)(void* ctx, uint32_t addr, uint32_t* avail) = nullptr;
};
// A list as handed to the hardware: first segment cpu/gpu/bytes, executed until end (0: gpu + bytes)
struct List {
    const uint8_t* cpu = nullptr;
    uint32_t gpu = 0, bytes = 0, end = 0;
};
enum class ListKind : uint8_t { kBin, kRender };

// Values a list sets that the other list of the job has to agree with
struct ListSummary {
    bool bin_cfg = false, render_cfg = false, initial_block = false;
    BinCfg bin;
    RenderCfg render;
    InitialBlock block;
};

// Appends issues to r; true when it found no errors
bool validate(uint32_t ver, ListKind kind, const List& l, const Memory& m, Report& r, ListSummary* sum = nullptr);
// Both lists of a job and their agreement
bool validate_job(uint32_t ver, const List& bin, const List& render, const Memory& m, Report& r);

} // namespace fb::v3d::cl
