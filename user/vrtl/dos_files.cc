// vrtl: DOS: files. Drive C is the current directory of the host.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "dos.h"

#include "libc/dirent.h"
#include "libc/errno.h"
#include "libc/fcntl.h"
#include "libc/string.h"
#include "libc/strings.h"
#include "libc/sys/stat.h"
#include "libc/sys/time.h"
#include "libc/time.h"
#include "libc/unistd.h"

namespace vrtl {

using namespace hw;

namespace {

constexpr uint8_t kReadOnly = 1, kHidden = 2, kSystemFile = 4, kLabel = 8, kDirectory = 0x10, kArchive = 0x20;
constexpr size_t kName = 8, kExtension = 3;

char upper(char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 32) : c; }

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

void dos_time(time_t when, uint16_t& time, uint16_t& date) {
    tm t{};
    localtime_r(&when, &t);
    if (t.tm_year < 80) t = tm{}, t.tm_year = 80, t.tm_mday = 1;
    time = static_cast<uint16_t>(t.tm_hour << 11 | t.tm_min << 5 | t.tm_sec / 2);
    date = static_cast<uint16_t>((t.tm_year - 80) << 9 | (t.tm_mon + 1) << 5 | t.tm_mday);
}

enum Device { kNoDevice, kCon, kNul };
Device device(const std::string& name) {
    size_t at = name.find_last_of("\\/:");
    std::string s = at == std::string::npos ? name : name.substr(at + 1);
    s = s.substr(0, s.find('.'));
    if (!strcasecmp(s.c_str(), "CON")) return kCon;
    for (const char* n : {"NUL", "AUX", "PRN", "COM1", "COM2", "LPT1", "LPT2", "LPT3"})
        if (!strcasecmp(s.c_str(), n)) return kNul;
    return kNoDevice;
}

} // namespace

Dos::~Dos() {
    for (File& f : files_)
        if (f.kind == File::kHost) close(f.fd);
}

uint16_t Dos::dos_error() {
    switch (errno) {
    case ENOENT: return kNoFile;
    case ENOTDIR: return kNoPath;
    case EMFILE: return kNoHandles;
    case EEXIST: return kExists;
    default: return kDenied;
    }
}

bool Dos::canonical(const std::string& name, std::string& out) const {
    size_t at = 0;
    if (name.size() > 1 && name[1] == ':') {
        if (upper(name[0]) != 'C') return false;
        at = 2;
    }
    const bool absolute = at < name.size() && (name[at] == '\\' || name[at] == '/');
    std::string path = absolute || directory_ == "\\" ? std::string() : directory_;
    while (at < name.size()) {
        size_t end = name.find_first_of("\\/", at);
        if (end == std::string::npos) end = name.size();
        const std::string part = name.substr(at, end - at);
        at = end + 1;
        if (part.empty() || part == ".") continue;
        if (part == "..") {
            if (path.empty()) return false;
            path.resize(path.rfind('\\'));
            continue;
        }
        // DOS cuts what is too long.
        const size_t dot = part.find('.');
        std::string cut = part.substr(0, dot).substr(0, kName);
        if (dot != std::string::npos && dot + 1 < part.size()) cut += '.' + part.substr(dot + 1, kExtension);
        path += '\\';
        for (const char c : cut) path += upper(c);
    }
    out = path.empty() ? "\\" : path;
    return true;
}

// The file whatever the case of its name; a new one gets small letters.
uint16_t Dos::host_path(const std::string& name, std::string& out, bool create) const {
    std::string path;
    if (!canonical(name, path)) return kNoPath;
    out = ".";
    for (size_t at = 1; at < path.size();) {
        size_t end = path.find('\\', at);
        if (end == std::string::npos) end = path.size();
        const std::string part = path.substr(at, end - at);
        at = end + 1;
        const bool last = at > path.size();
        DIR* d = opendir(out.c_str());
        if (!d) return kNoPath;
        std::string found;
        while (const dirent* e = readdir(d))
            if (!strcasecmp(e->d_name, part.c_str())) found = e->d_name;
        closedir(d);
        if (found.empty() && (!last || !create)) return last ? kNoFile : kNoPath;
        out += '/';
        if (!found.empty()) out += found;
        else for (const char c : part) out += c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c;
    }
    return kOk;
}

// --- Handles: a byte of the program's table is an index into files_. ---

uint16_t Dos::jft(uint16_t psp, uint32_t& at) const {
    const uint32_t table = vm_.get<uint32_t>(linear(psp, 0x34));
    at = linear(static_cast<uint16_t>(table >> 16), table);
    return vm_.get<uint16_t>(linear(psp, 0x32));
}

Dos::File* Dos::file(uint16_t handle) {
    uint32_t at = 0;
    if (handle >= jft(psp_, at)) return nullptr;
    const uint8_t index = vm_.get<uint8_t>(at + handle);
    return index < files_.size() && files_[index].kind != File::kFree ? &files_[index] : nullptr;
}

uint16_t Dos::new_handle(uint8_t index, uint16_t& handle) {
    uint32_t at = 0;
    const uint16_t n = jft(psp_, at);
    for (handle = 0; handle < n; ++handle) {
        if (vm_.get<uint8_t>(at + handle) != 0xFF) continue;
        vm_.put(at + handle, index);
        return kOk;
    }
    return kNoHandles;
}

void Dos::close_index(uint8_t index) {
    if (index >= files_.size() || files_[index].kind == File::kFree || --files_[index].refs) return;
    if (files_[index].kind == File::kHost) close(files_[index].fd);
    files_[index] = File{};
}

uint16_t Dos::close_handle(uint16_t handle) {
    uint32_t at = 0;
    if (!file(handle)) return kBadHandle;
    jft(psp_, at);
    close_index(vm_.get<uint8_t>(at + handle));
    vm_.put(at + handle, static_cast<uint8_t>(0xFF));
    return kOk;
}

uint16_t Dos::open_file(const std::string& name, uint8_t mode, int flags, uint16_t& handle) {
    File f{File::kHost, -1, 1, {}};
    if (const Device d = device(name)) {
        f.kind = d == kCon ? File::kConsole : File::kNull;
    } else {
        if (const uint16_t error = host_path(name, f.path, flags & O_CREAT)) return error;
        struct stat st{};
        if (stat(f.path.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) return kDenied;
        f.fd = open(f.path.c_str(), flags | (mode == 0 ? O_RDONLY : mode == 1 ? O_WRONLY : O_RDWR), 0666);
        if (f.fd < 0) return dos_error();
    }
    size_t index = 0;
    while (index < files_.size() && files_[index].kind != File::kFree) ++index;
    const uint16_t error = index < 0xFF ? new_handle(static_cast<uint8_t>(index), handle) : kNoHandles;
    if (error) {
        if (f.fd >= 0) close(f.fd);
        return error;
    }
    if (index == files_.size()) files_.push_back(f);
    else files_[index] = f;
    return kOk;
}

void Dos::extended_open() {
    const uint16_t action = static_cast<uint16_t>(g_->rdx);
    const std::string name = text(linear(g_->ds.selector, g_->rsi));
    std::string path;
    const bool exists = host_path(name, path) == kOk;
    if (exists ? !(action & 3u) : !(action & 0x10u)) return fail(exists ? kExists : kNoFile);
    uint16_t handle = 0;
    if (const uint16_t error = open_file(name, static_cast<uint8_t>(g_->rbx & 7u), !exists ? O_CREAT : action & 2u ? O_TRUNC : 0, handle)) return fail(error);
    set16(g_->rcx, !exists ? 2 : action & 2u ? 3 : 1);
    result(handle);
}

void Dos::read_file() {
    const File* f = file(static_cast<uint16_t>(g_->rbx));
    const uint32_t at = linear(g_->ds.selector, g_->rdx), want = static_cast<uint16_t>(g_->rcx);
    uint8_t* to = vm_.at(at, want);
    if (!f) return fail(kBadHandle);
    if (!to) return fail(kDenied);
    if (f->kind == File::kNull || !want) return result(0);
    if (f->kind == File::kHost) {
        uint32_t n = 0;
        for (ssize_t r = 0; n < want && (r = read(f->fd, to + n, want - n)) != 0; n += static_cast<uint32_t>(r))
            if (r < 0) return fail(kDenied);
        return result(static_cast<uint16_t>(n));
    }
    if (!console_.is_terminal()) {
        uint32_t n = 0;
        for (int c = 0; n < want && (c = console_.read(-1)) >= 0;) {
            to[n++] = static_cast<uint8_t>(c);
            if (c == '\n') break;
        }
        return result(static_cast<uint16_t>(n));
    }
    // A line of the keyboard; what does not fit is for the next call.
    while (input_.empty()) {
        uint16_t code = 0;
        if (!key(true, code)) return again();
        const uint8_t c = static_cast<uint8_t>(code);
        if (c == 3) return echo(c), put_char('\r'), put_char('\n'), end(0, 1);
        if (c == '\b') {
            if (!line_.empty()) line_.pop_back(), put_char('\b'), put_char(' '), put_char('\b');
        } else if (c == '\r') {
            put_char('\r'), put_char('\n');
            input_ = line_[0] == 0x1A && !line_.empty() ? std::string() : line_ + "\r\n";
            input_at_ = 0;
            line_.clear();
            if (input_.empty()) return result(0); // Ctrl-Z ends the input
        } else if (c) {
            line_ += static_cast<char>(c);
            echo(c);
        }
    }
    const size_t left = input_.size() - input_at_, n = left < want ? left : want;
    memcpy(to, input_.data() + input_at_, n);
    input_at_ += n;
    if (input_at_ == input_.size()) input_.clear(), input_at_ = 0;
    result(static_cast<uint16_t>(n));
}

void Dos::write_file() {
    const File* f = file(static_cast<uint16_t>(g_->rbx));
    const uint32_t n = static_cast<uint16_t>(g_->rcx);
    const uint8_t* from = vm_.at(linear(g_->ds.selector, g_->rdx), n);
    if (!f) return fail(kBadHandle);
    if (!from) return fail(kDenied);
    if (f->kind == File::kHost) {
        if (!n) return answer(ftruncate(f->fd, lseek(f->fd, 0, SEEK_CUR)) == 0 ? kOk : kDenied), set16(g_->rax, 0);
        uint32_t done = 0;
        for (ssize_t w = 0; done < n; done += static_cast<uint32_t>(w))
            if ((w = write(f->fd, from + done, n - done)) <= 0) {
                if (done || errno == ENOSPC) break; // DOS tells of a full disk by the count
                return fail(kDenied);
            }
        return result(static_cast<uint16_t>(done));
    }
    if (f->kind == File::kConsole && f->fd == 2 && !console_.shares_errors()) {
        console_.flush();
        if (write(2, from, n) < 0) return fail(kDenied);
    } else if (f->kind == File::kConsole) {
        for (uint32_t i = 0; i < n; ++i) put_char(from[i]);
    }
    result(static_cast<uint16_t>(n));
}

// --- Directories ---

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

// --- INT 21h, AH=44h and 57h ---

void Dos::device_control() {
    const uint8_t function = al();
    if (function == 0x08) return result(1); // a fixed disk
    if (function == 0x09 || function == 0x0E) return set16(g_->rdx, 0), result(0);
    const File* f = file(static_cast<uint16_t>(g_->rbx));
    if (!f) return fail(kBadHandle);
    switch (function) {
    case 0x00: {
        const bool terminal = f->fd == 2 ? isatty(2) : console_.is_terminal();
        const uint16_t info = f->kind == File::kHost || (f->kind == File::kConsole && !terminal) ? 0x0002 : f->kind == File::kNull ? 0x8084 : 0x80D3;
        return set16(g_->rdx, info), result(info);
    }
    case 0x01: return set_flag(kEflagsCf, false);
    case 0x06: {
        uint16_t code = 0;
        bool ready = f->kind != File::kConsole || !console_.is_terminal() || !input_.empty() || key(false, code);
        if (f->kind == File::kHost) {
            const off_t now = lseek(f->fd, 0, SEEK_CUR);
            struct stat st{};
            ready = fstat(f->fd, &st) == 0 && now < st.st_size;
        }
        return result(ready ? 0xFF : 0);
    }
    case 0x07: return result(0xFF);
    case 0x0A: return set16(g_->rdx, 0), result(0);
    default: return fail(kBadFunction);
    }
}

void Dos::file_time() {
    const File* f = file(static_cast<uint16_t>(g_->rbx));
    if (!f) return fail(kBadHandle);
    uint16_t time = 0, date = 0;
    if (al() == 0) {
        struct stat st{};
        if (f->kind == File::kHost && fstat(f->fd, &st) == 0) dos_time(st.st_mtime, time, date);
        return set16(g_->rcx, time), set16(g_->rdx, date), set_flag(kEflagsCf, false);
    }
    if (al() != 1) return fail(kBadFunction);
    time = static_cast<uint16_t>(g_->rcx), date = static_cast<uint16_t>(g_->rdx);
    tm t{};
    t.tm_year = 80 + (date >> 9), t.tm_mon = (date >> 5 & 15) - 1, t.tm_mday = date & 31;
    t.tm_hour = time >> 11, t.tm_min = time >> 5 & 63, t.tm_sec = (time & 31) * 2, t.tm_isdst = -1;
    const timeval when{mktime(&t), 0}, times[2] = {when, when};
    if (f->kind == File::kHost) utimes(f->path.c_str(), times);
    set_flag(kEflagsCf, false);
}

} // namespace vrtl
