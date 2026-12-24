// Host model of the AGX firmware command interface, from m1n1's structure definitions (independent of the driver)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

#include <string>
#include <vector>

namespace agx_model {

// Firmware ABI versions and GPU generations of m1n1's Ver matrix (constructutils.py) the driver supports
enum class V { k12_3, k12_4, k13_5 };
enum class G { k13, k14, k14x };

// One leaf field: its path ("job_params1.isp_scissor_base", "attachments[3].size") as m1n1 names it
struct Field {
    std::string path;
    uint32_t offset = 0, size = 0;
};

struct Layout {
    std::string name;
    uint32_t size = 0;
    std::vector<Field> fields;
    const Field* find(const std::string& path) const;
};

// Layout of a m1n1 class (WorkCommand3D, Start3DCmd, BufferManagerInfo, InitData, ...) for version v on g;
// false for unknown names
bool layout(const std::string& cls, V v, G g, Layout& out);
// The same for any row of m1n1's Ver.MATRIX (V12_1 = 0 ... V14_7 = 10, G13 = 0 ... G15X = 4), for cross-checks
bool layout_matrix(const std::string& cls, int v_index, int g_index, Layout& out);
// Little-endian value of a field of up to 8 bytes at base
uint64_t get(const Layout& l, const uint8_t* base, const std::string& path);

// One decoded microsequence command
struct Op {
    std::string cls; // m1n1 class name (Start3DCmd, TimestampCmd, ...)
    uint32_t offset = 0, size = 0;
    Layout layout;
};
// Decodes a microsequence until EndCmd or the end of the buffer; false on an unknown opcode
bool decode_microseq(const uint8_t* buf, uint32_t bytes, V v, G g, std::vector<Op>& out);

// Names of all modelled classes, including the RegMaps (ChannelStateFields, ...)
std::vector<std::string> class_names();
// Offset and size covering a member and everything nested in it ("struct_3", "attachments[2]")
bool span(const Layout& l, const std::string& prefix, Field& out);
// Value of a Const field (magic, msg_type) of a class for v on g
bool const_value(const std::string& cls, const std::string& path, V v, G g, uint64_t& out);
// Class m1n1's MicroSequence dispatches the leading 32-bit word to; nullptr if none
const char* microseq_class(uint32_t op);
// Class m1n1's CmdBufWork dispatches the leading 32-bit word to; nullptr if none
const char* cmdbuf_class(uint32_t cmdid);
// Decodes one work command (CmdBufWork) at buf; false on an unknown command or a short buffer
bool decode_cmdbuf(const uint8_t* buf, uint32_t bytes, V v, G g, Op& out);

// One ring of a channel (channels.py channelRings): message class, message size and count
struct Ring {
    std::string channel, msg;
    uint32_t size = 0, count = 0;
};
std::vector<Ring> channel_rings(V v, G g);

} // namespace agx_model
