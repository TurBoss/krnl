// amd-temp: AMD family 10h-1Ah processor temperature provider (/dev/hwmon/amd-temp)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/hwreg.h"
#include "abi/modinfo.h"
#include "cpu/amd_temp.h"
#include "cpu/provider.h"
#include "usr/usr.h"

KRNL_MOD_NAME("amd-temp-drv");
KRNL_MOD_ROLE("hwmon");
KRNL_MOD_CAPS("server,hwmon");
KRNL_MOD_AUTO(1);
KRNL_MATCH_PCI("1022:1203");
KRNL_MATCH_PCI("1022:1303");
KRNL_MATCH_PCI("1022:1703");
KRNL_MATCH_PCI("1022:1603");
KRNL_MATCH_PCI("1022:1403");
KRNL_MATCH_PCI("1022:141d");
KRNL_MATCH_PCI("1022:1573");
KRNL_MATCH_PCI("1022:15b3");
KRNL_MATCH_PCI("1022:1533");
KRNL_MATCH_PCI("1022:1583");
KRNL_MATCH_PCI("1022:1463");
KRNL_MATCH_PCI("1022:15eb");
KRNL_MATCH_PCI("1022:1493");
KRNL_MATCH_PCI("1022:13f3");
KRNL_MATCH_PCI("1022:144b");
KRNL_MATCH_PCI("1022:1443");
KRNL_MATCH_PCI("1022:1663");
KRNL_MATCH_PCI("1022:1727");
KRNL_MATCH_PCI("1022:1653");
KRNL_MATCH_PCI("1022:14b0");
KRNL_MATCH_PCI("1022:167c");
KRNL_MATCH_PCI("1022:166d");
KRNL_MATCH_PCI("1022:14e3");
KRNL_MATCH_PCI("1022:14f3");
KRNL_MATCH_PCI("1022:12fb");
KRNL_MATCH_PCI("1022:12c3");
KRNL_MATCH_PCI("1022:16fb");
KRNL_MATCH_PCI("1022:12cb");
KRNL_MATCH_PCI("1022:124b");
KRNL_MATCH_PCI("1022:12bb");
KRNL_MATCH_PCI("1022:127b");
KRNL_MATCH_PCI("1d94:1463");

namespace {

using namespace hwmon;
using namespace hwmon::amd_temp;

enum Kind : uint8_t { kTctl, kTdie, kTccd };

struct Chan {
    Kind    kind;
    uint8_t ccd;
};

// One per northbridge / data fabric node (F3 PCI function at 00:18+n.3).
struct Node {
    hwmon::Device dev;
    uint8_t  bus, slot;
    uint32_t node;
    Chan*    ch;
    uint32_t nch;
};

cpu::Runtime g_rt;
Config g_cfg;

int32_t f3(const Node& n, uint16_t reg, uint32_t* v) { return cpu::pci_cfg(g_rt, n.bus, n.slot, 3, reg, v); }

int32_t read_tempreg(const Node& n, uint32_t* v) {
    if (g_cfg.path == Path::kSmn) return cpu::sideband(g_rt, abi::kSidebandAmdSmn, n.node, kSmnReportedTemp, v);
    if (g_cfg.path == Path::kNbF0) return cpu::sideband(g_rt, abi::kSidebandAmdNbF0, n.node, kNbF0ReportedTemp, v);
    return f3(n, kRegReportedTemp, v);
}

int32_t read_htcreg(const Node& n, uint32_t* v) {
    if (g_cfg.path == Path::kNbF0) return cpu::sideband(g_rt, abi::kSidebandAmdNbF0, n.node, kNbF0Htc, v);
    return f3(n, kRegHtc, v);
}

int32_t read_ccd(const Node& n, uint32_t ccd, uint32_t* v) {
    return cpu::sideband(g_rt, abi::kSidebandAmdSmn, n.node, kSmnReportedTemp + g_cfg.ccd_offset + ccd * 4u, v);
}

uint32_t node_channels(Device& d) { return static_cast<Node*>(d.priv)->nch; }

bool node_info(Device& d, uint32_t i, ChannelInfo* out) {
    const Node& n = *static_cast<Node*>(d.priv);
    if (i >= n.nch) return false;
    const Chan& c = n.ch[i];
    out->type = Type::kTemp;
    // Linux numbering: temp1 Tctl, temp2 Tdie, temp3.. Tccd1..; labels only on Zen.
    out->index = static_cast<uint8_t>(c.kind == kTccd ? 3u + c.ccd : (c.kind == kTdie ? 2u : 1u));
    if (!g_cfg.is_zen) return true;
    cpu::Line l;
    if (c.kind == kTccd) l.s("Tccd").u(c.ccd + 1u);
    else l.s(c.kind == kTdie ? "Tdie" : "Tctl");
    l.b[l.n] = '\0';
    set_name(out->label, sizeof(out->label), l.b);
    return true;
}

int32_t node_read(Device& d, uint32_t i, int64_t* value) {
    const Node& n = *static_cast<Node*>(d.priv);
    if (i >= n.nch) return abi::kErrInval;
    const Chan& c = n.ch[i];
    uint32_t v = 0;
    const int32_t rc = c.kind == kTccd ? read_ccd(n, c.ccd, &v) : read_tempreg(n, &v);
    if (rc != 0) return rc;
    if (c.kind == kTccd) *value = ccd_temp(v);
    else *value = c.kind == kTdie ? tdie(g_cfg, v) : tctl(g_cfg, v);
    return kOk;
}

constexpr DeviceOps kOps{node_channels, node_info, node_read};

bool parse_hex(const char* s, size_t digits, uint32_t* out) {
    uint32_t v = 0;
    for (size_t i = 0; i < digits; ++i) {
        const char c = s[i];
        uint32_t d;
        if (c >= '0' && c <= '9') d = static_cast<uint32_t>(c - '0');
        else if (c >= 'a' && c <= 'f') d = static_cast<uint32_t>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') d = static_cast<uint32_t>(c - 'A' + 10);
        else return false;
        v = (v << 4) | d;
    }
    *out = v;
    return true;
}

// Node functions 3 from /dev/pci lines "BB:SS.F VVVV:DDDD ...", in bus/slot order.
Node* find_nodes(uint32_t* count) {
    size_t len = 0;
    char* text = cpu::read_text(g_rt, "/dev/pci", &len);
    *count = 0;
    if (!text) return nullptr;
    uint32_t matches = 0;
    for (int pass = 0; pass < 2; ++pass) {
        Node* nodes = nullptr;
        if (pass == 1) {
            if (!matches) break;
            nodes = static_cast<Node*>(usr::malloc(matches * sizeof(Node)));
            if (!nodes) break;
        }
        for (size_t i = 0; i < len;) {
            size_t e = i;
            while (e < len && text[e] != '\n') ++e;
            uint32_t bus = 0, slot = 0, func = 0, ven = 0, dev = 0;
            if (e - i >= 17 && parse_hex(text + i, 2, &bus) && text[i + 2] == ':' && parse_hex(text + i + 3, 2, &slot) &&
                text[i + 5] == '.' && parse_hex(text + i + 6, 1, &func) && parse_hex(text + i + 8, 4, &ven) &&
                text[i + 12] == ':' && parse_hex(text + i + 13, 4, &dev) &&
                match_pci(static_cast<uint16_t>(ven), static_cast<uint16_t>(dev)) && slot >= 0x18 && slot < 0x20) {
                if (pass == 0) {
                    ++matches;
                } else if (*count < matches) {
                    Node& n = nodes[(*count)++];
                    n = Node{};
                    n.bus = static_cast<uint8_t>(bus);
                    n.slot = static_cast<uint8_t>(slot);
                    n.node = slot - 0x18u; // amd_pci_dev_to_node_id()
                }
            }
            i = e + 1;
        }
        if (pass == 1) {
            usr::free(text);
            return nodes;
        }
    }
    usr::free(text);
    return nullptr;
}

} // namespace

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    cpu::init(g_rt);
    const cpu::CpuModel m = cpu::identify();
    const bool force = cpu::param(g_rt, "amd-temp.force", 0) != 0;
    cpu::Line l;
    if (m.vendor != cpu::Vendor::kAmd && m.vendor != cpu::Vendor::kHygon) {
        cpu::log(g_rt, l.s("[amd-temp] not an AMD or Hygon CPU, no sensors"));
        cpu::exit(g_rt, 0);
    }
    uint32_t count = 0;
    Node* nodes = find_nodes(&count);
    if (!nodes) {
        cpu::log(g_rt, l.s("[amd-temp] no AMD northbridge / data fabric function 3 device, no sensors"));
        cpu::exit(g_rt, 0);
    }
    g_cfg = configure(m);
    l.s("[amd-temp] ").s(m.brand).s(" family ").hex(m.family).s(" model ").hex(m.model).s(": ").u(count).s(" node(s), ");
    cpu::log(g_rt, l.s(g_cfg.path == Path::kSmn ? "SMN" : (g_cfg.path == Path::kNbF0 ? "D0F0xBC" : "F3xA4")));

    Registry reg;
    uint32_t sensors = 0;
    for (uint32_t ni = 0; ni < count; ++ni) {
        Node& n = nodes[ni];
        if (m.family == 0x10) {
            uint32_t dram = 0;
            cpu::pci_cfg(g_rt, n.bus, n.slot, 2, kRegDct0CfgHigh, &dram);
            if (has_erratum_319(m, dram)) {
                if (!force) {
                    cpu::log(g_rt, l.s("[amd-temp] node ").u(n.node).s(": unreliable CPU thermal sensor; monitoring disabled"));
                    continue;
                }
                cpu::log(g_rt, l.s("[amd-temp] node ").u(n.node).s(": unreliable CPU thermal sensor; check erratum 319"));
            }
        }
        uint32_t v = 0;
        const int32_t rc = read_tempreg(n, &v);
        if (rc != 0) {
            cpu::log(g_rt, l.s("[amd-temp] node ").u(n.node).s(": temperature register not readable (").i(rc).s("), skipped"));
            continue;
        }
        n.ch = static_cast<Chan*>(usr::malloc((2u + g_cfg.ccd_limit) * sizeof(Chan)));
        if (!n.ch) break;
        n.ch[n.nch++] = Chan{kTctl, 0};
        if (g_cfg.show_tdie) n.ch[n.nch++] = Chan{kTdie, 0};
        l.s("[amd-temp] node ").u(n.node).s(": Tctl ").temp(tctl(g_cfg, v));
        if (g_cfg.show_tdie) l.s(", Tdie ").temp(tdie(g_cfg, v));
        // Ignore inaccessible CCDs: 0, all-ones or the valid bit clear.
        for (uint32_t k = 0; k < g_cfg.ccd_limit; ++k) {
            uint32_t r = 0;
            if (read_ccd(n, k, &r) != 0 || !ccd_valid(r)) continue;
            n.ch[n.nch++] = Chan{kTccd, static_cast<uint8_t>(k)};
            l.s(", Tccd").u(k + 1u).c(' ').temp(ccd_temp(r));
        }
        uint32_t caps = 0, htc = 0;
        if (g_cfg.has_htc && f3(n, kRegNbCaps, &caps) == 0 && read_htcreg(n, &htc) == 0 && crit_visible(g_cfg, caps, htc)) {
            l.s(", crit ").temp(crit(htc)).s(" hyst ").temp(crit_hyst(htc));
        } else if (!g_cfg.is_zen) {
            l.s(", max ").temp(kMaxTemp);
        }
        cpu::log(g_rt, l);
        n.dev.ops = &kOps;
        n.dev.priv = &n;
        set_name(n.dev.chip, sizeof(n.dev.chip), "amd-temp");
        set_name(n.dev.bus, sizeof(n.dev.bus), "pci");
        n.dev.addr = (static_cast<uint32_t>(n.bus) << 8) | (static_cast<uint32_t>(n.slot) << 3) | 3u;
        reg.add(n.dev);
        sensors += n.nch;
    }
    cpu::log(g_rt, l.s("[amd-temp] ").u(reg.size()).s(" node(s) registered, ").u(sensors).s(" sensor(s)"));
    if (reg.size() == 0) cpu::exit(g_rt, 0);
    static constexpr char kPath[] = "/dev/hwmon/amd-temp";
    cpu::serve(g_rt, kPath, reg);
}
