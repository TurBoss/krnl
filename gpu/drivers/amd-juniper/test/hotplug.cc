// SPDX-License-Identifier: GPL-2.0-only
#include "drivers/amd-juniper/hotplug.h"
#include <cassert>

int main() {
    fb::juniper::Hotplug hp{};
    unsigned clears = 0;
    bool ready = false;
    auto sample = [&](bool high, uint64_t now, bool boot = false) {
        hp.sample(high, now, [&] { return ready; }, [&] { ++clears; }, boot);
    };
    sample(false, 0, true);
    sample(true, 50000);
    sample(false, 100000);
    assert(!hp.connected && !hp.reads && !clears);
    sample(true, 150000);
    sample(true, 200000);
    assert(hp.connected && hp.reads == 1 && clears == 1 && hp.changes == 1);
    ready = true;
    sample(true, 2199999);
    assert(hp.reads == 1);
    sample(true, 2200000);
    sample(true, 5000000);
    assert(hp.reads == 2);
    sample(false, 5050000);
    sample(true, 5100000);
    assert(hp.reads == 3 && hp.connected && clears == 1);
    sample(false, 5150000);
    sample(false, 5200000);
    sample(false, 5250000);
    assert(!hp.connected && hp.changes == 2 && clears == 2);
    sample(true, 5300000);
    sample(true, 5350000);
    assert(hp.connected && hp.changes == 3 && hp.reads == 4);
}
