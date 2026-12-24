// Fields the AGX driver writes, paired with m1n1's name for them, for the firmware structure cross-check
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <vector>

#include "drivers/apple-agx/fwlayout.h"

namespace agx_cross {

struct Named {
    const char* driver_struct;
    const char* driver_path;
    const char* model_struct;
    const char* model_path;
    fb::apple_agx::fw::Cond cond;
};

inline const std::vector<Named>& named_fields() {
    using namespace fb::apple_agx::fw;
    const Cond v13 = v_ge(V::k13_0b4), nx = g_lt(G::k14x);
    static const std::vector<Named> k = {
        {"RunVertex", "vm_slot", "WorkCommandTA", "context_id", kAll},
        {"RunVertex", "microsequence", "WorkCommandTA", "microsequence_ptr", kAll},
        {"RunVertex", "microsequence_size", "WorkCommandTA", "microsequence_size", kAll},
        {"RunVertex", "notifier", "WorkCommandTA", "event_control_addr", kAll},
        {"RunVertex", "buffer", "WorkCommandTA", "buffer_mgr_addr", kAll},
        {"RunVertex", "scene", "WorkCommandTA", "buf_thing_addr", kAll},
        {"RunVertex", "meta.stamp", "WorkCommandTA", "struct_3.stamp1_addr", kAll},
        {"RunVertex", "meta.fw_stamp", "WorkCommandTA", "struct_3.stamp2_addr", kAll},
        {"RunVertex", "meta.stamp_value", "WorkCommandTA", "struct_3.stamp_value", kAll},
        {"RunVertex", "meta.uuid", "WorkCommandTA", "struct_3.uuid2", kAll},
        {"RunVertex", "timestamp_pointers.start_addr", "WorkCommandTA", "ts_pointers.start_addr", kAll},
        {"RunVertex", "client_sequence", "WorkCommandTA", "client_sequence", kAll},
        {"RunFragment", "vm_slot", "WorkCommand3D", "context_id", kAll},
        {"RunFragment", "microsequence", "WorkCommand3D", "microsequence_ptr", kAll},
        {"RunFragment", "notifier", "WorkCommand3D", "event_control_addr", kAll},
        {"RunFragment", "buffer", "WorkCommand3D", "buffer_mgr_addr", kAll},
        {"RunFragment", "scene", "WorkCommand3D", "buf_thing_addr", kAll},
        {"RunFragment", "tvb_tilemap", "WorkCommand3D", "tvb_tilemap", kAll},
        {"RunFragment", "tile_count", "WorkCommand3D", "tile_count", kAll},
        {"RunFragment", "isp_merge_upper_x", "WorkCommand3D", "merge_upper_x", kAll},
        {"RunFragment", "job_params1.bg.address", "WorkCommand3D", "struct_2.clear_pipeline.address", nx},
        {"RunFragment", "job_params1.isp_scissor_base", "WorkCommand3D", "struct_2.scissor_array", nx},
        {"RunFragment", "job_params1.isp_dbias_base", "WorkCommand3D", "struct_2.depth_bias_array", nx},
        {"RunFragment", "job_params1.isp_oclqry_base", "WorkCommand3D", "struct_2.visibility_result_buffer", nx},
        {"RunFragment", "job_params1.z_load", "WorkCommand3D", "struct_2.depth_buffer_ptr1", nx},
        {"RunFragment", "job_params1.z_store", "WorkCommand3D", "struct_2.depth_buffer_ptr2", nx},
        {"RunFragment", "job_params1.s_load", "WorkCommand3D", "struct_2.stencil_buffer_ptr1", nx},
        {"RunFragment", "job_params1.s_store", "WorkCommand3D", "struct_2.stencil_buffer_ptr2", nx},
        {"RunFragment", "busy_flag", "WorkCommand3D", "busy_flag", kAll},
        {"RunFragment", "meta.stamp", "WorkCommand3D", "struct_7.stamp1_addr", kAll},
        {"RunFragment", "meta.fw_stamp", "WorkCommand3D", "struct_7.stamp2_addr", kAll},
        {"RunFragment", "meta.stamp_value", "WorkCommand3D", "struct_7.stamp_value", kAll},
        {"RunFragment", "meta.uuid", "WorkCommand3D", "struct_7.uuid", kAll},
        {"RunFragment", "timestamp_pointers.start_addr", "WorkCommand3D", "ts_pointers.start_addr", kAll},
        {"RunCompute", "vm_slot", "WorkCommandCP", "context_id", v13},
    };
    return k;
}

} // namespace agx_cross
