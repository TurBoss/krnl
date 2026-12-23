// vrtl: DOS: programs and their ends
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "dos.h"
#include "dos_data.h"

#include "hw/x86_regs.h"
#include "libc/string.h"
#include "libc/unistd.h"

namespace vrtl {

using namespace hw;

namespace {

struct [[gnu::packed]] ExeHeader {
    uint16_t magic, last_page, pages, relocations, header, min_extra, max_extra, ss, sp, checksum, ip, cs, table, overlay;
};
constexpr uint16_t kExeMagic = 0x5A4D, kExeMagic2 = 0x4D5A;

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

} // namespace vrtl
