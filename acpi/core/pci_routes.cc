// Interrupt routing of the PCI buses: _PRT and the interrupt links
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "acpi/core/pci_routes.h"

namespace acpi {
namespace {

constexpr uint32_t kStaEnabled = 1u << 1;

struct Link {
    Node* node;
    Resource irq;
    bool ok;
};

struct Router {
    Aml& a;
    const Machine& m;
    usr::Vec<abi::PciIrqRoute>& routes;
    Text& log;
    usr::Vec<Link> links{};
    bool full = false;

    void problem(const Node* n, const char* what) {
        add_path(log, n), add_text(log, ": "), add_text(log, what);
        if (a.error()) add_text(log, ", "), add_text(log, a.error()), log.push(' '), add_text(log, a.error_name());
        log.push('\n');
    }

    Ptr item(const Ptr& package, size_t i) {
        if (!package || package->type != Type::kPkg || i >= package->items.size()) return {};
        Obj* const o = package->items[i];
        ++o->refs;
        return a.follow(a.value(Ptr(o)));
    }

    template <class F> bool each_irq(Node* n, const char* object, const F& fn) {
        Node* const k = a.child(n, object);
        const Ptr v = k ? a.eval(k) : Ptr();
        return v && v->type == Type::kBuf && each_resource(v->bytes.data(), v->bytes.size(), [&](const Resource& r) {
            if (r.kind == Resource::Kind::kIrq) fn(r);
        });
    }

    // The least used line; of the first 16 better one that ISA devices do not need.
    uint32_t cost(uint64_t line) const {
        uint32_t n = line < 16 && (line < 9 || line > 11) ? 1000 : 0;
        for (const Link& l : links) n += l.ok && l.irq.base == line;
        return n;
    }

    bool set(Node* srs, const Resource& r) {
        const uint8_t shared = r.shared, edge = !r.level, low = r.low;
        const auto byte = [&](uint32_t i) { return static_cast<uint8_t>(r.base >> (8 * i)); };
        const uint16_t mask = static_cast<uint16_t>(r.base < 16 ? 1u << r.base : 0);
        const uint8_t small[] = {0x23, static_cast<uint8_t>(mask), static_cast<uint8_t>(mask >> 8),
                                 static_cast<uint8_t>(edge | low << 3 | shared << 4), 0x79, 0};
        const uint8_t large[] = {0x89, 6, 0, static_cast<uint8_t>(1 | edge << 1 | low << 2 | shared << 3), 1,
                                 byte(0), byte(1), byte(2), byte(3), 0x79, 0};
        const Ptr arg = r.large ? a.make_buf(large, sizeof(large)) : a.make_buf(small, sizeof(small));
        (void)a.eval(srs, &arg, 1);
        return arg && !a.error();
    }

    Link resolve(Node* n) {
        Link l{n, {}, false};
        Resource now{}, best{};
        bool has_now = false, has_best = false, offered = false, any = false;
        (void)each_irq(n, "_CRS", [&](const Resource& r) { if (!has_now && r.base) now = r, has_now = true; });
        (void)each_irq(n, "_PRS", [&](const Resource& r) {
            any = true;
            offered |= has_now && r.base == now.base;
            if (r.base && (!has_best || cost(r.base) < cost(best.base))) best = r, has_best = true;
        });
        l.ok = true;
        if (has_now && (offered || !any)) {
            l.irq = now;
            if (status(a, n) & kStaEnabled) return l;
        } else if (has_best) {
            l.irq = best;
        } else {
            problem(n, "no interrupt");
            return l.ok = false, l;
        }
        Node* const srs = a.child(n, "_SRS");
        if (srs && set(srs, l.irq)) return l;
        problem(n, "cannot be set");
        return l.ok = false, l;
    }

    const Link* link(Node* n) {
        for (const Link& l : links) if (l.node == n) return &l;
        if (!links.push(resolve(n))) return full = true, nullptr;
        return &links.back();
    }

    void table(Node* prt, uint32_t bus) {
        const Ptr t = a.eval(prt);
        if (!t || t->type != Type::kPkg) return problem(prt, "no routing table");
        for (size_t i = 0; i < t->items.size() && !full; ++i) {
            a.clear_error(); // a link that cannot be set takes only its own entries with it
            const Ptr e = item(t, i), adr = item(e, 0), pin = item(e, 1), source = item(e, 2), index = item(e, 3);
            if (!adr || !pin || !source || !index || adr->type != Type::kInt || pin->type != Type::kInt || pin->num > 3 || index->type != Type::kInt) {
                problem(prt, "wrong entry");
                continue;
            }
            abi::PciIrqRoute r{static_cast<uint32_t>(index->num), static_cast<uint8_t>(bus), static_cast<uint8_t>(adr->num >> 16 & 31),
                               static_cast<uint8_t>(pin->num + 1), abi::kPciIrqLevel | abi::kPciIrqLow};
            if (source->type == Type::kDevice) {
                const Link* const l = index->num ? nullptr : link(source->scope);
                if (!l || !l->ok) continue;
                r.line = static_cast<uint32_t>(l->irq.base);
                r.flags = static_cast<uint8_t>((l->irq.level ? abi::kPciIrqLevel : 0) | (l->irq.low ? abi::kPciIrqLow : 0));
            } else if (source->type != Type::kInt || source->num) {
                problem(prt, "unknown source");
                continue;
            }
            full |= !routes.push(r);
        }
    }

    bool config(uint64_t addr, uint64_t* v) { return m.access(m.ctx, kPciConfig, addr, 1, false, v); }

    void bus(Node* n, uint32_t number, uint32_t depth) {
        if (Node* const prt = a.child(n, "_PRT")) table(prt, number);
        for (Node* c = n->child; c && depth < 32 && !full; c = c->next) {
            uint64_t adr = 0, type = 0, below = 0;
            Node* const at = c->obj->type == Type::kDevice ? a.child(c, "_ADR") : nullptr;
            if (!at || !a.eval_int(at, &adr) || adr >> 16 > 31 || (adr & 0xFFFF) > 7) continue;
            const uint64_t fn = static_cast<uint64_t>(number) << 24 | (adr >> 16) << 19 | (adr & 7) << 16;
            if (!config(fn + 0x0E, &type) || (type & 0x7F) != 1 || !config(fn + 0x19, &below) || below <= number) continue;
            bus(c, static_cast<uint32_t>(below), depth + 1);
        }
    }
};

} // namespace

bool pci_routes(Aml& a, const Machine& m, usr::Vec<abi::PciIrqRoute>& routes, Text& log) {
    Router r{a, m, routes, log};
    each_device(a, a.root(), [&](Node* n, uint32_t) {
        if (r.full || (!has_id(a, n, "PNP0A03") && !has_id(a, n, "PNP0A08"))) return;
        uint64_t seg = 0, number = 0;
        if (Node* const s = a.child(n, "_SEG"); s && a.eval_int(s, &seg) && seg) return;
        if (Node* const b = a.child(n, "_BBN")) (void)a.eval_int(b, &number);
        r.bus(n, static_cast<uint32_t>(number & 0xFF), 0);
    });
    return !r.full;
}

} // namespace acpi
