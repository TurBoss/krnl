// AML interpreter: terms, objects and control flow
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "acpi/core/aml.h"
#include "acpi/core/aml_util.h"

namespace acpi {

namespace {

constexpr uint32_t seg4(const char* s) {
    uint32_t v = 0;
    for (uint32_t i = 0, end = 0; i < 4; ++i) {
        if (!end && !s[i]) end = 1;
        v |= static_cast<uint32_t>(static_cast<uint8_t>(end ? '_' : s[i])) << (8 * i);
    }
    return v;
}

constexpr bool name_start(uint8_t b) {
    return b == '\\' || b == '^' || b == '_' || b == 0x2E || b == 0x2F || (b >= 'A' && b <= 'Z');
}

bool is_container(Type t) {
    return t == Type::kDevice || t == Type::kProcessor || t == Type::kPower || t == Type::kThermal || t == Type::kScope ||
           t == Type::kMethod;
}

constexpr uint8_t kNativeOsi = 1;

// Systems that firmware may ask for; the newest one it knows selects its current code path.
constexpr const char* kOsi[] = {
    "Windows 2000", "Windows 2001", "Windows 2001 SP1", "Windows 2001 SP2", "Windows 2001.1", "Windows 2006", "Windows 2006.1",
    "Windows 2006 SP1", "Windows 2006 SP2", "Windows 2009", "Windows 2012", "Windows 2013", "Windows 2015", "Windows 2016",
    "Windows 2017", "Windows 2017.2", "Windows 2018", "Windows 2018.2", "Windows 2019", "Windows 2020", "Windows 2021",
    "Windows 2022", "Module Device", "Processor Device", "3.0 _SCP Extensions", "Processor Aggregator Device",
};

bool same(const usr::Vec<uint8_t>& s, const char* k) {
    size_t n = 0;
    while (n < s.size() && k[n] && static_cast<uint8_t>(k[n]) == s[n]) ++n;
    return n == s.size() && !k[n];
}

// Macs turn Thunderbolt off for any other system, and their paths for Windows are not meant for this one.
bool osi(const usr::Vec<uint8_t>& s, bool mac) {
    if (mac) return same(s, "Darwin");
    for (const char* k : kOsi) if (same(s, k)) return true;
    return false;
}

} // namespace

Ptr::Ptr(const Ptr& p) : o_(p.o_) {
    if (o_) ++o_->refs;
}

Ptr::~Ptr() {
    if (o_ && !--o_->refs) usr::destroy(o_);
}

void Obj::drop_items() {
    for (Obj* o : items) Ptr{o};
    items.clear();
}

// --- Objects ---

bool Aml::fail(const char* why) {
    if (!err_) err_ = why;
    return false;
}

Ptr Aml::make(Type t) {
    Ptr o(usr::make<Obj>());
    if (!o) fail("out of memory");
    else o->type = t;
    return o;
}

Ptr Aml::make_int(uint64_t v) {
    Ptr o = make(Type::kInt);
    if (o) o->num = mask(v);
    return o;
}

Ptr Aml::make_buf(const void* data, size_t n) {
    Ptr o = make(Type::kBuf);
    if (o && !o->bytes.append(static_cast<const uint8_t*>(data), n)) fail("out of memory");
    return o;
}

Ptr Aml::reference(const Ptr& to) {
    Ptr o = make(Type::kRef);
    if (o) o->target = to;
    return o;
}

bool Aml::copy_into(Obj& dst, const Obj& src) {
    const Nest nest(*this);
    if (!nest.ok()) return false;
    if (&dst == &src) return true;
    usr::Vec<Obj*> items;
    for (Obj* i : src.items) {
        ++i->refs;
        Ptr item(i);
        if (i->type != Type::kName && i->type != Type::kRef) item = own(item);
        if (!item || !items.push(item.get())) return fail("out of memory");
        ++item->refs;
    }
    if (!dst.bytes.copy_from(src.bytes)) return fail("out of memory");
    dst.drop_items();
    dst.items = static_cast<usr::Vec<Obj*>&&>(items);
    dst.type = src.type, dst.args = src.args, dst.update = src.update, dst.locked = src.locked, dst.bits = src.bits;
    dst.num = src.num, dst.len = src.len, dst.code = src.code, dst.scope = src.scope;
    dst.target = src.target, dst.index = src.index, dst.index_value = src.index_value;
    return true;
}

// An object of its own: a temporary as it is, else a copy.
Ptr Aml::own(const Ptr& v) {
    if (!v || v->refs == 1) return v;
    Ptr o = make(Type::kNone);
    if (o && !copy_into(*o, *v)) return {};
    return o;
}

Ptr Aml::value(const Ptr& v) {
    if (err_ || !v) return {};
    if (v->type == Type::kField || v->type == Type::kBufField) return read_field(*v);
    if (v->type != Type::kName) return v;
    Cur c{v->bytes.begin(), v->bytes.end()};
    Name n;
    if (!name(c, n)) return {};
    const Node* node = lookup(n, v->scope);
    if (!node) return v;
    const Nest nest(*this);
    return nest.ok() ? value(node->obj) : Ptr();
}

Ptr Aml::follow(const Ptr& v) {
    Ptr p = v;
    while (!err_ && p && p->type == Type::kRef && ++steps_ < kMaxSteps) {
        const Ptr to = p->target;
        if (!p->args) {
            p = value(to);
        } else if (to->type == Type::kPkg) {
            if (p->num >= to->items.size()) return fail("index"), Ptr();
            Obj* const item = to->items[static_cast<size_t>(p->num)];
            ++item->refs;
            p = value(Ptr(item));
        } else {
            if (p->num >= to->bytes.size()) return fail("index"), Ptr();
            p = make_int(to->bytes[static_cast<size_t>(p->num)]);
        }
    }
    return p;
}

uint64_t Aml::to_int(const Ptr& v) {
    const Ptr o = follow(value(v));
    if (err_) return 0;
    if (!o) return fail("no value"), 0;
    if (o->type == Type::kInt) return mask(o->num);
    uint64_t r = 0;
    if (o->type == Type::kBuf) {
        for (size_t i = 0; i < o->bytes.size() && i < int_bytes(); ++i) r |= static_cast<uint64_t>(o->bytes[i]) << (8 * i);
        return r;
    }
    if (o->type != Type::kStr) return fail("not a number"), 0;
    for (const uint8_t b : o->bytes) {
        const int d = digit(b);
        if (d < 0) break;
        r = r << 4 | static_cast<uint64_t>(d);
    }
    return mask(r);
}

void Aml::assign(Obj& dst, const Ptr& v) {
    if (err_) return;
    if (!v) return (void)fail("no value");
    switch (dst.type) {
    case Type::kField:
    case Type::kBufField:
        return write_field(dst, v);
    case Type::kInt: {
        const uint64_t n = to_int(v);
        if (!err_) dst.num = n;
        return;
    }
    case Type::kStr:
        if (const Ptr s = to_str(v); s && !dst.bytes.copy_from(s->bytes)) fail("out of memory");
        return;
    case Type::kBuf: {
        const Ptr b = to_buf(v);
        if (!b) return;
        const size_t len = dst.bytes.size() ? dst.bytes.size() : b->bytes.size(); // a buffer keeps its length
        if (!dst.bytes.copy_from(b->bytes) || !dst.bytes.resize(len)) fail("out of memory");
        return;
    }
    default:
        copy_into(dst, *v);
    }
}

void Aml::store(const Ptr& v, const Target& t) {
    if (err_ || (!t.slot && !t.obj)) return;
    if (!v) return (void)fail("no value");
    Ptr dst = t.slot ? *t.slot : t.obj;
    if (t.slot && !(t.arg && dst && dst->type == Type::kRef)) {
        *t.slot = own(v);
        return;
    }
    if (dst->type != Type::kRef) return assign(*dst, v);
    const Ptr to = dst->target;
    const size_t i = static_cast<size_t>(dst->num);
    if (!dst->args) {
        // Through a reference in an argument, only fields keep their type.
        if (t.slot && to->type != Type::kField && to->type != Type::kBufField) copy_into(*to, *v);
        else assign(*to, v);
        return;
    }
    if (to->type == Type::kPkg) {
        if (dst->num >= to->items.size()) return (void)fail("index");
        Ptr item = own(v);
        if (!item) return;
        Ptr old(to->items[i]);
        to->items[i] = item.get();
        ++item->refs;
    } else {
        if (dst->num >= to->bytes.size()) return (void)fail("index");
        to->bytes[i] = static_cast<uint8_t>(to_int(v));
    }
}

// --- Code and names ---

uint8_t Aml::u8(Cur& c) {
    if (c.p < c.end) return *c.p++;
    fail("code ends early");
    return 0;
}

uint64_t Aml::le(Cur& c, uint32_t n) {
    uint64_t v = 0;
    for (uint32_t i = 0; i < n; ++i) v |= static_cast<uint64_t>(u8(c)) << (8 * i);
    return v;
}

uint32_t Aml::pkg_len(Cur& c) {
    const uint8_t b = u8(c);
    const uint32_t more = b >> 6;
    if (!more) return b & 0x3F;
    uint32_t v = b & 0x0F;
    for (uint32_t i = 0; i < more; ++i) v |= static_cast<uint32_t>(u8(c)) << (4 + 8 * i);
    return v;
}

// Skips a package and returns what is in it.
Aml::Cur Aml::pkg(Cur& c) {
    const uint8_t* const start = c.p;
    const uint32_t n = pkg_len(c);
    if (err_ || n < static_cast<size_t>(c.p - start) || n > static_cast<size_t>(c.end - start)) {
        fail("package length");
        return {c.end, c.end};
    }
    const Cur body{c.p, start + n};
    c.p = body.end;
    return body;
}

bool Aml::name(Cur& c, Name& n) {
    if (c.p < c.end && *c.p == '\\') n.root = true, ++c.p;
    while (c.p < c.end && *c.p == '^') ++n.up, ++c.p;
    const uint8_t b = u8(c);
    if (b == 0x2E) n.count = 2;
    else if (b == 0x2F) n.count = u8(c);
    else if (b) n.count = 1, --c.p;
    if (err_ || static_cast<size_t>(c.end - c.p) < size_t{4} * n.count) return fail("name");
    n.segs = c.p;
    c.p += size_t{4} * n.count;
    return true;
}

Node* Aml::child_of(const Node* n, uint32_t seg) const {
    for (Node* k = n->child; k; k = k->next) if (k->name == seg) return k;
    return nullptr;
}

// The node of the first count parts, without a search towards the root.
Node* Aml::walk(const Name& n, Node* scope, uint32_t count) const {
    Node* at = n.root ? root_ : scope;
    for (uint32_t i = 0; i < n.up && at; ++i) at = at->parent;
    for (uint32_t i = 0; i < count && at; ++i) at = child_of(at, get32(n.segs + size_t{4} * i));
    return at;
}

Node* Aml::lookup(const Name& n, Node* scope) const {
    if (n.count != 1 || n.root || n.up) return walk(n, scope, n.count);
    for (const Node* s = scope; s; s = s->parent) if (Node* const k = child_of(s, get32(n.segs))) return k;
    return nullptr;
}

Node* Aml::named(Cur& c, Frame& f) {
    Name n;
    if (!name(c, n)) return nullptr;
    Node* const node = lookup(n, f.scope);
    if (!node) {
        if (n.count && !err_) for (uint32_t i = 0; i < 4; ++i) err_name_[i] = static_cast<char>(n.segs[4 * (n.count - 1) + i]), err_name_[4] = 0;
        fail("no such object");
    }
    return node;
}

Node* Aml::add(Node* parent, uint32_t seg, const Ptr& obj) {
    Node* const n = usr::make<Node>();
    if (!n) return fail("out of memory"), nullptr;
    n->name = seg, n->parent = parent, n->obj = obj;
    Node** at = &parent->child;
    while (*at) at = &(*at)->next;
    return *at = n;
}

Node* Aml::define(Frame& f, Node* parent, uint32_t seg, const Ptr& obj) {
    if (err_ || !obj) return nullptr;
    Node* n = child_of(parent, seg);
    if (n) {
        n->obj = obj;
    } else {
        n = add(parent, seg, obj);
        if (n && f.method && !f.made.push(n)) fail("out of memory");
    }
    if (n && is_container(obj->type)) obj->scope = n;
    return n;
}

Node* Aml::create(Cur& c, Frame& f, const Ptr& obj) {
    Name n;
    if (!name(c, n)) return nullptr;
    Node* const parent = n.count ? walk(n, f.scope, n.count - 1) : nullptr;
    if (!parent) return fail("no place for the object"), nullptr;
    return define(f, parent, get32(n.segs + size_t{4} * (n.count - 1)), obj);
}

void Aml::free_tree(Node* n) {
    while (n) {
        Node* const next = n->next;
        free_tree(n->child);
        usr::destroy(n);
        n = next;
    }
}

void Aml::retire(Node* n) {
    for (Node** at = &n->parent->child; *at; at = &(*at)->next) {
        if (*at != n) continue;
        *at = n->next;
        break;
    }
    n->next = nullptr;
    if (!n->child && !is_container(n->obj->type)) usr::destroy(n);
    else if (!retired_.push(n)) fail("out of memory");
}

Node* Aml::child(const Node* n, const char* s) const { return n ? child_of(n, seg4(s)) : nullptr; }

Node* Aml::find(const char* path, Node* scope) {
    Node* at = scope ? scope : root_;
    if (*path == '\\') at = root_, ++path;
    for (; *path == '^' && at; ++path) at = at->parent;
    bool first = true;
    while (*path && at) {
        char s[5]{};
        for (uint32_t i = 0; *path && *path != '.'; ++path) if (i < 4) s[i++] = *path;
        if (*path == '.') ++path, first = false;
        Node* k = child_of(at, seg4(s));
        for (Node* up = at; first && !*path && !k && scope && up; up = up->parent) k = child_of(up, seg4(s));
        at = k;
    }
    return at;
}

// --- Statements ---

Aml::~Aml() {
    for (Node* n : retired_) free_tree(n);
    free_tree(root_);
    for (uint8_t* t : tables_) usr::free(t);
}

bool Aml::init(bool mac) {
    mac_ = mac;
    const Ptr scope = make(Type::kScope);
    if (!scope || !(root_ = usr::make<Node>())) return fail("out of memory");
    root_->obj = scope, scope->scope = root_;
    static constexpr const char* kScopes[] = {"_SB_", "_GPE", "_PR_", "_SI_", "_TZ_"};
    for (const char* const s : kScopes) {
        Ptr o = make(Type::kScope);
        if (Node* const n = o ? add(root_, seg4(s), o) : nullptr) o->scope = n;
    }
    const Ptr os = make(Type::kStr), ask = make(Type::kMethod), gl = make(Type::kMutex), rev = make_int(2);
    if (err_) return false;
    constexpr char kOs[] = "Microsoft Windows NT";
    if (!os->bytes.append(reinterpret_cast<const uint8_t*>(kOs), sizeof(kOs) - 1)) return fail("out of memory");
    ask->args = 1, ask->update = kNativeOsi;
    gl->locked = true;
    add(root_, seg4("_OS_"), os);
    add(root_, seg4("_REV"), rev);
    add(root_, seg4("_GL_"), gl);
    if (Node* const n = add(root_, seg4("_OSI"), ask)) ask->scope = n;
    return !err_;
}

bool Aml::load(const uint8_t* t, size_t len) {
    if (len < 36 || get32(t + 4) < 36 || get32(t + 4) > len) return fail("table length");
    if (first_) wide_ = t[8] >= 2, first_ = false;
    err_ = nullptr, err_name_[0] = 0, steps_ = 0;
    Frame f;
    f.scope = root_;
    run({t + 36, t + get32(t + 4)}, f);
    return !err_;
}

Aml::Flow Aml::run(Cur c, Frame& f) {
    const Nest nest(*this);
    if (!nest.ok()) return Flow::kReturn;
    const char* skipped = nullptr;
    while (c.p < c.end) {
        const uint8_t op = *c.p, sub = c.end - c.p > 1 ? c.p[1] : 0;
        const bool sized = op == 0x10 || op == 0xA0 || op == 0xA2 || (op == 0x5B && sub >= 0x81 && sub <= 0x87);
        const Flow flow = statement(c, f);
        if (err_) {
            // While a table loads, a failed block does not take the rest of the table with it.
            if (f.method || !sized || steps_ >= kMaxSteps) return Flow::kReturn;
            skipped = err_, err_ = nullptr;
        } else if (flow != Flow::kNext) {
            return flow;
        }
    }
    if (skipped) err_ = skipped;
    return Flow::kNext;
}

Aml::Flow Aml::run_in(Cur c, Frame& f, Node* scope) {
    if (err_ || !scope) return Flow::kNext;
    Node* const outer = f.scope;
    f.scope = scope;
    const Flow flow = run(c, f);
    f.scope = outer;
    return flow;
}

Aml::Flow Aml::statement(Cur& c, Frame& f) {
    const uint8_t op = *c.p;
    switch (op) {
    case 0x10: { // Scope
        ++c.p;
        Cur body = pkg(c);
        Node* const n = err_ ? nullptr : named(body, f);
        return run_in(body, f, n);
    }
    case 0x5B: {
        const uint8_t sub = c.end - c.p > 1 ? c.p[1] : 0;
        if (sub < 0x82 || sub > 0x85) break;
        c.p += 2;
        Cur body = pkg(c);
        const Ptr o = make(sub == 0x82 ? Type::kDevice : sub == 0x83 ? Type::kProcessor : sub == 0x84 ? Type::kPower : Type::kThermal);
        Node* const n = err_ ? nullptr : create(body, f, o);
        if (!n) return Flow::kNext;
        if (sub == 0x83) o->num = u8(body), o->len = le(body, 4), o->bits = u8(body);
        if (sub == 0x84) (void)le(body, 3);
        return run_in(body, f, n);
    }
    case 0xA0: { // If
        ++c.p;
        Cur yes = pkg(c), no{c.end, c.end};
        if (!err_ && c.p < c.end && *c.p == 0xA1) ++c.p, no = pkg(c);
        const bool take = !err_ && integer(yes, f) != 0;
        return err_ ? Flow::kNext : run(take ? yes : no, f);
    }
    case 0xA1: // an Else whose If was skipped
        ++c.p;
        (void)pkg(c);
        return Flow::kNext;
    case 0xA2: { // While
        ++c.p;
        const Cur body = pkg(c);
        while (!err_) {
            Cur at = body;
            if (!integer(at, f) || err_) break;
            const Flow flow = run(at, f);
            if (flow == Flow::kReturn) return flow;
            if (flow == Flow::kBreak) break;
        }
        return Flow::kNext;
    }
    case 0xA4: // Return
        ++c.p;
        f.result = operand(c, f);
        return Flow::kReturn;
    case 0xA5:
        ++c.p;
        return Flow::kBreak;
    case 0x9F:
        ++c.p;
        return Flow::kContinue;
    case 0xA3: // Noop
    case 0xCC: // BreakPoint
        ++c.p;
        return Flow::kNext;
    default:
        break;
    }
    (void)term(c, f);
    return Flow::kNext;
}

Ptr Aml::call(Obj& m, const Ptr* args, uint32_t nargs) {
    const Nest nest(*this);
    if (!nest.ok()) return {};
    if (m.update == kNativeOsi) return make_int(nargs && args[0] && args[0]->type == Type::kStr && osi(args[0]->bytes, mac_) ? ~0ull : 0);
    Frame f;
    f.scope = m.scope, f.method = true;
    for (uint32_t i = 0; i < nargs && i < 7; ++i) f.args[i] = args[i];
    run({m.code, m.code + m.len}, f);
    while (!f.made.empty()) {
        retire(f.made.back());
        f.made.pop();
    }
    return err_ ? Ptr() : f.result;
}

Ptr Aml::eval(Node* n, const Ptr* args, uint32_t nargs) {
    err_ = nullptr, err_name_[0] = 0, steps_ = 0;
    if (!n) return fail("no such object"), Ptr();
    const Ptr o = n->obj;
    const Ptr r = o->type == Type::kMethod ? value(call(*o, args, nargs)) : value(o);
    if (gl_depth_) gl_depth_ = 1, global_lock(false); // left by a failed method
    return r;
}

bool Aml::eval_int(Node* n, uint64_t* out) {
    const Ptr v = eval(n);
    if (!v) return false;
    *out = to_int(v);
    return !err_;
}

// --- Terms ---

Ptr Aml::name_term(Cur& c, Frame& f) {
    Node* const n = named(c, f);
    if (!n) return {};
    const Ptr o = n->obj;
    if (o->type != Type::kMethod) return o;
    Ptr args[7];
    for (uint32_t i = 0; i < o->args && !err_; ++i) args[i] = operand(c, f);
    if (err_) return {};
    const Ptr r = call(*o, args, o->args);
    return r || err_ ? r : make_int(0);
}

Ptr Aml::super_name(Cur& c, Frame& f) {
    if (c.p >= c.end) return fail("code ends early"), Ptr();
    const uint8_t op = *c.p;
    if (op >= 0x60 && op <= 0x6E) {
        ++c.p;
        Ptr& slot = op < 0x68 ? f.locals[op - 0x60] : f.args[op - 0x68];
        if (!slot) slot = make(Type::kNone);
        return slot;
    }
    if (!name_start(op)) return term(c, f);
    Node* const n = named(c, f);
    return n ? n->obj : Ptr();
}

Aml::Target Aml::target(Cur& c, Frame& f) {
    Target t;
    if (c.p >= c.end) return fail("code ends early"), Target();
    const uint8_t op = *c.p;
    if (!op) {
        ++c.p;
    } else if (op == 0x5B && c.end - c.p > 1 && c.p[1] == 0x31) { // Debug
        c.p += 2;
    } else if (op >= 0x60 && op <= 0x6E) {
        ++c.p;
        t.arg = op >= 0x68;
        t.slot = t.arg ? &f.args[op - 0x68] : &f.locals[op - 0x60];
    } else {
        t.obj = super_name(c, f);
    }
    return t;
}

Ptr Aml::result(Cur& c, Frame& f, Ptr v) {
    if (err_) return {};
    store(v, target(c, f));
    return v;
}

Ptr Aml::package(Cur body, Frame& f, uint64_t count) {
    Ptr o = make(Type::kPkg);
    if (!o || count > 0x10000) return fail("package size"), Ptr();
    for (uint64_t i = 0; i < count && !err_; ++i) {
        Ptr item;
        if (body.p < body.end && name_start(*body.p)) {
            const uint8_t* const at = body.p;
            Name n;
            item = make(Type::kName);
            if (item && name(body, n)) item->scope = f.scope, (void)item->bytes.append(at, static_cast<size_t>(body.p - at));
        } else {
            item = body.p < body.end ? own(operand(body, f)) : make(Type::kNone);
        }
        if (err_ || !item) break;
        if (!o->items.push(item.get())) return fail("out of memory"), Ptr();
        ++item->refs;
    }
    return err_ ? Ptr() : o;
}

Ptr Aml::match(Cur& c, Frame& f) {
    const Ptr p = follow(operand(c, f));
    const uint8_t op1 = u8(c);
    const Ptr a = operand(c, f);
    const uint8_t op2 = u8(c);
    const Ptr b = operand(c, f);
    const uint64_t start = integer(c, f);
    if (err_ || !p || p->type != Type::kPkg) return fail("match"), Ptr();
    const auto hit = [&](const Ptr& v, uint8_t op, const Ptr& with) {
        if (!op) return true;
        const int r = compare(v, with);
        return op == 1 ? r == 0 : op == 2 ? r <= 0 : op == 3 ? r < 0 : op == 4 ? r >= 0 : r > 0;
    };
    for (uint64_t i = start; i < p->items.size() && !err_; ++i) {
        Obj* const item = p->items[static_cast<size_t>(i)];
        ++item->refs;
        const Ptr v = value(Ptr(item));
        if (!v || (v->type != Type::kInt && v->type != Type::kStr && v->type != Type::kBuf)) continue;
        if (hit(v, op1, a) && hit(v, op2, b)) return make_int(i);
    }
    return make_int(~0ull);
}

uint64_t Aml::arith(uint8_t op, uint64_t a, uint64_t b) {
    switch (op) {
    case 0x72: return a + b;
    case 0x74: return a - b;
    case 0x77: return a * b;
    case 0x79: return b < 64 ? a << b : 0;
    case 0x7A: return b < 64 ? a >> b : 0;
    case 0x7B: return a & b;
    case 0x7C: return ~(a & b);
    case 0x7D: return a | b;
    case 0x7E: return ~(a | b);
    case 0x7F: return a ^ b;
    default: return b ? a % b : (fail("division by zero"), 0);
    }
}

Ptr Aml::term(Cur& c, Frame& f) {
    const Nest nest(*this);
    if (!nest.ok()) return {};
    const uint8_t op = u8(c);
    if (err_) return {};
    if (name_start(op)) return --c.p, name_term(c, f);
    if (op >= 0x60 && op <= 0x6E) {
        const Ptr& v = op < 0x68 ? f.locals[op - 0x60] : f.args[op - 0x68];
        if (!v) fail("local without a value");
        return v;
    }
    switch (op) {
    case 0x00:
    case 0x01:
        return make_int(op);
    case 0xFF:
        return make_int(~0ull);
    case 0x0A:
        return make_int(u8(c));
    case 0x0B:
        return make_int(le(c, 2));
    case 0x0C:
        return make_int(le(c, 4));
    case 0x0E:
        return make_int(le(c, 8));
    case 0x0D: {
        const Ptr o = make(Type::kStr);
        const uint8_t* const at = c.p;
        while (u8(c)) {}
        if (err_ || !o->bytes.append(at, static_cast<size_t>(c.p - at - 1))) return fail("string"), Ptr();
        return o;
    }
    case 0x06: { // Alias
        const Node* const n = named(c, f);
        if (n) create(c, f, n->obj);
        return {};
    }
    case 0x08: { // Name
        Cur at = c;
        Name n;
        if (!name(c, n)) return {};
        const Ptr v = own(operand(c, f));
        if (v) create(at, f, v);
        return {};
    }
    case 0x11: { // Buffer
        Cur body = pkg(c);
        const uint64_t size = err_ ? 0 : integer(body, f);
        if (err_ || size > 0x1000000) return fail("buffer size"), Ptr();
        Ptr o = make_buf(body.p, static_cast<size_t>(body.end - body.p));
        if (o && size > o->bytes.size() && !o->bytes.resize(static_cast<size_t>(size))) fail("out of memory");
        return o;
    }
    case 0x12:
    case 0x13: {
        Cur body = pkg(c);
        const uint64_t count = err_ ? 0 : op == 0x12 ? u8(body) : integer(body, f);
        return err_ ? Ptr() : package(body, f, count);
    }
    case 0x14: { // Method
        Cur body = pkg(c);
        const Ptr o = make(Type::kMethod);
        if (err_ || !create(body, f, o)) return {};
        o->args = u8(body) & 7;
        o->code = body.p, o->len = static_cast<uint64_t>(body.end - body.p);
        return {};
    }
    case 0x15: { // External
        Name n;
        if (name(c, n)) (void)le(c, 2);
        return {};
    }
    case 0x5B:
        return ext_term(c, f);
    case 0x70: // Store
        return result(c, f, operand(c, f));
    case 0x71: { // RefOf
        const Ptr o = super_name(c, f);
        return !o || o->type == Type::kRef ? o : reference(o);
    }
    case 0x73: { // Concatenate
        const Ptr a = follow(operand(c, f)), b = follow(operand(c, f));
        return result(c, f, concat(a, b));
    }
    case 0x84: {
        const Ptr a = follow(operand(c, f)), b = follow(operand(c, f));
        return result(c, f, concat_res(a, b));
    }
    case 0x75:
    case 0x76: { // Increment, Decrement
        Cur at = c;
        const uint64_t v = to_int(super_name(c, f));
        const Ptr r = err_ ? Ptr() : make_int(op == 0x75 ? v + 1 : v - 1);
        return result(at, f, r);
    }
    case 0x78: { // Divide
        const uint64_t a = integer(c, f), b = integer(c, f);
        if (!err_ && !b) fail("division by zero");
        if (err_) return {};
        result(c, f, make_int(a % b));
        return result(c, f, make_int(a / b));
    }
    case 0x72: case 0x74: case 0x77: case 0x79: case 0x7A: case 0x7B: case 0x7C: case 0x7D: case 0x7E: case 0x7F: case 0x85: {
        const uint64_t a = integer(c, f), b = integer(c, f);
        const uint64_t r = err_ ? 0 : arith(op, a, b);
        return result(c, f, make_int(r));
    }
    case 0x80: // Not
        return result(c, f, make_int(~integer(c, f)));
    case 0x81:
    case 0x82: { // the highest or lowest bit, counted from 1
        const uint64_t v = integer(c, f);
        const int n = !v ? 0 : op == 0x81 ? 64 - __builtin_clzll(v) : __builtin_ctzll(v) + 1;
        return result(c, f, make_int(static_cast<uint64_t>(n)));
    }
    case 0x83: { // DerefOf
        const Ptr v = operand(c, f);
        if (!v || v->type != Type::kStr) return follow(v);
        if (!v->bytes.push(0)) return fail("out of memory"), Ptr();
        const Node* const n = find(reinterpret_cast<const char*>(v->bytes.data()), f.scope);
        v->bytes.pop();
        return n ? value(n->obj) : (fail("no such object"), Ptr());
    }
    case 0x86: // Notify
    {
        const Ptr o = super_name(c, f);
        const uint64_t v = integer(c, f);
        if (!err_ && m_.notify && o->scope) m_.notify(m_.ctx, o->scope, v);
        return {};
    }
    case 0x87: { // SizeOf
        const Ptr v = follow(super_name(c, f));
        if (!v) return {};
        return make_int(v->type == Type::kPkg ? v->items.size() : v->bytes.size());
    }
    case 0x88: { // Index
        const Ptr v = follow(operand(c, f));
        const uint64_t i = integer(c, f);
        if (err_ || !v) return fail("index"), Ptr();
        const size_t n = v->type == Type::kPkg ? v->items.size() : v->bytes.size();
        if (i >= n) return fail("index"), Ptr();
        const Ptr r = reference(v);
        if (r) r->args = 1, r->num = i;
        return result(c, f, r);
    }
    case 0x89:
        return match(c, f);
    case 0x8A: return buf_field(c, f, 32), Ptr();
    case 0x8B: return buf_field(c, f, 16), Ptr();
    case 0x8C: return buf_field(c, f, 8), Ptr();
    case 0x8D: return buf_field(c, f, 1), Ptr();
    case 0x8F: return buf_field(c, f, 64), Ptr();
    case 0x8E: { // ObjectType
        Ptr v = super_name(c, f);
        if (v && v->type == Type::kRef) v = follow(v);
        return !v ? Ptr() : make_int(v->type <= Type::kBufField ? static_cast<uint64_t>(v->type) : 0);
    }
    case 0x90:
    case 0x91: {
        const uint64_t a = integer(c, f), b = integer(c, f);
        return make_int((op == 0x90 ? a && b : a || b) ? ~0ull : 0);
    }
    case 0x92:
        return make_int(integer(c, f) ? 0 : ~0ull);
    case 0x93:
    case 0x94:
    case 0x95: {
        const Ptr a = follow(operand(c, f)), b = follow(operand(c, f));
        const int r = compare(a, b);
        return make_int((op == 0x93 ? r == 0 : op == 0x94 ? r > 0 : r < 0) ? ~0ull : 0);
    }
    case 0x96: {
        const Ptr v = to_buf(follow(operand(c, f)));
        return result(c, f, v);
    }
    case 0x97:
    case 0x98: {
        const Ptr v = listing(follow(operand(c, f)), op == 0x98);
        return result(c, f, v);
    }
    case 0x99: {
        const Ptr v = parse_int(follow(operand(c, f)));
        return result(c, f, v);
    }
    case 0x9C: { // ToString
        const Ptr v = to_buf(follow(operand(c, f)));
        const uint64_t max = integer(c, f);
        const Ptr o = make(Type::kStr);
        if (err_) return {};
        for (size_t i = 0; i < v->bytes.size() && i < max && v->bytes[i]; ++i) if (!o->bytes.push(v->bytes[i])) return fail("out of memory"), Ptr();
        return result(c, f, o);
    }
    case 0x9D: { // CopyObject replaces the target with its type
        const Ptr v = operand(c, f);
        const Target t = target(c, f);
        if (err_ || !v) return {};
        if (t.slot) *t.slot = own(v);
        else if (t.obj && (t.obj->type == Type::kField || t.obj->type == Type::kBufField)) write_field(*t.obj, v);
        else if (t.obj) copy_into(*t.obj, *v);
        return v;
    }
    case 0x9E: {
        const Ptr v = follow(operand(c, f));
        const uint64_t at = integer(c, f), n = integer(c, f);
        return result(c, f, mid(v, at, n));
    }
    default:
        return fail("unknown opcode"), Ptr();
    }
}

Ptr Aml::ext_term(Cur& c, Frame& f) {
    const uint8_t op = u8(c);
    switch (op) {
    case 0x01: // Mutex
        create(c, f, make(Type::kMutex));
        (void)u8(c);
        return {};
    case 0x02:
        create(c, f, make(Type::kEvent));
        return {};
    case 0x12: { // CondRefOf
        Ptr o;
        if (c.p < c.end && name_start(*c.p)) {
            Name n;
            if (!name(c, n)) return {};
            if (const Node* const node = lookup(n, f.scope)) o = node->obj;
        } else {
            o = super_name(c, f);
            if (o && o->type == Type::kNone) o = Ptr();
        }
        const Target t = target(c, f);
        if (o) store(o->type == Type::kRef ? o : reference(o), t);
        return make_int(o ? ~0ull : 0);
    }
    case 0x13:
        return buf_field(c, f, 0), Ptr();
    case 0x1F: // LoadTable: every SSDT is loaded already
        for (uint32_t i = 0; i < 6; ++i) (void)operand(c, f);
        return make_int(0);
    case 0x20: { // Load
        const Node* const n = named(c, f);
        const bool ok = n && load_from(*n->obj);
        return result(c, f, make_int(ok ? ~0ull : 0));
    }
    case 0x21:
    case 0x22: {
        const uint64_t t = integer(c, f);
        if (!err_ && m_.sleep_us) m_.sleep_us(m_.ctx, op == 0x21 ? t : t * 1000);
        return {};
    }
    case 0x23: // Acquire: one method runs at a time
    {
        const Ptr o = super_name(c, f);
        (void)le(c, 2);
        if (!err_ && o->locked) global_lock(true);
        return make_int(0);
    }
    case 0x25: // Wait
        (void)super_name(c, f);
        (void)integer(c, f);
        return make_int(0);
    case 0x27: // Release
        if (const Ptr o = super_name(c, f); o && o->locked) global_lock(false);
        return {};
    case 0x24:
    case 0x26: // Signal, Reset
        (void)super_name(c, f);
        return {};
    case 0x28: { // FromBCD
        uint64_t r = 0, scale = 1;
        for (uint64_t v = integer(c, f); v; v >>= 4, scale *= 10) r += (v & 15) * scale;
        return result(c, f, make_int(r));
    }
    case 0x29: {
        uint64_t r = 0;
        uint32_t shift = 0;
        for (uint64_t v = integer(c, f); v && shift < 64; v /= 10, shift += 4) r |= v % 10 << shift;
        return result(c, f, make_int(r));
    }
    case 0x30: // Revision
        return make_int(2);
    case 0x31: // Debug
        return make(Type::kNone);
    case 0x32:
        return fail("firmware reports a fatal error"), Ptr();
    case 0x33:
        return make_int(m_.time_100ns ? m_.time_100ns(m_.ctx) : 0);
    case 0x80: { // OperationRegion
        Cur at = c;
        Name n;
        if (!name(c, n)) return {};
        const Ptr o = make(Type::kRegion);
        const uint8_t space = u8(c);
        const uint64_t base = integer(c, f), len = integer(c, f);
        if (err_) return {};
        o->args = space, o->num = base, o->len = len, o->scope = f.scope;
        create(at, f, o);
        return {};
    }
    case 0x81: { // Field
        Cur body = pkg(c);
        const Node* const region = err_ ? nullptr : named(body, f);
        const uint8_t flags = err_ ? 0 : u8(body);
        if (!err_) field_list(body, f, region->obj, Ptr(), 0, flags);
        return {};
    }
    case 0x86: { // IndexField
        Cur body = pkg(c);
        const Node* const index = err_ ? nullptr : named(body, f);
        const Node* const data = err_ ? nullptr : named(body, f);
        const uint8_t flags = err_ ? 0 : u8(body);
        if (!err_) field_list(body, f, data->obj, index->obj, 0, flags);
        return {};
    }
    case 0x87: { // BankField
        Cur body = pkg(c);
        const Node* const region = err_ ? nullptr : named(body, f);
        const Node* const bank = err_ ? nullptr : named(body, f);
        const uint64_t v = err_ ? 0 : integer(body, f);
        const uint8_t flags = err_ ? 0 : u8(body);
        if (!err_) field_list(body, f, region->obj, bank->obj, v, flags);
        return {};
    }
    case 0x88: { // DataTableRegion
        Cur at = c;
        Name n;
        if (!name(c, n)) return {};
        for (uint32_t i = 0; i < 3; ++i) (void)operand(c, f);
        const Ptr o = make(Type::kRegion);
        if (!err_) o->args = 0xFF, o->scope = f.scope, create(at, f, o);
        return {};
    }
    default:
        return fail("unknown opcode"), Ptr();
    }
}

} // namespace acpi
