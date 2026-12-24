// Self-checks of the AGX firmware structure model against facts stated in m1n1 2.0.1
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "fw_model.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <set>

using namespace agx_model;

namespace {

int g_pass, g_fail;

void check(bool ok, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
void check(bool ok, const char* fmt, ...)
{
    if (ok) {
        g_pass++;
        return;
    }
    g_fail++;
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "FAIL: ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
}

// Ver.MATRIX rows used below
enum { V12_1, V12_3, V12_4, V13_0B4, V13_0B5, V13_0B6, V13_2, V13_3, V13_5B4, V13_5, V14_7 };
enum { G13, G14, G14X, G15, G15X };

const V kVs[] = {V::k12_3, V::k12_4, V::k13_5};
const G kGs[] = {G::k13, G::k14, G::k14x};
const char* const kVn[] = {"V12_3", "V12_4", "V13_5"};
const char* const kGn[] = {"G13", "G14", "G14X"};

Layout lay(const char* cls, int v, int g)
{
    Layout l;
    check(layout_matrix(cls, v, g, l), "layout %s v%d g%d", cls, v, g);
    return l;
}

uint32_t size_of(const char* cls, int v, int g)
{
    return lay(cls, v, g).size;
}

uint32_t off(const char* cls, int v, int g, const char* path)
{
    Layout l = lay(cls, v, g);
    Field f;
    if (!span(l, path, f)) {
        check(false, "%s.%s missing at v%d g%d", cls, path, v, g);
        return ~0u;
    }
    return f.offset;
}

void expect_size(const char* cls, int v, int g, uint32_t want, const char* src)
{
    uint32_t s = size_of(cls, v, g);
    check(s == want, "%s v%d g%d size %#x, m1n1 %s states %#x", cls, v, g, s, src, want);
}

void expect_off(const char* cls, int v, int g, const char* path, uint32_t want, const char* src)
{
    uint32_t o = off(cls, v, g, path);
    check(o == want, "%s.%s v%d g%d at %#x, m1n1 %s gives %#x", cls, path, v, g, o, src, want);
}

// Every class on every supported version: leaves contiguous, no gaps or overlaps, unique paths
void check_structure()
{
    for (const std::string& c : class_names()) {
        for (int vi = 0; vi < 3; vi++) {
            for (int gi = 0; gi < 3; gi++) {
                Layout l;
                check(layout(c, kVs[vi], kGs[gi], l), "layout %s", c.c_str());
                std::set<std::string> paths;
                bool uniq = true;
                for (const Field& f : l.fields)
                    uniq &= paths.insert(f.path).second;
                check(uniq, "%s %s %s: duplicate paths", c.c_str(), kVn[vi], kGn[gi]);
                bool regmap = c.find("Fields") != std::string::npos || c.find("Map") != std::string::npos;
                if (regmap) {
                    bool inside = true;
                    for (const Field& f : l.fields)
                        inside &= f.offset + f.size <= l.size;
                    check(inside, "%s: register beyond _SIZE", c.c_str());
                    continue;
                }
                uint32_t pos = 0;
                bool contiguous = true;
                for (const Field& f : l.fields) {
                    contiguous &= f.offset == pos && f.size > 0;
                    pos = f.offset + f.size;
                }
                check(contiguous && pos == l.size, "%s %s %s: leaves not packed (end %#x, size %#x)", c.c_str(),
                      kVn[vi], kGn[gi], pos, l.size);
            }
        }
        // every Ver condition of every class must parse on the whole matrix
        for (int v = V12_1; v <= V14_7; v++)
            for (int g = G13; g <= G15X; g++) {
                Layout l;
                layout_matrix(c, v, g, l);
            }
    }
    Layout l;
    check(!layout("NoSuchClass", V::k13_5, G::k13, l), "unknown class rejected");
    check(!layout_matrix("Start3DCmd", 11, 0, l), "matrix row out of range rejected");
}

// A field named unk_<hex> / pad_<hex> / unkptr_<hex> / unkpad_<hex> at top level: the offset it names
bool named_offset(const std::string& path, uint32_t& out)
{
    static const char* const pre[] = {"unk_", "pad_", "unkptr_", "unkpad_"};
    if (path.find_first_of(".[#") != std::string::npos)
        return false;
    for (const char* p : pre) {
        size_t n = strlen(p);
        if (path.compare(0, n, p) != 0 || path.size() == n)
            continue;
        const char* s = path.c_str() + n;
        char* end;
        unsigned long v = strtoul(s, &end, 16);
        if (*end != '\0')
            return false;
        out = (uint32_t)v;
        return true;
    }
    return false;
}

// Offsets the m1n1 field names encode, for the version that named them. except lists the names that
// disagree in m1n1 itself (documented in the report); they must keep disagreeing.
struct NameCheck {
    const char* cls;
    int v, g;
    const char* prefix; // nested member whose leaves carry absolute names, or nullptr for the top level
    std::vector<const char*> except;
};

void check_names()
{
    const NameCheck list[] = {
        {"BufferManagerMisc", V12_3, G13, nullptr, {}},
        {"BufferManagerInfo", V12_3, G13, nullptr, {}},
        {"BufferManagerInfo", V13_5, G14X, nullptr, {}},
        {"Start3DStorePipelineBinding", V12_3, G13, nullptr, {}},
        {"Start3DStruct1", V12_3, G13, nullptr, {}},
        {"Start3DStruct2", V12_3, G13, nullptr, {}},
        {"BufferThing", V12_3, G13, nullptr, {}},
        {"BufferThing", V13_5, G13, nullptr, {"unk_28", "unk_2c", "unk_30", "unk_38"}},
        {"Start3DStruct6", V12_3, G13, nullptr, {}},
        {"Start3DStruct7", V12_3, G13, nullptr, {}},
        {"Attachment", V12_3, G13, nullptr, {}},
        {"Start3DCmd", V12_3, G13, nullptr, {}},
        {"Start3DCmd", V13_0B4, G13, nullptr, {}},
        {"Finalize3DCmd", V12_3, G13, nullptr, {}},
        {"Finalize3DCmd", V13_0B4, G13, nullptr, {}},
        {"TilingParameters", V12_3, G13, nullptr, {}},
        {"StartTACmdStruct2", V12_3, G13, nullptr, {}},
        {"StartTACmd", V12_3, G13, nullptr, {}},
        {"StartTACmd", V13_5, G13, nullptr, {"unk_178"}},
        {"FinalizeTACmd", V12_3, G13, nullptr, {}},
        {"FinalizeTACmd", V13_5, G13, nullptr, {}},
        {"JobMeta", V12_3, G13, nullptr, {}},
        {"EncoderParams", V12_3, G13, nullptr, {"unk_1c"}},
        {"ComputeInfo", V12_3, G13, nullptr, {}},
        {"ComputeInfo2", V12_3, G13, nullptr, {}},
        {"StartComputeCmd", V12_3, G13, nullptr, {}},
        {"StartComputeCmd", V13_5, G13, nullptr, {}},
        {"FinalizeComputeCmd", V12_3, G13, nullptr, {}},
        {"EndCmd", V12_3, G13, nullptr, {}},
        {"TimestampCmd", V12_3, G13, nullptr, {}},
        {"WaitForInterruptCmd", V12_3, G13, nullptr, {}},
        {"Write32Cmd", V12_3, G13, nullptr, {}},
        {"Write64Cmd", V12_3, G13, nullptr, {}},
        {"WorkCommandInitBM", V12_3, G13, nullptr, {}},
        {"EventControl", V12_3, G13, nullptr, {}},
        {"EventControl", V13_5, G14X, nullptr, {}},
        {"WorkCommandCP", V12_3, G13, nullptr, {"unk_2c", "pad_2d9"}},
        {"WorkCommand1_UnkBuf2", V12_3, G13, nullptr, {}},
        {"WorkCommand3D", V12_3, G13, nullptr, {}},
        {"WorkCommandTA", V12_3, G13, nullptr, {"unk_3e8"}},
        {"WorkCommandTA", V12_3, G13, "struct_3", {}},
        {"JobList", V12_3, G13, nullptr, {}},
        {"GPUContextData", V12_3, G13, nullptr, {}},
        {"CommandQueuePointers", V12_3, G13, nullptr, {}},
        {"CommandQueueInfo", V12_3, G13, nullptr, {}},
        {"CommandQueueInfo", V13_5, G13, nullptr, {"unk_a8", "unk_b0"}},
        {"CommandQueueInfo", V13_5, G14X, nullptr, {}},
        {"DC_DestroyContext", V13_5, G13, nullptr, {}},
        {"DC_Write32", V13_5, G13, nullptr, {}},
        {"DC_GrowTVBAck", V13_5, G13, nullptr, {}},
        {"DC_1e", V13_5, G13, nullptr, {}},
        {"FaultMsg", V12_3, G13, nullptr, {}},
        {"FlagMsg", V12_3, G13, nullptr, {}},
        {"TimeoutMsg", V12_3, G13, nullptr, {"unkpad_16"}},
        {"FWCtlMsg", V12_3, G13, nullptr, {}},
        {"InitData_FWStatus", V12_3, G13, nullptr, {}},
        {"AGXHWDataShared2Curve", V12_3, G13, nullptr, {}},
        {"AGXHWDataShared3", V12_3, G13, nullptr, {}},
        {"AGXHWDataShared2", V12_3, G13, nullptr, {}},
        {"AGXHWDataA130Extra", V13_5, G13, nullptr, {}},
        {"AGXHWDataA", V12_3, G13, nullptr, {"unk_163c", "unk_1640", "unk_3640", "unk_3644", "unk_3c00", "unk_3c04",
                                             "unk_3c58", "unk_3c94", "unk_3c98", "unk_3ca0", "unk_3ca8", "unk_3cb0",
                                             "unk_3cd0", "unk_3cd8", "unk_3ce0", "unk_3ce4", "unk_3ce8", "unk_3cec",
                                             "unk_3cf0", "unk_3d34"}},
        {"AGXHWDataA", V12_3, G13, "t81xx_data", {}},
        {"AGXHWDataB", V12_3, G13, nullptr, {}},
        {"BufferMgrCtl", V12_3, G13, nullptr, {}},
        {"InitData_GPUQueueStatsTA", V12_3, G13, nullptr, {}},
        {"InitData_GPUQueueStats3D", V12_3, G13, nullptr, {}},
        {"InitData_GPUStats3D", V12_3, G13, nullptr, {"unk_d0"}},
        {"InitData_GPUGlobalStats3D", V12_3, G13, nullptr, {}},
        {"AGXFaultInfo", V12_3, G13, nullptr, {}},
        {"InitData_RegionB", V12_3, G13, nullptr, {}},
        {"InitData_RegionB", V13_5, G13, nullptr, {}},
        {"InitData_FaultInfo", V12_3, G13, nullptr, {}},
        {"InitData_RegionC", V12_3, G13, nullptr, {"unk_117bc", "unk_11901"}},
        {"InitData", V12_3, G13, nullptr, {"unk_ac", "unk_b0", "unk_b4", "unk_b8"}},
        {"InitData", V13_5, G13, nullptr, {"unk_8", "unk_c", "pad_8c"}},
    };
    for (const NameCheck& nc : list) {
        Layout l = lay(nc.cls, nc.v, nc.g);
        std::string pre = nc.prefix ? std::string(nc.prefix) + "." : "";
        int named = 0;
        for (const Field& f : l.fields) {
            if (f.path.compare(0, pre.size(), pre) != 0)
                continue;
            std::string leaf = f.path.substr(pre.size());
            uint32_t want;
            if (!named_offset(leaf, want))
                continue;
            named++;
            bool ex = false;
            for (const char* e : nc.except)
                ex |= leaf == e;
            if (ex)
                check(f.offset != want, "%s.%s v%d g%d now matches its name: drop the exception", nc.cls,
                      f.path.c_str(), nc.v, nc.g);
            else
                check(f.offset == want, "%s.%s v%d g%d at %#x, name says %#x", nc.cls, f.path.c_str(), nc.v, nc.g,
                      f.offset, want);
        }
        check(named > 0, "%s: no named fields", nc.cls);
    }
    // G14 insertions named after their offset
    expect_off("Start3DStruct2", V12_3, G14, "unk_58_g14_0", 0x58, "microsequence.py:256");
    expect_off("Start3DStruct2", V12_3, G14, "unk_58_g14_8", 0x60, "microsequence.py:257");
    expect_off("EventControl", V12_3, G14, "unk_98_g14_0", 0x98, "cmdqueue.py:109");
}

// Sizes and offsets m1n1 states in comments, Padding/Bytes arithmetic and allocation notes
void check_stated()
{
    expect_size("Start3DCmd", V12_3, G13, 0x194, "microsequence.py:413");
    expect_size("Finalize3DCmd", V12_3, G13, 0x9c, "microsequence.py:451");
    expect_size("FinalizeComputeCmd", V12_3, G13, 0x64, "microsequence.py:771");
    expect_size("TimestampCmd", V12_3, G13, 0x34, "microsequence.py:912");
    expect_size("Start3DStruct6", V12_3, G13, 0x3c, "microsequence.py:422");
    expect_size("Start3DStruct7", V12_3, G13, 0x34, "microsequence.py:424");
    expect_size("WorkCommand1_UnkBuf2", V12_3, G13, 0x18, "microsequence.py:436");
    expect_size("StartTACmdStruct2", V12_3, G13, 0x11c, "cmdqueue.py:337");
    expect_size("StartTACmdStruct3", V12_3, G13, 0x114, "cmdqueue.py:353");
    expect_size("JobList", V12_3, G13, 0x18, "cmdqueue.py:516");
    expect_size("ComputeArgs", V12_3, G13, 0x7fa0 + 0x50, "microsequence.py:651");
    expect_size("InitData_FWStatus", V12_3, G13, 0x80, "initdata.py:2126");
    expect_size("AGXFaultInfo", V12_3, G13, 0x80, "initdata.py:1638");
    expect_size("InitData_RegionB", V12_3, G13, 0x6bc0, "initdata.py:2122");
    expect_size("InitData_RegionC", V12_3, G13, 0x11d40, "initdata.py:2124");
    expect_size("InitData_GPUStats3D", V12_3, G13, 0x1c0, "initdata.py:1530");
    expect_size("InitData_BufferMgrCtl", V12_3, G13, 127 * 0x10, "initdata.py:1441");
    check(size_of("InitData_GPUGlobalStatsTA", V12_3, G13) <= 0x140, "stats_ta within its 0x140 (initdata.py:1707)");
    check(size_of("AGXHWDataB", V12_3, G13) <= 0xb80, "hwdata_b within its 0xb80 (initdata.py:1642)");
    expect_size("ChannelInfoSet", V12_3, G13, 0x110, "initdata.py:1627 pad_110");
    expect_size("FWLogMsg", V12_3, G13, 0xd8, "channels.py:474");
    expect_size("KTraceMsg", V12_3, G13, 0x38, "channels.py:481");
    expect_size("FWCtlMsg", V12_3, G13, 0x14, "channels.py:483");
    expect_size("UatLevelInfo", V12_3, G13, 0x20, "initdata.py:2131");
    // Start3DCmd: struct1_addr is WorkCommand3D + 0x3c0, struct2_addr WorkCommand3D + 0x78
    expect_off("WorkCommand3D", V12_3, G13, "struct_1", 0x3c0, "microsequence.py:415");
    expect_off("WorkCommand3D", V12_3, G13, "struct_2", 0x78, "microsequence.py:416");
    expect_off("WorkCommandTA", V12_3, G13, "struct_2", 0x38, "cmdqueue.py:337");
    expect_off("WorkCommandTA", V12_3, G13, "unk_594", 0x594, "cmdqueue.py:355");
    expect_off("WorkCommandTA", V12_3, G13, "client_sequence", 0x5d4, "cmdqueue.py:365 pad_5d5");
    expect_off("WorkCommand3D", V12_3, G13, "client_sequence", 0x924, "cmdqueue.py:284 pad_925");
    expect_off("InitData_RegionB", V12_3, G13, "unk_224", 0x224, "initdata.py:1659");
    // RegMap CommandQueuePointerMap and the Struct CommandQueuePointers describe the same memory
    expect_off("CommandQueuePointers", V12_3, G13, "gpu_doneptr", off("CommandQueuePointerMap", 0, 0, "GPU_DONEPTR"),
               "cmdqueue.py:476");
    expect_off("CommandQueuePointers", V12_3, G13, "gpu_rptr", off("CommandQueuePointerMap", 0, 0, "GPU_RPTR"),
               "cmdqueue.py:477");
    expect_off("CommandQueuePointers", V12_3, G13, "cpu_wptr", off("CommandQueuePointerMap", 0, 0, "CPU_WPTR"),
               "cmdqueue.py:478");
    expect_off("ChannelStateFields", V12_3, G13, "WRITE_PTR", 0x20, "channels.py:491");
    expect_off("FWControlStateFields", V12_3, G13, "WRITE_PTR", 0x10, "channels.py:497");
    expect_off("ChannelInfoSet", V12_3, G13, "Stats.ringbuffer_addr", 16 * 0x10 + 8, "channels.py:460");
    expect_off("InitData", V12_3, G13, "pad_8c", 0x8c, "initdata.py:2132");
    expect_off("InitData", V13_5, G13, "unk_ac", 0xac, "initdata.py:2134");
}

// Ring message sizes (channels.py:520 asserts msg.sizeof() == size) on each supported version
void check_rings()
{
    for (int vi = 0; vi < 3; vi++) {
        for (int gi = 0; gi < 3; gi++) {
            std::vector<Ring> rings = channel_rings(kVs[vi], kGs[gi]);
            check(rings.size() == 23, "23 rings");
            for (const Ring& r : rings) {
                std::vector<std::string> members;
                bool fixed = true; // FixedSized(Select(...)) messages: every member fits, the generic one is exact
                if (r.msg == "DeviceControlMsg") {
                    members = {"DC_DestroyContext", "DC_Init", "DC_UpdateIdleTS", "DC_1e", "DC_Write32",
                               "DC_ConfigurePerfCounters", "DC_DisablePerfCounters", "DC_GrowTVBAck", "UnknownMsg"};
                } else if (r.msg == "StatsMsg") {
                    members = {"StatsMsg_Power", "StatsMsg_PowerOn", "StatsMsg_PowerOff", "StatsMsg_Util",
                               "StatsMsg_AvgPower", "StatsMsg_Temp", "StatsMsg_PowerState", "StatsMsg_FWBusy",
                               "StatsMsg_PState", "StatsMsg_TempSensor", "UnknownMsg"};
                } else if (r.msg == "EventMsg") {
                    members = {"FaultMsg", "FlagMsg", "TimeoutMsg", "GrowTVBMsg", "ChannelError"};
                } else {
                    members = {r.msg};
                    fixed = false;
                }
                for (const std::string& m : members) {
                    Layout l;
                    check(layout(m, kVs[vi], kGs[gi], l), "ring message %s", m.c_str());
                    // FlagMsg is 0x36 (channels.py:357), its tail is sized from 0x18, not 0x16; UnknownMsg
                    // follows the DeviceControl size also in the Stats ring (channels.py:157, :335)
                    if (!fixed || (m != "FlagMsg" && !(m == "UnknownMsg" && r.msg == "StatsMsg")))
                        check(l.size == r.size, "%s %s %s: %#x, ring %s %#x", m.c_str(), kVn[vi], kGn[gi], l.size,
                              r.channel.c_str(), r.size);
                    else
                        check(l.size <= r.size, "%s %s %s: %#x beyond ring %#x", m.c_str(), kVn[vi], kGn[gi],
                              l.size, r.size);
                }
            }
        }
    }
    check(size_of("FlagMsg", V12_3, G13) == 0x36, "FlagMsg 0x36 as m1n1 spells it");
    for (const char* e : {"TimeoutMsg", "GrowTVBMsg", "ChannelError"})
        expect_size(e, V12_3, G13, 0x38, "channels.py:383");
    // channels.py:11 and :160 for the version split
    expect_size("RunCmdQueueMsg", V13_5, G14, 0x40, "channels.py:12");
    expect_size("RunCmdQueueMsg", V13_0B6, G14, 0x30, "channels.py:14");
    expect_size("DC_Any", V13_2, G14, 0x40, "channels.py:161");
    expect_size("DC_Any", V13_5, G14X, 0x30, "channels.py:163");
    expect_size("StatsMsg_Power", V13_0B4, G13, 0x40, "channels.py:322");
}

// Const discriminants: opcodes, work command magics and device control message types
void check_consts()
{
    const char* ops[] = {"WaitForInterruptCmd", "Wait2Cmd", "DoorbellCmd", "Store32Cmd", "Write32Cmd",
                         "Store64Cmd", "Write64Cmd", "Read32Cmd", "Read64Cmd", "ALUCmd", "Add16Cmd", "EndCmd",
                         "TimestampCmd", "ProfileCaptureCmd", "StartTACmd", "FinalizeTACmd", "Start3DCmd",
                         "Finalize3DCmd", "StartBlitCmd", "FinalizeBlitCmd", "StartComputeCmd",
                         "FinalizeComputeCmd", "CompleteCmd", "AbortCmd"};
    for (int vi = 0; vi < 3; vi++) {
        for (int gi = 0; gi < 3; gi++) {
            for (const char* o : ops) {
                uint64_t m;
                check(const_value(o, "magic", kVs[vi], kGs[gi], m), "%s magic", o);
                uint32_t word = (uint32_t)m;
                if (!strcmp(o, "Write32Cmd") || !strcmp(o, "Write64Cmd"))
                    word |= 0x20u << 24; // unk_3 = 0x20 selects the write form (microsequence.py:973)
                const char* c = microseq_class(word);
                check(c && !strcmp(c, o), "opcode %#x decodes to %s, not %s", word, c ? c : "-", o);
            }
            const char* work[] = {"WorkCommandTA", "WorkCommand3D", "WorkCommandBlit", "WorkCommandCP",
                                  "WorkCommandBarrier", "WorkCommandInitBM", "WorkCommandComputeUnk10",
                                  "WorkCommandComputeUnk11"};
            for (const char* w : work) {
                uint64_t m;
                check(const_value(w, "magic", kVs[vi], kGs[gi], m), "%s magic", w);
                const char* c = cmdbuf_class((uint32_t)m);
                check(c && !strcmp(c, w), "work command %u is %s, not %s", (unsigned)m, c ? c : "-", w);
            }
        }
    }
    check(!microseq_class(0x04) && !microseq_class(0x0e | 1u << 28) && !microseq_class(0x2d), "unknown opcodes");
    check(!cmdbuf_class(5) && !cmdbuf_class(12), "unknown work commands");
    struct {
        const char* cls;
        V v;
        uint64_t type;
    } dc[] = {
        {"DC_DestroyContext", V::k12_3, 0x17}, {"DC_DestroyContext", V::k13_5, 0x18},
        {"DC_Write32", V::k12_4, 0x18},        {"DC_Write32", V::k13_5, 0x19},
        {"DC_Init", V::k12_3, 0x19},           {"DC_Init", V::k13_5, 0x1a},
        {"DC_GrowTVBAck", V::k13_5, 0xd},      {"DC_UpdateIdleTS", V::k13_5, 0x23},
        {"DC_Write32B", V::k13_5, 0x13},       {"DC_1e", V::k13_5, 0x1e},
    };
    for (auto& d : dc) {
        for (G g : kGs) {
            uint64_t t = 0;
            check(const_value(d.cls, "msg_type", d.v, g, t) && t == d.type, "%s msg_type %#llx, want %#llx", d.cls,
                  (unsigned long long)t, (unsigned long long)d.type);
        }
    }
    uint64_t t;
    check(!const_value("DC_Any", "msg_type", V::k13_5, G::k13, t), "DC_Any msg_type is not constant");
    check(const_value("EventControlUnkBuf", "", V::k13_5, G::k13, t) == false, "value class without Const");
}

void put32(std::vector<uint8_t>& b, uint32_t at, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        b[at + i] = (uint8_t)(v >> (8 * i));
}

void put(std::vector<uint8_t>& b, uint32_t at, const Layout& l, const char* path, uint64_t v)
{
    const Field* f = l.find(path);
    check(f != nullptr, "%s.%s", l.name.c_str(), path);
    if (!f)
        return;
    for (uint32_t i = 0; i < f->size && i < 8; i++)
        b[at + f->offset + i] = (uint8_t)(v >> (8 * i));
}

// Builds a sequence from (class, opcode word) pairs, decodes it and compares
void check_sequence(V v, G g, const std::vector<std::pair<const char*, uint32_t>>& seq, uint32_t tail,
                    const char* what)
{
    std::vector<uint8_t> buf;
    std::vector<uint32_t> offs;
    std::vector<Layout> lays;
    for (auto& s : seq) {
        Layout l;
        check(layout(s.first, v, g, l), "layout %s", s.first);
        offs.push_back((uint32_t)buf.size());
        buf.resize(buf.size() + l.size, 0xa5);
        put32(buf, offs.back(), s.second);
        if (l.find("uuid"))
            put(buf, offs.back(), l, "uuid", 0x1000 + offs.size());
        lays.push_back(l);
    }
    buf.resize(buf.size() + tail, 0xff); // bytes after the terminator are never read
    std::vector<Op> ops;
    check(decode_microseq(buf.data(), (uint32_t)buf.size(), v, g, ops), "%s decodes", what);
    check(ops.size() == seq.size(), "%s: %zu ops, want %zu", what, ops.size(), seq.size());
    for (size_t i = 0; i < ops.size() && i < seq.size(); i++) {
        check(ops[i].cls == seq[i].first, "%s op %zu: %s, want %s", what, i, ops[i].cls.c_str(), seq[i].first);
        check(ops[i].offset == offs[i] && ops[i].size == lays[i].size, "%s op %zu at %#x+%#x, want %#x+%#x", what, i,
              ops[i].offset, ops[i].size, offs[i], lays[i].size);
        if (ops[i].layout.find("uuid"))
            check(get(ops[i].layout, buf.data() + ops[i].offset, "uuid") == 0x1000 + i + 1, "%s op %zu uuid", what,
                  i);
    }
}

void check_microseq()
{
    for (V v : kVs) {
        for (G g : kGs) {
            check_sequence(v, g,
                           {{"Start3DCmd", 0x24}, {"TimestampCmd", 0x19}, {"WaitForInterruptCmd", 0x01},
                            {"TimestampCmd", 0x80000019}, {"Finalize3DCmd", 0x25}, {"Write32Cmd", 0x2000000e},
                            {"Store64Cmd", 0x0f}, {"Add16Cmd", 0x17}, {"DoorbellCmd", 0x03}, {"EndCmd", 0x40000018}},
                           0x40, "3D");
            check_sequence(v, g,
                           {{"StartTACmd", 0x22}, {"TimestampCmd", 0x19}, {"WaitForInterruptCmd", 0x01},
                            {"TimestampCmd", 0x19}, {"FinalizeTACmd", 0x23}, {"EndCmd", 0x18}},
                           0, "TA");
            check_sequence(v, g,
                           {{"StartComputeCmd", 0x29}, {"Read64Cmd", 0x11}, {"ALUCmd", 0x16},
                            {"Write64Cmd", 0x2000000f}, {"Store32Cmd", 0x0e}, {"Read32Cmd", 0x10},
                            {"FinalizeComputeCmd", 0x2a}, {"CompleteCmd", 0x2b}},
                           0x10, "compute");
            check_sequence(v, g, {{"Wait2Cmd", 0x02}, {"ProfileCaptureCmd", 0x1f}, {"AbortCmd", 0x2c}}, 4, "abort");
            check_sequence(v, g, {{"StartBlitCmd", 0x26}, {"FinalizeBlitCmd", 0x27}, {"EndCmd", 0x18}}, 0, "blit");
        }
    }
    // the decoded Start3DCmd carries the Layout of its version
    std::vector<uint8_t> b(0x400, 0);
    b[0] = 0x24;
    b[size_of("Start3DCmd", V13_5, G14X)] = 0x18;
    std::vector<Op> ops;
    check(decode_microseq(b.data(), (uint32_t)b.size(), V::k13_5, G::k14x, ops) && !ops.empty() &&
              ops[0].layout.find("registers_addr") != nullptr && ops[0].layout.find("unk_7c_0") != nullptr,
          "Start3DCmd layout of V13_5 G14X");
    // stops at the end of the buffer without a terminator
    std::vector<uint8_t> w(8, 0);
    w[0] = 0x01;
    w[4] = 0x01;
    check(decode_microseq(w.data(), 8, V::k12_3, G::k13, ops) && ops.size() == 2, "end of buffer");
    // unknown opcode and a command cut short
    std::vector<uint8_t> u(16, 0);
    u[0] = 0x05;
    check(!decode_microseq(u.data(), 16, V::k12_3, G::k13, ops), "unknown opcode rejected");
    std::vector<uint8_t> s(0x20, 0);
    s[0] = 0x19;
    check(!decode_microseq(s.data(), 0x20, V::k12_3, G::k13, ops), "short TimestampCmd rejected");
}

void check_cmdbuf()
{
    for (V v : kVs) {
        for (G g : kGs) {
            for (uint32_t id : {0u, 1u, 2u, 3u, 4u, 6u, 10u, 11u}) {
                Layout l;
                layout(cmdbuf_class(id), v, g, l);
                std::vector<uint8_t> b(l.size, 0);
                b[0] = (uint8_t)id;
                Op op;
                check(decode_cmdbuf(b.data(), (uint32_t)b.size(), v, g, op) && op.cls == cmdbuf_class(id) &&
                          op.size == l.size,
                      "CmdBufWork %u", id);
                check(!decode_cmdbuf(b.data(), l.size - 1, v, g, op), "CmdBufWork %u short", id);
            }
        }
    }
}

// Spot checks of version dependent offsets worked out by hand from the m1n1 tables
void check_versions()
{
    // V13_0B4 inserts counter after magic in all work commands
    for (const char* w : {"WorkCommand3D", "WorkCommandTA", "WorkCommandCP"}) {
        expect_off(w, V13_5, G13, "counter", 4, "cmdqueue.py:160/240/321");
        check(!lay(w, V12_3, G13).find("counter"), "%s: no counter before V13_0B4", w);
    }
    // G14X: register lists replace the embedded structures
    expect_off("WorkCommand3D", V13_5, G14X, "registers[127].data", 0x78 + 8 + 127 * 12 + 4, "cmdqueue.py:267");
    check(!lay("WorkCommand3D", V13_5, G14X).find("struct_2.unk_0"), "no struct_2 on G14X");
    expect_off("WorkCommand3D", V13_5, G14X, "struct_3", 0x80 + 128 * 12 + 64 * 4, "cmdqueue.py:269");
    expect_off("WorkCommandTA", V13_5, G14X, "registers_addr", 0x40 + 128 * 12 + 0x100, "cmdqueue.py:341");
    expect_off("WorkCommandTA", V12_3, G13, "registers_addr", 0x44c, "cmdqueue.py:345 unkptr_45c");
    expect_off("Start3DCmd", V13_5, G14X, "buf_thing_addr", 0x1c, "microsequence.py:418");
    expect_off("Start3DCmd", V13_5, G13, "unk_7c", 0x84, "microsequence.py:438");
    expect_off("Start3DCmd", V13_5, G13, "attachments[15].unk_e", 0x94 + 15 * 0x10 + 0xe, "microsequence.py:442");
    expect_off("BufferManagerInfo", V13_5, G13, "page_list_addr", 0x1c, "microsequence.py:95");
    expect_off("BufferManagerInfo", V13_5, G14X, "page_list_addr", 0x20, "microsequence.py:95");
    expect_off("Finalize3DCmd", V12_3, G14, "restart_branch_offset", 0x94 + 8, "microsequence.py:478");
    expect_off("FinalizeComputeCmd", V13_5, G13, "computeinfo2_addr", 0x18, "microsequence.py:776");
    expect_off("CommandQueueInfo", V13_5, G13, "gpu_context_addr", 0xa4, "cmdqueue.py:544");
    expect_off("CommandQueueInfo", V13_5, G14X, "gpu_context_addr", 0xa0, "cmdqueue.py:544");
    expect_off("InitData_RegionB", V13_5, G14X, "unk_1d0", 0x1c0, "initdata.py:1648");
    expect_off("AGXHWDataB", V13_5, G13, "io_mappings[24].readwrite", 0x50 + 63 * 24 + 8 + 24 * 0x20 + 0x18,
               "initdata.py:1070");
    expect_off("AGXHWDataB", V12_3, G13, "chip_id", 0x450, "initdata.py:1072");
}

} // namespace

int main()
{
    check_structure();
    check_names();
    check_stated();
    check_rings();
    check_consts();
    check_microseq();
    check_cmdbuf();
    check_versions();
    if (g_fail) {
        fprintf(stderr, "fw_model: %d of %d checks failed\n", g_fail, g_pass + g_fail);
        return 1;
    }
    printf("fw_model: %d checks passed\n", g_pass);
    return 0;
}
