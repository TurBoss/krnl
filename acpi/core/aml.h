// AML interpreter: loads the DSDT and SSDTs into a namespace and runs control methods
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "user/common/vec.h"
#include <stddef.h>
#include <stdint.h>

namespace acpi {

enum class Type : uint8_t {
    kNone, kInt, kStr, kBuf, kPkg, kField, kDevice, kEvent, kMethod, kMutex, kRegion, kPower, kProcessor, kThermal,
    kBufField, kRef, kName, kScope,
};

enum Space : uint8_t { kSystemMemory = 0, kSystemIo = 1, kPciConfig = 2, kEmbeddedControl = 3, kPcc = 0x0A, kFixedHardware = 0x7F };

struct Node;
struct Obj;

// What the interpreter needs from the machine.
struct Machine {
    void* ctx;
    // One access of 1, 2, 4 or 8 bytes; false when the address is out of reach.
    bool (*access)(void* ctx, Space space, uint64_t addr, uint32_t bytes, bool write, uint64_t* value);
    void (*sleep_us)(void* ctx, uint64_t us);
    uint64_t (*time_100ns)(void* ctx);
    void (*notify)(void* ctx, const Node* n, uint64_t value);
    void (*global_lock)(void* ctx, bool take); // shared with the firmware
};

// Counted pointer to an object.
class Ptr {
public:
    constexpr Ptr() = default;
    explicit Ptr(Obj* o) : o_(o) {} // takes over the reference
    Ptr(const Ptr& p);
    Ptr(Ptr&& p) noexcept : o_(p.o_) { p.o_ = nullptr; }
    Ptr& operator=(Ptr p) noexcept {
        Obj* o = o_;
        o_ = p.o_, p.o_ = o;
        return *this;
    }
    ~Ptr();
    Obj* operator->() const { return o_; }
    Obj& operator*() const { return *o_; }
    Obj* get() const { return o_; }
    explicit operator bool() const { return o_ != nullptr; }

private:
    Obj* o_ = nullptr;
};

struct Obj {
    uint32_t refs = 1;
    Type type = Type::kNone;
    uint8_t args = 0;       // method: arguments; field: access type; region: Space; reference: 1 for an element
    uint8_t update = 0;     // field: 0 preserve, 1 ones, 2 zeros
    bool locked = false;    // field: takes the global lock; mutex: it is the global lock
    uint32_t bits = 0;      // field: length
    uint64_t num = 0;       // integer; region: address; field: first bit; reference: element; processor: id
    uint64_t len = 0;       // region and method code
    const uint8_t* code = nullptr;
    Node* scope = nullptr;  // container, method, region and unresolved name
    usr::Vec<uint8_t> bytes;  // string without its 0, buffer, encoded name
    usr::Vec<Obj*> items;     // package, one reference each
    Ptr target;             // field: its region, or the data field; reference and buffer field: the object
    Ptr index;              // field: the index or bank field
    uint64_t index_value = 0;
    ~Obj() { drop_items(); }
    void drop_items();
};

struct Node {
    uint32_t name = 0; // four characters, the first one in the lowest byte
    Node* parent = nullptr;
    Node* child = nullptr;
    Node* next = nullptr;
    Ptr obj;
};

class Aml {
public:
    explicit Aml(const Machine& m) : m_(m) {}
    ~Aml();
    Aml(const Aml&) = delete;
    Aml& operator=(const Aml&) = delete;

    // _OSI answers Darwin instead of the Windows versions on a Mac.
    bool init(bool mac = false);
    // Takes a whole DSDT or SSDT, which must stay in memory, and runs its module level code.
    // Failed statements are skipped, error() then tells about the last one.
    bool load(const uint8_t* table, size_t len);

    Node* root() const { return root_; }
    // "\\_SB.PCI0", or a single name that is searched from scope on towards the root.
    Node* find(const char* path, Node* scope = nullptr);
    Node* child(const Node* n, const char* name) const;
    // Runs a method or reads an object. Null without a result or on an error, see error().
    Ptr eval(Node* n, const Ptr* args = nullptr, uint32_t nargs = 0);
    bool eval_int(Node* n, uint64_t* out);
    uint64_t to_int(const Ptr& v);
    Ptr value(const Ptr& v); // reads fields and follows the names in a package
    Ptr follow(const Ptr& v); // the object behind references
    Ptr make(Type t);
    Ptr make_int(uint64_t v);
    Ptr make_buf(const void* data, size_t n);

    const char* error() const { return err_; }
    const char* error_name() const { return err_name_; } // the object that was looked for, the refused access, or ""
    void clear_error() { err_ = nullptr, err_name_[0] = 0; }

private:
    struct Cur {
        const uint8_t* p;
        const uint8_t* end;
    };
    struct Name { // points into the code
        bool root = false;
        uint32_t up = 0, count = 0;
        const uint8_t* segs = nullptr;
    };
    struct Frame {
        Node* scope = nullptr;
        bool method = false;
        Ptr locals[8], args[7], result;
        usr::Vec<Node*> made; // named objects end with the method that created them
    };
    struct Target {
        Ptr* slot = nullptr; // local or argument
        bool arg = false;
        Ptr obj;
    };
    enum class Flow : uint8_t { kNext, kBreak, kContinue, kReturn };
    class Nest { // one level of recursion
    public:
        explicit Nest(Aml& a) : a_(a) { ++a_.depth_; }
        ~Nest() { --a_.depth_; }
        bool ok() const {
            if (a_.depth_ >= kMaxDepth) return a_.fail("nested too deeply");
            return ++a_.steps_ < kMaxSteps ? !a_.err_ : a_.fail("runs too long");
        }

    private:
        Aml& a_;
    };
    static constexpr uint32_t kMaxDepth = 200;
    static constexpr uint64_t kMaxSteps = 20'000'000;

    bool fail(const char* why);
    uint8_t u8(Cur& c);
    uint64_t le(Cur& c, uint32_t n);
    uint32_t pkg_len(Cur& c);
    Cur pkg(Cur& c);

    bool name(Cur& c, Name& n);
    Node* child_of(const Node* n, uint32_t seg) const;
    Node* walk(const Name& n, Node* scope, uint32_t count) const;
    Node* lookup(const Name& n, Node* scope) const;
    Node* named(Cur& c, Frame& f);
    Node* add(Node* parent, uint32_t seg, const Ptr& obj);
    Node* create(Cur& c, Frame& f, const Ptr& obj);
    Node* define(Frame& f, Node* parent, uint32_t seg, const Ptr& obj);
    void free_tree(Node* n);
    void retire(Node* n);

    Flow run(Cur c, Frame& f);
    Flow run_in(Cur c, Frame& f, Node* scope);
    Flow statement(Cur& c, Frame& f);
    Ptr term(Cur& c, Frame& f);
    Ptr ext_term(Cur& c, Frame& f);
    Ptr name_term(Cur& c, Frame& f);
    Ptr operand(Cur& c, Frame& f) { return value(term(c, f)); }
    uint64_t integer(Cur& c, Frame& f) { return to_int(term(c, f)); }
    Ptr super_name(Cur& c, Frame& f);
    Target target(Cur& c, Frame& f);
    Ptr result(Cur& c, Frame& f, Ptr v); // stores v into the target that follows
    void store(const Ptr& v, const Target& t);
    void assign(Obj& dst, const Ptr& v);
    bool copy_into(Obj& dst, const Obj& src);
    Ptr own(const Ptr& v);
    Ptr call(Obj& method, const Ptr* args, uint32_t nargs);
    Ptr package(Cur body, Frame& f, uint64_t count);
    Ptr reference(const Ptr& to);
    Ptr to_buf(const Ptr& v);
    Ptr to_str(const Ptr& v);
    Ptr listing(const Ptr& v, bool hex);
    Ptr parse_int(const Ptr& v);
    Ptr concat(const Ptr& a, const Ptr& b);
    Ptr concat_res(const Ptr& a, const Ptr& b);
    Ptr mid(const Ptr& v, uint64_t at, uint64_t n);
    int compare(const Ptr& a, const Ptr& b);
    Ptr match(Cur& c, Frame& f);
    uint64_t arith(uint8_t op, uint64_t a, uint64_t b);

    void field_list(Cur c, Frame& f, const Ptr& target, const Ptr& index, uint64_t index_value, uint8_t flags);
    void buf_field(Cur& c, Frame& f, uint32_t bits);
    uint32_t unit_bytes(const Obj& f) const;
    bool transfer(Obj& f, bool write, uint8_t* data);
    bool move(Obj& f, bool write, uint8_t* data);
    void global_lock(bool take);
    bool unit(Obj& f, uint64_t byte, uint32_t bytes, bool write, uint64_t* v);
    bool pci_address(const Node* scope, uint64_t* addr);
    Ptr read_field(Obj& f);
    void write_field(Obj& f, const Ptr& v);
    bool load_from(Obj& src);
    bool refused(Space space, uint64_t addr, bool write);

    uint64_t mask(uint64_t v) const { return wide_ ? v : v & 0xFFFFFFFFu; }
    uint32_t int_bytes() const { return wide_ ? 8 : 4; }

    const Machine& m_;
    Node* root_ = nullptr;
    const char* err_ = nullptr;
    char err_name_[28]{};
    uint32_t depth_ = 0;
    uint32_t gl_depth_ = 0; // the global lock is recursive
    uint64_t steps_ = 0; // bounds loops that wait for an answer that never comes
    bool wide_ = true;   // 64-bit integers, since DSDT revision 2
    bool first_ = true;
    bool mac_ = false;
    usr::Vec<uint8_t*> tables_; // read by Load
    usr::Vec<Node*> retired_;   // containers that objects may still point to
};

} // namespace acpi
