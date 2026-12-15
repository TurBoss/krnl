// Standard stream objects std::cin, std::cout, std::cerr, std::clog
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <cstdio>
#include <iostream>

namespace std {

namespace {

class stdio_streambuf final : public streambuf {
    FILE** __fp_ptr_;
    int __peek_;
    bool __has_peek_;

    FILE* fp() const noexcept { return __fp_ptr_ ? *__fp_ptr_ : nullptr; }

  protected:
    int sync() override {
        FILE* f = fp();
        return f ? (::fflush(f) == 0 ? 0 : -1) : -1;
    }

    int_type underflow() override {
        FILE* f = fp();
        if (!f) return traits_type::eof();
        if (__has_peek_) return __peek_;
        int c = ::fgetc(f);
        if (c == EOF) return traits_type::eof();
        __peek_ = c;
        __has_peek_ = true;
        return __peek_;
    }

    int_type uflow() override {
        FILE* f = fp();
        if (!f) return traits_type::eof();
        if (__has_peek_) {
            __has_peek_ = false;
            return __peek_;
        }
        int c = ::fgetc(f);
        return (c == EOF) ? traits_type::eof() : c;
    }

    int_type pbackfail(int_type c = traits_type::eof()) override {
        if (traits_type::eq_int_type(c, traits_type::eof())) return traits_type::eof();
        __peek_ = c;
        __has_peek_ = true;
        return c;
    }

    int_type overflow(int_type c = traits_type::eof()) override {
        FILE* f = fp();
        if (!f) return traits_type::eof();
        if (traits_type::eq_int_type(c, traits_type::eof())) {
            return sync() == 0 ? traits_type::not_eof(c) : traits_type::eof();
        }
        int r = ::fputc(static_cast<unsigned char>(traits_type::to_char_type(c)), f);
        return (r == EOF) ? traits_type::eof() : c;
    }

    streamsize xsputn(const char* s, streamsize n) override {
        FILE* f = fp();
        if (!f || n <= 0) return 0;
        return static_cast<streamsize>(::fwrite(s, 1, static_cast<size_t>(n), f));
    }

    streamsize xsgetn(char* s, streamsize n) override {
        FILE* f = fp();
        if (!f || n <= 0) return 0;
        streamsize got = 0;
        if (__has_peek_ && n > 0) {
            s[0] = traits_type::to_char_type(__peek_);
            __has_peek_ = false;
            got = 1;
        }
        if (got < n) {
            got += static_cast<streamsize>(::fread(s + got, 1, static_cast<size_t>(n - got), f));
        }
        return got;
    }

  public:
    explicit stdio_streambuf(FILE** fp_ptr) noexcept : __fp_ptr_(fp_ptr), __peek_(0), __has_peek_(false) {}
};

static stdio_streambuf g_stdin_buf(&stdin);
static stdio_streambuf g_stdout_buf(&stdout);
static stdio_streambuf g_stderr_buf(&stderr);

} // namespace

istream cin(&g_stdin_buf);
ostream cout(&g_stdout_buf);
ostream cerr(&g_stderr_buf);
ostream clog(&g_stderr_buf);

namespace {

struct iostream_init {
    iostream_init() noexcept {
        cin.tie(&cout);
        cerr.setf(ios_base::unitbuf);
        cerr.tie(&cout);
    }
};

static iostream_init g_iostream_init;

} // namespace

} // namespace std
