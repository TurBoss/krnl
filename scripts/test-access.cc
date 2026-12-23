// Host unit test for the permission check and the path walk that all file servers share
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Build & run: make test-access

#include <map>
#include <set>
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <vector>

#include "abi/ring.h"
#define sys_ring_enter kernel_sys_ring_enter
#include "abi/syscall.h"
#undef sys_ring_enter

namespace {
std::set<std::pair<uint32_t, uint32_t>> g_groups; // {process, supplementary gid}
uint32_t g_queries = 0;
}

namespace abi {
// The kernel of the test only answers kGroupsTest.
inline intptr_t sys_ring_enter(IoRing* ring, uintptr_t) {
    while (ring->sq_head != ring->sq_tail) {
        const Sqe& s = ring->sq[ring->sq_head++ % kRingCapacity];
        Cqe c{};
        c.user_data = s.user_data;
        c.result = s.opcode == static_cast<uint8_t>(OpCode::kGroups) && s.op_flags == kGroupsTest
            ? static_cast<int32_t>(g_groups.count({s.handle, s.len})) : static_cast<int32_t>(kErrInval);
        ++g_queries;
        ring->cq[ring->cq_tail++ % kRingCapacity] = c;
    }
    return 0;
}
}

#include "common/accounts.h"
#include "common/path_walk.h"
#include "crypto/sha512_crypt.h"

namespace usr {
void* malloc(size_t size) { return ::malloc(size); }
void free(void* p) { ::free(p); }
}

namespace {

int g_failed = 0, g_passed = 0;

#define CHECK(cond) \
    do { \
        if (cond) ++g_passed; \
        else ++g_failed, printf("FAIL line %d: %s\n", __LINE__, #cond); \
    } while (0)

struct File {
    usr::Owner owner;
    char kind; // d, f or l
    std::string target;
    std::map<std::string, int> entries;
};

struct Tree {
    std::vector<File> files;

    int add(int dir, const char* name, char kind, uint32_t uid, uint32_t gid, uint16_t mode, const char* target = "") {
        const int i = static_cast<int>(files.size());
        files.push_back({{uid, gid, mode}, kind, target, {}});
        if (kind == 'd') files[i].entries[".."] = i ? dir : 0;
        if (i) files[dir].entries[name] = i;
        return i;
    }
    int root() const { return 0; }
    static bool same(int a, int b) { return a == b; }
    bool is_dir(int n) const { return files[n].kind == 'd'; }
    bool is_link(int n) const { return files[n].kind == 'l'; }
    usr::Owner owner(int n) const { return files[n].owner; }
    const char* mount_point() const { return "/mnt"; }
    int32_t lookup(int dir, const char* name, size_t len, int& out) const {
        const auto it = files[dir].entries.find(std::string(name, len));
        if (it == files[dir].entries.end()) return abi::kErrNoEnt;
        out = it->second;
        return 0;
    }
    bool read_link(int n, usr::Vec<char>& out) const { return out.append(files[n].target.data(), files[n].target.size()); }
};

abi::IoRing g_ring;

usr::Client client(uint32_t pid, uint32_t uid, uint32_t gid) {
    abi::IpcMsg msg{};
    msg.client_id = pid;
    msg.client_uid = static_cast<decltype(msg.client_uid)>(uid);
    msg.client_gid = static_cast<decltype(msg.client_gid)>(gid);
    return {g_ring, msg};
}

constexpr int32_t kOk = abi::kErrOk, kPerm = abi::kErrPerm, kNone = abi::kErrNoEnt, kExists = abi::kErrExists;
constexpr uint32_t kRead = abi::kOpenRead, kWrite = abi::kOpenWrite, kCreate = abi::kOpenWrite | abi::kOpenCreate;

void test_bits() {
    const usr::Client root = client(1, 0, 0), ann = client(2, 1000, 100), bob = client(3, 1001, 100), eve = client(4, 1002, 1002);
    for (uint32_t mode = 0; mode < 01000; ++mode) {
        const usr::Owner f{1000, 100, static_cast<uint16_t>(mode)};
        for (uint32_t want = 1; want < 8; ++want) {
            const bool u = (mode >> 6 & want) == want, g = (mode >> 3 & want) == want, o = (mode & want) == want;
            if (!root.may(f, want) || ann.may(f, want) != u || bob.may(f, want) != g || eve.may(f, want) != o) {
                CHECK(!"permission bits");
                return;
            }
        }
    }
    CHECK(true);

    const usr::Owner shared{0, 50, 0640};
    CHECK(!eve.may(shared, usr::kMayRead));
    g_groups.insert({4, 50});
    CHECK(eve.may(shared, usr::kMayRead) && !eve.may(shared, usr::kMayWrite) && !ann.may(shared, usr::kMayRead));
    // A group with fewer rights than others is kept out, too.
    CHECK(!eve.may({0, 50, 0604}, usr::kMayRead) && ann.may({0, 50, 0604}, usr::kMayRead));
    g_groups.clear();
    // The kernel is asked only if the group matters.
    g_queries = 0;
    CHECK(eve.may({0, 0, 0644}, usr::kMayRead) && eve.may({1002, 0, 0600}, usr::kMayRead) && g_queries == 0);
    // Group ids beyond those of the kernel do not wrap around.
    CHECK(!client(5, 1000, 0).may({0, 0x10000, 0640}, usr::kMayRead) && g_queries == 0);

    CHECK(ann.may_open({1000, 0, 0400}, kRead) && !ann.may_open({1000, 0, 0400}, kRead | kWrite));
    CHECK(!ann.may_open({1000, 0, 0400}, kRead | abi::kOpenTrunc));
    CHECK(!ann.may_open({1000, 0, 0200}, 0) && ann.may_open({1000, 0, 0400}, 0) && ann.may_open({1000, 0, 0200}, kWrite));
}

void test_change() {
    using Op = abi::FileControl;
    const usr::Client root = client(1, 0, 0), ann = client(2, 1000, 100);
    auto change = [](const usr::Client& who, usr::Owner& f, Op op, uint32_t mode, uint32_t uid, uint32_t gid) {
        abi::FileAttributes a{};
        a.mode = mode, a.uid = uid, a.gid = gid;
        return who.change(f, op, a);
    };
    usr::Owner f{1000, 100, 0644};
    CHECK(change(ann, f, Op::kChmod, 0100600, 0, 0) == kOk && f.mode == 0600);
    CHECK(change(ann, f, Op::kChown, 0, 1001, UINT32_MAX) == kPerm && f.uid == 1000);
    CHECK(change(ann, f, Op::kChown, 0, UINT32_MAX, 50) == kPerm && f.gid == 100);
    g_groups.insert({2, 50});
    CHECK(change(ann, f, Op::kChown, 0, UINT32_MAX, 50) == kOk && f.gid == 50);
    g_groups.clear();
    CHECK(change(ann, f, Op::kChmod, 02755, 0, 0) == kOk && f.mode == 0755); // no set-group-id of a group ann is not in
    f.mode = 06755;
    CHECK(change(root, f, Op::kChown, 0, 1001, 7) == kOk && f.uid == 1001 && f.gid == 7 && f.mode == 0755);
    CHECK(change(ann, f, Op::kChmod, 0777, 0, 0) == kPerm && change(ann, f, Op::kSetTimes, 0, 0, 0) == kPerm && f.mode == 0755);

    const usr::Owner made = ann.creates({0, 50, 02775}, 0644, false), sub = ann.creates({0, 50, 02775}, 0755, true);
    CHECK(made.uid == 1000 && made.gid == 50 && made.mode == 0644 && sub.gid == 50 && sub.mode == 02755);
    CHECK(ann.creates({0, 50, 0777}, 0600, false).gid == 100);
}

void test_paths() {
    Tree t;
    const int root = t.add(0, "", 'd', 0, 0, 0755);
    const int etc = t.add(root, "etc", 'd', 0, 0, 0755);
    const int motd = t.add(etc, "motd", 'f', 0, 0, 0644);
    const int shadow = t.add(etc, "shadow", 'f', 0, 0, 0600);
    const int ann = t.add(root, "ann", 'd', 1000, 100, 0700);
    const int note = t.add(ann, "note", 'f', 1000, 100, 0666);
    const int pub = t.add(root, "pub", 'd', 0, 0, 0755);
    t.add(pub, "to-note", 'l', 1001, 100, 0777, "../ann/note");
    t.add(pub, "new", 'l', 1001, 100, 0777, "/etc/new");
    const int tmp = t.add(root, "tmp", 'd', 0, 0, 01777);
    t.add(tmp, "a", 'f', 1000, 100, 0666);
    t.add(tmp, "to-note", 'l', 1001, 100, 0777, "../ann/note");
    t.add(tmp, "to-motd", 'l', 1001, 100, 0777, "/etc/motd");
    t.add(tmp, "mounted", 'l', 1001, 100, 0777, "/mnt/etc/motd");
    t.add(tmp, "to-etc", 'l', 1001, 100, 0777, "/etc/");
    t.add(tmp, "new", 'l', 1001, 100, 0777, "/etc/new");
    t.add(tmp, "loop", 'l', 1001, 100, 0777, "loop");
    t.add(tmp, "mine", 'd', 1001, 100, 0755);
    t.add(tmp, "locked", 'd', 1001, 100, 0555);
    const usr::Client su = client(1, 0, 0), a = client(2, 1000, 100), b = client(3, 1001, 100);

    usr::Walked<int> w, v;
    auto walk = [&](const usr::Client& who, const std::string& path, bool follow = true) {
        // An exact copy lets the sanitizer see reads past the end.
        const std::vector<char> p(path.begin(), path.end());
        return usr::walk_inside(t, who, p.data(), p.size(), follow, w);
    };
    auto open = [&](const usr::Client& who, const char* path, uint32_t flags) {
        const int32_t found = walk(who, path);
        return usr::may_open(t, who, found, w, flags);
    };
    auto remove = [&](const usr::Client& who, const char* path) {
        const int32_t found = walk(who, path, false);
        return usr::may_remove(t, who, found, w);
    };
    auto rename = [&](const usr::Client& who, const std::string& from, const std::string& to) {
        const int32_t found = usr::walk(t, who, from.data(), from.size(), false, v);
        const int32_t to_found = usr::walk(t, who, to.data(), to.size(), false, w);
        return usr::may_rename(t, who, found, v, to_found, w);
    };

    CHECK(walk(b, "") == kOk && w.node == root && !w.has_dir);
    CHECK(walk(b, "//etc/.//motd") == kOk && w.node == motd && w.dir == etc && std::string(w.name, w.len) == "motd");
    CHECK(walk(b, "etc/") == kOk && w.node == etc && w.has_dir && w.dir == root);
    CHECK(walk(b, "etc/..") == kOk && w.node == root && !w.has_dir);
    CHECK(walk(b, "../../etc") == kOk && w.node == etc);
    CHECK(walk(b, "etc/none") == kNone && w.has_dir && walk(b, "none/motd") == kNone && !w.has_dir);
    CHECK(walk(b, "etc/motd/x") == kNone && !w.has_dir && walk(b, "etc/motd/..") == kNone);
    CHECK(walk(su, "etc/" + std::string(300, 'x')) == kNone && !w.has_dir);

    CHECK(open(b, "etc/motd", kRead) == kOk && open(b, "etc/motd", kWrite) == kPerm && open(su, "etc/motd", kWrite) == kOk);
    CHECK(open(b, "etc/shadow", kRead) == kPerm && open(su, "etc/shadow", kRead) == kOk && w.node == shadow);
    CHECK(open(b, "etc/new", kCreate) == kPerm && open(su, "etc/new", kCreate) == kOk && open(b, "etc/new", kRead) == kNone);
    CHECK(open(b, "tmp/new2", kCreate) == kOk && open(b, "tmp/a", kCreate | abi::kOpenExclusive) == kExists);

    // A directory without search permission hides what is in it, on every way to it.
    CHECK(open(a, "ann/note", kRead) == kOk && w.node == note && open(b, "ann/note", kRead) == kPerm);
    CHECK(open(b, "ann/none", kRead) == kPerm && open(b, "tmp/to-note", kRead) == kPerm && open(a, "pub/to-note", kRead) == kOk);
    CHECK(open(b, "ann/../etc/motd", kRead) == kPerm);

    CHECK(open(b, "tmp/to-motd", kRead) == kOk && w.node == motd && open(b, "tmp/mounted", kRead) == kOk && w.node == motd);
    CHECK(open(b, "tmp/to-etc/motd", kRead) == kOk && open(b, "tmp/to-etc/new", kCreate) == kPerm);
    CHECK(open(b, "pub/new", kCreate) == kPerm && open(su, "pub/new", kCreate) == kOk && w.dir == etc && std::string(w.name) == "new");
    CHECK(walk(b, "tmp/loop") == kNone && !w.has_dir && walk(b, "tmp/loop", false) == kOk && w.has_dir);

    // In a shared directory only the links of oneself and of its owner are followed, but anybody may look at one.
    CHECK(open(a, "tmp/to-motd", kRead) == kPerm && open(su, "tmp/new", kCreate) == kPerm && walk(a, "tmp/to-etc/motd") == kPerm);
    CHECK(walk(a, "tmp/to-motd", false) == kOk);
    t.add(tmp, "of-root", 'l', 0, 0, 0777, "../etc//motd/");
    CHECK(open(a, "tmp/of-root", kRead) == kOk && w.node == motd);

    // What a server tells the kernel
    const auto& link = usr::g_found_link;
    auto once = [&](const std::string& path, bool follow) { return usr::walk(t, b, path.data(), path.size(), follow, w); };
    CHECK(once("tmp/to-etc/motd", false) == abi::kErrLink && link.rest == 4 && std::string(link.target.data(), link.target.size()) == "/etc/");
    CHECK(once("tmp/to-motd", true) == abi::kErrLink && link.rest == 0 && !link.second && once("tmp/to-motd", false) == kOk);
    abi::Sqe reply{};
    usr::reply_link(reply);
    CHECK(reply.aux[0] == 0);
    reply.op_flags = static_cast<uint32_t>(abi::kErrLink);
    usr::reply_link(reply);
    CHECK(reply.aux[0] == abi::kReplyLink && reply.len == 9 && reply.aux[1] == 0 && reply.aux[2] == 0);
    auto both = [&](const std::string& from, const std::string& to) {
        int32_t to_found = 0;
        const int32_t found = usr::walk_rename(t, b, from.data(), from.size(), to.data(), to.size(), v, w, to_found);
        return usr::may_rename(t, b, found, v, to_found, w);
    };
    CHECK(both("tmp/to-etc/x", "tmp/to-etc/yz") == abi::kErrLink && !link.second && link.rest == 1);
    CHECK(both("tmp/mine", "tmp/to-etc/yz") == abi::kErrLink && link.second && link.rest == 2);
    CHECK(both("tmp/to-motd", "tmp/to-moved") == kOk);

    // The sticky bit
    CHECK(remove(b, "tmp/a") == kPerm && remove(a, "tmp/a") == kOk && remove(b, "tmp/to-note") == kOk && remove(su, "tmp/a") == kOk);
    CHECK(remove(b, "etc/motd") == kPerm && remove(b, "") == abi::kErrInval && remove(b, "tmp/..") == abi::kErrInval);

    CHECK(rename(a, "tmp/a", "tmp/b") == kOk && rename(b, "tmp/a", "tmp/b") == kPerm);
    CHECK(rename(b, "tmp/to-motd", "tmp/a") == kPerm); // replaces a file of another user
    CHECK(rename(b, "tmp/mine", "tmp/b") == kOk && rename(b, "tmp/mine", "etc/b") == kPerm);
    CHECK(rename(b, "tmp/locked", "tmp/b") == kOk && rename(b, "tmp/locked", "tmp/mine/b") == kPerm && rename(b, "tmp/none", "tmp/b") == kNone);
}

void test_accounts() {
    static constexpr char kLines[] = "root:x:0:0:Administrator:/root:/bin/sh\n\nann:x:1000:100::/home/ann:/bin/sh:more\nshort:x\nbad::9x:0\nlast:x:5:6";
    usr::FieldTable<7> t;
    usr::Vec<char> text;
    CHECK(text.append(kLines, sizeof(kLines)) && t.parse(static_cast<usr::Vec<char>&&>(text)) && t.size() == 6);
    CHECK(std::string(t[0][0]) == "root" && std::string(t[0][6]) == "/bin/sh" && !*t[1][0]);
    CHECK(std::string(t[2][2]) == "1000" && std::string(t[2][5]) == "/home/ann" && std::string(t[2][6]) == "/bin/sh");
    CHECK(std::string(t[3][1]) == "x" && !*t[3][2] && !*t[3][6] && std::string(t[5][3]) == "6" && !*t[5][4]);
    uint32_t id = 7;
    CHECK(!usr::parse_id("", id) && !usr::parse_id("9x", id) && !usr::parse_id("-1", id) && !usr::parse_id("65536", id) && id == 7);
    CHECK(!usr::parse_id("4294967296", id) && usr::parse_id("65535", id) && id == 65535);

    // From "openssl passwd -6" and the reference implementation
    using crypto::Sha512Crypt;
    auto ok = [](const std::string& password, const char* hash) { return Sha512Crypt::verify(password.data(), password.size(), hash); };
    static constexpr char kHello[] = "$6$saltstring$svn8UoSVapNtMuq1ukKS4tPQd8iKwSMHWjl/O817G3uBnIFNjnQJuesI68u4OTLiBFdcbYEdFCoEOfaS35inz1";
    CHECK(ok("Hello world!", kHello) && !ok("Hello world", kHello) && !ok("", kHello));
    CHECK(ok(std::string(130, 'x'), "$6$saltstringsaltst$kaATEApF9ArcfwHfY0o3OYL2VfVEqIyGy.ukRnlC7GXf7wjfGU8q66onIbeQFCsyjVsX74.Va2oKoBsFhyW4O/"));
    CHECK(ok("Hello world!", "$6$rounds=10000$saltstringsaltstring$OW1/O6BYHV6BcXZu8QVeXbDWra3Oeqh0sbHbbMCVNSnCM/UrjmM0Dp8vOuZeHBy/YTBmSK6H9qs/y3RnOaw5v."));
    for (const char* bad : {"", "x", "!", "$6$", "$6$salt", "$6$salt$", "$6$rounds=5000", "$6$rounds=$", "$5$salt$abc"}) CHECK(!ok("", bad));
}

} // namespace

int main() {
    usr::ring_init(g_ring);
    test_bits();
    test_change();
    test_paths();
    test_accounts();
    printf("test-access: %d passed, %d failed\n", g_passed, g_failed);
    return g_failed != 0;
}
