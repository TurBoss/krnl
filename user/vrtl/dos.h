// vrtl: the services of BIOS and DOS for real-mode programs
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "hw/x86_regs.h"
#include "dpmi.h"
#include "machine.h"

#include <string>
#include <vector>

namespace vrtl {

constexpr uint32_t linear(uint16_t seg, uint64_t off) { return (static_cast<uint32_t>(seg) << 4) + static_cast<uint16_t>(off); }

// The BIOS: each vector points to a stub in ROM whose OUT comes to service().
class Bios : public Firmware {
public:
    Bios(Vm& vm, Console& console) : vm_(vm), console_(console) {}

    // Puts the ROM, the vectors and the data area into the memory.
    void install(Machine& machine);
    void service(Machine& machine, abi::VmRegs& regs) final;
    void type(Machine& machine, uint8_t c) override;
    bool room(Machine& machine) const override;

protected:
    virtual void dos(uint32_t /*vector*/) {}
    virtual void dpmi(uint32_t /*stub*/) {}

    uint8_t al() const { return static_cast<uint8_t>(g_->rax); }
    uint8_t ah() const { return static_cast<uint8_t>(g_->rax >> 8); }
    static void set16(uint64_t& r, uint32_t v) { r = (r & ~0xFFFFull) | (v & 0xFFFFu); }
    static void set_low(uint64_t& r, uint32_t v) { r = (r & ~0xFFull) | (v & 0xFFu); }
    static void set_high(uint64_t& r, uint32_t v) { r = (r & ~0xFF00ull) | (v & 0xFFu) << 8; }
    static void set_seg(abi::VmSeg& s, uint16_t seg) { s = {seg, hw::kSegData16, 0xFFFF, static_cast<uint64_t>(seg) << 4}; }
    void set_flag(uint64_t flag, bool on); // of the caller, on its stack

    // Lets the caller wait for an interrupt and then call again.
    void again() { g_->rip = (g_->rip & ~7ull) | 3u; }
    bool key(bool take, uint16_t& code); // scan code and character
    void put_char(uint8_t c, uint8_t color = 15); // on the screen, or to the terminal if that shows the text

    template <class T> T bda(uint32_t at) const { return vm_.get<T>(0x400u + at); }
    template <class T> void set_bda(uint32_t at, T v) { vm_.put(0x400u + at, v); }

    Vm& vm_;
    Console& console_;
    Machine* machine_ = nullptr;
    abi::VmRegs* g_ = nullptr;
    bool extended_ = true; // memory above the first megabyte is for the programs

private:
    void video();
    void palette();
    void fonts();
    void set_mode(uint8_t mode);
    void show_cursor();
    bool text_mode() const;
    uint32_t columns() const;
    uint32_t rows() const;
    uint32_t cell(uint8_t page, uint32_t row, uint32_t column) const;
    uint32_t pixel_at(uint32_t x, uint32_t y, uint32_t& bits, uint32_t& shift) const; // its address, or 0
    uint8_t pixel(uint32_t x, uint32_t y) const;
    void plot(uint32_t x, uint32_t y, uint8_t color);
    void draw(uint8_t c, uint8_t color, uint32_t row, uint32_t column);
    void scroll(uint8_t lines, uint8_t attribute, uint32_t top, uint32_t left, uint32_t bottom, uint32_t right, bool down);
    void teletype(uint8_t c, uint8_t color);
    void keyboard_irq();
    void push_key(uint16_t code);
    void system();
    void clock();
    void move_block();

    uint64_t wait_until_ = 0;
    std::vector<uint8_t> escape_;
};

class Dos : public Bios {
public:
    Dos(Vm& vm, Console& console) : Bios(vm, console) {}
    ~Dos();

    // Loads the first program; the registers are set for its entry.
    bool start(Machine& machine, const char* path, int argc, char** argv);
    int exit_code() const { return exit_code_; }

    bool protected_mode() const override { return dpmi_.protected_mode(); }
    bool takes(uint32_t vector) const override { return dpmi_.takes(vector); }
    void interrupt(abi::VmRegs& regs, uint32_t vector) override { dpmi_.interrupt(regs, vector); }
    void fault(abi::VmRegs& regs, uint32_t vector, uint32_t error) override { dpmi_.fault(regs, vector, error); }

    // Memory blocks; allocate() returns 0 and the others an error if they cannot.
    uint16_t allocate(uint32_t paragraphs, uint16_t owner, uint16_t& largest);
    uint16_t release(uint16_t segment);
    uint16_t resize(uint16_t segment, uint32_t paragraphs, uint16_t& largest);
    uint16_t psp() const { return psp_; }

private:
    enum Error : uint16_t {
        kOk = 0, kBadFunction = 1, kNoFile = 2, kNoPath = 3, kNoHandles = 4, kDenied = 5, kBadHandle = 6, kNoMemory = 8, kBadBlock = 9, kBadFormat = 11, kBadDrive = 15,
        kIsCurrent = 16, kOtherDevice = 17, kNoMoreFiles = 18, kExists = 80,
    };
    struct File {
        enum Kind : uint8_t { kFree, kConsole, kNull, kHost } kind = kFree;
        int fd = -1;
        uint32_t refs = 0;
        std::string path; // of the host
    };
    struct Frame { // of a process: its last call of DOS
        abi::VmRegs regs;
        uint16_t psp, dta[2];
    };
    struct Entry {
        char name[13];
        uint8_t attribute;
        uint16_t time, date;
        uint32_t size;
    };

    void dos(uint32_t vector) override;
    void dpmi(uint32_t stub) override { dpmi_.stub(*g_, stub); }
    void int21();
    void install_country();
    void national();
    void parse_name();
    void result(uint16_t ax) { set16(g_->rax, ax), set_flag(hw::kEflagsCf, false); }
    void fail(uint16_t error);
    void answer(uint16_t error) { error ? fail(error) : set_flag(hw::kEflagsCf, false); }
    std::string text(uint32_t at, char end = 0) const;

    // Characters
    bool read_char(uint8_t& c); // false: again() was called, or the program ended
    void read_line();
    void echo(uint8_t c);

    void merge_free();

    // Programs
    uint16_t execute(const std::string& path, uint16_t environment, const std::string& tail, bool run, uint32_t block);
    uint16_t overlay(const std::string& path, uint16_t segment, uint16_t factor);
    void make_psp(uint16_t segment, uint16_t parent, uint16_t top);
    void remember();
    void end(uint8_t code, uint8_t how, uint32_t keep = 0);

    // Files
    bool canonical(const std::string& name, std::string& out) const; // \DIR\FILE.EXT
    uint16_t host_path(const std::string& name, std::string& out, bool create = false) const;
    static uint16_t dos_error();
    File* file(uint16_t handle);
    uint16_t jft(uint16_t psp, uint32_t& at) const;
    uint16_t open_file(const std::string& name, uint8_t mode, int flags, uint16_t& handle);
    uint16_t new_handle(uint8_t index, uint16_t& handle);
    void close_index(uint8_t index);
    uint16_t close_handle(uint16_t handle);
    void read_file();
    void write_file();
    void extended_open();
    uint16_t find(bool first);
    bool list(const std::string& directory);
    void device_control();
    void file_time();

    Dpmi dpmi_{vm_, *this};
    std::vector<File> files_;
    std::vector<Frame> frames_;
    std::vector<std::string> searched_; // directories, whose number a search keeps in the program's memory
    std::vector<Entry> listing_;        // of the last one
    size_t listed_ = ~size_t{0};
    std::string directory_ = "\\";
    std::string line_, input_; // being typed; typed and not yet read
    size_t input_at_ = 0;
    uint16_t psp_ = 0, dta_[2] = {}, last_error_ = 0, child_code_ = 0, strategy_ = 0;
    int exit_code_ = -1;
};

} // namespace vrtl
