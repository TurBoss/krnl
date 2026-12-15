// Itanium C++ ABI runtime interface: RTTI class layouts and __cxa_* entry points
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once
#pragma GCC system_header

#include <typeinfo>

namespace __cxxabiv1 {

class __fundamental_type_info : public std::type_info {
  public:
    explicit __fundamental_type_info(const char* __n) : std::type_info(__n) {}
    ~__fundamental_type_info() override;
};

class __array_type_info : public std::type_info {
  public:
    explicit __array_type_info(const char* __n) : std::type_info(__n) {}
    ~__array_type_info() override;
};

class __function_type_info : public std::type_info {
  public:
    explicit __function_type_info(const char* __n) : std::type_info(__n) {}
    ~__function_type_info() override;
};

class __enum_type_info : public std::type_info {
  public:
    explicit __enum_type_info(const char* __n) : std::type_info(__n) {}
    ~__enum_type_info() override;
};

class __class_type_info : public std::type_info {
  public:
    explicit __class_type_info(const char* __n) : std::type_info(__n) {}
    ~__class_type_info() override;
};

class __si_class_type_info : public __class_type_info {
  public:
    const __class_type_info* __base_type;
    ~__si_class_type_info() override;
};

struct __base_class_type_info {
    const __class_type_info* __base_type;
    long __offset_flags;
    enum __offset_flags_masks { __virtual_mask = 0x1, __public_mask = 0x2, __offset_shift = 8 };
};

class __vmi_class_type_info : public __class_type_info {
  public:
    unsigned int __flags;
    unsigned int __base_count;
    __base_class_type_info __base_info[1];
    enum __flags_masks { __non_diamond_repeat_mask = 0x1, __diamond_shaped_mask = 0x2 };
    ~__vmi_class_type_info() override;
};

class __pbase_type_info : public std::type_info {
  public:
    unsigned int __flags;
    const std::type_info* __pointee;
    enum __masks {
        __const_mask = 0x1,
        __volatile_mask = 0x2,
        __restrict_mask = 0x4,
        __incomplete_mask = 0x8,
        __incomplete_class_mask = 0x10,
        __transaction_safe_mask = 0x20,
        __noexcept_mask = 0x40
    };
    ~__pbase_type_info() override;
};

class __pointer_type_info : public __pbase_type_info {
  public:
    ~__pointer_type_info() override;
};

class __pointer_to_member_type_info : public __pbase_type_info {
  public:
    const __class_type_info* __context;
    ~__pointer_to_member_type_info() override;
};

extern "C" {
void* __cxa_allocate_exception(std::size_t __thrown_size) noexcept;
void __cxa_free_exception(void* __thrown_exception) noexcept;
[[noreturn]] void __cxa_throw(void* __thrown_exception, std::type_info* __tinfo, void (*__dest)(void*));
void* __cxa_begin_catch(void* __exception_object) noexcept;
void __cxa_end_catch();
[[noreturn]] void __cxa_rethrow();
void* __cxa_get_exception_ptr(void* __exception_object) noexcept;
std::type_info* __cxa_current_exception_type() noexcept;
unsigned int __cxa_uncaught_exceptions() noexcept;
[[noreturn]] void __cxa_bad_cast();
[[noreturn]] void __cxa_bad_typeid();
[[noreturn]] void __cxa_throw_bad_array_new_length();
[[noreturn]] void __cxa_pure_virtual();
[[noreturn]] void __cxa_deleted_virtual();
int __cxa_guard_acquire(long long* __guard);
void __cxa_guard_release(long long* __guard);
void __cxa_guard_abort(long long* __guard);
void* __dynamic_cast(const void* __src_ptr, const __class_type_info* __src_type, const __class_type_info* __dst_type,
                     std::ptrdiff_t __src2dst);
// Demangling is not implemented: always fails with status -2 (invalid name) and returns nullptr.
char* __cxa_demangle(const char* __mangled_name, char* __output_buffer, std::size_t* __length, int* __status);
}

} // namespace __cxxabiv1

namespace abi = __cxxabiv1;
