// AGP GART chipsets, AGP 2.0/3.0 mode negotiation and the translation table the kernel keeps for a bridge
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Pure: chipset code reaches the hardware only through Hw, so tests/host/agp-gart runs it against register models.

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace kern::agp {

// AGP capability registers and status/command bits (AGP 3.0, 2.1.2; Linux 7.3 drivers/char/agp/agp.h:228-269)
constexpr uint8_t kCapStatus = 4, kCapCommand = 8, kCapCtrl = 0x10, kCapApSize = 0x14, kCapGartLo = 0x18;
constexpr uint32_t kRates = 7, kMode3 = 1u << 3, kFastWrite = 1u << 4, kEnable = 1u << 8, kSideBand = 1u << 9;
constexpr uint32_t kCal = 7u << 10, kArqsz = 7u << 13, kIsoch = 1u << 17, kRqShift = 24, kRq = 0xffu << 24;
constexpr uint32_t kCtrlAperture = 1u << 8, kCtrlGtlb = 1u << 7, kCtrlNoCal = 1u << 9;
constexpr uint8_t kCapIdAgp = 2;

// AGP pages are 4 KiB on every CPU; leaves of two-level tables hold 1024 entries and map 4 MiB
constexpr uint32_t kPage = 4096, kLeafEntries = 1024;

// Errata a chipset entry reports from its revision or the display device
enum : uint32_t { kErrFastWrite = 1, kErrSideBand = 2, kErr1x = 4 };

struct Bdf {
    uint8_t bus, slot, func;
};

// Everything the chipset code touches. Narrow config writes give the bits of the surrounding dword that clear on a 1
// (w1c), for buses that only write 32 bits at a time.
struct Hw {
    uint32_t (*cfg_read)(Bdf d, uint16_t reg); // reg multiple of 4
    void (*cfg_write)(Bdf d, uint16_t reg, uint32_t v);
    void (*cfg_write16)(Bdf d, uint16_t reg, uint16_t v, uint32_t w1c);
    void (*cfg_write8)(Bdf d, uint16_t reg, uint8_t v, uint32_t w1c);
    bool (*present)(Bdf d, uint16_t* vendor, uint16_t* device);
    uint32_t (*mmio_read)(uintptr_t addr, uint8_t bytes);
    void (*mmio_write)(uintptr_t addr, uint8_t bytes, uint32_t v);
    uintptr_t (*map)(uint64_t bus_addr, size_t len); // kernel-only uncached mapping of bridge registers, 0 on failure
    void (*unmap)(uintptr_t va, size_t len);
    void (*delay_us)(uint32_t us);
    // Kernel-only MSRs (i386 only, nullptr elsewhere) of online CPU cpu, counted from 0 to cpu_count() - 1
    uint32_t (*cpu_count)();
    bool (*msr)(uint32_t cpu, uint32_t msr, uint64_t* v, bool write);
    // Kernel memory for state that grows with the machine (per-CPU saves), nullptr when there is none
    void* (*alloc)(size_t bytes);
    void (*release)(void* p, size_t bytes);
    uint32_t (*platform_rev)(const char* node); // Open Firmware device-rev of a node, ~0u without
};

// The dword a bus without narrow config writes stores for v (mask wide) at reg: the W1C bits around it written 0
inline uint32_t narrow_dword(uint32_t old, uint16_t reg, uint32_t v, uint32_t mask, uint32_t w1c) {
    const uint32_t shift = (reg & 3u) * 8u;
    return (old & ~(mask << shift) & ~w1c) | (v & mask) << shift;
}

inline uint8_t cfg8(const Hw& hw, Bdf d, uint16_t reg) { return static_cast<uint8_t>(hw.cfg_read(d, reg & ~3u) >> (reg & 3u) * 8u); }
inline uint16_t cfg16(const Hw& hw, Bdf d, uint16_t reg) { return static_cast<uint16_t>(hw.cfg_read(d, reg & ~3u) >> (reg & 2u) * 8u); }

// An aperture size of a chipset entry and the code its size register holds for it
struct SizeCode {
    uint32_t mib, code;
};
struct Sizes {
    const SizeCode* v;
    uint32_t n;
    // Index of code, -1 if the entry does not know it
    int32_t find(uint32_t code) const {
        for (uint32_t i = 0; i < n; ++i)
            if (v[i].code == code) return static_cast<int32_t>(i);
        return -1;
    }
};
template <size_t N> constexpr Sizes sizes(const SizeCode (&a)[N]) { return {a, N}; }

// Entry byte order in memory, as the bridge reads it
enum class Order : uint8_t { kLittle, kBig };

// Where the leaf tables of a two-level GART are listed
enum class Dir : uint8_t {
    kNone,        // one table, its entries contiguous
    kMemAbsolute, // a page of 1024 entries indexed by bus address >> 22 (AMD-751/761, ATI IGP)
    kMemRelative, // a page of 1024 entries from the start of the aperture (ServerWorks)
    kOnChip,      // registers the enable entry writes (Efficeon)
};

// What probe found out about the aperture and the table it needs
struct Geometry {
    uint64_t aper_bus = 0, aper_size = 0;
    bool cpu_view = true;              // the CPU reaches the aperture at its bus address
    uint32_t entries = 0;              // aperture pages a caller binds
    uint32_t first = 0;                // table entry of aperture page 0
    uint32_t table_entries = 0;        // entries the table holds, at least first + entries
    Dir dir = Dir::kNone;
    uint64_t table_reach = 1ull << 32; // tables lie below
    uint64_t page_reach = 1ull << 32;  // bound pages lie below
};

// Tables the kernel allocated for enable
struct Tables {
    uint64_t table;         // one level: the table; kMem*: the directory page; kOnChip: 0
    const uint64_t* leaves; // two levels: the leaf pages
    uint32_t nleaves;
    uint64_t scratch;       // the page free entries point at
};

struct Ctx;

// What differs between chipsets. probe fills the context (partner devices, revision, aperture, errata) and may pick a
// variant of the entry's ops; it returns 0 or an abi error. Optional entries are nullptr.
struct Ops {
    int32_t (*probe)(Ctx& c) = nullptr;
    void (*enable)(const Ctx& c, const Tables& t) = nullptr; // translation through the tables on
    void (*flush)(const Ctx& c) = nullptr;                   // the bridge forgets cached entries
    void (*disable)(const Ctx& c) = nullptr;                 // translation off
    uint32_t (*pte)(uint64_t pa) = nullptr;
    uint32_t (*pde)(uint64_t pa) = nullptr;                                                                     // kMem* directories
    void (*page_sync)(const Ctx& c, uint64_t pa) = nullptr;                                                     // a table or bound page changed
    uint64_t (*pa)(uint32_t pte) = nullptr;                                                                     // with page_sync: page of an entry
    uint32_t (*command)(const Ctx& c, uint32_t bridge_status, uint32_t dev_status, uint32_t allowed) = nullptr; // nullptr: negotiate()
    void (*set_command)(const Ctx& c, uint32_t cmd) = nullptr;                                                  // nullptr: AGP command register
    void (*commanded)(const Ctx& c) = nullptr;                                                                  // after the device's command
    // CPU state the aperture needs, taken after every other check and before enable, given back after disable; claim
    // undoes its own part on failure
    int32_t (*claim)(Ctx& c) = nullptr;
    void (*unclaim)(const Ctx& c) = nullptr;
    Order order = Order::kLittle;
    bool keeps_translation = false; // disable cannot turn translation off: the tables stay until another enable
};

struct Chipset {
    uint16_t vendor, device;
    const char* name;
    const Ops* ops;
    const void* param; // the family's row parameters
    uint32_t flags;
};

enum : uint32_t {
    kBehindPort = 1, // the display device sits behind a PCI-PCI bridge on the chipset device's bus (PC chipsets)
    kSameBus = 2,    // the display device is on the chipset device's bus (Apple UniNorth/U3)
    kUnverified = 4, // register use only Linux documents, not run on hardware yet (docs/AGP.md)
    kPeerRoot = 8,   // the display device is on a root bus of its own, not the chipset device's (ServerWorks CNB20)
};

// Family state between probe and disable
struct State {
    uint64_t v[12];
};

struct Ctx {
    const Hw* hw = nullptr;
    const struct Chipset* row = nullptr;
    const Ops* ops = nullptr;
    Bdf dev{};                 // the chipset device the entry matched
    uint8_t rev = 0;
    uint16_t subsys_device = 0;
    uint64_t bar[6]{};         // bus addresses of the chipset device's memory BARs as enumerated
    uint64_t bar_size[6]{};
    Bdf agp{};                 // the device with the AGP capability the command goes to
    uint8_t cap = 0;
    uint8_t major = 0, minor = 0;
    bool mode3 = false;        // the bridge runs AGP 3.0 signalling
    uint32_t errata = 0;
    uint16_t display_vendor = 0;
    int32_t size_index = -1;   // in the entry's sizes
    uintptr_t regs = 0;        // kernel mapping of the bridge registers
    size_t regs_len = 0;
    uintptr_t aper_map = 0;    // kernel mapping of the first aperture pages (nForce flushes by reading them)
    size_t aper_map_len = 0;
    uint64_t* saved = nullptr; // claim's saves, from hw->alloc
    size_t saved_bytes = 0;
    Geometry geo;
    State st{};
    template <class T> T& state() {
        static_assert(sizeof(T) <= sizeof(State));
        return *reinterpret_cast<T*>(&st);
    }
    template <class T> const T& state() const { return *reinterpret_cast<const T*>(&st); }
    template <class T> const T& param() const { return *static_cast<const T*>(row->param); }
    uint32_t rd(uint16_t reg) const { return hw->cfg_read(dev, reg); }
    void wr(uint16_t reg, uint32_t v) const { hw->cfg_write(dev, reg, v); }
    uint8_t rd8(uint16_t reg) const { return cfg8(*hw, dev, reg); }
    uint16_t rd16(uint16_t reg) const { return cfg16(*hw, dev, reg); }
    void wr8(uint16_t reg, uint8_t v, uint32_t w1c = 0) const { hw->cfg_write8(dev, reg, v, w1c); }
    void wr16(uint16_t reg, uint16_t v, uint32_t w1c = 0) const { hw->cfg_write16(dev, reg, v, w1c); }
    uint32_t mmio(uint32_t off, uint8_t bytes) const { return hw->mmio_read(regs + off, bytes); }
    void mmio(uint32_t off, uint8_t bytes, uint32_t v) const { hw->mmio_write(regs + off, bytes, v); }
};

// Who reaches an aperture through the CPU: only the owner of the GART while it is on, nobody while the tables of a
// revoked GART stay (owner 0); binds only by the owner
struct Aperture {
    uint64_t cpu = 0, size = 0; // CPU address and bytes; size 0: no CPU view or none
    uint32_t owner = 0;
    bool overlaps(uint64_t pa, uint64_t bytes) const { return size && pa < cpu + size && cpu < pa + bytes; }
    bool closed_to(uint32_t pid, uint64_t pa, uint64_t bytes) const { return overlaps(pa, bytes) && (!owner || owner != pid); }
    bool binds(uint32_t pid) const { return owner && owner == pid; }
};

// The supported chipsets of a family, for the lookup and the host tests
struct Family {
    const char* name;
    const Chipset* rows;
    uint32_t n;
};

// The entry of a chipset device among the families built for this architecture, null for others
const Chipset* chipset(uint16_t vendor, uint16_t device);
const Family* const* families(uint32_t* n);

// AGP version from the capability header and AGP 3.0 mode from the status of c.agp/c.cap, unless probe set them
void read_version(Ctx& c);

// Offset of capability id of d, 0 without
uint8_t find_cap(const Hw& hw, Bdf d, uint8_t id);

// The registers of the AGP 3.0 capability of c.agp (Linux 7.3 generic.c agp3_generic_* :1341-1399): the size from
// APSIZE, the aperture at BAR 0, the table at GARTLO, translation by APERENB, flush by GTLBEN
Sizes agp3_sizes();
int32_t agp3_probe(Ctx& c);
void agp3_enable(const Ctx& c, const Tables& t);
void agp3_flush(const Ctx& c);
void agp3_disable(const Ctx& c);

// Command for both ends from their status and the bits the caller allows (0: everything): the highest common rate
// (AGP 2.0: 4x/2x/1x after the fix-up of bridges that report only their highest rate; AGP 3.0 mode: 8x/4x), side band,
// fast writes (not at 1x), the smaller request queue, in AGP 3.0 mode the larger ARQSZ and the shorter calibration
// cycle; then the errata. 0 without a common rate; without kEnable.
uint32_t negotiate(uint32_t bridge_status, uint32_t dev_status, uint32_t allowed, bool mode3, uint32_t errata);

// The command of a context, by the entry's op or negotiate()
uint32_t command(const Ctx& c, uint32_t bridge_status, uint32_t dev_status, uint32_t allowed);

// Writes cmd (with kEnable) to the bridge (entry op or AGP command register; an AGP 3.0 bridge in 2.0 mode turns its
// calibration cycle off first) and then to the display device, then the entry's commanded op
void write_command(const Ctx& c, Bdf dev, uint8_t dev_cap, uint32_t cmd);

// Stores an entry in the byte order the bridge reads
inline void store(uint32_t* p, uint32_t v, Order o) {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    const bool swap = o == Order::kLittle;
#else
    const bool swap = o == Order::kBig;
#endif
    *reinterpret_cast<volatile uint32_t*>(p) = swap ? __builtin_bswap32(v) : v;
}

// The entries of an aperture. Entry i of the table lives in leaf i / 1024 (one-level tables: leaves of one contiguous
// block). Aperture page p is table entry first + p. A bound page has the tag of its owner (non-zero); free pages and
// every entry outside the aperture point at the scratch page. Two-level directories list the leaves; unused
// directory entries point at a scratch leaf of free entries, and teardown leaves no directory entry valid.
class Table {
public:
    void init(const Ops* ops, uint32_t* const* leaves, uint32_t table_entries, uint32_t first, uint32_t count, uint32_t* tags,
              uint64_t scratch) {
        ops_ = ops, leaves_ = leaves, table_entries_ = table_entries, first_ = first, count_ = count, tags_ = tags, dir_ = nullptr;
        free_ = ops->pte(scratch);
        for (uint32_t i = 0; i < table_entries; ++i) store(at(i), free_, ops->order);
        for (uint32_t i = 0; i < count; ++i) tags_[i] = 0;
    }
    // Directory page dir of kind d: leaf k at index base + k, the other entries at the scratch leaf
    void init_dir(uint32_t* dir, Dir d, uint32_t base, const uint64_t* leaf_pa, uint32_t nleaves, uint32_t* scratch_leaf,
                  uint64_t scratch_leaf_pa) {
        for (uint32_t i = 0; scratch_leaf && i < kLeafEntries; ++i) store(scratch_leaf + i, free_, ops_->order);
        if (!dir || (d != Dir::kMemAbsolute && d != Dir::kMemRelative)) return;
        dir_ = dir;
        const uint32_t unused = ops_->pde(scratch_leaf_pa);
        for (uint32_t i = 0; i < kLeafEntries; ++i) store(dir + i, unused, ops_->order);
        for (uint32_t k = 0; k < nleaves; ++k) store(dir + base + k, ops_->pde(leaf_pa[k]), ops_->order);
    }
    // After translation is off and before the pages go
    void teardown_dir() {
        for (uint32_t i = 0; dir_ && i < kLeafEntries; ++i) store(dir_ + i, 0, ops_->order);
    }
    uint32_t count() const { return count_; }
    uint32_t table_entries() const { return table_entries_; }
    uint32_t raw(uint32_t i) const { return *at(i); } // table entry i in memory order
    uint32_t entry(uint32_t page) const { return value(raw(first_ + page)); }
    uint32_t tag(uint32_t page) const { return tags_[page]; }
    bool in_range(uint32_t page, uint32_t n) const { return n != 0 && page < count_ && n <= count_ - page; }
    bool unbound(uint32_t page, uint32_t n) const {
        for (uint32_t i = 0; i < n; ++i)
            if (tags_[page + i]) return false;
        return true;
    }
    // Page i of the range is pa(i)
    template <class PageAt> void bind(uint32_t page, uint32_t n, uint32_t tag, PageAt pa) {
        for (uint32_t i = 0; i < n; ++i) store(at(first_ + page + i), ops_->pte(pa(i)), ops_->order), tags_[page + i] = tag;
    }
    // Points the range at the scratch page; the tags stay for untag() once the bridge has forgotten the entries
    void clear(uint32_t page, uint32_t n) {
        for (uint32_t i = 0; i < n; ++i) store(at(first_ + page + i), free_, ops_->order);
    }
    // Unbinds [page, page + n): leave(page, n) while the entries still name the pages, every entry at the scratch page,
    // flushed(page, n) for the bridge, only then drop(tag, pages) for each owner
    template <class Leave, class Flushed, class Drop> void unbind(uint32_t page, uint32_t n, Leave leave, Flushed flushed, Drop drop) {
        leave(page, n);
        clear(page, n);
        flushed(page, n);
        untag(page, n, drop);
    }
    // drop(tag, pages) for each run of one tag
    template <class Drop> void untag(uint32_t page, uint32_t n, Drop drop) {
        for (uint32_t i = 0; i < n;) {
            const uint32_t t = tags_[page + i];
            uint32_t run = 0;
            while (i + run < n && tags_[page + i + run] == t) tags_[page + i + run] = 0, ++run;
            if (t) drop(t, run);
            i += run;
        }
    }
    // piece(first entry, entries) for each part of aperture pages [page, page + n) that is contiguous in a leaf
    template <class Piece> void pieces(uint32_t page, uint32_t n, Piece piece) const {
        for (uint32_t i = first_ + page, end = first_ + page + n; i < end;) {
            const uint32_t left = kLeafEntries - i % kLeafEntries, run = left < end - i ? left : end - i;
            piece(at(i), run);
            i += run;
        }
    }

private:
    uint32_t* at(uint32_t i) const { return leaves_[i / kLeafEntries] + i % kLeafEntries; }
    uint32_t value(uint32_t raw) const {
        uint32_t v = 0;
        store(&v, raw, ops_->order); // a byte swap is its own inverse
        return v;
    }
    const Ops* ops_ = nullptr;
    uint32_t* const* leaves_ = nullptr;
    uint32_t* tags_ = nullptr;
    uint32_t* dir_ = nullptr;
    uint32_t table_entries_ = 0, first_ = 0, count_ = 0, free_ = 0;
};

} // namespace kern::agp
