// Host model of the AGX firmware command structures, transcribed from m1n1 2.0.1 proxyclient/m1n1/fw/agx
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "fw_model.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>

#include <map>
#include <memory>
#include <set>

namespace agx_model {

namespace {

// constructutils.py:803 Ver.MATRIX; conditions are evaluated on the row indices
const char* const kVerNames[] = {"V12_1", "V12_3", "V12_4", "V13_0B4", "V13_0B5", "V13_0B6",
                                 "V13_2", "V13_3", "V13_5B4", "V13_5", "V14_7"};
const char* const kGenNames[] = {"G13", "G14", "G14X", "G15", "G15X"};

int vindex(V v)
{
    switch (v) {
    case V::k12_3: return 1;
    case V::k12_4: return 2;
    case V::k13_5: return 9;
    }
    return -1;
}

int gindex(G g)
{
    switch (g) {
    case G::k13: return 0;
    case G::k14: return 1;
    case G::k14x: return 2;
    }
    return -1;
}

[[noreturn]] void fatal(const char* what, const std::string& s)
{
    fprintf(stderr, "fw_model: %s: '%s'\n", what, s.c_str());
    abort();
}

// Evaluator for the Ver() condition strings: or/||, and/&&, not, comparisons on V, G and MATRIX names
class CondParser {
public:
    CondParser(const std::string& s, int v, int g) : s_(s), v_(v), g_(g) {}

    bool eval()
    {
        bool r = parse_or();
        skip_ws();
        if (p_ != s_.size())
            fatal("trailing text in condition", s_);
        return r;
    }

private:
    void skip_ws()
    {
        while (p_ < s_.size() && s_[p_] == ' ')
            p_++;
    }
    bool take(const char* tok)
    {
        skip_ws();
        size_t n = std::string(tok).size();
        if (s_.compare(p_, n, tok) != 0)
            return false;
        // word operators must not run into an identifier
        bool word = isalpha((unsigned char)tok[0]);
        if (word && p_ + n < s_.size() && (isalnum((unsigned char)s_[p_ + n]) || s_[p_ + n] == '_'))
            return false;
        p_ += n;
        return true;
    }
    bool parse_or()
    {
        bool r = parse_and();
        while (take("||") || take("or"))
            r = parse_and() || r;
        return r;
    }
    bool parse_and()
    {
        bool r = parse_not();
        while (take("&&") || take("and"))
            r = parse_not() && r;
        return r;
    }
    bool parse_not()
    {
        if (take("not"))
            return !parse_not();
        return parse_cmp();
    }
    bool parse_cmp()
    {
        skip_ws();
        if (take("(")) {
            bool r = parse_or();
            if (!take(")"))
                fatal("missing ) in condition", s_);
            return r;
        }
        int a = atom();
        static const char* const ops[] = {"<=", ">=", "==", "!=", "<", ">"};
        for (int i = 0; i < 6; i++) {
            if (!take(ops[i]))
                continue;
            int b = atom();
            switch (i) {
            case 0: return a <= b;
            case 1: return a >= b;
            case 2: return a == b;
            case 3: return a != b;
            case 4: return a < b;
            default: return a > b;
            }
        }
        fatal("missing comparison in condition", s_);
    }
    int atom()
    {
        skip_ws();
        size_t b = p_;
        while (p_ < s_.size() && (isalnum((unsigned char)s_[p_]) || s_[p_] == '_'))
            p_++;
        std::string id = s_.substr(b, p_ - b);
        if (id == "V")
            return v_;
        if (id == "G")
            return g_;
        for (int i = 0; i < (int)(sizeof(kVerNames) / sizeof(kVerNames[0])); i++)
            if (id == kVerNames[i])
                return i;
        for (int i = 0; i < (int)(sizeof(kGenNames) / sizeof(kGenNames[0])); i++)
            if (id == kGenNames[i])
                return i;
        fatal("unknown name in condition", s_);
    }

    const std::string& s_;
    size_t p_ = 0;
    int v_, g_;
};

bool cond_true(const char* cond, int v, int g)
{
    if (!cond)
        return true;
    std::string s(cond);
    return CondParser(s, v, g).eval();
}

// A field as m1n1 writes it: name ("" for unnamed padding), Construct type expression, Ver condition
struct FieldDef {
    const char* name;
    const char* type;
    const char* cond;
};

// value: ConstructValueClass, a single unnamed subcon that stands for the field itself
struct ClassDef {
    const char* name;
    bool value;
    std::vector<FieldDef> fields;
};

// Field tables in m1n1 order. ROPointer, Lazy, Tell and Peek members occupy no bytes and are left out;
// nested Default/Hex/Dec/HexDump wrappers are kept as written and sized by their inner type.
const std::vector<ClassDef>& class_table()
{
    static const std::vector<ClassDef> t = {
        // microsequence.py:25
        {"TimeStamp", true, {{"", "Int64ul", nullptr}}},
        // microsequence.py:31
        {"TimeStampPointers", false, {
            {"start_addr", "Int64ul", nullptr},
            {"end_addr", "Int64ul", nullptr},
        }},
        // microsequence.py:42
        {"TsFlag", true, {{"", "Int8ul", nullptr}}},
        // microsequence.py:48
        {"WrappedPointer", true, {{"", "Int64ul", nullptr}}},
        // microsequence.py:54
        {"StampCounter", true, {{"", "Hex(Int32ul)", nullptr}}},
        // microsequence.py:60
        {"BufferManagerBlockControl", false, {
            {"total", "Int32ul", nullptr},
            {"wptr", "Int32ul", nullptr},
            {"unk", "Int32ul", nullptr},
            {"pad", "ZPadding(0x34)", nullptr},
        }},
        // microsequence.py:68
        {"BufferManagerCounter", false, {
            {"count", "Int32ul", nullptr},
            {"pad", "ZPadding(0x3c)", nullptr},
        }},
        // microsequence.py:74
        {"BufferManagerMisc", false, {
            {"gpu_0", "Default(Int32ul, 0)", nullptr},
            {"gpu_4", "Default(Int32ul, 0)", nullptr},
            {"gpu_8", "Default(Int32ul, 0)", nullptr},
            {"gpu_c", "Default(Int32ul, 0)", nullptr},
            {"pad_10", "ZPadding(0x10)", nullptr},
            {"cpu_flag", "Int32ul", nullptr},
            {"pad_24", "ZPadding(0x1c)", nullptr},
        }},
        // microsequence.py:85
        {"BufferManagerInfo", false, {
            {"gpu_counter", "Int32ul", nullptr},
            {"unk_4", "Int32ul", nullptr},
            {"last_id", "Int32ul", nullptr},
            {"cur_id", "Int32ul", nullptr},
            {"unk_10", "Int32ul", nullptr},
            {"gpu_counter2", "Int32ul", nullptr},
            {"unk_18", "Int32ul", nullptr},
            {"unk_1c", "Int32ul", "V < V13_0B4 || G >= G14X"},
            {"page_list_addr", "Int64ul", nullptr},
            {"page_list_size", "Int32ul", nullptr},
            {"page_count", "Int32ul", nullptr},
            {"unk_30", "Int32ul", nullptr},
            {"block_count", "Int32ul", nullptr},
            {"unk_38", "Int32ul", nullptr},
            {"block_list_addr", "Int64ul", nullptr},
            {"block_ctl_addr", "Int64ul", nullptr},
            {"last_page", "Int32ul", nullptr},
            {"gpu_page_ptr1", "Int32ul", nullptr},
            {"gpu_page_ptr2", "Int32ul", nullptr},
            {"unk_58", "Int32ul", nullptr},
            {"block_size", "Int32ul", nullptr},
            {"unk_60", "Int64ul", nullptr},
            {"counter_addr", "Int64ul", nullptr},
            {"unk_70", "Int32ul", nullptr},
            {"unk_74", "Int32ul", nullptr},
            {"unk_78", "Int32ul", nullptr},
            {"unk_7c", "Int32ul", nullptr},
            {"unk_80", "Int32ul", nullptr},
            {"unk_84", "Int32ul", nullptr},
            {"unk_88", "Int32ul", nullptr},
            {"unk_8c", "Int32ul", nullptr},
            {"unk_90", "HexDump(Bytes(0x30))", nullptr},
        }},
        // microsequence.py:150
        {"RegisterDefinition", false, {
            {"number", "Int32ul", nullptr},
            {"data", "Int64ul", nullptr},
        }},
        // microsequence.py:161
        {"Start3DClearPipelineBinding", false, {
            {"pipeline_bind", "Int64ul", nullptr},
            {"address", "Int64ul", nullptr},
        }},
        // microsequence.py:172
        {"Start3DStorePipelineBinding", false, {
            {"unk_0", "Int64ul", nullptr},
            {"unk_8", "Int32ul", nullptr},
            {"pipeline_bind", "Int32ul", nullptr},
            {"unk_10", "Int32ul", nullptr},
            {"address", "Int32ul", nullptr},
            {"unk_18", "Int32ul", nullptr},
            {"unk_1c_padding", "Int32ul", nullptr},
        }},
        // microsequence.py:193
        {"Start3DArrayAddr", false, {
            {"ptr", "Int64ul", nullptr},
            {"unk_padding", "Int64ul", nullptr},
        }},
        // microsequence.py:204
        {"AuxFBInfo", false, {
            {"unk1", "Int32ul", nullptr},
            {"unk2", "Int32ul", nullptr},
            {"width", "Dec(Int32ul)", nullptr},
            {"height", "Dec(Int32ul)", nullptr},
            {"unk3", "Int64ul", "V >= V13_0B4"},
        }},
        // microsequence.py:221
        {"Start3DStruct1", false, {
            {"store_pipeline_bind", "Int32ul", nullptr},
            {"store_pipeline_addr", "Int32ul", nullptr},
            {"unk_8", "Int32ul", nullptr},
            {"unk_c", "Int32ul", nullptr},
            {"merge_upper_x", "Float32l", nullptr},
            {"merge_upper_y", "Float32l", nullptr},
            {"unk_18", "Int64ul", nullptr},
            {"tile_blocks_y", "Int16ul", nullptr},
            {"tile_blocks_x", "Int16ul", nullptr},
            {"unk_24", "Int32ul", nullptr},
            {"tile_counts", "Int32ul", nullptr},
            {"unk_2c", "Int32ul", nullptr},
            {"depth_clear_val1", "Float32l", nullptr},
            {"stencil_clear_val1", "Int8ul", nullptr},
            {"unk_35", "Int8ul", nullptr},
            {"unk_36", "Int16ul", nullptr},
            {"unk_38", "Int32ul", nullptr},
            {"unk_3c", "Int32ul", nullptr},
            {"helper_cfg", "Int32ul", nullptr},
            {"unk_44_padding", "HexDump(Bytes(0x9c))", nullptr},
        }},
        // microsequence.py:245
        {"Start3DStruct2", false, {
            {"unk_0", "Int64ul", nullptr},
            {"clear_pipeline", "Start3DClearPipelineBinding", nullptr},
            {"unk_18", "Int64ul", nullptr},
            {"scissor_array", "Int64ul", nullptr},
            {"depth_bias_array", "Int64ul", nullptr},
            {"aux_fb", "AuxFBInfo", nullptr},
            {"depth_dimensions", "Int64ul", nullptr},
            {"visibility_result_buffer", "Int64ul", nullptr},
            {"depth_flags", "Int64ul", nullptr},
            {"unk_58_g14_0", "Int64ul", "G >= G14"},
            {"unk_58_g14_8", "Int64ul", "G >= G14"},
            {"depth_buffer_ptr1", "Int64ul", nullptr},
            {"depth_buffer_ptr2", "Int64ul", nullptr},
            {"stencil_buffer_ptr1", "Int64ul", nullptr},
            {"stencil_buffer_ptr2", "Int64ul", nullptr},
            {"unk_68_g14_0", "HexDump(Bytes(0x20))", "G >= G14"},
            {"unk_78", "Array(4, Int64ul)", nullptr},
            {"depth_aux_buffer_ptr1", "Int64ul", nullptr},
            {"unk_a0", "Int64ul", nullptr},
            {"depth_aux_buffer_ptr2", "Int64ul", nullptr},
            {"unk_b0", "Int64ul", nullptr},
            {"stencil_aux_buffer_ptr1", "Int64ul", nullptr},
            {"unk_c0", "Int64ul", nullptr},
            {"stencil_aux_buffer_ptr2", "Int64ul", nullptr},
            {"unk_d0", "Int64ul", nullptr},
            {"tvb_tilemap", "Int64ul", nullptr},
            {"tvb_heapmeta_addr", "Int64ul", nullptr},
            {"unk_e8", "Int64ul", nullptr},
            {"tvb_heapmeta_addr2", "Int64ul", nullptr},
            {"unk_f8", "Int64ul", nullptr},
            {"aux_fb_ptr", "Int64ul", nullptr},
            {"unk_108", "Array(6, Int64ul)", nullptr},
            {"pipeline_base", "Int64ul", nullptr},
            {"unk_140", "Int64ul", nullptr},
            {"helper_program", "Int32ul", nullptr},
            {"unk_14c", "Int32ul", nullptr},
            {"helper_arg", "Int64ul", nullptr},
            {"unk_158", "Int64ul", nullptr},
            {"unk_160", "Int64ul", nullptr},
            {"unk_168_padding", "HexDump(Bytes(0x1d8))", "G < G14"},
            {"unk_198_padding", "HexDump(Bytes(0x1a8))", "G >= G14"},
            {"", "ZPadding(8)", "V < V13_0B4"},
        }},
        // microsequence.py:291
        {"Start3DStruct3", false, {
            {"registers_addr", "Int64ul", nullptr},
            {"register_count", "Int16ul", nullptr},
            {"registers_length", "Int16ul", nullptr},
            {"unk_d8", "Int32ul", nullptr},
            {"depth_bias_array", "Start3DArrayAddr", nullptr},
            {"scissor_array", "Start3DArrayAddr", nullptr},
            {"visibility_result_buffer", "Int64ul", nullptr},
            {"unk_118", "Int64ul", nullptr},
            {"unk_120", "Array(37, Int64ul)", nullptr},
            {"unk_reload_pipeline", "Start3DClearPipelineBinding", nullptr},
            {"unk_258", "Int64ul", nullptr},
            {"unk_260", "Int64ul", nullptr},
            {"unk_268", "Int64ul", nullptr},
            {"unk_270", "Int64ul", nullptr},
            {"reload_pipeline", "Start3DClearPipelineBinding", nullptr},
            {"depth_flags", "Int64ul", nullptr},
            {"unk_290", "Int64ul", nullptr},
            {"depth_buffer_ptr1", "Int64ul", nullptr},
            {"unk_2a0", "Int64ul", nullptr},
            {"unk_2a8", "Int64ul", nullptr},
            {"depth_buffer_ptr2", "Int64ul", nullptr},
            {"depth_buffer_ptr3", "Int64ul", nullptr},
            {"depth_aux_buffer_ptr", "Int64ul", nullptr},
            {"stencil_buffer_ptr1", "Int64ul", nullptr},
            {"unk_2d0", "Int64ul", nullptr},
            {"unk_2d8", "Int64ul", nullptr},
            {"stencil_buffer_ptr2", "Int64ul", nullptr},
            {"stencil_buffer_ptr3", "Int64ul", nullptr},
            {"stencil_aux_buffer_ptr", "Int64ul", nullptr},
            {"unk_2f8", "Array(2, Int64ul)", nullptr},
            {"aux_fb_unk0", "Int32ul", nullptr},
            {"unk_30c", "Int32ul", nullptr},
            {"aux_fb", "AuxFBInfo", nullptr},
            {"s2_unk_f8", "Int32ul", nullptr},
            {"unk_324_padding", "HexDump(Bytes(0xc))", nullptr},
            {"unk_partial_store_pipeline", "Start3DStorePipelineBinding", nullptr},
            {"partial_store_pipeline", "Start3DStorePipelineBinding", nullptr},
            {"depth_clear_val2", "Float32l", nullptr},
            {"stencil_clear_val2", "Int8ul", nullptr},
            {"unk_375", "Int8ul", nullptr},
            {"unk_376", "Int16ul", nullptr},
            {"unk_378", "Int32ul", nullptr},
            {"unk_37c", "Int32ul", nullptr},
            {"unk_380", "Int64ul", nullptr},
            {"unk_388", "Int64ul", nullptr},
            {"unk_390_0", "Int64ul", "V >= V13_0B4"},
            {"depth_dimensions", "Int64ul", nullptr},
        }},
        // microsequence.py:342
        {"BufferThing", false, {
            {"unk0_addr", "Int64ul", "G >= G14X"},
            {"unk0_addr2", "Int64ul", "G >= G14X"},
            {"unk_0", "Int64ul", nullptr},
            {"unk_8", "Int64ul", nullptr},
            {"unk_10", "Int64ul", nullptr},
            {"unkptr_18", "Int64ul", nullptr},
            {"unk_20", "Int32ul", nullptr},
            {"unk_28", "Int64ul", "V >= V13_3"},
            {"bm_misc_addr", "Int64ul", nullptr},
            {"unk_2c", "Int32ul", nullptr},
            {"unk_30", "Int64ul", "G < G14X"},
            {"unk_38", "Int64ul", "G < G14X"},
        }},
        // microsequence.py:360
        {"Start3DStruct6", false, {
            {"tvb_overflow_count", "Int64ul", nullptr},
            {"unk_8", "Int32ul", nullptr},
            {"unk_c", "Int32ul", nullptr},
            {"unk_10", "Int32ul", nullptr},
            {"encoder_id", "Int64ul", nullptr},
            {"unk_1c", "Int32ul", nullptr},
            {"sampler_array", "Int64ul", nullptr},
            {"sampler_count", "Int32ul", nullptr},
            {"sampler_max", "Int32ul", nullptr},
            {"unk_30", "Int32ul", nullptr},
            {"unk_34", "Int32ul", nullptr},
            {"unk_38", "Int32ul", nullptr},
        }},
        // microsequence.py:376
        {"Start3DStruct7", false, {
            {"unk_0_0", "Int32ul", "V >= V13_3"},
            {"unk_0", "Int64ul", nullptr},
            {"stamp1_addr", "WrappedPointer", nullptr},
            {"stamp2_addr", "WrappedPointer", nullptr},
            {"stamp_value", "Int32ul", nullptr},
            {"ev_3d", "Int32ul", nullptr},
            {"evctl_index", "Int32ul", nullptr},
            {"unk_24", "Int32ul", nullptr},
            {"uuid", "Int32ul", nullptr},
            {"queue_cmd_count", "Int32ul", nullptr},
            {"unk_30", "Int32ul", nullptr},
        }},
        // microsequence.py:398
        {"Attachment", false, {
            {"address", "Int64ul", nullptr},
            {"size", "Int32ul", nullptr},
            {"unk_c", "Int16ul", nullptr},
            {"unk_e", "Int16ul", nullptr},
        }},
        // microsequence.py:412
        {"Start3DCmd", false, {
            {"magic", "Const(0x24, Int32ul)", nullptr},
            {"struct1_addr", "Int64ul", nullptr},
            {"struct2_addr", "Int64ul", nullptr},
            {"registers_addr", "Int64ul", "G >= G14X"},
            {"buf_thing_addr", "Int64ul", nullptr},
            {"stats_ptr", "Int64ul", nullptr},
            {"busy_flag_ptr", "Int64ul", nullptr},
            {"struct6_addr", "Int64ul", nullptr},
            {"struct7_addr", "Int64ul", nullptr},
            {"cmdqueue_ptr", "Int64ul", nullptr},
            {"workitem_ptr", "Int64ul", nullptr},
            {"context_id", "Int32ul", nullptr},
            {"unk_50", "Int32ul", nullptr},
            {"submission_id", "Int32ul", nullptr},
            {"buffer_mgr_slot", "Int32ul", nullptr},
            {"unk_5c", "Int32ul", nullptr},
            {"queue_cmd_count", "Int64ul", nullptr},
            {"unk_68", "Int32ul", nullptr},
            {"unk_buf_ptr", "Int64ul", nullptr},
            {"unk_buf2_ptr", "Int64ul", nullptr},
            {"unk_7c_0", "Int64ul", "V >= V13_3"},
            {"unk_7c", "Int32ul", nullptr},
            {"unk_80", "Int32ul", nullptr},
            {"unk_84", "Int32ul", nullptr},
            {"uuid", "Int32ul", nullptr},
            {"attachments", "Array(16, Attachment)", nullptr},
            {"num_attachments", "Int32ul", nullptr},
            {"unk_190", "Int32ul", nullptr},
            {"counter", "Int64ul", "V >= V13_0B4"},
            {"unkptr_19c", "Int64ul", "V >= V13_0B4"},
        }},
        // microsequence.py:450
        {"Finalize3DCmd", false, {
            {"magic", "Const(0x25, Int32ul)", nullptr},
            {"uuid", "Int32ul", nullptr},
            {"unk_8", "Int32ul", nullptr},
            {"stamp_addr", "Int64ul", nullptr},
            {"stamp_value", "Int32ul", nullptr},
            {"unk_18", "Int32ul", nullptr},
            {"buf_thing_addr", "Int64ul", nullptr},
            {"buffer_mgr_addr", "Int64ul", nullptr},
            {"unk_2c", "Int64ul", nullptr},
            {"stats_ptr", "Int64ul", nullptr},
            {"struct7_addr", "Int64ul", nullptr},
            {"busy_flag_ptr", "Int64ul", nullptr},
            {"cmdqueue_ptr", "Int64ul", nullptr},
            {"workitem_ptr", "Int64ul", nullptr},
            {"unk_5c", "Int64ul", nullptr},
            {"unk_buf_ptr", "Int64ul", nullptr},
            {"unk_6c_0", "Int64ul", "V >= V13_3"},
            {"unk_6c", "Int64ul", nullptr},
            {"unk_74", "Int64ul", nullptr},
            {"unk_7c", "Int64ul", nullptr},
            {"unk_84", "Int64ul", nullptr},
            {"unk_8c", "Int64ul", nullptr},
            {"unk_8c_g14", "Int64ul", "G == G14 && V < V13_0B4"},
            {"restart_branch_offset", "Int32sl", nullptr},
            {"unk_98", "Int32ul", nullptr},
            {"unk_9c", "HexDump(Bytes(0x10))", "V >= V13_0B4"},
        }},
        // microsequence.py:484
        {"TilingParameters", false, {
            {"size1", "Int32ul", nullptr},
            {"unk_4", "Int32ul", nullptr},
            {"unk_8", "Int32ul", nullptr},
            {"x_max", "Dec(Int16ul)", nullptr},
            {"y_max", "Dec(Int16ul)", nullptr},
            {"tile_count", "Int32ul", nullptr},
            {"x_blocks", "Int32ul", nullptr},
            {"y_blocks", "Int32ul", nullptr},
            {"size2", "Int32ul", nullptr},
            {"size3", "Int32ul", nullptr},
            {"unk_24", "Int32ul", nullptr},
            {"unk_28", "Int32ul", nullptr},
            {"helper_cfg", "Int32ul", nullptr},
        }},
        // microsequence.py:501
        {"StartTACmdStruct2", false, {
            {"unk_0", "Hex(Int64ul)", nullptr},
            {"unk_8", "Hex(Int32ul)", nullptr},
            {"unk_c", "Hex(Int32ul)", nullptr},
            {"tvb_tilemap", "Hex(Int64ul)", nullptr},
            {"tvb_cluster_tilemaps", "Hex(Int64ul)", "G < G14"},
            {"tpc", "Hex(Int64ul)", nullptr},
            {"tvb_heapmeta_addr", "Hex(Int64ul)", nullptr},
            {"iogpu_unk_54", "Int32ul", nullptr},
            {"iogpu_unk_55", "Int32ul", nullptr},
            {"iogpu_unk_56", "Int64ul", nullptr},
            {"tvb_cluster_meta1", "Int64ul", "G < G14"},
            {"unk_48", "Int64ul", nullptr},
            {"unk_50", "Int64ul", nullptr},
            {"tvb_heapmeta_addr2", "Int64ul", nullptr},
            {"unk_60", "Int64ul", "G < G14"},
            {"core_mask", "Int64ul", "G < G14"},
            {"iogpu_deflake_1", "Int64ul", nullptr},
            {"iogpu_deflake_2", "Int64ul", nullptr},
            {"unk_80", "Int64ul", nullptr},
            {"iogpu_deflake_3", "Int64ul", nullptr},
            {"encoder_addr", "Int64ul", nullptr},
            {"tvb_cluster_meta2", "Int64ul", "G < G14"},
            {"tvb_cluster_meta3", "Int64ul", "G < G14"},
            {"tiling_control", "Int64ul", "G < G14"},
            {"unk_b0", "Array(6, Hex(Int64ul))", nullptr},
            {"pipeline_base", "Int64ul", nullptr},
            {"tvb_cluster_meta4", "Int64ul", "G < G14"},
            {"unk_f0", "Int64ul", "G < G14"},
            {"unk_f8", "Int64ul", nullptr},
            {"helper_program", "Int32ul", nullptr},
            {"unk_104", "Int32ul", nullptr},
            {"helper_arg", "Int64ul", nullptr},
            {"unk_110", "Hex(Int64ul)", nullptr},
            {"unk_118", "Int32ul", nullptr},
            {"", "ZPadding(8 * 9)", "G >= G14"},
        }},
        // microsequence.py:540
        {"StartTACmdStruct3", false, {
            {"unk_480", "Array(6, Int32ul)", nullptr},
            {"unk_498", "Int64ul", nullptr},
            {"unk_4a0", "Int32ul", nullptr},
            {"iogpu_deflake_1", "Int64ul", nullptr},
            {"unk_4ac", "Int32ul", nullptr},
            {"unk_4b0", "Int64ul", nullptr},
            {"unk_4b8", "Int32ul", nullptr},
            {"unk_4bc", "Int64ul", nullptr},
            {"unk_4c4_padding", "HexDump(Bytes(0x48))", nullptr},
            {"unk_50c", "Int32ul", nullptr},
            {"unk_510", "Int64ul", nullptr},
            {"unk_518", "Int64ul", nullptr},
            {"unk_520", "Int64ul", nullptr},
            {"unk_528", "Int32ul", nullptr},
            {"unk_52c", "Int32ul", nullptr},
            {"unk_530", "Int32ul", nullptr},
            {"encoder_id", "Int32ul", nullptr},
            {"unk_538", "Int32ul", nullptr},
            {"unk_53c", "Int32ul", nullptr},
            {"sampler_array", "Int64ul", nullptr},
            {"sampler_count", "Int32ul", nullptr},
            {"sampler_max", "Int32ul", nullptr},
            {"unk_550", "Array(6, Int32ul)", nullptr},
            {"stamp1_addr", "WrappedPointer", nullptr},
            {"stamp2_addr", "WrappedPointer", nullptr},
            {"stamp_value", "Int32ul", nullptr},
            {"ev_ta", "Int32ul", nullptr},
            {"evctl_index", "Int32ul", nullptr},
            {"unk_584", "Int32ul", nullptr},
            {"uuid2", "Int32ul", nullptr},
            {"queue_cmd_count", "Int32ul", nullptr},
            {"unk_590", "Int32ul", nullptr},
        }},
        // microsequence.py:583
        {"StartTACmd", false, {
            {"magic", "Const(0x22, Int32ul)", nullptr},
            {"tiling_params_addr", "Int64ul", nullptr},
            {"struct2_addr", "Int64ul", nullptr},
            {"registers_addr", "Int64ul", "G >= G14X"},
            {"buffer_mgr_addr", "Int64ul", nullptr},
            {"buf_thing_addr", "Int64ul", nullptr},
            {"stats_ptr", "Int64ul", nullptr},
            {"cmdqueue_ptr", "Int64ul", nullptr},
            {"context_id", "Int32ul", nullptr},
            {"unk_38", "Int32ul", nullptr},
            {"submission_id", "Int32ul", nullptr},
            {"buffer_mgr_slot", "Int64ul", nullptr},
            {"unk_48", "Int64ul", nullptr},
            {"unk_50", "Int32ul", nullptr},
            {"struct3_addr", "Int64ul", nullptr},
            {"unkptr_5c", "Int64ul", nullptr},
            {"unk_64", "Int32ul", nullptr},
            {"unk_68", "Int32ul", nullptr},
            {"uuid", "Int32ul", nullptr},
            {"unk_70", "Int32ul", nullptr},
            {"unk_74", "Array(29, Int64ul)", nullptr},
            {"unk_15c", "Int32ul", nullptr},
            {"unk_160", "Int64ul", nullptr},
            {"unk_168", "Int32ul", nullptr},
            {"unk_16c", "Int32ul", nullptr},
            {"unk_170", "Int64ul", nullptr},
            {"counter", "Int64ul", "V >= V13_0B4"},
            {"unkptr_180", "Int64ul", "V >= V13_0B4"},
            {"unk_178", "Int32ul", nullptr},
        }},
        // microsequence.py:619
        {"FinalizeTACmd", false, {
            {"magic", "Const(0x23, Int32ul)", nullptr},
            {"buf_thing_addr", "Int64ul", nullptr},
            {"buffer_mgr_addr", "Int64ul", nullptr},
            {"stats_ptr", "Int64ul", nullptr},
            {"cmdqueue_ptr", "Int64ul", nullptr},
            {"context_id", "Int32ul", nullptr},
            {"unk_28", "Int32ul", nullptr},
            {"struct3_addr", "Int64ul", nullptr},
            {"unk_34", "Int32ul", nullptr},
            {"uuid", "Int32ul", nullptr},
            {"stamp_addr", "Int64ul", nullptr},
            {"stamp_value", "Int32ul", nullptr},
            {"unk_48", "Int64ul", nullptr},
            {"unk_50", "Int32ul", nullptr},
            {"unk_54", "Int32ul", nullptr},
            {"unk_58", "Int64ul", nullptr},
            {"unk_60", "Int32ul", nullptr},
            {"unk_64", "Int32ul", nullptr},
            {"unk_68", "Int32ul", nullptr},
            {"unk_6c_g14", "Int64ul", "G == G14 && V < V13_0B4"},
            {"restart_branch_offset", "Int32sl", nullptr},
            {"unk_70", "Int32ul", nullptr},
            {"unk_74", "HexDump(Bytes(0x10))", "V >= V13_0B4"},
        }},
        // microsequence.py:649
        {"ComputeArgs", false, {
            {"unk", "Bytes(0x7fa0)", nullptr},
            {"arg_buffers", "Array(8, Int64ul)", nullptr},
            {"threadgroups_per_grid_addr", "Int64ul", nullptr},
            {"threads_per_threadgroup_addr", "Int64ul", nullptr},
        }},
        // microsequence.py:657
        {"JobMeta", false, {
            {"unk_0", "Int32ul", nullptr},
            {"stamp_addr", "WrappedPointer", nullptr},
            {"fw_stamp_addr", "WrappedPointer", nullptr},
            {"stamp_value", "Int32ul", nullptr},
            {"stamp_slot", "Int32ul", nullptr},
            {"evctl_index", "Int32ul", nullptr},
            {"unk_20", "Int32ul", nullptr},
            {"uuid", "Int32ul", nullptr},
            {"queue_cmd_count", "Int32ul", nullptr},
        }},
        // microsequence.py:672
        {"EncoderParams", false, {
            {"unk_0", "Int32ul", nullptr},
            {"unk_4", "Int32ul", nullptr},
            {"unk_8", "Int32ul", nullptr},
            {"encoder_id", "Int32ul", nullptr},
            {"unk_10", "Int32ul", nullptr},
            {"iogpu_compute_unk44", "Int32ul", nullptr},
            {"seq_buffer", "Int64ul", nullptr},
            {"unk_1c", "Int64ul", nullptr},
        }},
        // microsequence.py:684
        {"SubBufferList", false, {
            {"buffers", "Array(256 + 12, Array(4, Int32ul))", nullptr},
        }},
        // microsequence.py:700
        {"HelperArg", false, {
            {"core_stride", "Int32ul", nullptr},
            {"alloc_size_map", "Array(16, Int16ul)", nullptr},
            {"max_subgroups", "Array(16, Int16ul)", nullptr},
            {"core_list", "Array(128, Int16ul)", nullptr},
        }},
        // microsequence.py:708
        {"ComputeInfo", false, {
            {"iogpu_deflake_1", "Int64ul", nullptr},
            {"encoder", "Int64ul", nullptr},
            {"iogpu_deflake_2", "Int64ul", nullptr},
            {"iogpu_deflake_3", "Int64ul", nullptr},
            {"iogpu_deflake_4", "Int64ul", nullptr},
            {"iogpu_deflake_5", "Int64ul", nullptr},
            {"pipeline_base", "Int64ul", nullptr},
            {"unk_38", "Int64ul", nullptr},
            {"helper_program", "Int32ul", nullptr},
            {"unk_44", "Int32ul", nullptr},
            {"helper_arg", "Int64ul", nullptr},
            {"helper_cfg", "Int32ul", nullptr},
            {"unk_54", "Int32ul", nullptr},
            {"unk_58", "Int32ul", nullptr},
            {"unk_5c", "Int32ul", nullptr},
            {"iogpu_unk_40", "Int32ul", nullptr},
            {"unk_pad", "ZPadding(0xec)", nullptr},
        }},
        // microsequence.py:732
        {"ComputeInfo2", false, {
            {"unk_0_0", "ZPadding(4)", "V >= V13_0B4"},
            {"unk_0", "HexDump(Bytes(0x24))", nullptr},
            {"iogpu_deflake_1", "Int64ul", nullptr},
            {"encoder_end", "Int64ul", nullptr},
            {"unk_34", "HexDump(Bytes(0x20))", nullptr},
            {"unk_g14x", "Int32ul", nullptr},
            {"unk_58", "Int32ul", nullptr},
            {"unk_5c", "ZPadding(4)", "V < V13_0B4"},
        }},
        // microsequence.py:744
        {"StartComputeCmd", false, {
            {"magic", "Const(0x29, Int32ul)", nullptr},
            {"unk_buf_addr", "Int64ul", nullptr},
            {"computeinfo_addr", "Int64ul", nullptr},
            {"registers_addr", "Int64ul", "G >= G14X"},
            {"stats_ptr", "Int64ul", nullptr},
            {"cmdqueue_ptr", "Int64ul", nullptr},
            {"context_id", "Int32ul", nullptr},
            {"unk_28", "Int32ul", nullptr},
            {"counter1", "Int32ul", nullptr},
            {"counter2", "Int32ul", nullptr},
            {"unk_34", "Int32ul", nullptr},
            {"unk_38", "Int32ul", nullptr},
            {"computeinfo2_addr", "Int64ul", nullptr},
            {"unk_44", "Int32ul", nullptr},
            {"uuid", "Int32ul", nullptr},
            {"attachments", "Array(16, Attachment)", nullptr},
            {"num_attachments", "Int32ul", nullptr},
            {"padding", "Bytes(4)", nullptr},
            {"unk_flag_addr", "Int64ul", "V >= V13_0B4"},
            {"counter", "Int64ul", "V >= V13_0B4"},
            {"event_ctrl_buf_addr", "Int64ul", "V >= V13_0B4"},
        }},
        // microsequence.py:770
        {"FinalizeComputeCmd", false, {
            {"magic", "Const(0x2a, Int32ul)", nullptr},
            {"unkptr_4", "Int64ul", nullptr},
            {"cmdqueue_ptr", "Int64ul", nullptr},
            {"context_id", "Int32ul", nullptr},
            {"unk_18", "Int32ul", "V < V13_0B4"},
            {"computeinfo2_addr", "Int64ul", nullptr},
            {"unk_24", "Int32ul", nullptr},
            {"uuid", "Int32ul", nullptr},
            {"stamp", "Int64ul", nullptr},
            {"stamp_value", "Int32ul", nullptr},
            {"unk_38", "Int32ul", nullptr},
            {"unk_3c", "Int32ul", nullptr},
            {"unk_40", "Int32ul", nullptr},
            {"unk_44", "Int32ul", nullptr},
            {"unk_48", "Int32ul", nullptr},
            {"unk_4c", "Int32ul", nullptr},
            {"unk_50", "Int32ul", nullptr},
            {"unk_54", "Int32ul", nullptr},
            {"unk_58", "Int32ul", nullptr},
            {"unk_5c_g14", "Int64ul", "G == G14 && V < V13_0B4"},
            {"restart_branch_offset", "Int32sl", nullptr},
            {"unk_60", "Int32ul", nullptr},
            {"unk_64", "HexDump(Bytes(0xd))", "V >= V13_0B4"},
            {"unkptr_71", "Int64ul", "V >= V13_0B4"},
            {"pad_79", "ZPadding(7)", "V >= V13_0B4"},
        }},
        // microsequence.py:799
        {"BlitInfo", false, {
            {"unk_18", "Int64ul", nullptr},
            {"unk_20", "Int64ul", nullptr},
            {"unk_28", "Int64ul", nullptr},
            {"unk_30", "Int64ul", nullptr},
            {"unk_38", "Int64ul", nullptr},
            {"unk_40", "Int64ul", nullptr},
            {"unk_48", "HexDump(Bytes(0xa0))", nullptr},
            {"unkptr_e8", "Int64ul", nullptr},
            {"unk_f0", "Int64ul", nullptr},
            {"unkptr_f8", "Int64ul", nullptr},
            {"pipeline_base", "Int64ul", nullptr},
            {"unk_108", "Int64ul", nullptr},
            {"unk_110", "HexDump(Bytes(0x248))", nullptr},
            {"unk_358", "Int32ul", nullptr},
            {"unk_35c", "Int32ul", nullptr},
            {"unk_360", "Int32ul", nullptr},
            {"unk_364", "Int32ul", nullptr},
            {"unk_368", "Float32l", nullptr},
            {"unk_36c", "Float32l", nullptr},
            {"unk_370", "Int64ul", nullptr},
            {"unk_378", "Int64ul", nullptr},
            {"unk_380", "Int64ul", nullptr},
            {"unk_388", "Int64ul", nullptr},
            {"unk_390", "HexDump(Bytes(0xa8))", nullptr},
        }},
        // microsequence.py:827
        {"BlitInfo2", false, {
            {"unk_0", "HexDump(Bytes(0x24))", nullptr},
            {"unk_24", "Int64ul", nullptr},
            {"unk_470", "Int64ul", nullptr},
            {"unk_478", "Int32ul", nullptr},
            {"unk_47c", "Int32ul", nullptr},
            {"unk_480", "Int64ul", nullptr},
            {"unk_488", "Int64ul", nullptr},
        }},
        // microsequence.py:838
        {"StartBlitCmd", false, {
            {"magic", "Const(0x26, Int32ul)", nullptr},
            {"unkptr_4", "Int64ul", nullptr},
            {"unkptr_c", "Int64ul", nullptr},
            {"registers_addr", "Int64ul", nullptr},
            {"unk_1c_0", "Int32ul", "G >= G14X"},
            {"unkptr_1c", "Int64ul", nullptr},
            {"unkptr_24", "Int64ul", nullptr},
            {"context_id", "Int32ul", nullptr},
            {"unk_30", "Int32ul", nullptr},
            {"submission_id", "Int32ul", nullptr},
            {"unk_38", "Int32ul", nullptr},
            {"unk_3c", "Int32ul", nullptr},
            {"unk_40", "Int32ul", nullptr},
            {"unkptr_44", "Int64ul", nullptr},
            {"unkptr_4c", "Int64ul", nullptr},
            {"uuid", "Int32ul", nullptr},
            {"unk_2c", "Int32ul", "G < G14X"},
            {"attachments", "Array(16, Attachment)", nullptr},
            {"num_attachments", "Int32ul", nullptr},
            {"unk_160", "Int32ul", nullptr},
            {"counter", "Int64ul", "V >= V13_0B4"},
            {"unkptr_19c", "Int64ul", "V >= V13_0B4"},
        }},
        // microsequence.py:864
        {"FinalizeBlitCmd", false, {
            {"magic", "Const(0x27, Int32ul)", nullptr},
            {"unkptr_4", "Int64ul", nullptr},
            {"unkptr_c", "Int64ul", nullptr},
            {"context_id", "Int32ul", nullptr},
            {"unk_18", "Int32ul", nullptr},
            {"unkptr_1c", "Int64ul", nullptr},
            {"uuid", "Int32ul", nullptr},
            {"unk_28", "Int32ul", "V < V13_3"},
            {"stamp_addr", "Int64ul", nullptr},
            {"stamp_value", "Int32ul", nullptr},
            {"unk_38", "HexDump(Bytes(0x24))", nullptr},
            {"restart_branch_offset", "Int32sl", nullptr},
            {"unk_60", "Int32ul", nullptr},
            {"unk_5d8_0", "Int32ul", "V >= V13_0B4"},
            {"unk_5d8_4", "Int8ul", "V >= V13_0B4"},
            {"evctl_buf_addr", "Int64ul", "V >= V13_0B4"},
            {"unk_5d8_4", "Array(3, Int8ul)", "V >= V13_0B4"},
            {"unk_0", "Int32ul", "V >= V13_0B4"},
            {"unkptr_1", "Int64ul", "V >= V13_0B4"},
            {"unkptr_2", "Int64ul", "V >= V13_0B4"},
            {"unkptr_3", "Int64ul", "V >= V13_0B4"},
            {"unkptr_4", "Int64ul", "V >= V13_0B4"},
            {"unkptr_5", "Int64ul", "V >= V13_0B4"},
            {"unk_9c", "Int64ul", "V >= V13_0B4"},
            {"unkptr_6", "Int64ul", "V >= V13_0B4"},
            {"unk_ac", "HexDump(Bytes(0x30))", "V >= V13_0B4"},
            {"unk_dc", "Int32ul", "V >= V13_0B4"},
            {"unk_e0", "HexDump(Bytes(0x14))", "V >= V13_0B4"},
        }},
        // microsequence.py:897
        {"EndCmd", false, {
            {"magic", "Const(0x18, Int8ul)", nullptr},
            {"unk_1", "Int8ul", nullptr},
            {"unk_2", "Int8ul", nullptr},
            {"flags", "Int8ul", nullptr},
        }},
        // microsequence.py:911
        {"TimestampCmd", false, {
            {"magic", "Const(0x19, Int8ul)", nullptr},
            {"unk_1", "Int8ul", nullptr},
            {"unk_2", "Int8ul", nullptr},
            {"unk_3", "Int8ul", nullptr},
            {"ts0_addr", "Int64ul", nullptr},
            {"ts_pointers_addr", "Int64ul", nullptr},
            {"unk_addr", "Int64ul", nullptr},
            {"cmdqueue_ptr", "Int64ul", nullptr},
            {"user_ts_pointers_addr", "Int64ul", nullptr},
            {"unk_ts_addr", "Int64ul", "V >= V13_0B4"},
            {"uuid", "Int32ul", nullptr},
            {"unk_30", "Int32ul", nullptr},
        }},
        // microsequence.py:931
        {"WaitForInterruptCmd", false, {
            {"magic", "Const(0x01, Int8ul)", nullptr},
            {"unk_1", "Int8ul", nullptr},
            {"unk_2", "Int8ul", nullptr},
            {"unk_3", "Int8ul", nullptr},
        }},
        // microsequence.py:945
        {"Wait2Cmd", false, {
            {"magic", "Const(0x02, Int32ul)", nullptr},
        }},
        // microsequence.py:950
        {"NopCmd", false, {
            {"magic", "Const(0x00, Int32ul)", nullptr},
        }},
        // microsequence.py:960
        {"Write32Cmd", false, {
            {"magic", "Const(0x0e, Int8ul)", nullptr},
            {"unk_1", "Int8ul", nullptr},
            {"unk_2", "Int8ul", nullptr},
            {"unk_3", "Int8ul", nullptr},
            {"addr", "Int64ul", nullptr},
            {"val", "Int32ul", nullptr},
        }},
        // microsequence.py:977
        {"Store32Cmd", false, {
            {"magic", "Const(0x0e, Int8ul)", nullptr},
            {"unk_1", "Int8ul", nullptr},
            {"unk_2", "Int8ul", nullptr},
            {"unk_3", "Int8ul", nullptr},
            {"addr", "Int64ul", nullptr},
        }},
        // microsequence.py:991
        {"Store64Cmd", false, {
            {"magic", "Const(0x0f, Int8ul)", nullptr},
            {"unk_1", "Int8ul", nullptr},
            {"unk_2", "Int8ul", nullptr},
            {"unk_3", "Int8ul", nullptr},
            {"addr", "Int64ul", nullptr},
        }},
        // microsequence.py:1005
        {"Write64Cmd", false, {
            {"magic", "Const(0x0f, Int8ul)", nullptr},
            {"unk_1", "Int8ul", nullptr},
            {"unk_2", "Int8ul", nullptr},
            {"unk_3", "Int8ul", nullptr},
            {"addr", "Int64ul", nullptr},
            {"val", "Int64ul", nullptr},
        }},
        // microsequence.py:1022
        {"Read32Cmd", false, {
            {"magic", "Const(0x10, Int8ul)", nullptr},
            {"unk_1", "Int8ul", nullptr},
            {"unk_2", "Int8ul", nullptr},
            {"unk_3", "Int8ul", nullptr},
            {"addr", "Int64ul", nullptr},
        }},
        // microsequence.py:1036
        {"Read64Cmd", false, {
            {"magic", "Const(0x11, Int8ul)", nullptr},
            {"unk_1", "Int8ul", nullptr},
            {"unk_2", "Int8ul", nullptr},
            {"unk_3", "Int8ul", nullptr},
            {"addr", "Int64ul", nullptr},
        }},
        // microsequence.py:1050
        {"ALUCmd", false, {
            {"magic", "Const(0x16, Int8ul)", nullptr},
            {"v1", "Int8ul", nullptr},
            {"op", "Int16ul", nullptr},
            {"arg", "Int64ul", nullptr},
        }},
        // microsequence.py:1070
        {"Add16Cmd", false, {
            {"magic", "Const(0x17, Int8ul)", nullptr},
            {"arg1", "Int16ul", nullptr},
            {"arg2", "Int8ul", nullptr},
        }},
        // microsequence.py:1082
        {"CompleteCmd", false, {
            {"magic", "Const(0x2b, Int8ul)", nullptr},
            {"", "ZPadding(3)", nullptr},
            {"unk", "Int64ul", nullptr},
            {"stamp_addr", "Int64ul", nullptr},
            {"stamp_val", "Int32ul", nullptr},
            {"pad", "ZPadding(0x14)", nullptr},
        }},
        // microsequence.py:1096
        {"AbortCmd", false, {
            {"magic", "Const(0x2c, Int8ul)", nullptr},
            {"", "ZPadding(3)", nullptr},
            {"bits", "Int32ul", nullptr},
            {"unk1", "Int32ul", nullptr},
            {"unk2", "Int64ul", nullptr},
            {"unk3", "Int64ul", nullptr},
            {"stamp_addr", "Int64ul", nullptr},
            {"stamp_val", "Int32ul", nullptr},
            {"pad", "ZPadding(0x14)", nullptr},
        }},
        // microsequence.py:1116
        {"DoorbellCmd", false, {
            {"magic", "Const(0x03, Int8ul)", nullptr},
            {"pad", "Int8ul", nullptr},
            {"arg", "Int16ul", nullptr},
        }},
        // microsequence.py:1128
        {"ProfileCaptureCmd", false, {
            {"magic", "Const(0x1f, Int8ul)", nullptr},
            {"arg0", "Int8ul", nullptr},
            {"arg1", "Int8ul", nullptr},
            {"arg2", "Int8ul", nullptr},
            {"encoder_id", "Int32ul", nullptr},
            {"uuid", "Int32ul", nullptr},
            {"workitem_ptr", "Int64ul", nullptr},
        }},
        // cmdqueue.py:9
        {"WorkCommandBarrier", false, {
            {"magic", "Const(0x4, Int32ul)", nullptr},
            {"stamp_addr", "Int64ul", nullptr},
            {"wait_value", "Int32ul", nullptr},
            {"event", "Int32ul", nullptr},
            {"stamp_self", "Int32ul", nullptr},
            {"uuid", "Int32ul", nullptr},
            {"unk", "Default(Int32ul, 0)", nullptr},
            {"pad", "ZPadding(0x20)", "G >= G14X"},
        }},
        // cmdqueue.py:30
        {"WorkCommandInitBM", false, {
            {"magic", "Const(0x6, Hex(Int32ul))", nullptr},
            {"context_id", "Hex(Int32ul)", nullptr},
            {"buffer_mgr_slot", "Hex(Int32ul)", nullptr},
            {"unk_c", "Hex(Int32ul)", nullptr},
            {"unk_10", "Hex(Int32ul)", nullptr},
            {"buffer_mgr_addr", "Int64ul", nullptr},
            {"stamp_value", "Hex(Int32ul)", nullptr},
        }},
        // cmdqueue.py:49
        {"WorkCommandComputeUnk10", false, {
            {"magic", "Const(0xa, Hex(Int32ul))", nullptr},
            {"unk", "Hex(Int32ul)", nullptr},
        }},
        // cmdqueue.py:58
        {"WorkCommandComputeUnk11", false, {
            {"magic", "Const(0xb, Hex(Int32ul))", nullptr},
            {"unk", "Hex(Int32ul)", nullptr},
        }},
        // cmdqueue.py:67
        {"Flag", true, {{"", "Hex(Int32ul)", nullptr}}},
        // cmdqueue.py:73
        {"LinkedListHead", false, {
            {"prev", "Int64ul", nullptr},
            {"next", "Int64ul", nullptr},
        }},
        // cmdqueue.py:84
        {"EventControlUnkBuf", true, {{"", "HexDump(Bytes(0x8))", nullptr}}},
        // cmdqueue.py:91
        {"EventControl", false, {
            {"event_count_addr", "Int64ul", nullptr},
            {"submission_id", "Int32ul", nullptr},
            {"cur_count", "Int32ul", nullptr},
            {"unk_10", "Int32ul", nullptr},
            {"unk_14", "Int32ul", nullptr},
            {"unk_18", "Int64ul", nullptr},
            {"unk_20", "Int32ul", nullptr},
            {"vm_slot", "Int32ul", nullptr},
            {"has_ta", "Int32ul", nullptr},
            {"pstamp_ta", "Array(4, Int64ul)", nullptr},
            {"has_3d", "Int32ul", nullptr},
            {"pstamp_3d", "Array(4, Int64ul)", nullptr},
            {"has_cp", "Int32ul", nullptr},
            {"pstamp_cp", "Array(4, Int64ul)", nullptr},
            {"in_list", "Int32ul", nullptr},
            {"unk_98_g14_0", "HexDump(Bytes(0x14))", "G >= G14 && V < V13_0B4"},
            {"list_head", "LinkedListHead", nullptr},
            {"unk_a8_g14_0", "ZPadding(4)", "G >= G14 && V < V13_0B4"},
            {"unk_buf", "EventControlUnkBuf", "V >= V13_0B4"},
        }},
        // cmdqueue.py:132
        {"WorkCommandCP", false, {
            {"magic", "Const(0x3, Hex(Int32ul))", nullptr},
            {"counter", "Int64ul", "V >= V13_0B4"},
            {"unk_4", "Hex(Int32ul)", nullptr},
            {"context_id", "Hex(Int32ul)", nullptr},
            {"event_control_addr", "Hex(Int64ul)", nullptr},
            {"unk_2c", "Int32ul", nullptr},
            {"registers", "Array(128, RegisterDefinition)", "G >= G14X"},
            {"unk_g14x", "Default(Array(64, Int32ul), [0]*64)", "G >= G14X"},
            {"unk_buf", "HexDump(Bytes(0x50))", "G < G14X"},
            {"compute_info", "ComputeInfo", "G < G14X"},
            {"registers_addr", "Int64ul", nullptr},
            {"register_count", "Int16ul", nullptr},
            {"registers_length", "Int16ul", nullptr},
            {"unk_pad", "HexDump(Bytes(0x24))", nullptr},
            {"microsequence_ptr", "Hex(Int64ul)", nullptr},
            {"microsequence_size", "Hex(Int32ul)", nullptr},
            {"compute_info2", "ComputeInfo2", nullptr},
            {"encoder_params", "EncoderParams", nullptr},
            {"job_meta", "JobMeta", nullptr},
            {"ts1", "TimeStamp", nullptr},
            {"ts_pointers", "TimeStampPointers", nullptr},
            {"user_ts_pointers", "TimeStampPointers", nullptr},
            {"client_sequence", "Int8ul", nullptr},
            {"unk_ts2", "TimeStamp", "V >= V13_0B4"},
            {"unk_ts", "TimeStamp", "V >= V13_0B4"},
            {"unk_2e1", "Default(HexDump(Bytes(0x1c)), bytes(0x1c))", "V >= V13_0B4"},
            {"unk_flag", "Flag", "V >= V13_0B4"},
            {"unk_pad", "Default(HexDump(Bytes(0x10)), bytes(0x10))", "V >= V13_0B4"},
            {"pad_2d9", "Default(HexDump(Bytes(0x7)), bytes(0x7))", nullptr},
        }},
        // cmdqueue.py:192
        {"WorkCommand0_UnkBuf", true, {{"", "HexDump(Bytes(0x18))", nullptr}}},
        // cmdqueue.py:198
        {"WorkCommand1_UnkBuf", true, {{"", "HexDump(Bytes(0x110))", nullptr}}},
        // cmdqueue.py:204
        {"WorkCommand1_UnkBuf2", false, {
            {"unk_0", "Int64ul", nullptr},
            {"unk_8", "Int64ul", nullptr},
            {"unk_10", "Int64ul", nullptr},
        }},
        // cmdqueue.py:211
        {"WorkCommand3D", false, {
            {"magic", "Const(0x1, Hex(Int32ul))", nullptr},
            {"counter", "Int64ul", "V >= V13_0B4"},
            {"context_id", "Hex(Int32ul)", nullptr},
            {"unk_8", "Hex(Int32ul)", nullptr},
            {"microsequence_ptr", "Hex(Int64ul)", nullptr},
            {"microsequence_size", "Hex(Int32ul)", nullptr},
            {"event_control_addr", "Hex(Int64ul)", nullptr},
            {"buffer_mgr_addr", "Int64ul", nullptr},
            {"buf_thing_addr", "Int64ul", nullptr},
            {"unk_emptybuf_addr", "Hex(Int64ul)", nullptr},
            {"tvb_tilemap", "Hex(Int64ul)", nullptr},
            {"unk_40", "Hex(Int64ul)", nullptr},
            {"unk_48", "Hex(Int32ul)", nullptr},
            {"tile_blocks_y", "Hex(Int16ul)", nullptr},
            {"tile_blocks_x", "Hex(Int16ul)", nullptr},
            {"unk_50", "Hex(Int64ul)", nullptr},
            {"unk_58", "Hex(Int64ul)", nullptr},
            {"merge_upper_x", "Hex(Float32l)", nullptr},
            {"merge_upper_y", "Hex(Float32l)", nullptr},
            {"unk_68", "Hex(Int64ul)", nullptr},
            {"tile_count", "Hex(Int64ul)", nullptr},
            {"struct_2", "Start3DStruct2", "G < G14X"},
            {"struct_1", "Start3DStruct1", "G < G14X"},
            {"registers", "Array(128, RegisterDefinition)", "G >= G14X"},
            {"unk_g14x", "Default(Array(64, Int32ul), [0]*64)", "G >= G14X"},
            {"struct_3", "Start3DStruct3", nullptr},
            {"unk_758", "Flag", nullptr},
            {"unk_75c", "Flag", nullptr},
            {"unk_buf", "WorkCommand1_UnkBuf", nullptr},
            {"busy_flag", "Flag", nullptr},
            {"struct_6", "Start3DStruct6", nullptr},
            {"struct_7", "Start3DStruct7", nullptr},
            {"unk_buf2", "WorkCommand1_UnkBuf2", nullptr},
            {"ts1", "TimeStamp", nullptr},
            {"ts_pointers", "TimeStampPointers", nullptr},
            {"user_ts_pointers", "TimeStampPointers", nullptr},
            {"client_sequence", "Int8ul", nullptr},
            {"unk_ts2", "TimeStamp", "V >= V13_0B4"},
            {"unk_ts", "TimeStamp", "V >= V13_0B4"},
            {"unk_pad3", "Default(HexDump(Bytes(0x20)), bytes(0x20))", "V >= V13_0B4"},
            {"pad_925", "Default(HexDump(Bytes(0x3)), bytes(0x3))", nullptr},
            {"unk_pad2", "Default(HexDump(Bytes(0x3c)), bytes(0x3c))", "V == V13_3"},
        }},
        // cmdqueue.py:295
        {"WorkCommandTA", false, {
            {"magic", "Const(0x0, Hex(Int32ul))", nullptr},
            {"counter", "Int64ul", "V >= V13_0B4"},
            {"context_id", "Hex(Int32ul)", nullptr},
            {"unk_8", "Hex(Int32ul)", nullptr},
            {"event_control_addr", "Hex(Int64ul)", nullptr},
            {"buffer_mgr_slot", "Hex(Int64ul)", nullptr},
            {"buffer_mgr_addr", "Int64ul", nullptr},
            {"buf_thing_addr", "Int64ul", nullptr},
            {"unk_emptybuf_addr", "Hex(Int64ul)", nullptr},
            {"unk_34", "Hex(Int32ul)", nullptr},
            {"registers", "Array(128, RegisterDefinition)", "G >= G14X"},
            {"unk_154", "Default(HexDump(Bytes(0x100)), bytes(0x100))", "G >= G14X"},
            {"struct_2", "StartTACmdStruct2", "G < G14X"},
            {"unk_154", "Default(HexDump(Bytes(0x268)), bytes(0x268))", "G < G14X"},
            {"tiling_params", "TilingParameters", "G < G14X"},
            {"unk_3e8", "HexDump(Bytes(0x60))", "G < G14X"},
            {"registers_addr", "Int64ul", nullptr},
            {"register_count", "Int16ul", nullptr},
            {"registers_length", "Int16ul", nullptr},
            {"unk_pad", "Int32ul", nullptr},
            {"unkptr_45c", "Int64ul", nullptr},
            {"tvb_size", "Int64ul", nullptr},
            {"microsequence_ptr", "Hex(Int64ul)", nullptr},
            {"microsequence_size", "Hex(Int32ul)", nullptr},
            {"ev_3d", "Int32ul", nullptr},
            {"stamp_value", "Int32ul", nullptr},
            {"struct_3", "StartTACmdStruct3", nullptr},
            {"unk_594", "WorkCommand0_UnkBuf", nullptr},
            {"ts1", "TimeStamp", nullptr},
            {"ts_pointers", "TimeStampPointers", nullptr},
            {"user_ts_pointers", "TimeStampPointers", nullptr},
            {"client_sequence", "Int8ul", nullptr},
            {"unk_ts2", "TimeStamp", "V >= V13_0B4"},
            {"unk_ts", "TimeStamp", "V >= V13_0B4"},
            {"unk_5d8_15", "Default(HexDump(Bytes(0x18)), bytes(0x18))", "V >= V13_0B4"},
            {"pad_5d5", "Default(HexDump(Bytes(0x3)), bytes(0x3))", nullptr},
            {"pad_5d8", "Default(HexDump(Bytes(0x8)), bytes(0x8))", nullptr},
            {"unk_pad2", "Default(HexDump(Bytes(0xc)), bytes(0xc))", "V >= V13_3"},
        }},
        // cmdqueue.py:370
        {"WorkCommandBlit", false, {
            {"magic", "Const(0x2, Int32ul)", nullptr},
            {"counter", "Int64ul", "V >= V13_0B4"},
            {"context_id", "Int32ul", nullptr},
            {"event_control_addr", "Hex(Int64ul)", nullptr},
            {"unk_10", "Hex(Int32ul)", nullptr},
            {"unk_14", "Int32ul", nullptr},
            {"blit_info", "BlitInfo", "G < G14X"},
            {"registers", "Array(128, RegisterDefinition)", "G >= G14X"},
            {"unk_g14x", "Default(Array(64, Int32ul), [0]*64)", "G >= G14X"},
            {"registers_addr", "Int64ul", nullptr},
            {"register_count", "Int16ul", nullptr},
            {"registers_length", "Int16ul", nullptr},
            {"blit_info2", "BlitInfo2", nullptr},
            {"microsequence_ptr", "Hex(Int64ul)", nullptr},
            {"microsequence_size", "Hex(Int32ul)", nullptr},
            {"unkptr_49c", "HexDump(Bytes(0x114))", nullptr},
            {"job_meta", "JobMeta", nullptr},
            {"unk_5d8", "Int32ul", nullptr},
            {"unk_stamp_ptr", "Int64ul", nullptr},
            {"unk_stamp_val", "Int32ul", nullptr},
            {"unk_5ec", "Int32ul", nullptr},
            {"encoder_params", "EncoderParams", nullptr},
            {"unk_618", "Int32ul", nullptr},
            {"ts1", "TimeStamp", nullptr},
            {"ts_pointers", "TimeStampPointers", nullptr},
            {"user_ts_pointers", "TimeStampPointers", nullptr},
            {"client_sequence", "Int8ul", nullptr},
            {"pad_645", "Default(HexDump(Bytes(0x3)), bytes(0x3))", nullptr},
            {"unk_648", "Int32ul", nullptr},
            {"unk_64c", "Int8ul", nullptr},
            {"pad_64d", "Default(HexDump(Bytes(0x7)), bytes(0x7))", nullptr},
        }},
        // cmdqueue.py:408
        {"UnknownWorkCommand", false, {
            {"magic", "Hex(Int32ul)", nullptr},
            {"unk_4", "Hex(Int32ul)", nullptr},
            {"unk_8", "Hex(Int32ul)", nullptr},
            {"unk_c", "Hex(Int32ul)", nullptr},
            {"unk_10", "Hex(Int32ul)", nullptr},
            {"unk_14", "Hex(Int32ul)", nullptr},
            {"unk_18", "Hex(Int32ul)", nullptr},
            {"unk_1c", "Hex(Int32ul)", nullptr},
        }},
        // cmdqueue.py:435
        {"JobList", false, {
            {"first_job", "Default(Int64ul, 0)", nullptr},
            {"last_head", "Int64ul", nullptr},
            {"unkptr_10", "Default(Int64ul, 0)", nullptr},
        }},
        // cmdqueue.py:442
        {"GPUContextData", false, {
            {"queue_table_index", "Int8ul", nullptr},
            {"pid_table_index", "Int8ul", nullptr},
            {"unk_2", "Default(Bytes(3), bytes(3))", nullptr},
            {"unk_5", "Int8ul", nullptr},
            {"unk_6", "Int32ul", nullptr},
            {"unk_a", "Int32ul", nullptr},
            {"unk_e", "Int32ul", nullptr},
            {"unk_12", "Int32ul", nullptr},
            {"unk_16", "Int32ul", nullptr},
            {"unk_1a", "Int32ul", nullptr},
            {"unk_1e", "Int8ul", nullptr},
            {"unk_1f", "Int8ul", nullptr},
            {"unk_20", "Default(Bytes(3), bytes(3))", nullptr},
            {"unk_23", "Int8ul", nullptr},
            {"unk_24", "Default(Bytes(0x1c), bytes(0x1c))", nullptr},
        }},
        // cmdqueue.py:480
        {"CommandQueuePointers", false, {
            {"gpu_doneptr", "Int32ul", nullptr},
            {"", "ZPadding(12)", nullptr},
            {"unk_10", "Int32ul", nullptr},
            {"", "ZPadding(12)", nullptr},
            {"unk_20", "Int32ul", nullptr},
            {"", "ZPadding(12)", nullptr},
            {"gpu_rptr", "Int32ul", nullptr},
            {"", "ZPadding(12)", nullptr},
            {"cpu_wptr", "Int32ul", nullptr},
            {"", "ZPadding(12)", nullptr},
            {"rb_size", "Int32ul", nullptr},
            {"", "ZPadding(12)", nullptr},
        }},
        // cmdqueue.py:505
        {"CommandQueueInfo", false, {
            {"pointers_addr", "Hex(Int64ul)", nullptr},
            {"rb_addr", "Hex(Int64ul)", nullptr},
            {"job_list_addr", "Hex(Int64ul)", nullptr},
            {"gpu_buf_addr", "Hex(Int64ul)", nullptr},
            {"gpu_rptr1", "Hex(Int32ul)", nullptr},
            {"gpu_rptr2", "Hex(Int32ul)", nullptr},
            {"gpu_rptr3", "Hex(Int32ul)", nullptr},
            {"event_id", "Int32sl", nullptr},
            {"priority", "Hex(Int32ul)", nullptr},
            {"unk_34", "Hex(Int32ul)", nullptr},
            {"unk_38", "Hex(Int64ul)", nullptr},
            {"unk_40", "Hex(Int32ul)", nullptr},
            {"unk_44", "Hex(Int32ul)", nullptr},
            {"prio5", "Hex(Int32ul)", nullptr},
            {"unk_4c", "Int32sl", nullptr},
            {"uuid", "Hex(Int32ul)", nullptr},
            {"unk_54", "Int32sl", nullptr},
            {"unk_58", "Hex(Int64ul)", nullptr},
            {"busy", "Hex(Int32ul)", nullptr},
            {"pad1", "ZPadding(0x1c)", nullptr},
            {"unk_80", "Hex(Int32ul)", nullptr},
            {"has_commands", "Hex(Int32ul)", nullptr},
            {"unk_88", "Int32ul", nullptr},
            {"unk_8c", "Int32ul", nullptr},
            {"unk_90", "Int32ul", nullptr},
            {"unk_94", "Int32ul", nullptr},
            {"inflight_commands", "Int32ul", nullptr},
            {"unk_9c", "Int32ul", nullptr},
            {"unk_a0_0", "Int32ul", "V >= V13_2 && G < G14X"},
            {"gpu_context_addr", "Hex(Int64ul)", nullptr},
            {"unk_a8", "Int64ul", nullptr},
            {"unk_b0", "Int32ul", "V >= V13_2 && G < G14X"},
        }},
        // channels.py:16
        {"RunCmdQueueMsg", false, {
            {"queue_type", "Default(Int32ul, 0)", nullptr},
            {"cmdqueue_addr", "Default(Hex(Int64ul), 0)", nullptr},
            {"head", "Default(Int32ul, 0)", nullptr},
            {"event_number", "Default(Int32ul, 0)", nullptr},
            {"new_queue", "Default(Int32ul, 0)", nullptr},
            {"timestamp", "Default(Int64ul, 0)", nullptr},
            {"data", "HexDump(Default(Bytes(0x10), bytes(0x10)))", nullptr},
            {"", "ZPadding(0x10)", "G >= G14 && V >= V13_2 && G < G14X"},
        }},
        // channels.py:45
        {"DC_DestroyContext", false, {
            {"msg_type", "Const(0x17, Int32ul)", "V < V13_3"},
            {"msg_type", "Const(0x18, Int32ul)", "V >= V13_3"},
            {"unk_4", "Hex(Int32ul)", nullptr},
            {"unk_8", "Hex(Int32ul)", nullptr},
            {"unk_c", "Hex(Int32ul)", nullptr},
            {"unk_10", "Hex(Int32ul)", nullptr},
            {"unk_14", "Hex(Int32ul)", nullptr},
            {"unk_18", "Hex(Int32ul)", nullptr},
            {"context_addr", "Hex(Int64ul)", nullptr},
            {"rest", "HexDump(Default(Bytes(0xc), bytes(0xc)))", nullptr},
            {"", "ZPadding(0x10)", "G == G14 && V >= V13_2"},
        }},
        // channels.py:60
        {"DC_Write32", false, {
            {"msg_type", "Const(0x18, Int32ul)", "V < V13_3"},
            {"msg_type", "Const(0x19, Int32ul)", "V >= V13_3"},
            {"addr", "Hex(Int64ul)", nullptr},
            {"data", "Int32ul", nullptr},
            {"unk_10", "Int32ul", nullptr},
            {"unk_14", "Int32ul", nullptr},
            {"unk_18", "Int32ul", nullptr},
            {"unk_1c", "Int32ul", nullptr},
            {"rest", "HexDump(Default(Bytes(0x10), bytes(0x10)))", nullptr},
            {"", "ZPadding(0x10)", "G == G14 && V >= V13_2"},
        }},
        // channels.py:74
        {"DC_Write32B", false, {
            {"msg_type", "Const(0x13, Int32ul)", nullptr},
            {"addr", "Hex(Int64ul)", nullptr},
            {"data", "Int32ul", nullptr},
            {"unk_10", "Int32ul", nullptr},
            {"unk_14", "Int32ul", nullptr},
            {"unk_18", "Int32ul", nullptr},
            {"unk_1c", "Int32ul", nullptr},
            {"rest", "HexDump(Default(Bytes(0x10), bytes(0x10)))", nullptr},
            {"", "ZPadding(0x10)", "G == G14 && V >= V13_2"},
        }},
        // channels.py:87
        {"DC_Init", false, {
            {"msg_type", "Const(0x19, Int32ul)", "V < V13_3"},
            {"msg_type", "Const(0x1a, Int32ul)", "V >= V13_3"},
            {"data", "HexDump(Default(Bytes(0x2c), bytes(0x2c)))", nullptr},
            {"", "ZPadding(0x10)", "G == G14 && V >= V13_2"},
        }},
        // channels.py:95
        {"DC_09", false, {
            {"msg_type", "Const(0x9, Int32ul)", nullptr},
            {"unk_4", "Int64ul", nullptr},
            {"unkptr_c", "Int64ul", nullptr},
            {"unk_14", "Int64ul", nullptr},
            {"data", "HexDump(Default(Bytes(0x14), bytes(0x14)))", nullptr},
            {"", "ZPadding(0x10)", "G == G14 && V >= V13_2"},
        }},
        // channels.py:105
        {"DC_ConfigurePerfCounters", false, {
            {"msg_type", "Const(0xb, Int32ul)", nullptr},
            {"data", "HexDump(Default(Bytes(0x2c), bytes(0x2c)))", nullptr},
            {"", "ZPadding(0x10)", "G == G14 && V >= V13_2"},
        }},
        // channels.py:112
        {"DC_DisablePerfCounters", false, {
            {"msg_type", "Const(0xc, Int32ul)", nullptr},
            {"data", "HexDump(Default(Bytes(0x2c), bytes(0x2c)))", nullptr},
            {"", "ZPadding(0x10)", "G == G14 && V >= V13_2"},
        }},
        // channels.py:119
        {"DC_GrowTVBAck", false, {
            {"msg_type", "Const(0xd, Int32ul)", nullptr},
            {"unk_4", "Int32ul", nullptr},
            {"bm_id", "Int32ul", nullptr},
            {"vm_id", "Int32ul", nullptr},
            {"counter", "Int32ul", nullptr},
            {"rest", "HexDump(Default(Bytes(0x1c), bytes(0x1c)))", nullptr},
            {"", "ZPadding(0x10)", "G == G14 && V >= V13_2"},
        }},
        // channels.py:130
        {"DC_Any", false, {
            {"msg_type", "Int32ul", nullptr},
            {"data", "HexDump(Default(Bytes(0x2c), bytes(0x2c)))", nullptr},
            {"", "ZPadding(0x10)", "G == G14 && V >= V13_2"},
        }},
        // channels.py:137
        {"DC_1e", false, {
            {"msg_type", "Const(0x1e, Int32ul)", nullptr},
            {"unk_4", "Int64ul", nullptr},
            {"unk_c", "Int64ul", nullptr},
            {"data", "HexDump(Default(Bytes(0x1c), bytes(0x1c)))", nullptr},
            {"", "ZPadding(0x10)", "G == G14 && V >= V13_2"},
        }},
        // channels.py:146
        {"DC_UpdateIdleTS", false, {
            {"msg_type", "Const(0x23, Int32ul)", nullptr},
            {"data", "HexDump(Default(Bytes(0x2c), bytes(0x2c)))", nullptr},
            {"", "ZPadding(0x10)", "G == G14 && V >= V13_2"},
        }},
        // channels.py:153
        {"UnknownMsg", false, {
            {"msg_type", "Hex(Int32ul)", nullptr},
            {"data", "HexDump(Bytes(0x2c))", nullptr},
            {"", "ZPadding(0x10)", "G == G14 && V >= V13_2"},
        }},
        // channels.py:177
        {"StatsMsg_Power", false, {
            {"msg_type", "Hex(Const(0x00, Int32ul))", nullptr},
            {"", "ZPadding(0x18)", nullptr},
            {"power", "Hex(Int64ul)", nullptr},
            {"", "ZPadding(0xc)", nullptr},
            {"", "ZPadding(0x10)", "V >= V13_0B4"},
        }},
        // channels.py:189
        {"StatsMsg_PowerOn", false, {
            {"msg_type", "Hex(Const(0x02, Int32ul))", nullptr},
            {"power_off_ticks", "Dec(Int64ul)", nullptr},
            {"", "ZPadding(0x24)", nullptr},
            {"", "ZPadding(0x10)", "V >= V13_0B4"},
        }},
        // channels.py:200
        {"StatsMsg_PowerOff", false, {
            {"msg_type", "Hex(Const(0x03, Int32ul))", nullptr},
            {"power_on_ticks", "Dec(Int64ul)", nullptr},
            {"", "ZPadding(0x24)", nullptr},
            {"", "ZPadding(0x10)", "V >= V13_0B4"},
        }},
        // channels.py:211
        {"StatsMsg_Util", false, {
            {"msg_type", "Hex(Const(0x04, Int32ul))", nullptr},
            {"timestamp", "Hex(Int64ul)", nullptr},
            {"util1", "Dec(Int32ul)", nullptr},
            {"util2", "Dec(Int32ul)", nullptr},
            {"util3", "Dec(Int32ul)", nullptr},
            {"util4", "Dec(Int32ul)", nullptr},
            {"", "ZPadding(0x14)", nullptr},
            {"", "ZPadding(0x10)", "V >= V13_0B4"},
        }},
        // channels.py:225
        {"StatsMsg_AvgPower", false, {
            {"msg_type", "Hex(Const(0x09, Int32ul))", nullptr},
            {"active_cs", "Dec(Int64ul)", nullptr},
            {"unk2", "Hex(Int32ul)", nullptr},
            {"unk3", "Hex(Int32ul)", nullptr},
            {"unk4", "Hex(Int32ul)", nullptr},
            {"avg_power", "Dec(Int32ul)", nullptr},
            {"", "ZPadding(0x14)", nullptr},
            {"", "ZPadding(0x10)", "V >= V13_0B4"},
        }},
        // channels.py:240
        {"StatsMsg_Temp", false, {
            {"msg_type", "Hex(Const(0x0a, Int32ul))", nullptr},
            {"", "ZPadding(8)", nullptr},
            {"raw_value", "Hex(Int32ul)", nullptr},
            {"scale", "Hex(Int32ul)", nullptr},
            {"tmin", "Hex(Int32ul)", nullptr},
            {"tmax", "Hex(Int32ul)", nullptr},
            {"", "ZPadding(0x14)", nullptr},
            {"", "ZPadding(0x10)", "V >= V13_0B4"},
        }},
        // channels.py:256
        {"StatsMsg_PowerState", false, {
            {"msg_type", "Hex(Const(0x0b, Int32ul))", nullptr},
            {"timestamp", "Hex(Int64ul)", nullptr},
            {"last_busy_ts", "Hex(Int64ul)", nullptr},
            {"active", "Hex(Int32ul)", nullptr},
            {"poweroff", "Dec(Int32ul)", nullptr},
            {"unk2", "Dec(Int32ul)", nullptr},
            {"pstate", "Dec(Int32ul)", nullptr},
            {"unk4", "Dec(Int32ul)", nullptr},
            {"unk5", "Dec(Int32ul)", nullptr},
            {"", "ZPadding(4)", nullptr},
            {"", "ZPadding(0x10)", "V >= V13_0B4"},
        }},
        // channels.py:277
        {"StatsMsg_FWBusy", false, {
            {"msg_type", "Hex(Const(0x0c, Int32ul))", nullptr},
            {"timestamp", "Hex(Int64ul)", nullptr},
            {"flag", "Int32ul", nullptr},
            {"", "ZPadding(0x20)", nullptr},
            {"", "ZPadding(0x10)", "V >= V13_0B4"},
        }},
        // channels.py:289
        {"StatsMsg_PState", false, {
            {"msg_type", "Hex(Const(0x0d, Int32ul))", nullptr},
            {"", "ZPadding(8)", nullptr},
            {"ps_min", "Dec(Int32ul)", nullptr},
            {"unk1", "Dec(Int32ul)", nullptr},
            {"ps_max", "Dec(Int32ul)", nullptr},
            {"unk3", "Dec(Int32ul)", nullptr},
            {"", "ZPadding(0x14)", nullptr},
            {"", "ZPadding(0x10)", "V >= V13_0B4"},
        }},
        // channels.py:303
        {"StatsMsg_TempSensor", false, {
            {"msg_type", "Hex(Const(0x0e, Int32ul))", nullptr},
            {"", "ZPadding(4)", nullptr},
            {"sensor_id", "Hex(Int32ul)", nullptr},
            {"raw_value", "Hex(Int32ul)", nullptr},
            {"scale", "Dec(Int32ul)", nullptr},
            {"tmin", "Dec(Int32ul)", nullptr},
            {"tmax", "Dec(Int32ul)", nullptr},
            {"", "ZPadding(0x14)", nullptr},
            {"", "ZPadding(0x10)", "V >= V13_0B4"},
        }},
        // channels.py:338
        {"FWLogMsg", false, {
            {"msg_type", "Hex(Const(0x03, Int32ul))", nullptr},
            {"seq_no", "Hex(Int32ul)", nullptr},
            {"timestamp", "Hex(Int64ul)", nullptr},
            {"msg", "PaddedString(0xc8, \"ascii\")", nullptr},
        }},
        // channels.py:346
        {"FaultMsg", false, {
            {"msg_type", "Hex(Const(0, Int32ul))", nullptr},
            {"unk_4", "HexDump(Bytes(0x34))", nullptr},
        }},
        // channels.py:352
        {"FlagMsg", false, {
            {"msg_type", "Hex(Const(1, Int32ul))", nullptr},
            {"firing", "Array(2, Hex(Int64ul))", nullptr},
            {"unk_14", "Hex(Int16ul)", nullptr},
            {"tail", "Bytes(0x38 - 0x18)", nullptr},
        }},
        // channels.py:360
        {"TimeoutMsg", false, {
            {"msg_type", "Hex(Const(4, Int32ul))", nullptr},
            {"counter", "Hex(Int64ul)", nullptr},
            {"stamp_index", "Hex(Int32sl)", nullptr},
            {"unkpad_16", "HexDump(Bytes(0x38 - 0x10))", nullptr},
        }},
        // channels.py:368
        {"GrowTVBMsg", false, {
            {"msg_type", "Hex(Const(7, Int32ul))", nullptr},
            {"vm_id", "Hex(Int32ul)", nullptr},
            {"bm_id", "Hex(Int32ul)", nullptr},
            {"counter", "Hex(Int32ul)", nullptr},
            {"tail", "HexDump(Bytes(0x38 - 0x10))", nullptr},
        }},
        // channels.py:377
        {"ChannelError", false, {
            {"msg_type", "Hex(Const(8, Int32ul))", nullptr},
            {"tail", "HexDump(Bytes(0x38 - 0x4))", nullptr},
        }},
        // channels.py:416
        {"KTraceMsg", false, {
            {"msg_type", "Hex(Const(5, Int32ul))", nullptr},
            {"timestamp", "Hex(Int64ul)", nullptr},
            {"args", "Array(4, Int64ul)", nullptr},
            {"code", "Int8ul", nullptr},
            {"channel", "Int8ul", nullptr},
            {"pad", "Const(0, Int8ul)", nullptr},
            {"thread", "Int8ul", nullptr},
            {"unk_flag", "Int64ul", nullptr},
        }},
        // channels.py:445
        {"FWCtlMsg", false, {
            {"addr", "Int64ul", nullptr},
            {"unk_8", "Int32ul", nullptr},
            {"context_id", "Int32ul", nullptr},
            {"unk_10", "Int16ul", nullptr},
            {"unk_12", "Int16ul", nullptr},
        }},
        // channels.py:553
        {"ChannelInfo", false, {
            {"state_addr", "Hex(Int64ul)", nullptr},
            {"ringbuffer_addr", "Hex(Int64ul)", nullptr},
        }},
        // initdata.py:10
        {"InitData_FWStatus", false, {
            {"fwctl_channel", "ChannelInfo", nullptr},
            {"halt_count", "Int32ul", nullptr},
            {"", "ZPadding(0xc)", nullptr},
            {"halted", "Int32ul", nullptr},
            {"", "ZPadding(0xc)", nullptr},
            {"resume", "Int32ul", nullptr},
            {"", "ZPadding(0xc)", nullptr},
            {"unk_40", "Int32ul", nullptr},
            {"", "ZPadding(0xc)", nullptr},
            {"unk_ctr", "Int32ul", nullptr},
            {"", "ZPadding(0xc)", nullptr},
            {"unk_60", "Int32ul", nullptr},
            {"", "ZPadding(0xc)", nullptr},
            {"unk_70", "Int32ul", nullptr},
            {"", "ZPadding(0xc)", nullptr},
        }},
        // initdata.py:39
        {"AGXHWDataShared1", false, {
            {"table", "Array(16, Int32sl)", nullptr},
            {"unk_44", "HexDump(Bytes(0x60))", nullptr},
            {"unk_a4", "Int32ul", nullptr},
            {"unk_a8", "Int32ul", nullptr},
        }},
        // initdata.py:54
        {"AGXHWDataShared2Curve", false, {
            {"unk_0", "Int32ul", nullptr},
            {"unk_4", "Int32ul", nullptr},
            {"t1", "Array(16, Int16ul)", nullptr},
            {"t2", "Array(16, Int16sl)", nullptr},
            {"t3", "Array(8, Array(16, Int32sl))", nullptr},
        }},
        // initdata.py:81
        {"AGXHWDataShared2T8112", false, {
            {"unk_0", "Array(5, Int32ul)", nullptr},
            {"unk_14", "Int32ul", nullptr},
            {"unk_18", "Array(8, Int32ul)", nullptr},
            {"curve1", "AGXHWDataShared2Curve", nullptr},
            {"curve2", "AGXHWDataShared2Curve", nullptr},
        }},
        // initdata.py:122
        {"AGXHWDataShared3", false, {
            {"unk_0", "Dec(Int32ul)", nullptr},
            {"unk_4", "Dec(Int32ul)", nullptr},
            {"unk_8", "Dec(Int32ul)", nullptr},
            {"table", "Array(16, Dec(Int32ul))", nullptr},
            {"unk_4c", "Dec(Int32ul)", nullptr},
        }},
        // initdata.py:145
        {"AGXHWDataShared2", false, {
            {"table", "Array(10, Int32sl)", nullptr},
            {"unk_28", "HexDump(Bytes(0x10))", nullptr},
            {"unk_38", "AGXHWDataShared2T8112", nullptr},
            {"unk_500", "Int32ul", nullptr},
            {"unk_504", "Int32ul", nullptr},
            {"unk_508", "Int32ul", nullptr},
            {"unk_50c", "Int32ul", nullptr},
        }},
        // initdata.py:168
        {"AGXHWDataA130Extra", false, {
            {"unk_0", "HexDump(Bytes(0x38))", nullptr},
            {"unk_38", "Dec(Int32ul)", nullptr},
            {"unk_3c", "Dec(Int32ul)", nullptr},
            {"gpu_se_inactive_threshold", "Dec(Int32ul)", nullptr},
            {"unk_44", "Int32ul", nullptr},
            {"gpu_se_engagement_criteria", "Dec(Int32sl)", nullptr},
            {"gpu_se_reset_criteria", "Dec(Int32ul)", nullptr},
            {"unk_50", "Int32ul", nullptr},
            {"unk_54", "Dec(Int32ul)", nullptr},
            {"unk_58", "Int32ul", nullptr},
            {"unk_5c", "Int32ul", nullptr},
            {"gpu_se_filter_a_neg", "Float32l", nullptr},
            {"gpu_se_filter_1_a_neg", "Float32l", nullptr},
            {"gpu_se_filter_a", "Float32l", nullptr},
            {"gpu_se_filter_1_a", "Float32l", nullptr},
            {"gpu_se_ki_dt", "Float32l", nullptr},
            {"gpu_se_ki_1_dt", "Float32l", nullptr},
            {"unk_78", "Float32l", nullptr},
            {"unk_7c", "Float32l", nullptr},
            {"gpu_se_kp", "Float32l", nullptr},
            {"gpu_se_kp_1", "Float32l", nullptr},
            {"unk_88", "Int32ul", nullptr},
            {"unk_8c", "Dec(Int32ul)", nullptr},
            {"max_pstate_scaled_1", "Dec(Int32ul)", nullptr},
            {"unk_94", "Int32ul", nullptr},
            {"unk_98", "Int32ul", nullptr},
            {"unk_9c", "Float32l", nullptr},
            {"unk_a0", "Dec(Int32ul)", nullptr},
            {"unk_a4", "Int32ul", nullptr},
            {"gpu_se_filter_time_constant_ms", "Dec(Int32ul)", nullptr},
            {"gpu_se_filter_time_constant_1_ms", "Dec(Int32ul)", nullptr},
            {"gpu_se_filter_time_constant_clks", "Dec(Int64ul)", nullptr},
            {"gpu_se_filter_time_constant_1_clks", "Dec(Int64ul)", nullptr},
            {"unk_c0", "Int32ul", nullptr},
            {"unk_c4", "Float32l", nullptr},
            {"unk_c8", "HexDump(Bytes(0x4c))", nullptr},
            {"unk_114", "Float32l", nullptr},
            {"unk_118", "Int32ul", nullptr},
            {"unk_11c", "Int32ul", nullptr},
            {"unk_120", "Int32ul", nullptr},
            {"unk_124", "Dec(Int32ul)", nullptr},
            {"max_pstate_scaled_2", "Dec(Int32ul)", nullptr},
            {"unk_12c", "HexDump(Bytes(0x8c))", nullptr},
        }},
        // initdata.py:268
        {"AGXHWDataT81xx", false, {
            {"unk_d8c", "Int32ul", nullptr},
            {"unk_d90", "Int32ul", nullptr},
            {"unk_d94", "Int32ul", nullptr},
            {"unk_d98", "Int32ul", nullptr},
            {"unk_d9c", "Float32l", nullptr},
            {"unk_da0", "Int32ul", nullptr},
            {"unk_da4", "Float32l", nullptr},
            {"unk_da8", "Int32ul", nullptr},
            {"unk_dac", "Float32l", nullptr},
            {"unk_db0", "Int32ul", nullptr},
            {"unk_db4", "Int32ul", nullptr},
            {"unk_db8", "Float32l", nullptr},
            {"unk_dbc", "Float32l", nullptr},
            {"unk_dc0", "Int32ul", nullptr},
            {"unk_dc4", "Int32ul", nullptr},
            {"unk_dc8", "Int32ul", nullptr},
            {"unk_dcc", "Int32ul", nullptr},
        }},
        // initdata.py:326
        {"PowerZone", false, {
            {"val", "Float32l", nullptr},
            {"target", "Dec(Int32ul)", nullptr},
            {"target_off", "Dec(Int32ul)", nullptr},
            {"filter_tc_x4", "Dec(Int32ul)", nullptr},
            {"filter_tc_xperiod", "Dec(Int32ul)", nullptr},
            {"unk_10", "Dec(Int32ul)", "V >= V13_0B4"},
            {"unk_14", "Dec(Int32ul)", "V >= V13_0B4"},
            {"filter_tc_neginv", "Float32l", nullptr},
            {"filter_tc_inv", "Float32l", nullptr},
            {"pad", "Int32ul", nullptr},
        }},
        // initdata.py:361
        {"AGXHWDataA", false, {
            {"unk_0", "Int32ul", nullptr},
            {"clocks_per_period", "Int32ul", nullptr},
            {"clocks_per_period_2", "Int32ul", "V >= V13_0B4"},
            {"unk_8", "Int32ul", nullptr},
            {"pwr_status", "Int32ul", nullptr},
            {"unk_10", "Float32l", nullptr},
            {"unk_14", "Int32ul", nullptr},
            {"unk_18", "Int32ul", nullptr},
            {"unk_1c", "Int32ul", nullptr},
            {"unk_20", "Int32ul", nullptr},
            {"unk_24", "Int32ul", nullptr},
            {"actual_pstate", "Int32ul", nullptr},
            {"tgt_pstate", "Int32ul", nullptr},
            {"unk_30", "Int32ul", nullptr},
            {"cur_pstate", "Int32ul", nullptr},
            {"unk_38", "Int32ul", nullptr},
            {"unk_3c_0", "Int32ul", "V >= V13_0B4"},
            {"base_pstate_scaled", "Int32ul", nullptr},
            {"unk_40", "Int32ul", nullptr},
            {"max_pstate_scaled", "Int32ul", nullptr},
            {"unk_48", "Int32ul", nullptr},
            {"min_pstate_scaled", "Int32ul", nullptr},
            {"freq_mhz", "Float32l", nullptr},
            {"unk_54", "HexDump(Bytes(0x20))", nullptr},
            {"unk_74_0", "Int32ul", "V >= V13_0B4"},
            {"unk_74", "Array(16, Float32l)", nullptr},
            {"unk_b4", "HexDump(Bytes(0x100))", nullptr},
            {"unk_1b4", "Int32ul", nullptr},
            {"temp_c", "Int32ul", nullptr},
            {"avg_power_mw", "Dec(Int32ul)", nullptr},
            {"update_ts", "Int64ul", nullptr},
            {"unk_1c8", "Int32ul", nullptr},
            {"unk_1cc", "HexDump(Bytes(0x644 - 0x1cc))", nullptr},
            {"pad_644", "HexDump(Bytes(8))", nullptr},
            {"unk_64c", "Int32ul", nullptr},
            {"unk_650", "Int32ul", nullptr},
            {"pad_654", "Int32ul", nullptr},
            {"pwr_filter_a_neg", "Float32l", nullptr},
            {"pad_65c", "Int32ul", nullptr},
            {"pwr_filter_a", "Float32l", nullptr},
            {"pad_664", "Int32ul", nullptr},
            {"pwr_integral_gain", "Float32l", nullptr},
            {"pad_66c", "Int32ul", nullptr},
            {"pwr_integral_min_clamp", "Float32l", nullptr},
            {"max_power_1", "Float32l", nullptr},
            {"pwr_proportional_gain", "Float32l", nullptr},
            {"pad_67c", "Int32ul", nullptr},
            {"pwr_pstate_related_k", "Float32l", nullptr},
            {"pwr_pstate_max_dc_offset", "Int32sl", nullptr},
            {"unk_688", "Int32ul", nullptr},
            {"max_pstate_scaled_2", "Int32ul", nullptr},
            {"pad_690", "Int32ul", nullptr},
            {"unk_694", "Int32ul", nullptr},
            {"max_power_2", "Int32ul", nullptr},
            {"pad_69c", "HexDump(Bytes(0x18))", nullptr},
            {"unk_6b4", "Int32ul", nullptr},
            {"unk_6b8_0", "HexDump(Bytes(0x10))", "V >= V13_0B4"},
            {"max_pstate_scaled_3", "Int32ul", nullptr},
            {"unk_6bc", "Int32ul", nullptr},
            {"pad_6c0", "HexDump(Bytes(0x14))", nullptr},
            {"ppm_filter_tc_periods_x4", "Int32ul", nullptr},
            {"unk_6d8", "Int32ul", nullptr},
            {"pad_6dc", "Int32ul", nullptr},
            {"ppm_filter_a_neg", "Float32l", nullptr},
            {"pad_6e4", "Int32ul", nullptr},
            {"ppm_filter_a", "Float32l", nullptr},
            {"pad_6ec", "Int32ul", nullptr},
            {"ppm_ki_dt", "Float32l", nullptr},
            {"pad_6f4", "Int32ul", nullptr},
            {"pwr_integral_min_clamp_2", "Int32ul", nullptr},
            {"unk_6fc", "Float32l", nullptr},
            {"ppm_kp", "Float32l", nullptr},
            {"pad_704", "Int32ul", nullptr},
            {"unk_708", "Int32ul", nullptr},
            {"pwr_min_duty_cycle", "Int32ul", nullptr},
            {"max_pstate_scaled_4", "Int32ul", nullptr},
            {"unk_714", "Int32ul", nullptr},
            {"pad_718", "Int32ul", nullptr},
            {"unk_71c", "Float32l", nullptr},
            {"max_power_3", "Int32ul", nullptr},
            {"cur_power_mw_2", "Int32ul", nullptr},
            {"ppm_filter_tc_ms", "Int32ul", nullptr},
            {"unk_72c", "Int32ul", nullptr},
            {"ppm_filter_tc_clks", "Int32ul", "V >= V13_0B4"},
            {"unk_730_4", "Int32ul", "V >= V13_0B4"},
            {"unk_730_8", "Int32ul", "V >= V13_0B4"},
            {"unk_730_c", "Int32ul", "V >= V13_0B4"},
            {"unk_730", "Float32l", nullptr},
            {"unk_734", "Int32ul", nullptr},
            {"unk_738", "Int32ul", nullptr},
            {"unk_73c", "Int32ul", nullptr},
            {"unk_740", "Int32ul", nullptr},
            {"unk_744", "Int32ul", nullptr},
            {"unk_748", "Array(4, Float32l)", nullptr},
            {"unk_758", "Int32ul", nullptr},
            {"perf_tgt_utilization", "Int32ul", nullptr},
            {"pad_760", "Int32ul", nullptr},
            {"perf_boost_min_util", "Int32ul", nullptr},
            {"perf_boost_ce_step", "Int32ul", nullptr},
            {"perf_reset_iters", "Int32ul", nullptr},
            {"pad_770", "Int32ul", nullptr},
            {"unk_774", "Int32ul", nullptr},
            {"unk_778", "Int32ul", nullptr},
            {"perf_filter_drop_threshold", "Int32ul", nullptr},
            {"perf_filter_a_neg", "Float32l", nullptr},
            {"perf_filter_a2_neg", "Float32l", nullptr},
            {"perf_filter_a", "Float32l", nullptr},
            {"perf_filter_a2", "Float32l", nullptr},
            {"perf_ki", "Float32l", nullptr},
            {"perf_ki2", "Float32l", nullptr},
            {"perf_integral_min_clamp", "Float32l", nullptr},
            {"unk_79c", "Float32l", nullptr},
            {"perf_kp", "Float32l", nullptr},
            {"perf_kp2", "Float32l", nullptr},
            {"boost_state_unk_k", "Float32l", nullptr},
            {"base_pstate_scaled_2", "Dec(Int32ul)", nullptr},
            {"max_pstate_scaled_5", "Dec(Int32ul)", nullptr},
            {"base_pstate_scaled_3", "Dec(Int32ul)", nullptr},
            {"pad_7b8", "Int32ul", nullptr},
            {"perf_cur_utilization", "Float32l", nullptr},
            {"perf_tgt_utilization_2", "Int32ul", nullptr},
            {"pad_7c4", "HexDump(Bytes(0x18))", nullptr},
            {"unk_7dc", "Int32ul", nullptr},
            {"unk_7e0_0", "HexDump(Bytes(0x10))", "V >= V13_0B4"},
            {"base_pstate_scaled_4", "Dec(Int32ul)", nullptr},
            {"pad_7e4", "Int32ul", nullptr},
            {"unk_7e8", "HexDump(Bytes(0x14))", nullptr},
            {"unk_7fc", "Float32l", nullptr},
            {"pwr_min_duty_cycle_2", "Float32l", nullptr},
            {"max_pstate_scaled_6", "Float32l", nullptr},
            {"max_freq_mhz", "Int32ul", nullptr},
            {"pad_80c", "Int32ul", nullptr},
            {"unk_810", "Int32ul", nullptr},
            {"pad_814", "Int32ul", nullptr},
            {"pwr_min_duty_cycle_3", "Int32ul", nullptr},
            {"unk_81c", "Int32ul", nullptr},
            {"pad_820", "Int32ul", nullptr},
            {"min_pstate_scaled_4", "Float32l", nullptr},
            {"max_pstate_scaled_7", "Dec(Int32ul)", nullptr},
            {"unk_82c", "Int32ul", nullptr},
            {"unk_alpha_neg", "Float32l", nullptr},
            {"unk_alpha", "Float32l", nullptr},
            {"unk_838", "Int32ul", nullptr},
            {"unk_83c", "Int32ul", nullptr},
            {"pad_840", "HexDump(Bytes(0x86c - 0x838 - 8))", nullptr},
            {"unk_86c", "Int32ul", nullptr},
            {"fast_die0_sensor_mask64", "Int64ul", nullptr},
            {"fast_die1_sensor_mask64", "Int64ul", "G >= G14X"},
            {"fast_die0_release_temp_cc", "Int32ul", nullptr},
            {"unk_87c", "Int32sl", nullptr},
            {"unk_880", "Int32ul", nullptr},
            {"unk_884", "Int32ul", nullptr},
            {"pad_888", "Int32ul", nullptr},
            {"unk_88c", "Int32ul", nullptr},
            {"pad_890", "Int32ul", nullptr},
            {"unk_894", "Float32l", nullptr},
            {"pad_898", "Int32ul", nullptr},
            {"fast_die0_ki_dt", "Float32l", nullptr},
            {"pad_8a0", "Int32ul", nullptr},
            {"unk_8a4", "Int32ul", nullptr},
            {"unk_8a8", "Float32l", nullptr},
            {"fast_die0_kp", "Float32l", nullptr},
            {"pad_8b0", "Int32ul", nullptr},
            {"unk_8b4", "Int32ul", nullptr},
            {"pwr_min_duty_cycle_4", "Int32ul", nullptr},
            {"max_pstate_scaled_8", "Dec(Int32ul)", nullptr},
            {"max_pstate_scaled_9", "Dec(Int32ul)", nullptr},
            {"fast_die0_prop_tgt_delta", "Int32ul", nullptr},
            {"unk_8c8", "Int32ul", nullptr},
            {"unk_8cc", "Int32ul", nullptr},
            {"pad_8d0", "HexDump(Bytes(0x14))", nullptr},
            {"unk_8e4_0", "HexDump(Bytes(0x10))", "V >= V13_0B4"},
            {"unk_8e4", "Int32ul", nullptr},
            {"unk_8e8", "Int32ul", nullptr},
            {"max_pstate_scaled_10", "Dec(Int32ul)", nullptr},
            {"unk_8f0", "Int32ul", nullptr},
            {"unk_8f4", "Int32ul", nullptr},
            {"pad_8f8", "Int32ul", nullptr},
            {"pad_8fc", "Int32ul", nullptr},
            {"unk_900", "HexDump(Bytes(0x24))", nullptr},
            {"unk_924", "Array(8, Array(8, Float32l))", "G < G14X"},
            {"unk_a24", "Array(8, Array(8, Float32l))", "G < G14X"},
            {"unk_924", "Array(8, Array(16, Float32l))", "G >= G14X"},
            {"unk_a24", "Array(8, Array(16, Float32l))", "G >= G14X"},
            {"unk_b24", "HexDump(Bytes(0x70))", nullptr},
            {"max_pstate_scaled_11", "Dec(Int32ul)", nullptr},
            {"freq_with_off", "Int32ul", nullptr},
            {"unk_b9c", "Int32ul", nullptr},
            {"unk_ba0", "Int64ul", nullptr},
            {"unk_ba8", "Int64ul", nullptr},
            {"unk_bb0", "Int32ul", nullptr},
            {"unk_bb4", "Int32ul", nullptr},
            {"pad_bb8_0", "Default(HexDump(Bytes(0x200)), bytes(0x200))", "V >= V13_3"},
            {"pad_bb8_200", "Default(HexDump(Bytes(8)), bytes(8))", "V >= V13_5B4"},
            {"pad_bb8", "HexDump(Bytes(0xc2c - 0xbb8))", nullptr},
            {"unk_c2c", "Int32ul", nullptr},
            {"power_zone_count", "Int32ul", nullptr},
            {"max_power_4", "Int32ul", nullptr},
            {"max_power_5", "Int32ul", nullptr},
            {"max_power_6", "Int32ul", nullptr},
            {"unk_c40", "Int32ul", nullptr},
            {"unk_c44", "Float32l", nullptr},
            {"avg_power_target_filter_a_neg", "Float32l", nullptr},
            {"avg_power_target_filter_a", "Float32l", nullptr},
            {"avg_power_target_filter_tc_x4", "Dec(Int32ul)", nullptr},
            {"avg_power_target_filter_tc_xperiod", "Dec(Int32ul)", nullptr},
            {"avg_power_target_filter_tc_clks", "Int32ul", "V >= V13_0B4"},
            {"unk_c58_4", "Int32ul", "V >= V13_0B4"},
            {"power_zones", "Array(5, PowerZone)", nullptr},
            {"avg_power_filter_tc_periods_x4", "Dec(Int32ul)", nullptr},
            {"unk_cfc", "Int32ul", nullptr},
            {"unk_d00", "Int32ul", nullptr},
            {"avg_power_filter_a_neg", "Float32l", nullptr},
            {"unk_d08", "Int32ul", nullptr},
            {"avg_power_filter_a", "Float32l", nullptr},
            {"unk_d10", "Int32ul", nullptr},
            {"avg_power_ki_dt", "Float32l", nullptr},
            {"unk_d18", "Int32ul", nullptr},
            {"unk_d1c", "Int32ul", nullptr},
            {"unk_d20", "Float32l", nullptr},
            {"avg_power_kp", "Float32l", nullptr},
            {"unk_d28", "Int32ul", nullptr},
            {"unk_d2c", "Int32ul", nullptr},
            {"avg_power_min_duty_cycle", "Int32ul", nullptr},
            {"max_pstate_scaled_12", "Int32ul", nullptr},
            {"max_pstate_scaled_13", "Int32ul", nullptr},
            {"unk_d3c", "Int32ul", nullptr},
            {"max_power_7", "Float32l", nullptr},
            {"max_power_8", "Int32ul", nullptr},
            {"unk_d48", "Int32ul", nullptr},
            {"avg_power_filter_tc_ms", "Int32ul", nullptr},
            {"unk_d50", "Int32ul", nullptr},
            {"avg_power_filter_tc_clks", "Int32ul", "V >= V13_0B4"},
            {"unk_d54_4", "HexDump(Bytes(0xc))", "V >= V13_0B4"},
            {"unk_d54", "HexDump(Bytes(0x10))", nullptr},
            {"max_pstate_scaled_14", "Int32ul", nullptr},
            {"unk_d68", "Bytes(0x24)", nullptr},
            {"t81xx_data", "AGXHWDataT81xx", nullptr},
            {"unk_dd0", "HexDump(Bytes(0x40))", nullptr},
            {"unk_e10_pad", "HexDump(Bytes(0x10))", "V >= V13_2"},
            {"unk_e10_0", "AGXHWDataA130Extra", "V >= V13_0B4"},
            {"unk_e10", "HexDump(Bytes(0xc))", nullptr},
            {"fast_die0_sensor_mask64_2", "Int64ul", nullptr},
            {"fast_die1_sensor_mask64_2", "Int64ul", "G >= G14X"},
            {"unk_e24", "Int32ul", nullptr},
            {"unk_e28", "Int32ul", nullptr},
            {"unk_e2c", "HexDump(Bytes(0x1c))", nullptr},
            {"unk_e48", "Array(8, Array(8, Float32l))", "G < G14X"},
            {"unk_f48", "Array(8, Array(8, Float32l))", "G < G14X"},
            {"unk_e48", "Array(8, Array(16, Float32l))", "G >= G14X"},
            {"unk_f48", "Array(8, Array(16, Float32l))", "G >= G14X"},
            {"pad_1048_0", "Default(HexDump(Bytes(0x600)), bytes(0x600))", "G >= G14X"},
            {"pad_1048", "Default(HexDump(Bytes(0x5e4)), bytes(0x5e4))", nullptr},
            {"fast_die0_sensor_mask64_alt", "Int64ul", nullptr},
            {"fast_die1_sensor_mask64_alt", "Int64ul", "G >= G14X"},
            {"fast_die0_sensor_present", "Int32ul", "V < V13_0B4"},
            {"unk_163c", "Int32ul", nullptr},
            {"unk_1640", "HexDump(Bytes(0x2000))", nullptr},
            {"unk_3640_0", "Default(HexDump(Bytes(0x2000)), bytes(0x2000))", "G >= G14X"},
            {"unk_3640", "Int32ul", nullptr},
            {"unk_3644", "Int32ul", nullptr},
            {"hws1", "AGXHWDataShared1", nullptr},
            {"unk_hws2", "Array(16, Dec(Int16ul))", "V >= V13_0B4"},
            {"hws2", "AGXHWDataShared2", nullptr},
            {"unk_3c00", "Int32ul", nullptr},
            {"unk_3c04", "Int32ul", nullptr},
            {"hws3", "AGXHWDataShared3", nullptr},
            {"unk_3c58", "HexDump(Bytes(0x3c))", nullptr},
            {"unk_3c94", "Int32ul", nullptr},
            {"unk_3c98", "Int64ul", nullptr},
            {"unk_3ca0", "Int64ul", nullptr},
            {"unk_3ca8", "Int64ul", nullptr},
            {"unk_3cb0", "Int64ul", nullptr},
            {"ts_last_idle", "Int64ul", nullptr},
            {"ts_last_poweron", "Int64ul", nullptr},
            {"ts_last_poweroff", "Int64ul", nullptr},
            {"unk_3cd0", "Int64ul", nullptr},
            {"unk_3cd8", "Int64ul", nullptr},
            {"unk_3ce0_0", "Int32ul", "V >= V13_0B4"},
            {"unk_3ce0", "Int32ul", nullptr},
            {"unk_3ce4", "Int32ul", nullptr},
            {"unk_3ce8", "Int32ul", nullptr},
            {"unk_3cec", "Int32ul", nullptr},
            {"unk_3cf0", "Int32ul", nullptr},
            {"unk_3cf4", "Array(8, Float32l)", nullptr},
            {"unk_3d14", "Array(8, Float32l)", nullptr},
            {"unk_3d34_0", "Array(8, Float32l)", "V >= V13_0B4"},
            {"unk_3d34_20", "Default(HexDump(Bytes(0x18)), bytes(0x18))", "V >= V13_0B4"},
            {"unk_3d34", "HexDump(Bytes(0x38))", nullptr},
        }},
        // initdata.py:1013
        {"IOMapping", false, {
            {"phys_addr", "Int64ul", nullptr},
            {"virt_addr", "Int64ul", nullptr},
            {"size", "Int32ul", nullptr},
            {"range_size", "Int32ul", nullptr},
            {"readwrite", "Int64ul", nullptr},
        }},
        // initdata.py:1053
        {"AGXHWDataB", false, {
            {"unk_0", "Int64ul", "V < V13_0B4"},
            {"unk_8", "Int64ul", nullptr},
            {"unk_10", "Int64ul", "V < V13_0B4"},
            {"unk_18", "Int64ul", nullptr},
            {"unk_20", "Int64ul", nullptr},
            {"unk_28", "Int64ul", nullptr},
            {"unk_30", "Int64ul", nullptr},
            {"timestamp_region_base", "Int64ul", nullptr},
            {"pad_40", "HexDump(Bytes(0x20))", nullptr},
            {"yuv_matrices", "Array(15, Array(3, Array(4, Int16sl)))", "V < V13_0B4"},
            {"yuv_matrices", "Array(63, Array(3, Array(4, Int16sl)))", "V >= V13_0B4"},
            {"pad_1c8", "HexDump(Bytes(8))", nullptr},
            {"io_mappings", "Array(0x14, IOMapping)", "V < V13_0B4"},
            {"io_mappings", "Array(0x17, IOMapping)", "V >= V13_0B4 && V < V13_3"},
            {"io_mappings", "Array(0x18, IOMapping)", "V >= V13_3 && V < V13_5B4"},
            {"io_mappings", "Array(0x19, IOMapping)", "V >= V13_5B4"},
            {"sgx_sram_ptr", "Int64ul", "V >= V13_0B4"},
            {"chip_id", "Int32ul", nullptr},
            {"unk_454", "Int32ul", nullptr},
            {"unk_458", "Int32ul", nullptr},
            {"unk_45c", "Int32ul", nullptr},
            {"unk_460", "Int32ul", nullptr},
            {"unk_464", "Int32ul", nullptr},
            {"unk_468", "Int32ul", nullptr},
            {"unk_46c", "Int32ul", nullptr},
            {"unk_470", "Int32ul", nullptr},
            {"unk_474", "Int32ul", nullptr},
            {"unk_478", "Int32ul", nullptr},
            {"unk_47c", "Int32ul", nullptr},
            {"unk_480", "Int32ul", nullptr},
            {"unk_484", "Int32ul", nullptr},
            {"unk_488", "Int32ul", nullptr},
            {"unk_48c", "Int32ul", nullptr},
            {"base_clock_khz", "Int32ul", nullptr},
            {"power_sample_period", "Int32ul", nullptr},
            {"pad_498", "ZPadding(4)", nullptr},
            {"unk_49c", "Int32ul", nullptr},
            {"unk_4a0", "Int32ul", nullptr},
            {"unk_4a4", "Int32ul", nullptr},
            {"pad_4a8", "ZPadding(4)", nullptr},
            {"unk_4ac", "Int32ul", nullptr},
            {"pad_4b0", "ZPadding(8)", nullptr},
            {"unk_4b8", "Int32ul", nullptr},
            {"unk_4bc", "ZPadding(4)", nullptr},
            {"unk_4c0", "Int32ul", nullptr},
            {"unk_4c4", "Int32ul", nullptr},
            {"unk_4c8", "Int32ul", nullptr},
            {"unk_4cc", "Int32ul", nullptr},
            {"unk_4d0", "Int32ul", nullptr},
            {"unk_4d4", "Int32ul", nullptr},
            {"unk_4d8", "ZPadding(4)", nullptr},
            {"unk_4dc", "Int32ul", nullptr},
            {"unk_4e0", "Int64ul", nullptr},
            {"unk_4e8", "Int32ul", nullptr},
            {"unk_4ec", "Int32ul", nullptr},
            {"unk_4f0", "Int32ul", nullptr},
            {"unk_4f4", "Int32ul", nullptr},
            {"unk_4f8", "Int32ul", nullptr},
            {"unk_4fc", "Int32ul", nullptr},
            {"unk_500", "Int32ul", nullptr},
            {"unk_504_0", "Int32ul", "V >= V13_0B4"},
            {"unk_504", "Int32ul", nullptr},
            {"unk_508", "Int32ul", nullptr},
            {"unk_50c", "Int32ul", nullptr},
            {"unk_510", "Int32ul", nullptr},
            {"unk_514", "Int32ul", nullptr},
            {"unk_518", "Int32ul", nullptr},
            {"unk_51c", "Int32ul", nullptr},
            {"unk_520", "Int32ul", nullptr},
            {"unk_524", "Int32ul", nullptr},
            {"unk_528", "Int32ul", nullptr},
            {"unk_52c", "Int32ul", nullptr},
            {"unk_530", "Int32ul", nullptr},
            {"unk_534", "Int32ul", nullptr},
            {"unk_538", "Int32ul", nullptr},
            {"unk_53c_0", "Int32ul", "V >= V13_0B4"},
            {"num_frags", "Int32ul", nullptr},
            {"unk_540", "Int32ul", nullptr},
            {"unk_544", "Int32ul", nullptr},
            {"unk_548", "Int32ul", nullptr},
            {"unk_54c", "Int32ul", nullptr},
            {"unk_550", "Int32ul", nullptr},
            {"unk_554", "Int32ul", nullptr},
            {"gpu_region_base", "Int64ul", nullptr},
            {"gpu_core", "Int32ul", nullptr},
            {"gpu_rev", "Int32ul", nullptr},
            {"num_cores", "Int32ul", nullptr},
            {"max_pstate", "Int32ul", nullptr},
            {"num_pstates", "Int32ul", "V < V13_0B4"},
            {"frequencies", "Array(16, Dec(Int32ul))", nullptr},
            {"voltages", "Array(16, Array(8, Dec(Int32ul)))", nullptr},
            {"voltages_sram", "Array(16, Array(8, Dec(Int32ul)))", nullptr},
            {"unk_9f4_0", "ZPadding(64)", "V >= V13_3"},
            {"unk_9b4", "Array(16, Float32l)", nullptr},
            {"unk_9f4", "Array(16, Int32ul)", nullptr},
            {"rel_max_powers", "Array(16, Dec(Int32ul))", nullptr},
            {"rel_boost_freqs", "Array(16, Dec(Int32ul))", nullptr},
            {"unk_arr_0", "Array(32, Int32ul)", "V >= V13_3"},
            {"min_sram_volt", "Dec(Int32ul)", "V < V13_0B4"},
            {"unk_ab8", "Int32ul", "V < V13_0B4"},
            {"unk_abc", "Int32ul", "V < V13_0B4"},
            {"unk_ac0", "Int32ul", "V < V13_0B4"},
            {"cs_max_pstate", "Int32ul", "V >= V13_0B4"},
            {"cs_frequencies", "Array(16, Dec(Int32ul))", "V >= V13_0B4"},
            {"cs_voltages", "Array(16, Array(2, Dec(Int32ul)))", "V >= V13_0B4"},
            {"cs_voltages_sram", "Array(16, Array(2, Dec(Int32ul)))", "V >= V13_0B4"},
            {"cs_unkpad", "Int32ul", "V >= V13_0B4"},
            {"afr_max_pstate", "Int32ul", "V >= V13_0B4"},
            {"afr_frequencies", "Array(8, Dec(Int32ul))", "V >= V13_0B4"},
            {"afr_voltages", "Array(8, Array(2, Dec(Int32ul)))", "V >= V13_0B4"},
            {"afr_voltages_sram", "Array(8, Array(2, Dec(Int32ul)))", "V >= V13_0B4"},
            {"afr_unkpad", "Int32ul", "V >= V13_0B4"},
            {"pad_ac4_0", "ZPadding(0x44c)", "V >= V13_3"},
            {"pad_ac4", "ZPadding(8)", nullptr},
            {"unk_acc", "Int32ul", nullptr},
            {"unk_ad0", "Int32ul", nullptr},
            {"pad_ad4", "ZPadding(16)", nullptr},
            {"unk_ae4", "Array(4, Int32ul)", nullptr},
            {"pad_af4", "ZPadding(4)", nullptr},
            {"unk_af8", "Int32ul", nullptr},
            {"unk_afc", "Int32ul", nullptr},
            {"unk_b00", "Int32ul", nullptr},
            {"unk_b04", "Int32ul", nullptr},
            {"unk_b08", "Int32ul", nullptr},
            {"unk_b0c", "Int32ul", nullptr},
            {"pad_b10_0", "ZPadding(8)", "G >= G14X"},
            {"unk_b10", "Int32ul", nullptr},
            {"pad_b14", "ZPadding(8)", nullptr},
            {"unk_b1c", "Int32ul", nullptr},
            {"unk_b20", "Int32ul", nullptr},
            {"unk_b24", "Int32ul", nullptr},
            {"unk_b28", "Int32ul", nullptr},
            {"unk_b2c", "Int32ul", nullptr},
            {"unk_b30", "Int32ul", nullptr},
            {"unk_b34", "Int32ul", nullptr},
            {"unk_b38_0", "Int32ul", "V >= V13_0B4"},
            {"unk_b38_4", "Int32ul", "V >= V13_0B4"},
            {"unk_b38_8", "Int32ul", "V >= V13_3"},
            {"unk_b38", "Array(6, Int64ul)", nullptr},
            {"unk_b68", "Int32ul", nullptr},
            {"unk_b6c", "HexDump(Bytes(0xd0))", "V >= V13_0B4"},
            {"unk_c3c_0", "Default(HexDump(Bytes(0x8)), bytes(0x8))", "G >= G14X"},
            {"unk_c3c_8", "Default(HexDump(Bytes(0x10)), bytes(0x10))", "G < G14X && V >= V13_5B4"},
            {"unk_c3c_10", "Default(HexDump(Bytes(0x20)), bytes(0x20))", "V >= V13_5B4"},
            {"unk_c3c", "Int32ul", "V >= V13_0B4"},
        }},
        // initdata.py:1425
        {"BufferMgrCtl", false, {
            {"unk_0", "Int32ul", nullptr},
            {"unk_4", "Int32ul", nullptr},
            {"unk_8", "Int32ul", nullptr},
            {"unk_c", "Int32ul", nullptr},
        }},
        // initdata.py:1439
        {"InitData_BufferMgrCtl", false, {
            {"array", "Array(127, BufferMgrCtl)", nullptr},
        }},
        // initdata.py:1447
        {"InitData_GPUQueueStatsTA", false, {
            {"busy", "Int32ul", nullptr},
            {"unk_4", "Int32ul", nullptr},
            {"cur_cmdqueue", "Int64ul", nullptr},
            {"cur_count", "Int32ul", nullptr},
            {"unk_14", "Int32ul", nullptr},
        }},
        // initdata.py:1464
        {"InitData_GPUStatsTA", false, {
            {"unk_4", "Int32ul", nullptr},
            {"queues", "Array(4, InitData_GPUQueueStatsTA)", "G < G14X"},
            {"queues", "Array(8, InitData_GPUQueueStatsTA)", "G >= G14X"},
            {"unk_68", "Bytes(0x8)", nullptr},
            {"unk_70", "Int32ul", nullptr},
            {"unk_74", "Int32ul", nullptr},
            {"unk_c0", "HexDump(Bytes(0x558))", "V >= V13_0B4"},
            {"unk_timestamp", "Array(16, Int64ul)", nullptr},
            {"unk_80", "HexDump(Bytes(0x40))", nullptr},
            {"unk_684", "HexDump(Bytes(0x800))", "G >= G14X"},
        }},
        // initdata.py:1492
        {"InitData_GPUQueueStats3D", false, {
            {"busy", "Int32ul", nullptr},
            {"", "ZPadding(4)", "V >= V13_0B4"},
            {"cur_cmdqueue", "Int64ul", nullptr},
            {"unk_c", "Int32ul", nullptr},
            {"unk_10", "Int32ul", nullptr},
            {"unk_14", "HexDump(Bytes(0x10))", nullptr},
            {"", "ZPadding(4)", "V < V13_0B4"},
        }},
        // initdata.py:1509
        {"InitData_GPUStats3D", false, {
            {"unk_0", "Bytes(0x18)", nullptr},
            {"unk_d0_0", "Default(HexDump(Bytes(0x50)), bytes(0x50))", "G >= G14X"},
            {"queues", "Array(4, InitData_GPUQueueStats3D)", "G < G14X"},
            {"queues", "Array(8, InitData_GPUQueueStats3D)", "G >= G14X"},
            {"unk_d0_0", "Default(HexDump(Bytes(0x820)), bytes(0x820))", "G >= G14X"},
            {"unk_d0", "HexDump(Bytes(0x38))", nullptr},
            {"tvb_overflows_1", "Int32ul", nullptr},
            {"tvb_overflows_2", "Int32ul", nullptr},
            {"unk_f8", "Int32ul", nullptr},
            {"unk_fc", "Int32ul", nullptr},
            {"cur_stamp_id", "Int32sl", nullptr},
            {"unk_104", "Bytes(0x14)", nullptr},
            {"unk_118", "Int32sl", nullptr},
            {"unk_11c", "Int32ul", nullptr},
            {"unk_120", "Int32ul", nullptr},
            {"unk_124", "Int32ul", nullptr},
            {"unk_128", "Int32ul", nullptr},
            {"unk_12c", "Int32ul", nullptr},
            {"unk_timestamp", "Int64ul", nullptr},
            {"unk_138", "Bytes(0x1c0 - 0x138)", nullptr},
            {"unk_1c0", "HexDump(Bytes(0x580))", "V >= V13_0B4"},
        }},
        // initdata.py:1559
        {"InitData_GPUGlobalStatsTA", false, {
            {"total_cmds", "Int32ul", nullptr},
            {"stats", "InitData_GPUStatsTA", nullptr},
        }},
        // initdata.py:1569
        {"InitData_GPUGlobalStats3D", false, {
            {"total_cmds", "Int32ul", nullptr},
            {"unk_4", "Int32ul", nullptr},
            {"stats", "InitData_GPUStats3D", nullptr},
        }},
        // initdata.py:1581
        {"AGXFaultInfo", false, {
            {"status", "Int32ul", nullptr},
            {"do_not_halt", "Int32ul", nullptr},
            {"did_not_halt", "Int32ul", nullptr},
            {"unk_c", "Default(Int32ul, 0)", nullptr},
            {"unk_10", "Default(Int32ul, 0)", nullptr},
            {"unk_14", "Default(Int32ul, 0)", nullptr},
            {"total_halts", "Default(Int32ul, 0)", nullptr},
            {"unk_1c", "Default(Int32ul, 0)", nullptr},
            {"unk_20", "Default(Int32ul, 0)", nullptr},
            {"unk_24", "Default(Int32ul, 0)", nullptr},
            {"unk_28", "Default(Int32ul, 0)", nullptr},
            {"unk_2c", "Default(Int32ul, 0)", nullptr},
            {"unk_30", "Default(Int32ul, 0)", nullptr},
            {"unk_34", "Default(Int32ul, 0)", nullptr},
            {"unk_38", "Default(Int32ul, 0)", nullptr},
            {"unk_3c", "Default(Int32ul, 0)", nullptr},
            {"unk_40", "Default(Int32ul, 0)", nullptr},
            {"unk_44", "Default(Int32ul, 0)", nullptr},
            {"unk_48", "Default(Int32ul, 0)", nullptr},
            {"unk_4c", "Default(Int32ul, 0)", nullptr},
            {"unk_50", "Default(Int32ul, 0)", nullptr},
            {"unk_54", "Default(Int32ul, 0)", nullptr},
            {"unk_58", "Default(Int32ul, 0)", nullptr},
            {"unk_5c", "Default(Int32ul, 0)", nullptr},
            {"unk_60", "Default(Int32ul, 0)", nullptr},
            {"unk_64", "Default(Int32ul, 0)", nullptr},
            {"unk_68", "Default(Int32ul, 0)", nullptr},
            {"unk_6c", "Default(Int32ul, 0)", nullptr},
            {"unk_70", "Default(Int32ul, 0)", nullptr},
            {"unk_74", "Default(Int32ul, 0)", nullptr},
            {"unk_78", "Default(Int32ul, 0)", nullptr},
            {"unk_7c", "Default(Int32ul, 0)", nullptr},
        }},
        // initdata.py:1624
        {"InitData_RegionB", false, {
            {"channels", "ChannelInfoSet", nullptr},
            {"pad_110", "ZPadding(0x50)", nullptr},
            {"unk_160", "Default(Int64ul, 0)", nullptr},
            {"unk_168", "Default(Int64ul, 0)", nullptr},
            {"stats_ta_addr", "Int64ul", nullptr},
            {"stats_3d_addr", "Int64ul", nullptr},
            {"stats_cp_addr", "Int64ul", nullptr},
            {"hwdata_a_addr", "Int64ul", nullptr},
            {"fault_info_addr", "Int64ul", nullptr},
            {"unkptr_198", "Int64ul", nullptr},
            {"hwdata_b_addr", "Int64ul", nullptr},
            {"hwdata_b_addr2", "Int64ul", nullptr},
            {"fwlog_ring2", "Int64ul", nullptr},
            {"unkptr_1b8", "Int64ul", nullptr},
            {"unkptr_1c0", "Int64ul", "G < G14X"},
            {"unkptr_1c8", "Int64ul", "G < G14X"},
            {"unk_1d0", "Int32ul", nullptr},
            {"unk_1d4", "Int32ul", nullptr},
            {"unk_1d8", "HexDump(Bytes(0x3c))", nullptr},
            {"buffer_mgr_ctl_gpu_addr", "Int64ul", nullptr},
            {"buffer_mgr_ctl_addr", "Int64ul", nullptr},
            {"unk_224", "HexDump(Bytes(0x685c))", nullptr},
            {"unk_6a80", "Int32ul", nullptr},
            {"gpu_idle", "Int32ul", nullptr},
            {"unkpad_6a88", "HexDump(Bytes(0x14))", nullptr},
            {"unk_6a9c", "Int32ul", nullptr},
            {"unk_ctr0", "Int32ul", nullptr},
            {"unk_ctr1", "Int32ul", nullptr},
            {"unk_6aa8", "Int32ul", nullptr},
            {"unk_6aac", "Int32ul", nullptr},
            {"unk_ctr2", "Int32ul", nullptr},
            {"unk_6ab4", "Int32ul", nullptr},
            {"unk_6ab8", "Int32ul", nullptr},
            {"unk_6abc", "Int32ul", nullptr},
            {"unk_6ac0", "Int32ul", nullptr},
            {"unk_6ac4", "Int32ul", nullptr},
            {"unk_ctr3", "Int32ul", nullptr},
            {"unk_6acc", "Int32ul", nullptr},
            {"unk_6ad0", "Int32ul", nullptr},
            {"unk_6ad4", "Int32ul", nullptr},
            {"unk_6ad8", "Int32ul", nullptr},
            {"unk_6adc", "Int32ul", nullptr},
            {"unk_6ae0", "Int32ul", nullptr},
            {"unk_6ae4", "Int32ul", nullptr},
            {"unk_6ae8", "Int32ul", nullptr},
            {"unk_6aec", "Int32ul", nullptr},
            {"unk_6af0", "Int32ul", nullptr},
            {"unk_ctr4", "Int32ul", nullptr},
            {"unk_ctr5", "Int32ul", nullptr},
            {"unk_6afc", "Int32ul", nullptr},
            {"pad_6b00", "HexDump(Bytes(0x38))", nullptr},
            {"pad_6b00_extra", "HexDump(Bytes(0x4800))", "G >= G14X"},
            {"unk_6b38", "Int32ul", nullptr},
            {"pad_6b3c", "HexDump(Bytes(0x84))", nullptr},
        }},
        // initdata.py:1722
        {"InitData_PendingStamp", false, {
            {"info", "Int32ul", nullptr},
            {"wait_value", "Int32ul", nullptr},
        }},
        // initdata.py:1736
        {"InitData_FaultInfo", false, {
            {"unk_0", "Int32ul", nullptr},
            {"unk_4", "Int32ul", nullptr},
            {"queue_uuid", "Int32ul", nullptr},
            {"unk_c", "Int32ul", nullptr},
            {"unk_10", "Int32ul", nullptr},
            {"unk_14", "Int32ul", nullptr},
        }},
        // initdata.py:1755
        {"RCPowerZone", false, {
            {"target", "Dec(Int32ul)", nullptr},
            {"target_off", "Dec(Int32ul)", nullptr},
            {"tc", "Dec(Int32ul)", nullptr},
        }},
        // initdata.py:1771
        {"PerfCounterDesc", false, {
            {"regs", "Int64ul", nullptr},
            {"dis_mask", "Int32ul", nullptr},
            {"en_mask", "Int32ul", nullptr},
            {"source_mask", "Int32ul", nullptr},
            {"base_reg", "Int32ul", nullptr},
            {"unk_type", "Int8ul", nullptr},
            {"count", "Int8ul", nullptr},
            {"index", "Int8ul", nullptr},
            {"pad0", "Int8ul", nullptr},
            {"pad1", "Int32ul", nullptr},
        }},
        // initdata.py:1796
        {"InitData_RegionC", false, {
            {"ktrace_enable", "Int32ul", nullptr},
            {"unk_4", "HexDump(Bytes(0x20))", nullptr},
            {"unk_24_0", "Int32ul", "V >= V13_2"},
            {"unk_24", "Int32ul", nullptr},
            {"debug", "Int32ul", "V >= V13_0B4"},
            {"unk_28_4", "Int32ul", "V >= V13_3"},
            {"unk_28", "Int32ul", nullptr},
            {"unk_2c_0", "Int32ul", "V >= V13_0B4"},
            {"unk_2c", "Int32ul", nullptr},
            {"unk_30", "Int32ul", nullptr},
            {"unk_34", "Int32ul", nullptr},
            {"unk_38", "HexDump(Bytes(0x1c))", nullptr},
            {"unk_54", "Int16ul", nullptr},
            {"unk_56", "Int16ul", nullptr},
            {"unk_58", "Int16ul", nullptr},
            {"unk_5a", "Int32ul", nullptr},
            {"unk_5e", "Int32ul", nullptr},
            {"unk_62", "Int32ul", nullptr},
            {"unk_66_0", "HexDump(Bytes(0xc))", "V >= V13_0B4"},
            {"unk_66", "Int32ul", nullptr},
            {"unk_6a", "HexDump(Bytes(0x12))", nullptr},
            {"perfctrs", "Array(512, PerfCounterDesc)", nullptr},
            {"perfctr_count", "Int32ul", nullptr},
            {"unk_4080", "HexDump(Bytes(0x3f80))", nullptr},
            {"unk_8000_pad", "Default(HexDump(Bytes(0x484c)), bytes(0x484c))", "G >= G14X"},
            {"unk_8000_0", "Int32ul", "V >= V13_0B4 && V < V13_2"},
            {"unk_8000_pad2", "Default(HexDump(Bytes(0x54)), bytes(0x54))", "V >= V13_3"},
            {"unk_8000", "HexDump(Bytes(0x878))", nullptr},
            {"unk_8878", "Int32ul", nullptr},
            {"unk_887c", "Int32ul", nullptr},
            {"unk_8880", "HexDump(Bytes(0x10))", nullptr},
            {"unk_8890", "Int32ul", nullptr},
            {"unkptr_8894", "Int64ul", nullptr},
            {"size_889c", "Int32ul", nullptr},
            {"unkptr_88a0", "Int64ul", nullptr},
            {"perf_source_list", "Int64ul", nullptr},
            {"perf_source_count", "Int32ul", nullptr},
            {"unkptr_88b4", "Int64ul", nullptr},
            {"unk_88bc", "Int32ul", nullptr},
            {"unk_88c0", "Int16ul", nullptr},
            {"unk_88c2", "Int8ul", nullptr},
            {"unkpad_88c3", "Int8ul", nullptr},
            {"unk_88c4", "HexDump(Bytes(0x3c))", nullptr},
            {"unk_8900", "Int32ul", nullptr},
            {"unk_atomic", "Int32ul", nullptr},
            {"max_power", "Int32ul", nullptr},
            {"max_pstate_scaled", "Int32ul", nullptr},
            {"max_pstate_scaled_2", "Int32ul", nullptr},
            {"unk_8914", "Int32ul", nullptr},
            {"unk_8918", "Int32ul", nullptr},
            {"max_pstate_scaled_3", "Int32ul", nullptr},
            {"unk_8920", "Int32ul", nullptr},
            {"power_zone_count", "Int32ul", nullptr},
            {"avg_power_filter_tc_periods", "Int32ul", nullptr},
            {"avg_power_ki_dt", "Float32l", nullptr},
            {"avg_power_kp", "Float32l", nullptr},
            {"avg_power_min_duty_cycle", "Int32ul", nullptr},
            {"avg_power_target_filter_tc", "Int32ul", nullptr},
            {"power_zones", "Array(5, RCPowerZone)", nullptr},
            {"unk_8978", "HexDump(Bytes(0x44))", nullptr},
            {"unk_89bc_0", "HexDump(Bytes(0x3c))", "V >= V13_0B4"},
            {"unk_89bc", "Int32ul", nullptr},
            {"fast_die0_release_temp", "Int32ul", nullptr},
            {"unk_89c4", "Int32sl", nullptr},
            {"fast_die0_prop_tgt_delta", "Int32ul", nullptr},
            {"fast_die0_kp", "Float32l", nullptr},
            {"fast_die0_ki_dt", "Float32l", nullptr},
            {"unk_89d4", "HexDump(Bytes(0xc))", nullptr},
            {"unk_89e0", "Int32ul", nullptr},
            {"max_power_2", "Int32ul", nullptr},
            {"ppm_kp", "Float32l", nullptr},
            {"ppm_ki_dt", "Float32l", nullptr},
            {"unk_89f0", "Int32ul", nullptr},
            {"unk_89f4_0", "HexDump(Bytes(0x8))", "V >= V13_0B4"},
            {"unk_89f4_8", "Int32ul", "V >= V13_0B4"},
            {"unk_89f4_c", "HexDump(Bytes(0x50))", "V >= V13_0B4"},
            {"unk_89f4_5c", "Default(HexDump(Bytes(0xc)), bytes(0xc))", "V >= V13_3"},
            {"unk_89f4", "Int32ul", nullptr},
            {"hws1", "AGXHWDataShared1", nullptr},
            {"hws2", "AGXHWDataShared2", nullptr},
            {"unk_hws2_0", "Int32ul", "V >= V13_0B4"},
            {"unk_hws2_4", "Array(8, Float32l)", "V >= V13_0B4"},
            {"unk_hws2_24", "Int32ul", "V >= V13_0B4"},
            {"unk_hws2_28", "Int32ul", nullptr},
            {"hws3", "AGXHWDataShared3", nullptr},
            {"unk_9004", "HexDump(Bytes(8))", nullptr},
            {"unk_900c", "Int32ul", nullptr},
            {"unk_9010_0", "Int32ul", "V >= V13_0B4"},
            {"unk_9010_4", "HexDump(Bytes(0x14))", "V >= V13_0B4"},
            {"unk_9010", "HexDump(Bytes(0x2c))", nullptr},
            {"unk_903c", "Int32ul", nullptr},
            {"unk_9040", "HexDump(Bytes(0xc0))", nullptr},
            {"unk_9100", "HexDump(Bytes(0x6f00))", nullptr},
            {"unk_10000", "HexDump(Bytes(0xe50))", nullptr},
            {"unk_10e50", "Int32ul", nullptr},
            {"unk_10e54", "HexDump(Bytes(0x2c))", nullptr},
            {"unk_x_pad", "ZPadding(4)", "G >= G14X && V < V13_3 || G <= G14 && V >= V13_3"},
            {"fault_control", "Int32ul", nullptr},
            {"do_init", "Int32ul", nullptr},
            {"unk_10e88", "HexDump(Bytes(0x188))", nullptr},
            {"idle_ts", "Int64ul", nullptr},
            {"idle_unk", "Int64ul", nullptr},
            {"unk_11020", "Int32ul", nullptr},
            {"unk_11024", "Int32ul", nullptr},
            {"unk_11028", "Int32ul", nullptr},
            {"unk_1102c_0", "Int32ul", "V >= V13_0B4"},
            {"unk_1102c_4", "Int32ul", "V >= V13_0B4"},
            {"unk_1102c_8", "Dec(Int32ul)", "V >= V13_0B4"},
            {"unk_1102c_c", "Int32ul", "V >= V13_0B4"},
            {"unk_1102c_10", "Int32ul", "V >= V13_0B4"},
            {"unk_1102c", "Int32ul", nullptr},
            {"idle_to_off_delay_ms", "Int32ul", nullptr},
            {"fender_idle_to_off_delay_ms", "Int32ul", nullptr},
            {"fw_early_wake_timeout_ms", "Int32ul", nullptr},
            {"pending_stamps", "Array(0x100, InitData_PendingStamp)", nullptr},
            {"unkpad_ps", "ZPadding(0x80)", nullptr},
            {"unk_117bc", "Int32ul", nullptr},
            {"fault_info", "InitData_FaultInfo", nullptr},
            {"counter", "Int32ul", nullptr},
            {"unk_118dc", "Int32ul", nullptr},
            {"unk_118e0_0", "HexDump(Bytes(0x9c))", "V >= V13_0B4"},
            {"unk_118e0_9c", "Default(HexDump(Bytes(0x580)), bytes(0x580))", "G >= G14X"},
            {"unk_118e0_9c_x", "Default(HexDump(Bytes(8)), bytes(8))", "V >= V13_3"},
            {"unk_118e0", "Dec(Int32ul)", nullptr},
            {"unk_118e4_0", "Dec(Int32ul)", "V >= V13_0B4"},
            {"unk_118e4", "Int32ul", nullptr},
            {"unk_118e8", "Int32ul", nullptr},
            {"unk_118ec", "Array(0x400, Int8ul)", nullptr},
            {"unk_11901", "HexDump(Bytes(0x54))", nullptr},
            {"unk_11d40", "HexDump(Bytes(0x19c))", "V >= V13_0B4"},
            {"unk_11edc", "Int32ul", "V >= V13_0B4"},
            {"unk_11ee0", "HexDump(Bytes(0x1c))", "V >= V13_0B4"},
            {"unk_11efc", "Int32ul", "V >= V13_0B4"},
            {"unk_11f00", "HexDump(Bytes(0x280))", "V >= V13_3"},
        }},
        // initdata.py:2091
        {"UatLevelInfo", false, {
            {"unk_3", "Int8ul", nullptr},
            {"unk_1", "Int8ul", nullptr},
            {"unk_2", "Int8ul", nullptr},
            {"index_shift", "Int8ul", nullptr},
            {"num_entries", "Int16ul", nullptr},
            {"unk_4", "Int16ul", nullptr},
            {"unk_8", "Int64ul", nullptr},
            {"phys_mask", "Int64ul", nullptr},
            {"index_mask", "Int64ul", nullptr},
        }},
        // initdata.py:2115
        {"InitData", false, {
            {"ver_info", "Array(4, Int16ul)", "V >= V13_0B4"},
            {"regionA_addr", "Int64ul", nullptr},
            {"unk_8", "Default(Int32ul, 0)", nullptr},
            {"unk_c", "Default(Int32ul, 0)", nullptr},
            {"regionB_addr", "Int64ul", nullptr},
            {"regionC_addr", "Int64ul", nullptr},
            {"fw_status_addr", "Int64ul", nullptr},
            {"uat_page_size", "Int16ul", nullptr},
            {"uat_page_bits", "Int8ul", nullptr},
            {"uat_num_levels", "Int8ul", nullptr},
            {"uat_level_info", "Array(3, UatLevelInfo)", nullptr},
            {"pad_8c", "HexDump(Default(Bytes(0x14), bytes(0x14)))", nullptr},
            {"host_mapped_fw_allocations", "Int32ul", nullptr},
            {"unk_ac", "Int32ul", nullptr},
            {"unk_b0", "Int32ul", nullptr},
            {"unk_b4", "Int32ul", nullptr},
            {"unk_b8", "Int32ul", nullptr},
        }},
        // channels.py:559 ChannelInfoSet: one ChannelInfo per channelNames entry (channels.py:454) except FWCtl
        {"ChannelInfoSet", false, {
            {"TA_0", "ChannelInfo", nullptr}, {"3D_0", "ChannelInfo", nullptr}, {"CL_0", "ChannelInfo", nullptr},
            {"TA_1", "ChannelInfo", nullptr}, {"3D_1", "ChannelInfo", nullptr}, {"CL_1", "ChannelInfo", nullptr},
            {"TA_2", "ChannelInfo", nullptr}, {"3D_2", "ChannelInfo", nullptr}, {"CL_2", "ChannelInfo", nullptr},
            {"TA_3", "ChannelInfo", nullptr}, {"3D_3", "ChannelInfo", nullptr}, {"CL_3", "ChannelInfo", nullptr},
            {"DevCtrl", "ChannelInfo", nullptr},
            {"Event", "ChannelInfo", nullptr}, {"FWLog", "ChannelInfo", nullptr}, {"KTrace", "ChannelInfo", nullptr},
            {"Stats", "ChannelInfo", nullptr},
        }},
    };
    return t;
}

// RegMaps: fixed offsets of Register32 fields, size from _SIZE or the last register
struct RegDef {
    const char* name;
    uint32_t size;
    std::vector<std::pair<const char*, uint32_t>> regs;
};

const std::vector<RegDef>& regmap_table()
{
    static const std::vector<RegDef> t = {
        // cmdqueue.py:475
        {"CommandQueuePointerMap", 0x44, {{"GPU_DONEPTR", 0x00}, {"GPU_RPTR", 0x30}, {"CPU_WPTR", 0x40}}},
        // channels.py:487
        {"ChannelStateFields", 0x30, {{"READ_PTR", 0x00}, {"WRITE_PTR", 0x20}}},
        // channels.py:493
        {"FWControlStateFields", 0x20, {{"READ_PTR", 0x00}, {"WRITE_PTR", 0x10}}},
    };
    return t;
}

// microsequence.py:1142 MicroSequence: op & 0x3f, then op >> 28 for 0x0e/0x0f (sub -1: any)
struct OpDef {
    uint32_t op;
    int sub;
    const char* cls;
};
const OpDef kMicroOps[] = {
    {0x01, -1, "WaitForInterruptCmd"}, {0x02, -1, "Wait2Cmd"}, {0x03, -1, "DoorbellCmd"},
    {0x0e, 0, "Store32Cmd"}, {0x0e, 2, "Write32Cmd"}, {0x0f, 0, "Store64Cmd"}, {0x0f, 2, "Write64Cmd"},
    {0x10, -1, "Read32Cmd"}, {0x11, -1, "Read64Cmd"}, {0x16, -1, "ALUCmd"}, {0x17, -1, "Add16Cmd"},
    {0x18, -1, "EndCmd"}, {0x19, -1, "TimestampCmd"}, {0x1f, -1, "ProfileCaptureCmd"},
    {0x22, -1, "StartTACmd"}, {0x23, -1, "FinalizeTACmd"}, {0x24, -1, "Start3DCmd"}, {0x25, -1, "Finalize3DCmd"},
    {0x26, -1, "StartBlitCmd"}, {0x27, -1, "FinalizeBlitCmd"}, {0x29, -1, "StartComputeCmd"},
    {0x2a, -1, "FinalizeComputeCmd"}, {0x2b, -1, "CompleteCmd"}, {0x2c, -1, "AbortCmd"},
};
// microsequence.py:1143 RepeatUntil: the sequence ends after these
bool microseq_last(uint32_t op)
{
    uint32_t o = op & 0x3f;
    return o == 0x18 || o == 0x2b || o == 0x2c;
}

// cmdqueue.py:420 CmdBufWork
const std::pair<uint32_t, const char*> kWorkCmds[] = {
    {0, "WorkCommandTA"}, {1, "WorkCommand3D"}, {2, "WorkCommandBlit"}, {3, "WorkCommandCP"},
    {4, "WorkCommandBarrier"}, {6, "WorkCommandInitBM"}, {10, "WorkCommandComputeUnk10"},
    {11, "WorkCommandComputeUnk11"},
};

// channels.py:469 channelRings; message size is size_true when cond holds (channels.py:11, :160, :319)
struct RingDef {
    const char* channel;
    const char* msg;
    const char* cond;
    uint32_t size_true, size_false, count;
};
const RingDef kRings[] = {
    {"TA_0", "RunCmdQueueMsg", "G >= G14 && V >= V13_2 && G < G14X", 0x40, 0x30, 0x100},
    {"3D_0", "RunCmdQueueMsg", "G >= G14 && V >= V13_2 && G < G14X", 0x40, 0x30, 0x100},
    {"CL_0", "RunCmdQueueMsg", "G >= G14 && V >= V13_2 && G < G14X", 0x40, 0x30, 0x100},
    {"TA_1", "RunCmdQueueMsg", "G >= G14 && V >= V13_2 && G < G14X", 0x40, 0x30, 0x100},
    {"3D_1", "RunCmdQueueMsg", "G >= G14 && V >= V13_2 && G < G14X", 0x40, 0x30, 0x100},
    {"CL_1", "RunCmdQueueMsg", "G >= G14 && V >= V13_2 && G < G14X", 0x40, 0x30, 0x100},
    {"TA_2", "RunCmdQueueMsg", "G >= G14 && V >= V13_2 && G < G14X", 0x40, 0x30, 0x100},
    {"3D_2", "RunCmdQueueMsg", "G >= G14 && V >= V13_2 && G < G14X", 0x40, 0x30, 0x100},
    {"CL_2", "RunCmdQueueMsg", "G >= G14 && V >= V13_2 && G < G14X", 0x40, 0x30, 0x100},
    {"TA_3", "RunCmdQueueMsg", "G >= G14 && V >= V13_2 && G < G14X", 0x40, 0x30, 0x100},
    {"3D_3", "RunCmdQueueMsg", "G >= G14 && V >= V13_2 && G < G14X", 0x40, 0x30, 0x100},
    {"CL_3", "RunCmdQueueMsg", "G >= G14 && V >= V13_2 && G < G14X", 0x40, 0x30, 0x100},
    {"DevCtrl", "DeviceControlMsg", "G == G14 && V >= V13_2", 0x40, 0x30, 0x100},
    {"Event", "EventMsg", nullptr, 0x38, 0x38, 0x100},
    {"FWLog", "FWLogMsg", nullptr, 0xd8, 0xd8, 0x100},
    {"FWLog", "FWLogMsg", nullptr, 0xd8, 0xd8, 0x100},
    {"FWLog", "FWLogMsg", nullptr, 0xd8, 0xd8, 0x100},
    {"FWLog", "FWLogMsg", nullptr, 0xd8, 0xd8, 0x100},
    {"FWLog", "FWLogMsg", nullptr, 0xd8, 0xd8, 0x100},
    {"FWLog", "FWLogMsg", nullptr, 0xd8, 0xd8, 0x100},
    {"KTrace", "KTraceMsg", nullptr, 0x38, 0x38, 0x200},
    {"Stats", "StatsMsg", "V < V13_0B4", 0x30, 0x40, 0x100},
    {"FWCtl", "FWCtlMsg", nullptr, 0x14, 0x14, 0x100},
};

const ClassDef* find_class(const std::string& name)
{
    static const std::map<std::string, const ClassDef*> idx = [] {
        std::map<std::string, const ClassDef*> m;
        for (const ClassDef& c : class_table())
            if (!m.emplace(c.name, &c).second)
                fatal("duplicate class", c.name);
        return m;
    }();
    auto it = idx.find(name);
    return it == idx.end() ? nullptr : it->second;
}

// Parsed Construct type expression
struct TNode {
    enum Kind { Scalar, Blob, Array, Class } kind = Scalar;
    uint32_t size = 0, count = 0;
    std::unique_ptr<TNode> elem;
    const ClassDef* cls = nullptr;
    bool has_const = false;
    uint64_t cval = 0;
};

class TypeParser {
public:
    explicit TypeParser(const std::string& s) : s_(s) {}

    std::unique_ptr<TNode> parse()
    {
        auto t = type();
        skip_ws();
        if (p_ != s_.size())
            fatal("trailing text in type", s_);
        return t;
    }

private:
    void skip_ws()
    {
        while (p_ < s_.size() && s_[p_] == ' ')
            p_++;
    }
    bool take(char c)
    {
        skip_ws();
        if (p_ < s_.size() && s_[p_] == c) {
            p_++;
            return true;
        }
        return false;
    }
    void expect(char c)
    {
        if (!take(c))
            fatal("malformed type", s_);
    }
    std::string ident()
    {
        skip_ws();
        size_t b = p_;
        while (p_ < s_.size() && (isalnum((unsigned char)s_[p_]) || s_[p_] == '_'))
            p_++;
        return s_.substr(b, p_ - b);
    }
    // skips one argument up to the ',' or ')' that ends it
    void skip_arg()
    {
        int depth = 0;
        bool quote = false;
        while (p_ < s_.size()) {
            char c = s_[p_];
            if (quote) {
                quote = c != '"' && c != '\'';
            } else if (c == '"' || c == '\'') {
                quote = true;
            } else if (c == '(' || c == '[') {
                depth++;
            } else if (c == ')' || c == ']') {
                if (depth == 0)
                    return;
                depth--;
            } else if (c == ',' && depth == 0) {
                return;
            }
            p_++;
        }
    }
    uint64_t number()
    {
        skip_ws();
        if (take('(')) {
            uint64_t v = expr();
            expect(')');
            return v;
        }
        size_t b = p_;
        while (p_ < s_.size() && isalnum((unsigned char)s_[p_]))
            p_++;
        if (b == p_)
            fatal("number expected in type", s_);
        return strtoull(s_.substr(b, p_ - b).c_str(), nullptr, 0);
    }
    uint64_t term()
    {
        uint64_t v = number();
        while (take('*'))
            v *= number();
        return v;
    }
    uint64_t expr()
    {
        uint64_t v = term();
        for (;;) {
            if (take('+'))
                v += term();
            else if (take('-'))
                v -= term();
            else
                return v;
        }
    }
    std::unique_ptr<TNode> type()
    {
        static const std::map<std::string, uint32_t> scalars = {
            {"Int8ul", 1}, {"Int8sl", 1}, {"Int8ub", 1}, {"Int16ul", 2}, {"Int16sl", 2}, {"Int32ul", 4},
            {"Int32sl", 4}, {"Int64ul", 8}, {"Int64sl", 8}, {"Float32l", 4}, {"Float64l", 8},
        };
        std::string id = ident();
        auto t = std::make_unique<TNode>();
        auto sc = scalars.find(id);
        if (sc != scalars.end()) {
            t->size = sc->second;
            return t;
        }
        if (id == "Hex" || id == "Dec" || id == "HexDump" || id == "Bool") {
            expect('(');
            t = type();
            expect(')');
            return t;
        }
        if (id == "Default") {
            expect('(');
            t = type();
            expect(',');
            skip_arg();
            expect(')');
            return t;
        }
        if (id == "Const") {
            expect('(');
            uint64_t v = expr();
            expect(',');
            t = type();
            expect(')');
            t->has_const = true;
            t->cval = v;
            return t;
        }
        if (id == "Bytes" || id == "ZPadding" || id == "Padding" || id == "PaddedString") {
            expect('(');
            t->kind = TNode::Blob;
            t->size = (uint32_t)expr();
            if (take(','))
                skip_arg();
            expect(')');
            return t;
        }
        if (id == "Array") {
            expect('(');
            t->kind = TNode::Array;
            t->count = (uint32_t)expr();
            expect(',');
            t->elem = type();
            expect(')');
            t->size = t->count * t->elem->size;
            return t;
        }
        t->kind = TNode::Class;
        t->cls = find_class(id);
        if (!t->cls)
            fatal("unknown type", id);
        return t;
    }

    const std::string& s_;
    size_t p_ = 0;
};

struct Leaf {
    Field f;
    bool has_const = false;
    uint64_t cval = 0;
};

// Parsed field types, cached per table entry
const TNode& field_type(const FieldDef& fd)
{
    static std::map<const FieldDef*, std::unique_ptr<TNode>> cache;
    auto it = cache.find(&fd);
    if (it == cache.end())
        it = cache.emplace(&fd, TypeParser(std::string(fd.type)).parse()).first;
    return *it->second;
}

std::string hex(uint32_t v)
{
    char b[16];
    snprintf(b, sizeof(b), "%x", v);
    return b;
}

std::string join(const std::string& prefix, const std::string& name)
{
    return prefix.empty() ? name : prefix + "." + name;
}

void walk_class(const ClassDef& c, const std::string& prefix, uint32_t& off, int v, int g, std::vector<Leaf>& out);

void walk_type(const TNode& t, const std::string& path, uint32_t& off, int v, int g, std::vector<Leaf>& out)
{
    switch (t.kind) {
    case TNode::Scalar:
    case TNode::Blob: {
        Leaf l;
        l.f.path = path;
        l.f.offset = off;
        l.f.size = t.size;
        l.has_const = t.has_const;
        l.cval = t.cval;
        out.push_back(l);
        off += t.size;
        break;
    }
    case TNode::Array:
        for (uint32_t i = 0; i < t.count; i++)
            walk_type(*t.elem, path + "[" + std::to_string(i) + "]", off, v, g, out);
        break;
    case TNode::Class:
        walk_class(*t.cls, path, off, v, g, out);
        break;
    }
}

void walk_class(const ClassDef& c, const std::string& prefix, uint32_t& off, int v, int g, std::vector<Leaf>& out)
{
    uint32_t base = off;
    std::set<std::string> names;
    for (const FieldDef& fd : c.fields) {
        if (!cond_true(fd.cond, v, g))
            continue;
        std::string name = fd.name;
        if (c.value) {
            walk_type(field_type(fd), prefix, off, v, g, out);
            continue;
        }
        if (name.empty())
            name = "_pad_" + hex(off - base);
        // m1n1 reuses a few names within one Struct; later ones get a #2 suffix
        for (int n = 2; !names.insert(name).second; n++)
            name = std::string(fd.name) + "#" + std::to_string(n);
        walk_type(field_type(fd), join(prefix, name), off, v, g, out);
    }
}

bool build(const std::string& cls, int v, int g, Layout& lay, std::vector<Leaf>* leaves)
{
    lay = Layout();
    lay.name = cls;
    if (const ClassDef* c = find_class(cls)) {
        std::vector<Leaf> l;
        uint32_t off = 0;
        walk_class(*c, "", off, v, g, l);
        lay.size = off;
        for (const Leaf& x : l)
            lay.fields.push_back(x.f);
        if (leaves)
            *leaves = std::move(l);
        return true;
    }
    for (const RegDef& r : regmap_table()) {
        if (cls != r.name)
            continue;
        lay.size = r.size;
        for (auto& reg : r.regs) {
            Field f;
            f.path = reg.first;
            f.offset = reg.second;
            f.size = 4;
            lay.fields.push_back(f);
        }
        return true;
    }
    return false;
}

const OpDef* find_op(uint32_t op)
{
    for (const OpDef& d : kMicroOps)
        if (d.op == (op & 0x3f) && (d.sub < 0 || (uint32_t)d.sub == op >> 28))
            return &d;
    return nullptr;
}

} // namespace

const Field* Layout::find(const std::string& path) const
{
    for (const Field& f : fields)
        if (f.path == path)
            return &f;
    return nullptr;
}

bool layout(const std::string& cls, V v, G g, Layout& out)
{
    return build(cls, vindex(v), gindex(g), out, nullptr);
}

bool layout_matrix(const std::string& cls, int v_index, int g_index, Layout& out)
{
    if (v_index < 0 || v_index >= (int)(sizeof(kVerNames) / sizeof(kVerNames[0])) || g_index < 0 ||
        g_index >= (int)(sizeof(kGenNames) / sizeof(kGenNames[0])))
        return false;
    return build(cls, v_index, g_index, out, nullptr);
}

uint64_t get(const Layout& l, const uint8_t* base, const std::string& path)
{
    const Field* f = l.find(path);
    if (!f)
        fatal("no such field", l.name + "." + path);
    uint64_t r = 0;
    for (uint32_t i = 0; i < f->size && i < 8; i++)
        r |= (uint64_t)base[f->offset + i] << (8 * i);
    return r;
}

std::vector<std::string> class_names()
{
    std::vector<std::string> r;
    for (const ClassDef& c : class_table())
        r.push_back(c.name);
    for (const RegDef& m : regmap_table())
        r.push_back(m.name);
    return r;
}

bool span(const Layout& l, const std::string& prefix, Field& out)
{
    bool any = false;
    uint32_t lo = 0, hi = 0;
    for (const Field& f : l.fields) {
        bool in = f.path == prefix || (f.path.size() > prefix.size() && f.path.compare(0, prefix.size(), prefix) == 0 &&
                                       (f.path[prefix.size()] == '.' || f.path[prefix.size()] == '['));
        if (!in)
            continue;
        if (!any || f.offset < lo)
            lo = f.offset;
        if (!any || f.offset + f.size > hi)
            hi = f.offset + f.size;
        any = true;
    }
    if (!any)
        return false;
    out.path = prefix;
    out.offset = lo;
    out.size = hi - lo;
    return true;
}

bool const_value(const std::string& cls, const std::string& path, V v, G g, uint64_t& out)
{
    Layout lay;
    std::vector<Leaf> leaves;
    if (!build(cls, vindex(v), gindex(g), lay, &leaves))
        return false;
    for (const Leaf& l : leaves) {
        if (l.f.path == path && l.has_const) {
            out = l.cval;
            return true;
        }
    }
    return false;
}

const char* microseq_class(uint32_t op)
{
    const OpDef* d = find_op(op);
    return d ? d->cls : nullptr;
}

const char* cmdbuf_class(uint32_t cmdid)
{
    for (auto& w : kWorkCmds)
        if (w.first == cmdid)
            return w.second;
    return nullptr;
}

static uint32_t peek32(const uint8_t* p)
{
    return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

bool decode_microseq(const uint8_t* buf, uint32_t bytes, V v, G g, std::vector<Op>& out)
{
    out.clear();
    uint32_t off = 0;
    while (off + 4 <= bytes) {
        uint32_t op = peek32(buf + off);
        const char* cls = microseq_class(op);
        if (!cls)
            return false;
        Op o;
        o.cls = cls;
        o.offset = off;
        layout(cls, v, g, o.layout);
        o.size = o.layout.size;
        if (o.size > bytes - off)
            return false;
        off += o.size;
        out.push_back(std::move(o));
        if (microseq_last(op))
            break;
    }
    return true;
}

bool decode_cmdbuf(const uint8_t* buf, uint32_t bytes, V v, G g, Op& out)
{
    if (bytes < 4)
        return false;
    const char* cls = cmdbuf_class(peek32(buf));
    if (!cls)
        return false;
    out = Op();
    out.cls = cls;
    layout(cls, v, g, out.layout);
    out.size = out.layout.size;
    return out.size <= bytes;
}

std::vector<Ring> channel_rings(V v, G g)
{
    std::vector<Ring> r;
    for (const RingDef& d : kRings) {
        Ring x;
        x.channel = d.channel;
        x.msg = d.msg;
        x.size = cond_true(d.cond, vindex(v), gindex(g)) ? d.size_true : d.size_false;
        x.count = d.count;
        r.push_back(x);
    }
    return r;
}

} // namespace agx_model
