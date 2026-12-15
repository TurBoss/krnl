// Standard exception class implementations
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <cstdlib>
#include <cstring>
#include <stdexcept>

namespace std {

namespace __detail {

__exc_str::__exc_str(const char* s) noexcept : __ptr_(nullptr), __owned_(false) {
    if (!s) return;
    size_t n = std::strlen(s);
    char* copy = static_cast<char*>(std::malloc(n + 1));
    if (copy) {
        std::memcpy(copy, s, n + 1);
        __ptr_ = copy;
        __owned_ = true;
    } else {
        __ptr_ = s;
        __owned_ = false;
    }
}

__exc_str::__exc_str(const __exc_str& o) noexcept : __exc_str(o.__ptr_) {}

__exc_str& __exc_str::operator=(const __exc_str& o) noexcept {
    if (this != &o) {
        if (__owned_) std::free(const_cast<char*>(__ptr_));
        __ptr_ = nullptr;
        __owned_ = false;
        if (o.__ptr_) {
            size_t n = std::strlen(o.__ptr_);
            char* copy = static_cast<char*>(std::malloc(n + 1));
            if (copy) {
                std::memcpy(copy, o.__ptr_, n + 1);
                __ptr_ = copy;
                __owned_ = true;
            } else {
                __ptr_ = o.__ptr_;
            }
        }
    }
    return *this;
}

__exc_str::~__exc_str() noexcept {
    if (__owned_) std::free(const_cast<char*>(__ptr_));
}

} // namespace __detail

logic_error::~logic_error() noexcept = default;
const char* logic_error::what() const noexcept { return __msg_.c_str(); }

domain_error::~domain_error() noexcept = default;
invalid_argument::~invalid_argument() noexcept = default;
length_error::~length_error() noexcept = default;
out_of_range::~out_of_range() noexcept = default;

runtime_error::~runtime_error() noexcept = default;
const char* runtime_error::what() const noexcept { return __msg_.c_str(); }

range_error::~range_error() noexcept = default;
overflow_error::~overflow_error() noexcept = default;
underflow_error::~underflow_error() noexcept = default;

} // namespace std
