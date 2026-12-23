// vrtl: options of the command line, and the devices they add
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "pci.h"
#include "publish.h"
#include "vm.h"

namespace vrtl {

// Prints what it takes if it is not such a number.
bool parse_number(const char* option, const char* value, unsigned long min, unsigned long max, unsigned long& v);
// Whether it is an option whose value is on or off
bool parse_switch(const char* option, const char* name, const char* value, bool& v);

// -net, -mac and -publish
struct NetSpec {
    const char *kind = nullptr, *mac = nullptr; // none without a kind
    usr::Vec<PublishedPort> ports;

    bool parse(const char* option, const char* value); // false if it is another option or a wrong value
    bool is_user() const;
    bool valid() const { return ports.size() == 0 || is_user(); }
};

struct Devices {
    PciBus pci;
    usr::Vec<PciDevice*> all;
    ~Devices() {
        for (PciDevice* d : all) delete d;
    }

    // They print why they cannot; a null device has done so.
    bool add(PciDevice* d);
    bool add_common(Vm& vm); // what each guest with a kernel has
    bool add_disk(Vm& vm, const char* spec, uint32_t cpus); // FILE or FILE,ro
    bool add_net(Vm& vm, NetSpec& spec, uint32_t cpus);
};

} // namespace vrtl
