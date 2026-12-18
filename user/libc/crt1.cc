// C runtime startup object (crt1) for static and dynamically linked executables
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <stdint.h>

extern "C" {

int main(int argc, char** argv);
[[noreturn]] void __libc_start_main(uintptr_t task_id, int (*main_fn)(int, char**),
                                    void (**init_start)(), void (**init_end)());

using InitFn = void (*)();
extern InitFn __init_array_start[] __attribute__((weak));
extern InitFn __init_array_end[] __attribute__((weak));

[[gnu::section(".text.user_entry"), noreturn]] void _start(uintptr_t task_id) {
    __libc_start_main(task_id, &main, __init_array_start, __init_array_end);
}

} // extern "C"
