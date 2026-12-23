// vrtl: DOS: programs, memory and characters
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "dos.h"

#include "libc/errno.h"
#include "libc/fcntl.h"
#include "libc/stdio.h"
#include "libc/string.h"
#include "libc/sys/stat.h"
#include "libc/time.h"
#include "libc/unistd.h"

namespace vrtl {

using namespace hw;

namespace {

// Segments. Programs begin at 64 KiB, as those packed by EXEPACK do not run below.
constexpr uint16_t kDosData = 0x0060, kFirstBlock = 0x0100, kProgramArea = 0x0FFF, kMemoryTop = 0xA000;
constexpr uint32_t kInDos = 0, kCountry = 0x10, kLists = 0x42, kUpper = 0x80, kCollate = 0x110, kNameChars = 0x220, kNoLeadBytes = 0x240; // in kDosData
constexpr uint32_t kCountryBytes = 34;
constexpr uint16_t kSystem = 8;                                // the owner of blocks of DOS itself

struct [[gnu::packed]] Mcb { // the header of a memory block, one paragraph
    uint8_t type;            // 'M', or 'Z' for the last one
    uint16_t owner;          // 0: free
    uint16_t size;           // paragraphs behind it
    uint8_t reserved[3];
    char name[8];
};
static_assert(sizeof(Mcb) == 16);

struct [[gnu::packed]] ExeHeader {
    uint16_t magic, last_page, pages, relocations, header, min_extra, max_extra, ss, sp, checksum, ip, cs, table, overlay;
};
constexpr uint16_t kExeMagic = 0x5A4D, kExeMagic2 = 0x4D5A;

constexpr uint32_t kPspBytes = 0x100, kPspTop = 2, kPspVectors = 0x0A, kPspParent = 0x16, kPspHandles = 0x18, kPspEnv = 0x2C, kPspCount = 0x32, kPspTable = 0x34, kPspTail = 0x80;
constexpr uint32_t kHandles = 20, kTailMax = 126;

// Capital letters of code page 437 from 80h; the others have none
constexpr uint8_t kCapitals[] = {0x80, 0x9A, 'E', 'A', 0x8E, 'A', 0x8F, 0x80, 'E', 'E', 'E', 'I', 'I', 'I', 0x8E, 0x8F, 0x90, 0x92, 0x92, 'O', 0x99, 'O', 'U', 'U', 'Y', 0x99, 0x9A,
                                 0x9B, 0x9C, 0x9D, 0x9E, 0x9F, 'A', 'I', 'O', 'U', 0xA5};
uint8_t capital(uint8_t c) { return c >= 'a' && c <= 'z' ? static_cast<uint8_t>(c - 32) : c >= 0x80 && c < 0x80 + sizeof(kCapitals) ? kCapitals[c - 0x80] : c; }

} // namespace

// Registers for the entry of a program
static void enter(abi::VmRegs& g, uint16_t psp, uint16_t cs, uint16_t ip, uint16_t ss, uint16_t sp) {
    auto seg = [](uint16_t s, uint16_t attributes) { return abi::VmSeg{s, attributes, 0xFFFF, static_cast<uint64_t>(s) << 4}; };
    g.rax = g.rbx = g.rcx = g.rdx = g.rsi = g.rdi = g.rbp = 0;
    g.cs = seg(cs, kSegCode16), g.ss = seg(ss, kSegData16);
    g.ds = g.es = seg(psp, kSegData16);
    g.rip = ip, g.rsp = sp;
    g.rflags = kEflagsFixed | kEflagsIf;
}

bool Dos::start(Machine& machine, const char* path, int argc, char** argv) {
    install(machine);
    vm_.put(linear(kFirstBlock, 0), Mcb{'M', kSystem, static_cast<uint16_t>(kProgramArea - kFirstBlock - 1u), {}, {}});
    vm_.put(linear(kProgramArea, 0), Mcb{'Z', 0, static_cast<uint16_t>(kMemoryTop - kProgramArea - 1u), {}, {}});
    vm_.put(linear(kDosData, kLists - 2u), kFirstBlock);
    // United States: date order, currency, separators of thousands, decimals, date and time
    const uint8_t country[kCountryBytes] = {0, 0, '$', 0, 0, 0, 0, ',', 0, '.', 0, '-', 0, ':', 0, 0, 2, 0, 0, 0, 0, 0, ',', 0};
    vm_.put(linear(kDosData, kCountry), country);
    // The tables of INT 21h, AX=65xxh, each behind its length
    vm_.put(linear(kDosData, kUpper), static_cast<uint16_t>(128));
    vm_.put(linear(kDosData, kCollate), static_cast<uint16_t>(256));
    for (uint32_t c = 0; c < 256; ++c) {
        if (c >= 128) vm_.put(linear(kDosData, kUpper + 2u + c - 128u), capital(static_cast<uint8_t>(c)));
        vm_.put(linear(kDosData, kCollate + 2u + c), capital(static_cast<uint8_t>(c)));
    }
    const uint8_t name_chars[] = {22, 0, 1, 0, 0xFF, 0, 0, ' ', 2, 14, '.', '"', '/', '\\', '[', ']', ':', '|', '<', '>', '+', '=', ';', ','};
    vm_.put(linear(kDosData, kNameChars), name_chars);
    vm_.put(linear(kDosData, kNoLeadBytes), static_cast<uint32_t>(0));

    files_.resize(3);
    files_[0] = {File::kConsole, -1, 2, {}};
    files_[1] = {File::kNull, -1, 2, {}};
    files_[2] = {File::kConsole, 2, 1, {}};
    std::string tail;
    for (int i = 0; i < argc; ++i) tail += ' ', tail += argv[i];
    abi::VmRegs regs{};
    if (!vm_.get_regs(regs)) return false;
    machine_ = &machine, g_ = &regs;
    const uint16_t error = execute(path, 0, tail, true, 0);
    if (error) {
        fprintf(stderr, "vrtl: cannot start %s: %s\n", path, error == kNoMemory ? "it needs more memory" : error == kBadFormat ? "it is no DOS program" : "no such file");
        return false;
    }
    return vm_.set_regs(regs);
}

std::string Dos::text(uint32_t at, char end) const {
    std::string s;
    for (char c; vm_.at(at, 1) && (c = vm_.get<char>(at)) != end && s.size() < 0x10000u; ++at) s += c;
    return s;
}

void Dos::fail(uint16_t error) {
    last_error_ = error;
    set16(g_->rax, error);
    set_flag(kEflagsCf, true);
}

// --- Memory ---

void Dos::merge_free() {
    for (uint16_t at = kFirstBlock;;) {
        Mcb m = vm_.get<Mcb>(linear(at, 0));
        if (m.type == 'Z') return;
        const uint16_t next = static_cast<uint16_t>(at + m.size + 1u);
        const Mcb n = vm_.get<Mcb>(linear(next, 0));
        if (m.type != 'M' || (n.type != 'M' && n.type != 'Z')) return; // a program wrote over them
        if (m.owner || n.owner) {
            at = next;
            continue;
        }
        m.type = n.type, m.size = static_cast<uint16_t>(m.size + n.size + 1u);
        vm_.put(linear(at, 0), m);
    }
}

// Returns the segment, or 0 and the size of the largest free block.
uint16_t Dos::allocate(uint32_t paragraphs, uint16_t owner, uint16_t& largest) {
    merge_free();
    uint16_t best = 0;
    largest = 0;
    for (uint16_t at = kFirstBlock;;) {
        const Mcb m = vm_.get<Mcb>(linear(at, 0));
        if (m.type != 'M' && m.type != 'Z') return 0;
        if (!m.owner) {
            if (m.size > largest) largest = m.size;
            const uint16_t kept = best ? vm_.get<Mcb>(linear(best, 0)).size : 0;
            const uint8_t fit = strategy_ & 3u; // first, best, last
            if (m.size >= paragraphs && (!best || (fit == 1 && m.size < kept) || fit == 2)) best = at;
        }
        if (m.type == 'Z') break;
        at = static_cast<uint16_t>(at + m.size + 1u);
    }
    if (!best) return 0;
    Mcb m = vm_.get<Mcb>(linear(best, 0));
    if (m.size > paragraphs) {
        const uint16_t rest = static_cast<uint16_t>(m.size - paragraphs - 1u);
        if ((strategy_ & 3u) == 2) { // from the end
            vm_.put(linear(best, 0), Mcb{'M', 0, rest, {}, {}});
            best = static_cast<uint16_t>(best + rest + 1u);
        } else {
            vm_.put(linear(static_cast<uint16_t>(best + paragraphs + 1u), 0), Mcb{m.type, 0, rest, {}, {}});
            m.type = 'M';
        }
        m.size = static_cast<uint16_t>(paragraphs);
    }
    const uint16_t segment = static_cast<uint16_t>(best + 1u);
    m.owner = owner ? owner : segment;
    vm_.put(linear(best, 0), m);
    return segment;
}

uint16_t Dos::release(uint16_t segment) {
    Mcb m = vm_.get<Mcb>(linear(static_cast<uint16_t>(segment - 1u), 0));
    if (segment <= kFirstBlock || (m.type != 'M' && m.type != 'Z')) return kBadBlock;
    m.owner = 0;
    vm_.put(linear(static_cast<uint16_t>(segment - 1u), 0), m);
    return kOk;
}

uint16_t Dos::resize(uint16_t segment, uint32_t paragraphs, uint16_t& largest) {
    const uint16_t at = static_cast<uint16_t>(segment - 1u);
    Mcb m = vm_.get<Mcb>(linear(at, 0));
    if (segment <= kFirstBlock || (m.type != 'M' && m.type != 'Z')) return kBadBlock;
    merge_free();
    if (m.type == 'M') {
        const Mcb n = vm_.get<Mcb>(linear(static_cast<uint16_t>(segment + m.size), 0));
        if (!n.owner && paragraphs > m.size) m.type = n.type, m.size = static_cast<uint16_t>(m.size + n.size + 1u);
    }
    largest = m.size;
    const bool fits = paragraphs <= m.size;
    if (paragraphs < m.size && fits) {
        vm_.put(linear(static_cast<uint16_t>(segment + paragraphs), 0), Mcb{m.type, 0, static_cast<uint16_t>(m.size - paragraphs - 1u), {}, {}});
        m.type = 'M', m.size = static_cast<uint16_t>(paragraphs);
    }
    vm_.put(linear(at, 0), m); // DOS keeps all it found, also if that is too little
    return fits ? kOk : kNoMemory;
}

// --- Programs ---

void Dos::make_psp(uint16_t segment, uint16_t parent, uint16_t top) {
    const uint32_t psp = linear(segment, 0);
    memset(vm_.at(psp, kPspBytes), 0, kPspBytes);
    vm_.put(psp, static_cast<uint16_t>(0x20CD)); // INT 20h, where a RET of the program leads
    vm_.put(psp + kPspTop, top);
    for (uint32_t i = 0; i < 3; ++i) vm_.put(psp + kPspVectors + i * 4u, vm_.get<uint32_t>((0x22u + i) * 4u));
    vm_.put(psp + kPspParent, parent);
    for (uint32_t i = 0; i < kHandles; ++i) {
        uint8_t index = i < 3 ? 0 : i < 5 ? 1 : 0xFF; // input, output, errors; serial port and printer
        if (i == 2) index = 2;
        uint32_t at = 0;
        if (parent) index = i < jft(parent, at) ? vm_.get<uint8_t>(at + i) : 0xFF;
        if (parent && index < files_.size()) ++files_[index].refs;
        vm_.put(psp + kPspHandles + i, index);
    }
    vm_.put(psp + kPspCount, static_cast<uint16_t>(kHandles));
    const uint16_t table[2] = {static_cast<uint16_t>(kPspHandles), segment};
    vm_.put(psp + kPspTable, table);
    const uint8_t call_dos[3] = {0xCD, 0x21, 0xCB};
    vm_.put(psp + 0x50u, call_dos);
    memset(vm_.at(psp + 0x5Du, 11), ' ', 11), memset(vm_.at(psp + 0x6Du, 11), ' ', 11); // file names of no arguments
}

// Runs a program, or only loads it (AL=1) and tells its entry in the caller's block.
uint16_t Dos::execute(const std::string& path, uint16_t environment, const std::string& tail, bool run, uint32_t block) {
    Image image;
    std::string host = path, name;
    if (psp_) {
        if (const uint16_t error = host_path(path, host)) return error;
        canonical(path, name);
    } else {
        const size_t slash = path.rfind('/');
        canonical(slash == std::string::npos ? path : path.substr(slash + 1), name);
    }
    if (access(host.c_str(), R_OK) != 0 || !image.read(host.c_str())) return kNoFile;

    ExeHeader exe{};
    if (image.size >= sizeof(exe)) memcpy(&exe, image.data, sizeof(exe));
    const bool is_exe = exe.magic == kExeMagic || exe.magic == kExeMagic2;
    const size_t skip = is_exe ? exe.header * 16u : 0;
    size_t bytes = image.size;
    if (is_exe) {
        const size_t told = exe.pages * 512u - (exe.last_page ? 512u - exe.last_page : 0u);
        if (told < bytes) bytes = told;
        if (skip > bytes || exe.table + exe.relocations * 4u > image.size) return kBadFormat;
        bytes -= skip;
    } else if (bytes > 0xFF00u - kPspBytes) {
        return kBadFormat;
    }

    // Its environment: the strings, then its own path
    static constexpr char kFirst[] = "PATH=C:\\\0COMSPEC=C:\\COMMAND.COM\0PROMPT=$P$G\0";
    std::string strings(kFirst, psp_ ? 0 : sizeof(kFirst) - 1u);
    if (psp_)
        for (uint32_t at = linear(environment ? environment : vm_.get<uint16_t>(linear(psp_, kPspEnv)), 0); vm_.get<char>(at);) {
            const std::string s = text(at);
            strings += s, strings += '\0';
            at += static_cast<uint32_t>(s.size()) + 1u;
        }
    strings += '\0', strings += '\1', strings += '\0';
    strings += "C:" + name, strings += '\0';
    uint16_t largest = 0;
    const uint16_t saved = strategy_;
    strategy_ = 0;
    const uint16_t env = allocate(static_cast<uint32_t>((strings.size() + 15u) / 16u), kSystem, largest);
    const uint32_t body = static_cast<uint32_t>((bytes + 15u) / 16u) + kPspBytes / 16u, need = body + (is_exe ? exe.min_extra : 0x10u);
    uint32_t want = is_exe ? body + exe.max_extra : 0xFFFFu;
    uint16_t psp = env ? allocate(0xFFFF, 0, largest) : 0;
    if (want > largest) want = largest;
    if (env && want >= need) psp = allocate(want, 0, largest);
    strategy_ = saved;
    if (!psp) {
        if (env) release(env);
        return kNoMemory;
    }
    memcpy(vm_.at(linear(env, 0), strings.size()), strings.data(), strings.size());
    vm_.put(linear(static_cast<uint16_t>(env - 1u), 0) + 1u, psp); // its owner
    Mcb m = vm_.get<Mcb>(linear(static_cast<uint16_t>(psp - 1u), 0));
    const size_t file_at = name.rfind('\\') + 1u;
    for (size_t i = 0; i < sizeof(m.name); ++i) m.name[i] = file_at + i < name.size() && name[file_at + i] != '.' ? name[file_at + i] : '\0';
    vm_.put(linear(static_cast<uint16_t>(psp - 1u), 0), m);

    if (psp_) vm_.put(0x22u * 4u, vm_.get<uint32_t>(linear(g_->ss.selector, g_->rsp))); // it ends behind this call
    make_psp(psp, psp_ ? psp_ : psp, static_cast<uint16_t>(psp + m.size));
    if (!psp_)
        for (uint32_t i = 0; i < 5; ++i) vm_.put(linear(psp, kPspHandles + i), static_cast<uint8_t>(i == 2 ? 2 : i < 2 ? 0 : 1));
    vm_.put(linear(psp, kPspEnv), env);
    const size_t n = tail.size() < kTailMax ? tail.size() : kTailMax;
    vm_.put(linear(psp, kPspTail), static_cast<uint8_t>(n));
    memcpy(vm_.at(linear(psp, kPspTail + 1u), n + 1u), tail.data(), n);
    vm_.put(linear(psp, kPspTail + 1u + n), '\r');

    const uint16_t load = static_cast<uint16_t>(psp + kPspBytes / 16u);
    uint8_t* to = vm_.at(linear(load, 0), bytes);
    memcpy(to, image.data + skip, bytes);
    uint16_t cs = psp, ip = kPspBytes, ss = psp, sp = static_cast<uint16_t>(m.size >= 0x1000u ? 0xFFFEu : m.size * 16u - 2u);
    if (is_exe) {
        for (uint32_t i = 0; i < exe.relocations; ++i) {
            uint16_t at[2];
            memcpy(at, image.data + exe.table + i * 4u, sizeof(at));
            const uint32_t fix = linear(static_cast<uint16_t>(load + at[1]), at[0]);
            vm_.put(fix, static_cast<uint16_t>(vm_.get<uint16_t>(fix) + load));
        }
        cs = static_cast<uint16_t>(load + exe.cs), ip = exe.ip, ss = static_cast<uint16_t>(load + exe.ss), sp = exe.sp;
    } else {
        vm_.put(linear(ss, sp), static_cast<uint16_t>(0));
    }

    if (!run) {
        const uint16_t entry[4] = {static_cast<uint16_t>(sp - 2u), ss, ip, cs};
        vm_.put(linear(ss, entry[0]), static_cast<uint16_t>(0)); // the AX it starts with
        vm_.put(block + 0x0Eu, entry);
        psp_ = psp;
        return kOk;
    }
    psp_ = psp;
    dta_[0] = psp, dta_[1] = kPspTail;
    enter(*g_, psp, cs, ip, ss, sp);
    return kOk;
}

uint16_t Dos::overlay(const std::string& path, uint16_t segment, uint16_t factor) {
    std::string host;
    if (const uint16_t error = host_path(path, host)) return error;
    Image image;
    if (access(host.c_str(), R_OK) != 0 || !image.read(host.c_str())) return kNoFile;
    ExeHeader exe{};
    if (image.size >= sizeof(exe)) memcpy(&exe, image.data, sizeof(exe));
    const bool is_exe = exe.magic == kExeMagic;
    const size_t skip = is_exe ? exe.header * 16u : 0;
    if (skip > image.size || (is_exe && exe.table + exe.relocations * 4u > image.size)) return kBadFormat;
    uint8_t* to = vm_.at(linear(segment, 0), image.size - skip);
    if (!to) return kNoMemory;
    memcpy(to, image.data + skip, image.size - skip);
    for (uint32_t i = 0; is_exe && i < exe.relocations; ++i) {
        uint16_t at[2];
        memcpy(at, image.data + exe.table + i * 4u, sizeof(at));
        const uint32_t fix = linear(static_cast<uint16_t>(segment + at[1]), at[0]);
        vm_.put(fix, static_cast<uint16_t>(vm_.get<uint16_t>(fix) + factor));
    }
    return kOk;
}

// Ends the program; with paragraphs to keep it stays in memory.
void Dos::end(uint8_t code, uint8_t how, uint32_t keep) {
    child_code_ = static_cast<uint16_t>(how << 8 | code);
    if (!keep) {
        uint32_t at = 0;
        for (uint16_t i = 0, n = jft(psp_, at); i < n; ++i) close_index(vm_.get<uint8_t>(at + i));
        for (uint16_t block = kFirstBlock;;) {
            Mcb m = vm_.get<Mcb>(linear(block, 0));
            if (m.type != 'M' && m.type != 'Z') break;
            if (m.owner == psp_) m.owner = 0, vm_.put(linear(block, 0), m);
            if (m.type == 'Z') break;
            block = static_cast<uint16_t>(block + m.size + 1u);
        }
    } else {
        uint16_t largest = 0;
        resize(psp_, keep, largest);
    }
    for (uint32_t i = 0; i < 3; ++i) vm_.put((0x22u + i) * 4u, vm_.get<uint32_t>(linear(psp_, kPspVectors + i * 4u)));
    // To the parent's last call of DOS, but to the terminate address (INT 22h) of the child
    const uint16_t child = psp_, parent = vm_.get<uint16_t>(linear(child, kPspParent));
    const uint32_t to = vm_.get<uint32_t>(linear(child, kPspVectors));
    size_t i = 0;
    while (i < frames_.size() && frames_[i].psp != parent) ++i;
    if (parent == child || i == frames_.size()) {
        exit_code_ = code;
        return machine_->stop(Machine::Stop::kPowerOff);
    }
    psp_ = parent;
    *g_ = frames_[i].regs;
    dta_[0] = frames_[i].dta[0], dta_[1] = frames_[i].dta[1];
    for (i = 0; i < frames_.size();)
        if (frames_[i].psp == child) frames_[i] = frames_.back(), frames_.pop_back();
        else ++i;
    const uint32_t sp = linear(g_->ss.selector, g_->rsp);
    vm_.put(sp, to);
    vm_.put(sp + 4u, static_cast<uint16_t>(kEflagsFixed | kEflagsIf));
}

// The registers a process calls DOS with
void Dos::remember() {
    size_t i = 0;
    while (i < frames_.size() && frames_[i].psp != psp_) ++i;
    if (i == frames_.size()) frames_.emplace_back();
    frames_[i] = {*g_, psp_, {dta_[0], dta_[1]}};
}

// --- Characters ---

void Dos::echo(uint8_t c) {
    if (c < ' ' && c != '\r' && c != '\n' && c != '\b' && c != '\t') put_char('^'), c = static_cast<uint8_t>(c + '@');
    put_char(c);
}

bool Dos::read_char(uint8_t& c) {
    if (!console_.is_terminal()) { // a file or pipe instead of the keyboard
        const int typed = console_.read(-1);
        if (typed < 0) return end(0, 0), false;
        c = typed == '\n' ? '\r' : static_cast<uint8_t>(typed);
        return true;
    }
    if (input_at_ < input_.size()) { // the second byte of a key without a character
        c = static_cast<uint8_t>(input_[input_at_++]);
        if (input_at_ == input_.size()) input_.clear(), input_at_ = 0;
        return true;
    }
    uint16_t code = 0;
    if (!key(true, code)) return again(), false;
    c = static_cast<uint8_t>(code);
    if (!c) input_ = static_cast<char>(code >> 8), input_at_ = 0;
    if (c == 3 && ah() != 0x07 && ah() != 0x06) {
        echo(c), put_char('\r'), put_char('\n');
        return end(0, 1), false;
    }
    return true;
}

// INT 21h, AH=0Ah
void Dos::read_line() {
    const uint32_t at = linear(g_->ds.selector, g_->rdx), max = vm_.get<uint8_t>(at);
    for (uint8_t c; read_char(c);) {
        if (c == '\r') {
            vm_.put(at + 1u, static_cast<uint8_t>(line_.size()));
            line_ += '\r';
            for (size_t i = 0; i < line_.size() && i < max; ++i) vm_.put(at + 2u + i, line_[i]);
            line_.clear();
            return put_char('\r');
        }
        if (c == '\b') {
            if (!line_.empty()) line_.pop_back(), put_char('\b'), put_char(' '), put_char('\b');
        } else if (!c) {
            read_char(c); // no editing keys
        } else if (line_.size() + 1u < max) {
            line_ += static_cast<char>(c);
            echo(c);
        } else {
            put_char(7);
        }
    }
}

// INT 21h, AH=65h
void Dos::national() {
    const uint32_t ds_dx = linear(g_->ds.selector, g_->rdx), to = linear(g_->es.selector, g_->rdi), room = static_cast<uint16_t>(g_->rcx);
    const uint8_t what = al();
    if (what == 0x20) return set_low(g_->rdx, capital(static_cast<uint8_t>(g_->rdx))), set_flag(kEflagsCf, false);
    if (what == 0x21 || what == 0x22) {
        const uint32_t n = what == 0x21 ? room : static_cast<uint32_t>(text(ds_dx).size());
        for (uint32_t i = 0; i < n; ++i) vm_.put(ds_dx + i, capital(vm_.get<uint8_t>(ds_dx + i)));
        return set_flag(kEflagsCf, false);
    }
    if (what == 0x23) {
        const uint8_t c = capital(static_cast<uint8_t>(g_->rdx));
        return result(c == 'Y' ? 1 : c == 'N' ? 0 : 2);
    }
    vm_.put(to, what);
    if (what == 1) { // the country with its number and code page
        constexpr uint16_t kHead[] = {kCountryBytes + 4u, 1, 437};
        const uint32_t n = sizeof(kHead) + 1u + kCountryBytes;
        if (room < 5) return fail(kBadFunction);
        uint8_t all[n];
        all[0] = what;
        memcpy(all + 1, kHead, sizeof(kHead));
        memcpy(all + 1 + sizeof(kHead), vm_.at(linear(kDosData, kCountry), kCountryBytes), kCountryBytes);
        memcpy(vm_.at(to, n), all, room < n ? room : n);
        set16(g_->rcx, room < n ? room : n);
        return set_flag(kEflagsCf, false);
    }
    const uint32_t table = what == 2 || what == 4 ? kUpper : what == 5 ? kNameChars : what == 6 ? kCollate : what == 7 ? kNoLeadBytes : 0;
    if (!table || room < 5) return fail(kBadFunction);
    const uint16_t at[2] = {static_cast<uint16_t>(table), kDosData};
    vm_.put(to + 1u, at);
    set16(g_->rcx, 5);
    set_flag(kEflagsCf, false);
}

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

// --- INT 21h ---

void Dos::dos(uint32_t vector) {
    switch (vector) {
    case 0x00:
    case 0x02:
    case 0x06: {
        const uint32_t sp = linear(g_->ss.selector, g_->rsp);
        console_.flush();
        fprintf(stderr, "\r\nvrtl: %s at %04X:%04X\r\n", vector == 6 ? "invalid instruction" : vector ? "floating-point error" : "division error", vm_.get<uint16_t>(sp + 2u), vm_.get<uint16_t>(sp));
        return end(255, 2);
    }
    case 0x20: return end(0, 0);
    case 0x21: return remember(), int21();
    case 0x23: return end(0, 1);
    case 0x24: return set_low(g_->rax, 3); // fail
    case 0x27: return end(0, 3, static_cast<uint32_t>((g_->rdx & 0xFFFFu) + 15u) / 16u);
    case 0x29: return put_char(al());
    default: return;
    }
}

void Dos::int21() {
    const uint32_t ds_dx = linear(g_->ds.selector, g_->rdx);
    const uint16_t bx = static_cast<uint16_t>(g_->rbx), cx = static_cast<uint16_t>(g_->rcx), dx = static_cast<uint16_t>(g_->rdx);
    uint16_t largest = 0, handle = 0;
    switch (ah()) {
    case 0x00: return end(0, 0);
    case 0x01:
    case 0x07:
    case 0x08: {
        uint8_t c = 0;
        if (!read_char(c)) return;
        if (ah() == 0x01) echo(c);
        return set_low(g_->rax, c);
    }
    case 0x02: return put_char(static_cast<uint8_t>(dx)), set_low(g_->rax, dx);
    case 0x06: {
        if (static_cast<uint8_t>(dx) != 0xFF) return put_char(static_cast<uint8_t>(dx)), set_low(g_->rax, dx);
        uint16_t code = 0;
        const bool any = !console_.is_terminal() || input_at_ < input_.size() || key(false, code);
        uint8_t c = 0;
        if (any && !read_char(c)) return;
        set_low(g_->rax, c);
        return set_flag(kEflagsZf, !any);
    }
    case 0x09:
        for (const char c : text(ds_dx, '$')) put_char(static_cast<uint8_t>(c));
        return set_low(g_->rax, '$');
    case 0x0A: return read_line();
    case 0x0B: {
        uint16_t code = 0;
        return set_low(g_->rax, !console_.is_terminal() || input_at_ < input_.size() || key(false, code) ? 0xFF : 0);
    }
    case 0x0C: { // empties the buffer, then one of the inputs
        const uint8_t next = al();
        uint16_t code = 0;
        while (console_.is_terminal() && key(true, code)) {}
        input_.clear(), input_at_ = 0;
        if (next != 0x01 && next != 0x06 && next != 0x07 && next != 0x08 && next != 0x0A) return;
        set_high(g_->rax, next); // waiting comes back as this function
        return int21();
    }
    case 0x0D: return;
    case 0x0E: return set_low(g_->rax, 3); // drives
    case 0x19: return set_low(g_->rax, 2); // C
    case 0x1A:
        dta_[0] = g_->ds.selector, dta_[1] = dx;
        return;
    case 0x25: {
        const uint16_t to[2] = {dx, g_->ds.selector};
        vm_.put(al() * 4u, to);
        return;
    }
    case 0x26: return make_psp(dx, psp_, vm_.get<uint16_t>(linear(psp_, kPspTop)));
    case 0x29: return parse_name();
    case 0x2A:
    case 0x2C: {
        timespec now{};
        clock_gettime(CLOCK_REALTIME, &now);
        tm t{};
        localtime_r(&now.tv_sec, &t);
        if (ah() == 0x2A) {
            set16(g_->rcx, static_cast<uint32_t>(t.tm_year + 1900));
            set16(g_->rdx, static_cast<uint32_t>((t.tm_mon + 1) << 8 | t.tm_mday));
            return set_low(g_->rax, static_cast<uint32_t>(t.tm_wday));
        }
        set16(g_->rcx, static_cast<uint32_t>(t.tm_hour << 8 | t.tm_min));
        return set16(g_->rdx, static_cast<uint32_t>(t.tm_sec << 8 | now.tv_nsec / 10'000'000));
    }
    case 0x2B:
    case 0x2D: return set_low(g_->rax, 0xFF); // the clock is the host's
    case 0x2E: return;
    case 0x2F: return set_seg(g_->es, dta_[0]), set16(g_->rbx, dta_[1]);
    case 0x30: return set16(g_->rax, 0x0005), set16(g_->rbx, 0), set16(g_->rcx, 0); // DOS 5.0
    case 0x31: return end(al(), 3, dx > 6u ? dx : 6u);
    case 0x33:
        if (al() == 0x00) set_low(g_->rdx, 0);
        if (al() == 0x05) set_low(g_->rdx, 3); // boot drive
        if (al() == 0x06) set16(g_->rbx, 0x0005), set16(g_->rdx, 0);
        return;
    case 0x34: return set_seg(g_->es, kDosData), set16(g_->rbx, kInDos);
    case 0x35: return set_seg(g_->es, vm_.get<uint16_t>(al() * 4u + 2u)), set16(g_->rbx, vm_.get<uint16_t>(al() * 4u));
    case 0x36: // 32 KiB clusters, 1 GiB free of 2 GiB: what DOS can tell
        return set16(g_->rax, 64), set16(g_->rbx, 0x7FFF), set16(g_->rcx, 512), set16(g_->rdx, 0xFFFE);
    case 0x37:
        if (al() == 0) set_low(g_->rdx, '/');
        return set_low(g_->rax, 0);
    case 0x38:
        if (dx == 0xFFFF) return set_flag(kEflagsCf, false);
        memcpy(vm_.at(ds_dx, kCountryBytes), vm_.at(linear(kDosData, kCountry), kCountryBytes), kCountryBytes);
        set16(g_->rbx, 1);
        return result(1);
    case 0x48: {
        const uint16_t segment = allocate(bx, psp_, largest);
        if (segment) return result(segment);
        set16(g_->rbx, largest);
        return fail(kNoMemory);
    }
    case 0x49: return answer(release(g_->es.selector));
    case 0x4A: {
        const uint16_t error = resize(g_->es.selector, bx, largest);
        if (error) set16(g_->rbx, largest);
        return answer(error);
    }
    case 0x4B: {
        const uint32_t block = linear(g_->es.selector, bx);
        const std::string path = text(ds_dx);
        if (al() == 3) return answer(overlay(path, vm_.get<uint16_t>(block), vm_.get<uint16_t>(block + 2u)));
        if (al() > 1) return fail(kBadFunction);
        const uint32_t tail = linear(vm_.get<uint16_t>(block + 4u), vm_.get<uint16_t>(block + 2u));
        std::string arguments;
        for (uint32_t i = 0, n = vm_.get<uint8_t>(tail); i < n; ++i) arguments += vm_.get<char>(tail + 1u + i);
        const uint32_t names[2] = {vm_.get<uint32_t>(block + 6u), vm_.get<uint32_t>(block + 10u)};
        if (const uint16_t error = execute(path, vm_.get<uint16_t>(block), arguments, al() == 0, block)) return fail(error);
        for (uint32_t i = 0; i < 2; ++i) { // the file names of its first arguments
            const uint8_t* from = vm_.at(linear(static_cast<uint16_t>(names[i] >> 16), names[i]), 16);
            if (from) memcpy(vm_.at(linear(psp_, 0x5Cu + i * 16u), 16), from, 16);
        }
        return al() == 1 ? set_flag(kEflagsCf, false) : void();
    }
    case 0x4C: return end(al(), 0);
    case 0x4D: return result(child_code_), void(child_code_ = 0);
    case 0x50: psp_ = bx; return;
    case 0x51:
    case 0x62: return set16(g_->rbx, psp_);
    case 0x52: return set_seg(g_->es, kDosData), set16(g_->rbx, kLists);
    case 0x58:
        if (al() == 0) return result(strategy_);
        if (al() == 1) return strategy_ = bx, set_flag(kEflagsCf, false);
        return al() == 2 ? result(0) : fail(kBadFunction); // no upper memory
    case 0x59:
        set16(g_->rax, last_error_);
        set16(g_->rbx, last_error_ == kNoFile || last_error_ == kNoPath ? 0x0803 : 0x0D04); // not found: ask again; unknown: give up
        return set16(g_->rcx, 0x0200);
    case 0x39:
    case 0x3A:
    case 0x3B:
    case 0x41:
    case 0x43:
    case 0x56: {
        std::string name = text(ds_dx), path, to;
        if (ah() == 0x3B) {
            if (const uint16_t error = host_path(name, path)) return fail(error == kNoFile ? kNoPath : error);
            struct stat st{};
            if (stat(path.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) return fail(kNoPath);
            canonical(name, directory_);
            return set_flag(kEflagsCf, false);
        }
        if (const uint16_t error = host_path(name, path, ah() == 0x39)) return fail(error);
        if (ah() == 0x43) {
            struct stat st{};
            if (stat(path.c_str(), &st) != 0) return fail(dos_error());
            const uint16_t attributes = static_cast<uint16_t>((S_ISDIR(st.st_mode) ? 0x10u : 0x20u) | (st.st_mode & 0200u ? 0u : 1u));
            if (al() == 0) return set16(g_->rcx, attributes), result(attributes);
            const mode_t mode = cx & 1u ? st.st_mode & ~0222u : st.st_mode | 0200u;
            return answer(mode == st.st_mode || chmod(path.c_str(), mode & 07777u) == 0 ? kOk : dos_error());
        }
        if (ah() == 0x56) {
            if (const uint16_t error = host_path(text(linear(g_->es.selector, g_->rdi)), to, true)) return fail(error);
            if (access(to.c_str(), F_OK) == 0) return fail(kDenied);
            return answer(rename(path.c_str(), to.c_str()) == 0 ? kOk : dos_error());
        }
        struct stat st{};
        const bool is_dir = stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
        if (ah() == 0x41 && is_dir) return fail(kDenied);
        if (ah() == 0x3A && !is_dir) return fail(kNoPath);
        return answer((ah() == 0x39 ? mkdir(path.c_str(), 0777) : ah() == 0x3A ? rmdir(path.c_str()) : unlink(path.c_str())) == 0 ? kOk : dos_error());
    }
    case 0x3C:
    case 0x5B: {
        const uint16_t error = open_file(text(ds_dx), 2, O_CREAT | (ah() == 0x5B ? O_EXCL : O_TRUNC), handle);
        return error ? fail(error) : result(handle);
    }
    case 0x5A: { // a name of its own in a directory
        std::string name = text(ds_dx);
        if (!name.empty() && name.back() != '\\' && name.back() != '/') name += '\\';
        const size_t at = name.size();
        uint16_t error = kExists;
        for (uint32_t n = static_cast<uint32_t>(now_ns() >> 10); error == kExists; ++n) {
            char unique[16];
            snprintf(unique, sizeof(unique), "%08X", static_cast<unsigned>(n));
            name.replace(at, std::string::npos, unique);
            error = open_file(name, 2, O_CREAT | O_EXCL, handle);
        }
        if (error) return fail(error);
        memcpy(vm_.at(ds_dx, name.size() + 1u), name.c_str(), name.size() + 1u);
        return result(handle);
    }
    case 0x3D: {
        const uint16_t error = open_file(text(ds_dx), al() & 7u, 0, handle);
        return error ? fail(error) : result(handle);
    }
    case 0x6C: return extended_open();
    case 0x3E: return answer(close_handle(bx));
    case 0x3F: return read_file();
    case 0x40: return write_file();
    case 0x42: {
        File* f = file(bx);
        if (!f) return fail(kBadHandle);
        if (al() > 2) return fail(kBadFunction);
        const uint32_t offset = static_cast<uint32_t>(cx) << 16 | dx;
        off_t at = 0;
        if (f->kind == File::kHost) {
            at = lseek(f->fd, al() ? static_cast<off_t>(static_cast<int32_t>(offset)) : static_cast<off_t>(offset), al() == 0 ? SEEK_SET : al() == 1 ? SEEK_CUR : SEEK_END);
            if (at < 0) return fail(kBadFunction);
        }
        set16(g_->rdx, static_cast<uint32_t>(at) >> 16);
        return result(static_cast<uint16_t>(at));
    }
    case 0x44: return device_control();
    case 0x45: {
        uint32_t at = 0;
        if (!file(bx)) return fail(kBadHandle);
        jft(psp_, at);
        const uint8_t index = vm_.get<uint8_t>(at + bx);
        const uint16_t error = new_handle(index, handle);
        if (error) return fail(error);
        ++files_[index].refs;
        return result(handle);
    }
    case 0x46: {
        uint32_t at = 0;
        if (!file(bx) || cx >= jft(psp_, at)) return fail(kBadHandle);
        const uint8_t index = vm_.get<uint8_t>(at + bx);
        if (cx == bx) return set_flag(kEflagsCf, false);
        ++files_[index].refs;
        close_handle(cx);
        vm_.put(at + cx, index);
        return set_flag(kEflagsCf, false);
    }
    case 0x47:
        if (static_cast<uint8_t>(dx) != 0 && static_cast<uint8_t>(dx) != 3) return fail(kBadDrive);
        memcpy(vm_.at(linear(g_->ds.selector, g_->rsi), directory_.size()), directory_.c_str() + 1, directory_.size());
        return result(0x0100);
    case 0x4E: return answer(find(true));
    case 0x4F: return answer(find(false));
    case 0x57: return file_time();
    case 0x5C: return set_flag(kEflagsCf, false); // nobody else is here to lock out
    case 0x60: {
        std::string name;
        if (!canonical(text(linear(g_->ds.selector, g_->rsi)), name)) return fail(kNoPath);
        name = "C:" + name;
        memcpy(vm_.at(linear(g_->es.selector, g_->rdi), name.size() + 1u), name.c_str(), name.size() + 1u);
        return set_flag(kEflagsCf, false);
    }
    case 0x55:
        make_psp(dx, psp_, static_cast<uint16_t>(g_->rsi));
        psp_ = dx;
        return;
    case 0x63:
        if (al() == 0) set_seg(g_->ds, kDosData), set16(g_->rsi, kNoLeadBytes + 2u);
        return set_low(g_->rax, 0);
    case 0x65: return national();
    case 0x69: { // the serial number of a drive
        struct [[gnu::packed]] {
            uint16_t level;
            uint32_t serial;
            char label[11], type[8];
        } constexpr kInfo{0, 0, {'N', 'O', ' ', 'N', 'A', 'M', 'E', ' ', ' ', ' ', ' '}, {'F', 'A', 'T', '1', '6', ' ', ' ', ' '}};
        if (al() != 0 || !vm_.at(ds_dx, sizeof(kInfo))) return fail(kBadFunction);
        vm_.put(ds_dx, kInfo);
        return set_flag(kEflagsCf, false);
    }
    case 0x71: return fail(0x7100); // no long file names
    case 0x67: { // a larger table of handles
        uint32_t at = 0;
        const uint16_t n = jft(psp_, at);
        if (bx <= n) return set_flag(kEflagsCf, false);
        const uint16_t segment = allocate((bx + 15u) / 16u, psp_, largest);
        if (!segment) return fail(kNoMemory);
        const uint32_t to = linear(segment, 0);
        for (uint32_t i = 0; i < bx; ++i) vm_.put(to + i, i < n ? vm_.get<uint8_t>(at + i) : static_cast<uint8_t>(0xFF));
        const uint16_t table[2] = {0, segment};
        vm_.put(linear(psp_, kPspCount), bx), vm_.put(linear(psp_, kPspTable), table);
        return set_flag(kEflagsCf, false);
    }
    case 0x68: return answer(file(bx) ? kOk : kBadHandle);
    default:
        console_.flush();
        fprintf(stderr, "\r\nvrtl: DOS function %02Xh is not implemented\r\n", ah());
        set_low(g_->rax, 0);
        return fail(kBadFunction);
    }
}

} // namespace vrtl
