#pragma once

#include "hal/hal.h"

extern "C" {
extern const uint8_t g_mod_init_start[];
extern const uint8_t g_mod_init_end[];
extern const uint8_t g_mod_cons_srv_start[];
extern const uint8_t g_mod_cons_srv_end[];
extern const uint8_t g_mod_blk_srv_start[];
extern const uint8_t g_mod_blk_srv_end[];
extern const uint8_t g_mod_fs_srv_start[];
extern const uint8_t g_mod_fs_srv_end[];
extern const uint8_t g_mod_net_srv_start[];
extern const uint8_t g_mod_net_srv_end[];
extern const uint8_t g_mod_tmpfs_srv_start[];
extern const uint8_t g_mod_tmpfs_srv_end[];
extern const uint8_t g_mod_hello_start[];
extern const uint8_t g_mod_hello_end[];
extern const uint8_t g_mod_sh_start[];
extern const uint8_t g_mod_sh_end[];
extern const uint8_t g_mod_wc_start[];
extern const uint8_t g_mod_wc_end[];
}

namespace hal {

inline uint32_t fill_boot_modules(BootModule* mods) {
    uint32_t n = 0;
    auto add = [&](const char* name, const uint8_t* start, const uint8_t* end) {
        if (n < kMaxBootModules) {
            mods[n++] = BootModule{name, start, static_cast<size_t>(end - start)};
        }
    };
    add("init",      g_mod_init_start,      g_mod_init_end);
    add("cons-srv",  g_mod_cons_srv_start,  g_mod_cons_srv_end);
    add("blk-srv",   g_mod_blk_srv_start,   g_mod_blk_srv_end);
    add("fs-srv",    g_mod_fs_srv_start,    g_mod_fs_srv_end);
    add("net-srv",   g_mod_net_srv_start,   g_mod_net_srv_end);
    add("tmpfs-srv", g_mod_tmpfs_srv_start, g_mod_tmpfs_srv_end);
    add("hello",     g_mod_hello_start,     g_mod_hello_end);
    add("sh",        g_mod_sh_start,        g_mod_sh_end);
    add("wc",        g_mod_wc_start,        g_mod_wc_end);
    return n;
}

} // namespace hal
