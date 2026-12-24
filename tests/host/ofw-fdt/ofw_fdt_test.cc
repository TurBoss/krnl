// Open Firmware / Sun PROM v2 flattener (hal/common/ofw_fdt.h) against synthetic device trees
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "hal/common/ofw_claim.h"
#include "hal/common/ofw_fdt.h"

namespace {

int g_checks = 0, g_fails = 0;

void check(bool ok, const std::string& what) {
    ++g_checks;
    if (!ok) {
        ++g_fails;
        std::printf("FAIL: %s\n", what.c_str());
    }
}

struct Prop {
    std::string name;
    std::vector<uint8_t> val;
    bool no_len = false;    // getproplen answers -1
    bool get_fails = false; // getprop answers -1
};

struct Node {
    std::string name, unit;
    std::vector<Prop> props;
    std::vector<int> kids;
    int parent = -1;
};

struct Tree {
    std::vector<Node> n;
    int add(int parent, const std::string& name, const std::string& unit = "") {
        Node x;
        x.name = name, x.unit = unit, x.parent = parent;
        std::vector<uint8_t> v(name.begin(), name.end());
        v.push_back(0);
        x.props.push_back({"name", v});
        n.push_back(x);
        const int id = static_cast<int>(n.size()) - 1;
        if (parent >= 0) n[parent].kids.push_back(id);
        return id;
    }
    void prop(int id, const std::string& name, std::vector<uint8_t> v) { n[id].props.push_back({name, std::move(v)}); }
    std::string base(int id) const { return n[id].unit.empty() ? n[id].name : n[id].name + "@" + n[id].unit; }
    std::string path(int id) const {
        if (n[id].parent < 0) return "/";
        return (n[id].parent == 0 ? std::string() : path(n[id].parent)) + "/" + base(id);
    }
    int peer(int id) const {
        const int p = n[id].parent;
        if (p < 0) return -1;
        const auto& k = n[p].kids;
        for (size_t i = 0; i + 1 < k.size(); ++i)
            if (k[i] == id) return k[i + 1];
        return -1;
    }
    const Prop* find(int id, const char* name) const {
        for (const auto& p : n[id].props)
            if (p.name == name) return &p;
        return nullptr;
    }
};

const Tree* g_tree = nullptr;

// Memory Open Firmware hands out for claim: a stack in g_arena, exact claims refused
std::vector<uint8_t>* g_arena = nullptr;
uint64_t g_top = 0;
uint64_t arena() { return reinterpret_cast<uint64_t>(g_arena->data()); }

// IEEE 1275 client interface over g_tree; phandle = index + 1, cells 64-bit as on SPARC64
void of_call(uint64_t* a) {
    const Tree& t = *g_tree;
    const std::string svc = reinterpret_cast<const char*>(a[0]);
    const auto node = [](uint64_t ph) { return static_cast<int>(static_cast<int32_t>(ph)) - 1; };
    const auto ret = [](int64_t v) { return static_cast<uint64_t>(v); };
    if (svc == "finddevice") {
        a[4] = t.n.empty() ? ret(-1) : 1;
    } else if (svc == "child") {
        const int id = node(a[3]);
        a[4] = t.n[id].kids.empty() ? 0 : t.n[id].kids[0] + 1;
    } else if (svc == "peer") {
        const int p = t.peer(node(a[3]));
        a[4] = p < 0 ? 0 : p + 1;
    } else if (svc == "package-to-path") {
        const std::string p = t.path(node(a[3]));
        const size_t len = a[5];
        std::memcpy(reinterpret_cast<char*>(a[4]), p.data(), p.size() < len ? p.size() : len);
        a[6] = p.size();
    } else if (svc == "nextprop") {
        const int id = node(a[3]);
        const char* prev = reinterpret_cast<const char*>(a[4]);
        auto* out = reinterpret_cast<char*>(a[5]);
        const auto& ps = t.n[id].props;
        size_t i = 0;
        if (prev[0]) {
            while (i < ps.size() && ps[i].name != prev) ++i;
            if (i == ps.size()) {
                a[6] = ret(-1);
                return;
            }
            ++i;
        }
        if (i == ps.size()) {
            out[0] = 0;
            a[6] = 0;
            return;
        }
        if (ps[i].name.size() >= hal::ofw::kPropNameBuf) {
            a[6] = ret(-1);
            return;
        }
        std::strcpy(out, ps[i].name.c_str());
        a[6] = 1;
    } else if (svc == "getproplen") {
        const Prop* p = t.find(node(a[3]), reinterpret_cast<const char*>(a[4]));
        a[5] = (!p || p->no_len) ? ret(-1) : p->val.size();
    } else if (svc == "getprop") {
        const Prop* p = t.find(node(a[3]), reinterpret_cast<const char*>(a[4]));
        if (!p || p->get_fails) {
            a[7] = ret(-1);
            return;
        }
        const size_t n = p->val.size() < a[6] ? p->val.size() : a[6];
        std::memcpy(reinterpret_cast<void*>(a[5]), p->val.data(), n);
        a[7] = p->val.size();
    } else if (svc == "claim") {
        const uint64_t at = (g_top + 4095u) & ~uint64_t{4095};
        if (!g_arena || a[5] == 0 || at + a[4] > g_arena->size()) {
            a[6] = ret(-1);
            return;
        }
        g_top = at + a[4];
        a[6] = arena() + at;
    } else if (svc == "release") {
        if (a[3] + a[4] == arena() + g_top) g_top = a[3] - arena();
    } else {
        a[a[1] + 3] = ret(-1);
    }
}

// Sun PROM v2 node ops over g_tree; node = index + 1, 0 ends a list
int32_t v2_next(int32_t nd) {
    if (nd == 0) return g_tree->n.empty() ? 0 : 1;
    const int p = g_tree->peer(nd - 1);
    return p < 0 ? 0 : p + 1;
}
int32_t v2_child(int32_t nd) {
    const auto& k = g_tree->n[nd - 1].kids;
    return k.empty() ? 0 : k[0] + 1;
}
int32_t v2_proplen(int32_t nd, const char* name) {
    const Prop* p = g_tree->find(nd - 1, name);
    return (!p || p->no_len) ? -1 : static_cast<int32_t>(p->val.size());
}
int32_t v2_getprop(int32_t nd, const char* name, char* out) {
    const Prop* p = g_tree->find(nd - 1, name);
    if (!p || p->get_fails) return -1;
    std::memcpy(out, p->val.data(), p->val.size());
    return static_cast<int32_t>(p->val.size());
}
const char* v2_nextprop(int32_t nd, const char* prev) {
    const auto& ps = g_tree->n[nd - 1].props;
    size_t i = 0;
    if (prev[0]) {
        while (i < ps.size() && ps[i].name != prev) ++i;
        if (i == ps.size()) return nullptr;
        ++i;
    }
    return i == ps.size() ? "" : ps[i].name.c_str();
}
const hal::ofw::SunPromNodeOps kV2Ops = {v2_next, v2_child, v2_proplen, v2_getprop, nullptr, v2_nextprop};

uint32_t be32(const uint8_t* p) { return uint32_t{p[0]} << 24 | uint32_t{p[1]} << 16 | uint32_t{p[2]} << 8 | p[3]; }

bool skipped(const Prop& p) { return p.no_len || p.get_fails; }

// Parses the blob and compares it with the tree: every node and its name, every property that getproplen and getprop
// give, in order and complete
bool same_tree(const std::vector<uint8_t>& blob, uint32_t size, const Tree& t, bool v2, std::string& why) {
    if (size < 40 || be32(&blob[0]) != hal::fdt::kMagic || be32(&blob[4]) != size) return why = "header", false;
    const uint32_t off_st = be32(&blob[8]), off_str = be32(&blob[12]), str_len = be32(&blob[32]), st_len = be32(&blob[36]);
    if (off_st + st_len != off_str || off_str + str_len > size) return why = "layout", false;
    size_t pos = off_st;
    auto tok = [&]() {
        const uint32_t v = be32(&blob[pos]);
        pos += 4;
        return v;
    };
    auto str = [&](uint32_t off) { return std::string(reinterpret_cast<const char*>(&blob[off_str + off])); };
    std::vector<int> stack;
    std::vector<size_t> next_kid;
    for (;;) {
        if (pos + 4 > off_str) return why = "struct runs out", false;
        const uint32_t k = tok();
        if (k == hal::fdt::kTokBeginNode) {
            const std::string name(reinterpret_cast<const char*>(&blob[pos]));
            pos += (name.size() + 4) & ~size_t{3};
            int id = 0;
            if (stack.empty()) {
                if (!name.empty()) return why = "root name", false;
            } else {
                const int p = stack.back();
                if (next_kid.back() >= t.n[p].kids.size()) return why = "extra node under " + t.path(p), false;
                id = t.n[p].kids[next_kid.back()++];
                const std::string want = v2 ? t.n[id].name : t.base(id);
                if (name != want) return why = "node name " + name + " for " + want, false;
            }
            stack.push_back(id);
            next_kid.push_back(0);
            size_t pi = 0;
            const auto& ps = t.n[id].props;
            while (be32(&blob[pos]) == hal::fdt::kTokProp) {
                pos += 4;
                const uint32_t len = tok(), nameoff = tok();
                while (pi < ps.size() && skipped(ps[pi])) ++pi;
                if (pi == ps.size()) return why = "extra property in " + t.path(id), false;
                const Prop& p = ps[pi++];
                if (str(nameoff) != p.name) return why = "property " + str(nameoff) + " for " + p.name, false;
                if (len != p.val.size() || (len && std::memcmp(&blob[pos], p.val.data(), len)))
                    return why = "value of " + t.path(id) + " " + p.name, false;
                pos += (len + 3) & ~size_t{3};
            }
            while (pi < ps.size() && skipped(ps[pi])) ++pi;
            if (pi != ps.size()) return why = "missing property " + ps[pi].name + " in " + t.path(id), false;
        } else if (k == hal::fdt::kTokEndNode) {
            if (stack.empty()) return why = "unbalanced", false;
            if (next_kid.back() != t.n[stack.back()].kids.size())
                return why = "missing node under " + t.path(stack.back()), false;
            stack.pop_back();
            next_kid.pop_back();
        } else if (k == hal::fdt::kTokEnd) {
            if (!stack.empty() || pos != off_str) return why = "end", false;
            return true;
        } else {
            return why = "token", false;
        }
    }
}

uint32_t flatten(const Tree& t, std::vector<uint8_t>& buf, bool v2) {
    g_tree = &t;
    return v2 ? hal::ofw::flatten_prom_v2_to_fdt(buf.data(), buf.size(), &kV2Ops)
              : hal::ofw::flatten_to_fdt<uint64_t>(buf.data(), buf.size(), of_call);
}

// Flattens into a generous buffer and checks the result; then every smaller buffer has to fail as a whole and every
// one that fits has to give the same bytes
void run(const std::string& name, const Tree& t, bool v2, bool sweep) {
    const std::string what = name + (v2 ? " (PROM v2)" : " (IEEE 1275)");
    std::vector<uint8_t> big(4u << 20, 0xa5);
    const uint32_t n = flatten(t, big, v2);
    std::string why = "no blob";
    check(n && same_tree(big, n, t, v2, why), what + ": " + why);
    if (!n || !sweep) return;
    size_t lo = 0, hi = big.size();
    while (lo + 1 < hi) {
        const size_t mid = (lo + hi) / 2;
        std::vector<uint8_t> b(mid, 0x5a);
        (flatten(t, b, v2) ? hi : lo) = mid;
    }
    bool partial = false, unstable = false;
    for (size_t cap = hi > 300 ? hi - 300 : 0; cap < hi + 300; ++cap) {
        std::vector<uint8_t> b(cap, 0x3c);
        const uint32_t m = flatten(t, b, v2);
        if (cap < hi && m) partial = true;
        if (cap >= hi && (m != n || std::memcmp(b.data(), big.data(), n))) unstable = true;
    }
    check(!partial, what + ": a smaller buffer fails as a whole");
    check(!unstable, what + ": every buffer that fits gives the same blob");
    // Beyond the blob: the node stack, and on IEEE 1275 the whole path of the node, read in place
    size_t path = 0;
    for (size_t i = 1; i < t.n.size() && !v2; ++i)
        if (t.path(static_cast<int>(i)).size() + 1u > path) path = t.path(static_cast<int>(i)).size() + 1u;
    check(hi <= size_t{n} + 4u * 64u + path + 8u,
          what + ": needs the blob, the node stack and a path only (" + std::to_string(hi) + " for " + std::to_string(n) + ")");
}

std::vector<uint8_t> bytes(size_t n, uint8_t seed) {
    std::vector<uint8_t> v(n);
    for (size_t i = 0; i < n; ++i) v[i] = static_cast<uint8_t>(seed + i * 7u + (i >> 8));
    return v;
}

Tree mac_like() {
    Tree t;
    const int root = t.add(-1, "device-tree");
    t.prop(root, "compatible", {'P', 'o', 'w', 'e', 'r', 'M', 'a', 'c', '3', ',', '1', 0});
    t.prop(root, "#address-cells", {0, 0, 0, 1});
    const int cpus = t.add(root, "cpus");
    t.add(cpus, "PowerPC,G4", "0");
    const int pci = t.add(root, "pci", "f2000000");
    t.prop(pci, "reg", bytes(8, 1));
    const int mio = t.add(pci, "mac-io", "c");
    t.add(mio, "escc", "13000");
    t.add(mio, "ata-3", "20000");
    const int uni = t.add(root, "uni-n", "f8000000");
    t.prop(uni, "device-rev", {0, 0, 0, 7});
    t.add(root, "chosen");
    return t;
}

void cases() {
    for (int v2 = 0; v2 < 2; ++v2) {
        run("small tree", mac_like(), v2, true);

        // A property far beyond the old 1 KiB buffer, between others
        Tree l = mac_like();
        l.prop(4, "ndrv", bytes(70000, 3));
        l.prop(4, "after", {1, 2, 3});
        run("70000-byte property", l, v2, true);

        // Properties that getproplen or getprop refuse are left out, the others stay
        Tree f = mac_like();
        f.prop(2, "nolen", {1});
        f.n[2].props.back().no_len = true;
        f.prop(2, "fails", {1, 2});
        f.n[2].props.back().get_fails = true;
        f.prop(2, "empty", {});
        f.prop(2, "kept", {9});
        run("refused properties", f, v2, true);

        // Deeper than the old 16 levels, with a path far over the old 256 bytes
        Tree d = mac_like();
        int at = 0;
        for (int i = 0; i < 60; ++i) at = d.add(at, "bridge-level-" + std::to_string(i), std::to_string(i * 4096));
        d.prop(at, "leaf", {0xde, 0xad});
        run("60 levels", d, v2, true);

        // More than 128 properties in one node and more than 8 KiB of names
        Tree p = mac_like();
        const int many = p.add(0, "many-props");
        for (int i = 0; i < 700; ++i) {
            char name[32];
            std::snprintf(name, sizeof(name), "property-%04d-abcdefghijk", i);
            p.prop(many, name, bytes(static_cast<size_t>(i % 13), static_cast<uint8_t>(i)));
        }
        run("700 properties", p, v2, true);

        Tree w = mac_like();
        for (int i = 0; i < 400; ++i) {
            const int c = w.add(3, "dev", std::to_string(i));
            w.prop(c, "reg", bytes(16, static_cast<uint8_t>(i)));
        }
        run("400 peers", w, v2, false);
    }

    // Claimed buffers: doubled past 8 MiB while Open Firmware has memory, released when too small
    {
        Tree h = mac_like();
        h.prop(4, "huge", bytes(9u << 20, 5));
        g_tree = &h;
        // Open Firmware's memory, the range's size
        for (const auto [mib, range_mib] : {std::pair{32u, 32u}, {12u, 12u}, {12u, 32u}}) {
            std::vector<uint8_t> mem(size_t{mib} << 20);
            g_arena = &mem, g_top = 0;
            const hal::ofw::ClaimRange r{arena(), arena() + (uint64_t{range_mib} << 20), 0, 0};
            const hal::ofw::ClaimedTree c = hal::ofw::flatten_claimed<uint64_t>(of_call, hal::ofw::kNoClaim, r);
            const std::string what =
                "9 MiB property, " + std::to_string(mib) + " MiB to claim in " + std::to_string(range_mib) + " MiB";
            if (mib == 32) {
                std::vector<uint8_t> blob(c.size);
                if (c.size) std::memcpy(blob.data(), reinterpret_cast<const void*>(c.base), c.size);
                std::string why;
                check(c.size > (8u << 20) && c.base == arena() && c.cap == (16u << 20) && c.tried == c.cap &&
                          g_top == c.cap && same_tree(blob, c.size, h, false, why),
                      what + ": fits in 16 MiB " + why);
            } else if (range_mib == 32) {
                check(!c.size && c.tried == (16u << 20) && g_top == 0, what + ": the 16 MiB claim fails, nothing left claimed");
            } else {
                check(!c.size && c.tried == (8u << 20) && g_top == 0, what + ": 16 MiB outgrows the range, nothing left claimed");
            }
            g_arena = nullptr;
        }
        Tree s = mac_like();
        g_tree = &s;
        std::vector<uint8_t> mem(1u << 20);
        g_arena = &mem, g_top = 0;
        const hal::ofw::ClaimRange r{arena(), arena() + mem.size(), 0, 0};
        hal::ofw::ClaimedTree c = hal::ofw::flatten_claimed<uint64_t>(of_call, hal::ofw::kNoClaim, r);
        check(c.size && c.cap == (64u << 10) && c.tried == c.cap, "small tree: the first buffer");
        const hal::ofw::ClaimRange tight{arena(), arena() + (32u << 10), 0, 0};
        g_top = 0;
        c = hal::ofw::flatten_claimed<uint64_t>(of_call, hal::ofw::kNoClaim, tight);
        check(!c.size && !c.tried && g_top == 0, "range below the first buffer: nothing claimed");
        g_arena = nullptr;
    }

    Tree e;
    std::vector<uint8_t> b(4096);
    check(flatten(e, b, false) == 0 && flatten(e, b, true) == 0, "no root: no blob");
    const Tree t = mac_like();
    std::vector<uint8_t> tiny(40);
    check(flatten(t, tiny, false) == 0 && flatten(t, tiny, true) == 0, "buffer below the header: no blob");
}

} // namespace

int main() {
    cases();
    std::printf("%s: %d checks, %d failed\n", g_fails ? "FAIL" : "PASS", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
