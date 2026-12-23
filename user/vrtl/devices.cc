// vrtl: options of the command line, and the devices they add
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "devices.h"
#include "virtio_balloon.h"
#include "virtio_blk.h"
#include "virtio_net.h"
#include "virtio_rng.h"

#include "common/parse_num.h"
#include "libc/fcntl.h"
#include "libc/stdio.h"
#include "libc/string.h"
#include "libc/unistd.h"

#include <string>

namespace vrtl {

bool parse_number(const char* option, const char* value, unsigned long min, unsigned long max, unsigned long& v) {
    if (usr::parse_num(value, min, max, &v)) return true;
    fprintf(stderr, "vrtl: %s takes %lu to %lu\n", option, min, max);
    return false;
}

bool parse_switch(const char* option, const char* name, const char* value, bool& v) {
    const bool on = !strcmp(value, "on");
    if (strcmp(option, name) != 0 || (!on && strcmp(value, "off") != 0)) return false;
    v = on;
    return true;
}

static constexpr char kBridge[] = "bridge=";

bool NetSpec::parse(const char* option, const char* value) {
    if (!strcmp(option, "-mac")) return (mac = value) != nullptr;
    if (!strcmp(option, "-net")) {
        const bool none = !strcmp(value, "none");
        if (!none && strcmp(value, "user") != 0 && strncmp(value, kBridge, sizeof(kBridge) - 1u) != 0) return false;
        kind = none ? nullptr : value;
        return true;
    }
    PublishedPort p;
    return !strcmp(option, "-publish") && p.parse(value) && ports.push(p);
}

bool NetSpec::is_user() const { return kind && !strcmp(kind, "user"); }

bool Devices::add(PciDevice* d) {
    if (!d || !all.push(d)) return false;
    if (!pci.add(*d)) fputs("vrtl: too many devices\n", stderr);
    return pci.size() == all.size();
}

bool Devices::add_common(Vm& vm) { return add(VirtioRng::open(vm)) && add(VirtioBalloon::open(vm)); }

bool Devices::add_disk(Vm& vm, const char* spec, uint32_t cpus) {
    constexpr std::string_view kReadOnly = ",ro";
    std::string path = spec;
    const bool read_only = path.size() > kReadOnly.size() && std::string_view(path).substr(path.size() - kReadOnly.size()) == kReadOnly;
    if (read_only) path.resize(path.size() - kReadOnly.size());
    return add(VirtioBlk::open(vm, path.c_str(), read_only, cpus < VirtioBlk::kMaxQueues ? cpus : VirtioBlk::kMaxQueues));
}

static bool parse_mac(const char* text, uint8_t* mac) {
    char* end = nullptr;
    for (int i = 0; i < 6; ++i, text = end + 1) {
        const unsigned long v = strtoul(text, &end, 16);
        if (end == text || v > 0xFF || *end != (i < 5 ? ':' : 0)) return false;
        mac[i] = static_cast<uint8_t>(v);
    }
    return !(mac[0] & 1u);
}

// Behind a NAT all guests may have the same address, on a real network each has its own.
bool Devices::add_net(Vm& vm, NetSpec& spec, uint32_t cpus) {
    uint8_t mac[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x57};
    if (!spec.kind) return true;
    if (spec.mac && !parse_mac(spec.mac, mac)) {
        fprintf(stderr, "vrtl: %s is not an address of a network card\n", spec.mac);
        return false;
    }
    if (spec.is_user()) return add(VirtioNet::user(vm, cpus, mac, spec.ports));
    if (!spec.mac) {
        const int fd = open("/dev/urandom", O_RDONLY);
        const bool ok = fd >= 0 && read(fd, mac + 3, 3) == 3;
        if (fd >= 0) close(fd);
        if (!ok) return false;
    }
    return add(VirtioNet::bridged(vm, mac, spec.kind + sizeof(kBridge) - 1u));
}

} // namespace vrtl
