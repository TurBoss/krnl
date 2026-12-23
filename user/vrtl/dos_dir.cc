// vrtl: DOS: file names and searches
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "dos.h"
#include "dos_data.h"

#include "libc/dirent.h"
#include "libc/string.h"
#include "libc/strings.h"
#include "libc/sys/stat.h"

namespace vrtl {

using namespace hw;

namespace {

constexpr uint8_t kReadOnly = 1, kHidden = 2, kSystemFile = 4, kLabel = 8, kDirectory = 0x10, kArchive = 0x20;

// Whether a host's name is one DOS can have
bool is_dos_name(const char* s) {
    const char* dot = strchr(s, '.');
    const size_t base = dot ? static_cast<size_t>(dot - s) : strlen(s), extension = dot ? strlen(dot + 1) : 0;
    if (base == 0 || base > kName || extension > kExtension || (dot && (extension == 0 || strchr(dot + 1, '.')))) return false;
    for (; *s; ++s)
        if (static_cast<uint8_t>(*s) <= ' ' || strchr("\"*+,/:;<=>?[\\]|", *s)) return false;
    return true;
}

// To the 11 characters of a directory entry; '*' becomes '?' up to the end of its part.
void pad(const std::string& s, char (&out)[kName + kExtension]) {
    memset(out, ' ', sizeof(out));
    size_t at = 0, end = kName;
    for (const char c : s) {
        if (c == '.' && end == kName) at = kName, end = sizeof(out);
        else if (c == '*') while (at < end) out[at++] = '?';
        else if (at < end) out[at++] = upper(c);
    }
}

} // namespace

// INT 21h, AH=29h: a file name at DS:SI into the control block at ES:DI
void Dos::parse_name() {
    const uint8_t how = al();
    const uint32_t from = linear(g_->ds.selector, g_->rsi), to = linear(g_->es.selector, g_->rdi);
    uint32_t at = 0;
    auto c = [&] { return vm_.get<char>(from + at); };
    auto is = [](char x, const char* set) { return x && strchr(set, x); };
    if (how & 1u) while (is(c(), ":;,=+ \t")) ++at;
    else while (is(c(), " \t")) ++at;
    uint8_t drive = 0, answer_ = 0;
    if (c() && vm_.get<char>(from + at + 1u) == ':') {
        drive = static_cast<uint8_t>(capital(static_cast<uint8_t>(c())) - '@');
        if (drive != 3) answer_ = 0xFF;
        at += 2;
    }
    if (drive || !(how & 2u)) vm_.put(to, drive);
    auto part = [&](uint32_t where, uint32_t size, bool keep) {
        uint32_t n = 0;
        for (; static_cast<uint8_t>(c()) > ' ' && !is(c(), ".\"/\\[]:|<>+=;,"); ++at) {
            const bool star = c() == '*';
            if ((star || c() == '?') && !answer_) answer_ = 1;
            for (bool more = true; more && n < size; more = star) vm_.put(to + where + n++, star ? '?' : static_cast<char>(capital(static_cast<uint8_t>(c()))));
        }
        for (const bool any = n; n < size && (any || !keep); ++n) vm_.put(to + where + n, ' ');
    };
    part(1, 8, how & 4u);
    const bool dot = c() == '.';
    at += dot;
    if (dot) part(9, 3, false);
    else if (!(how & 8u)) memset(vm_.at(to + 9u, 3), ' ', 3);
    set16(g_->rsi, static_cast<uint32_t>(g_->rsi) + at);
    set_low(g_->rax, answer_);
}

bool Dos::list(const std::string& directory) {
    std::string path;
    listing_.clear();
    if (host_path(directory, path) != kOk) return false;
    DIR* d = opendir(path.c_str());
    if (!d) return false;
    while (const dirent* e = readdir(d)) {
        const bool dots = !strcmp(e->d_name, ".") || !strcmp(e->d_name, "..");
        if (dots ? directory == "\\" : !is_dos_name(e->d_name)) continue;
        struct stat st{};
        if (stat((path + '/' + e->d_name).c_str(), &st) != 0) continue;
        Entry x{};
        for (size_t i = 0; e->d_name[i]; ++i) x.name[i] = upper(e->d_name[i]);
        x.attribute = static_cast<uint8_t>((S_ISDIR(st.st_mode) ? kDirectory : kArchive) | (st.st_mode & 0200u ? 0 : kReadOnly));
        dos_time(st.st_mtime, x.time, x.date);
        x.size = S_ISDIR(st.st_mode) ? 0 : st.st_size > 0xFFFFFFFFll ? 0xFFFFFFFFu : static_cast<uint32_t>(st.st_size);
        listing_.push_back(x);
    }
    closedir(d);
    return true;
}

// The state of a search is in the first 21 bytes of the program's transfer area.
uint16_t Dos::find(bool first) {
    struct [[gnu::packed]] Search {
        uint8_t drive;
        char pattern[kName + kExtension];
        uint8_t attribute;
        uint16_t next, directory;
        uint32_t unused;
        uint8_t found;
        uint16_t time, date;
        uint32_t size;
        char name[13];
    };
    static_assert(sizeof(Search) == 43);
    const uint32_t at = linear(dta_[0], dta_[1]);
    Search s = vm_.get<Search>(at);
    if (first) {
        const std::string name = text(linear(g_->ds.selector, g_->rdx));
        const size_t cut = name.find_last_of("\\/:");
        std::string directory;
        if (!canonical(cut == std::string::npos ? "" : name.substr(0, cut + 1), directory)) return kNoPath;
        const std::string pattern = cut == std::string::npos ? name : name.substr(cut + 1);
        s = Search{};
        s.drive = 3;
        s.attribute = static_cast<uint8_t>(g_->rcx);
        pad(pattern, s.pattern);
        size_t i = 0;
        while (i < searched_.size() && searched_[i] != directory) ++i;
        if (i > 0xFFFF) return kNoHandles;
        if (i == searched_.size()) searched_.push_back(directory);
        s.directory = static_cast<uint16_t>(i);
        listed_ = i;
        if (!list(directory)) return kNoPath;
        if (s.attribute == kLabel) return kNoMoreFiles; // the drive has none
    } else if (s.directory >= searched_.size()) {
        return kNoMoreFiles;
    } else if (listed_ != s.directory) {
        listed_ = s.directory;
        if (!list(searched_[listed_])) return kNoMoreFiles;
    }
    for (; s.next < listing_.size(); ++s.next) {
        const Entry& e = listing_[s.next];
        if (e.attribute & (kHidden | kSystemFile | kDirectory) & ~s.attribute) continue;
        char name[kName + kExtension];
        if (e.name[0] == '.') memset(name, ' ', sizeof(name)), memcpy(name, e.name, strlen(e.name));
        else pad(e.name, name);
        bool same = true;
        for (size_t i = 0; i < sizeof(name); ++i) same = same && (s.pattern[i] == '?' || s.pattern[i] == name[i]);
        if (!same) continue;
        ++s.next;
        s.found = e.attribute, s.time = e.time, s.date = e.date, s.size = e.size;
        memcpy(s.name, e.name, sizeof(s.name));
        vm_.put(at, s);
        set16(g_->rax, 0);
        return kOk;
    }
    vm_.put(at, s);
    return first ? kNoFile : kNoMoreFiles;
}

} // namespace vrtl
