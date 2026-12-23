// Dynamic linker startup handoff and runtime dlfcn/TLS interface
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace abi {

constexpr uint32_t kDynStartMagic = 0x44594E31u; // "DYN1"

// Written by the kernel onto the initial user stack when an executable has PT_INTERP.
// Passed as the first argument to the dynamic linker's _start(uintptr_t arg).
struct DynStartInfo {
    uint32_t magic;       // kDynStartMagic
    uint32_t pagesz;      // page size (e.g. 4096)
    uint64_t task_id;     // original entry_arg (task_id | flags<<24) for main's _start
    uint64_t phdr;        // VA of main executable's program headers
    uint64_t phent;       // sizeof(ElfPhdr)
    uint64_t phnum;       // number of program headers
    uint64_t entry;       // VA of main executable's entry point (+ main_bias if ET_DYN)
    uint64_t main_bias;   // load bias of main executable (0 for ET_EXEC, pie_bias for ET_DYN)
    uint64_t interp_base; // load bias of ld.so
    uint64_t interp_dyn;  // VA of ld.so's PT_DYNAMIC (0 if none)
    uint64_t user_sp;     // initial user stack pointer (pointing to argc/argv/envp)
};

// Runtime callbacks provided by ld.so to libc.so (via __krnl_dl_ops) before constructors run.
struct DlRuntimeOps {
    void*       (*dlopen)(const char* filename, int flags);
    void*       (*dlsym)(void* handle, const char* symbol);
    int         (*dlclose)(void* handle);
    const char* (*dlerror)();
    size_t      (*tls_size)();
    uintptr_t   (*tls_init)(uintptr_t block);
    intptr_t    (*tls_offset)(uintptr_t module); // of a module's block from the thread pointer, for __tls_get_addr
};

} // namespace abi
