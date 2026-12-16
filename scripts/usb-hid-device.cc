// Emulated USB input device for QEMU's usb-redir: several HID interfaces, long descriptors and reports
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// usb-hid-device <usb socket> <interface>[,<interface>...] [speed=1] [loops=1]
// Interfaces: keyboard (boot), noreport (boot keyboard that refuses its report descriptor), keys (consumer control),
// touchpad (mouse and multitouch, descriptor above 1 KiB), touchscreen (ten fingers, reports above 64 bytes).
// Each interface sends its reports once the host polls it. The socket belongs to QEMU:
//   -chardev socket,id=c,path=<usb socket>,server=on,wait=off -device usb-redir,chardev=c

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <string>
#include <vector>

#include <usbredirparser.h>

namespace {

using Bytes = std::vector<uint8_t>;

uint64_t now_ms() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000ull + t.tv_nsec / 1000000;
}
void add(Bytes& b, const Bytes& more) { b.insert(b.end(), more.begin(), more.end()); }

struct Iface {
    std::string name;
    uint8_t boot = 0;
    uint16_t mps = 64;
    Bytes desc;
    std::vector<Bytes> reports;
    uint8_t protocol = 1;
    bool on = false;
    size_t sent = 0;
    uint64_t next = 0;
};

const Bytes kKeyboard = {0x05, 1, 0x09, 6, 0xA1, 1, 0x05, 7, 0x19, 0xE0, 0x29, 0xE7, 0x15, 0, 0x25, 1, 0x75, 1, 0x95, 8, 0x81, 2, 0x95, 1, 0x75, 8, 0x81, 1,
                         0x95, 6, 0x26, 0xFF, 0, 0x19, 0, 0x2A, 0xFF, 0, 0x81, 0, 0xC0};

Bytes finger(int bytes_of_size) {
    Bytes b = {0x05, 0x0D, 0x09, 0x22, 0xA1, 2, 0x15, 0, 0x25, 1, 0x09, 0x42, 0x75, 1, 0x95, 1, 0x81, 2, 0x95, 7, 0x81, 3, 0x25, 0x7F, 0x09, 0x51,
               0x75, 8, 0x95, 1, 0x81, 2, 0x05, 1, 0x26, 0xFF, 0x7F, 0x75, 16, 0x09, 0x30, 0x81, 2, 0x09, 0x31, 0x81, 2};
    if (bytes_of_size) add(b, {0x05, 0x0D, 0x26, 0xFF, 0, 0x75, 8, 0x09, 0x48, 0x81, 2, 0x09, 0x49, 0x81, 2});
    b.push_back(0xC0);
    return b;
}

Iface make(const std::string& name) {
    Iface f{};
    f.name = name;
    if (name == "keyboard" || name == "noreport") {
        f.boot = 1, f.mps = 8;
        if (name == "keyboard") f.desc = kKeyboard;
        f.reports = {{2, 0, 0, 0, 0, 0, 0, 0}, {2, 0, 0x0E, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 0, 0}};
    } else if (name == "keys") {
        f.desc = {0x05, 0x0C, 0x09, 1, 0xA1, 1, 0x85, 3, 0x15, 0, 0x26, 0xFF, 3, 0x19, 0, 0x2A, 0xFF, 3, 0x75, 16, 0x95, 1, 0x81, 0, 0xC0,
                  0x05, 1, 0x09, 0x80, 0xA1, 1, 0x85, 4, 0x19, 0x81, 0x29, 0x83, 0x25, 1, 0x75, 1, 0x95, 3, 0x81, 2, 0x95, 5, 0x81, 1, 0xC0};
        f.reports = {{3, 0xE2, 0}, {3, 0, 0}, {4, 2}, {4, 0}};
    } else if (name == "touchpad") {
        f.desc = {0x05, 1, 0x09, 2, 0xA1, 1, 0x85, 1, 0x09, 1, 0xA1, 0, 0x05, 9, 0x19, 1, 0x29, 2, 0x15, 0, 0x25, 1, 0x75, 1, 0x95, 2, 0x81, 2,
                  0x95, 6, 0x81, 3, 0x05, 1, 0x09, 0x30, 0x09, 0x31, 0x15, 0x81, 0x25, 0x7F, 0x75, 8, 0x95, 2, 0x81, 6, 0xC0, 0xC0};
        // Vendor pages with feature reports, as firmware update functions have them
        for (uint8_t i = 0; i < 50; ++i) add(f.desc, {0x06, i, 0xFF, 0x09, 1, 0xA1, 1, 0x85, static_cast<uint8_t>(0x20 + i), 0x09, 2, 0x75, 8, 0x95, 60, 0xB1, 2, 0xC0});
        add(f.desc, {0x05, 0x0D, 0x09, 5, 0xA1, 1, 0x85, 4});
        for (int i = 0; i < 5; ++i) add(f.desc, finger(0));
        add(f.desc, {0x05, 0x0D, 0x09, 0x54, 0x25, 5, 0x75, 8, 0x95, 1, 0x81, 2, 0x05, 9, 0x09, 1, 0x25, 1, 0x81, 2, 0xC0});
        Bytes pad(33);
        pad[0] = 4, pad[1] = 1, pad[3] = 100, pad[31] = 1, pad[32] = 1;
        f.reports = {{1, 0, 7, 0xF7}, pad, {1, 1, 0, 0}, {1, 0, 0, 0}};
    } else if (name == "touchscreen") {
        f.desc = {0x05, 0x0D, 0x09, 4, 0xA1, 1, 0x85, 1};
        for (int i = 0; i < 10; ++i) add(f.desc, finger(2));
        add(f.desc, {0x05, 0x0D, 0x09, 0x54, 0x25, 10, 0x75, 8, 0x95, 1, 0x81, 2, 0xC0});
        Bytes r(82);
        r[0] = 1, r[1] = 1, r[4] = 0x40, r[5] = 0xFF, r[6] = 0x7F; // finger 0 at 16384, 32767
        for (int i = 1; i < 10; ++i) r[1 + 8 * i] = 1, r[2 + 8 * i] = static_cast<uint8_t>(i);
        r[81] = 10;
        Bytes up = r;
        for (int i = 0; i < 10; ++i) up[1 + 8 * i] = 0;
        f.reports = {r, up};
    } else {
        fprintf(stderr, "unknown interface %s\n", name.c_str());
        exit(2);
    }
    return f;
}

class Device {
public:
    Device(int fd, std::vector<Iface> ifaces, uint8_t speed, uint32_t loops) : fd_(fd), if_(std::move(ifaces)), speed_(speed), loops_(loops) {}
    int run();

private:
    const int fd_;
    std::vector<Iface> if_;
    const uint8_t speed_;
    const uint32_t loops_;
    usbredirparser* p_ = nullptr;
    uint8_t config_ = 0;
    uint32_t violations_ = 0;
    uint64_t intr_id_ = 0;

    static Device* self(void* v) { return static_cast<Device*>(v); }
    void bad(const char* what, unsigned a) { printf("VIOLATION: %s %u\n", what, a), ++violations_; }
    Bytes hid_desc(const Iface& f) const {
        const size_t n = f.desc.empty() ? kKeyboard.size() : f.desc.size();
        return {9, 0x21, 0x11, 1, 0, 1, 0x22, static_cast<uint8_t>(n), static_cast<uint8_t>(n >> 8)};
    }
    bool control(const usb_redir_control_packet_header& h, Bytes& out);
    void callbacks();
    void send_info();
    void pump();
};

bool Device::control(const usb_redir_control_packet_header& h, Bytes& out) {
    const uint8_t type = h.value >> 8, index = h.value & 255;
    if (h.requesttype == 0x80 && h.request == 6) {
        if (type == 1) {
            out = {18, 1, 0, 2, 0, 0, 0, 64, 0x6B, 0x1D, 0x05, 0x01, 0, 1, 0, 0, 0, 1};
            return true;
        }
        if (type != 2 || index) return false;
        out = {9, 2, 0, 0, static_cast<uint8_t>(if_.size()), 1, 0, 0xA0, 50};
        for (size_t i = 0; i < if_.size(); ++i) {
            const Iface& f = if_[i];
            add(out, {9, 4, static_cast<uint8_t>(i), 0, 1, 3, f.boot, f.boot, 0});
            add(out, hid_desc(f));
            add(out, {7, 5, static_cast<uint8_t>(0x81 + i), 3, static_cast<uint8_t>(f.mps), 0, static_cast<uint8_t>(speed_ >= 2 ? 4 : 8)});
        }
        out[2] = static_cast<uint8_t>(out.size()), out[3] = static_cast<uint8_t>(out.size() >> 8);
        return true;
    }
    if (h.index >= if_.size()) return bad("request for interface", h.index), false;
    Iface& f = if_[h.index];
    if (h.requesttype == 0x81 && h.request == 6 && type == 0x22) {
        if (f.desc.empty()) return false;
        if (h.length != f.desc.size()) bad("report descriptor request of length", h.length);
        out = f.desc;
        return true;
    }
    if (h.requesttype == 0x21 && h.request == 0x0A) return f.boot != 0; // SET_IDLE, optional for the others
    if (h.requesttype == 0x21 && h.request == 0x0B) {
        if (!f.boot) return bad("SET_PROTOCOL for interface", h.index), false;
        f.protocol = static_cast<uint8_t>(h.value);
        return true;
    }
    bad("unexpected request", static_cast<unsigned>(h.requesttype) << 8 | h.request);
    return false;
}

void Device::send_info() {
    usb_redir_interface_info_header ifc{};
    usb_redir_ep_info_header e{};
    for (int i = 0; i < 32; ++i) e.type[i] = usb_redir_type_invalid;
    e.type[0] = e.type[16] = usb_redir_type_control;
    if (config_) {
        ifc.interface_count = static_cast<uint32_t>(if_.size());
        for (size_t i = 0; i < if_.size(); ++i) {
            ifc.interface[i] = static_cast<uint8_t>(i);
            ifc.interface_class[i] = 3;
            e.type[17 + i] = usb_redir_type_interrupt;
            e.interface[17 + i] = static_cast<uint8_t>(i);
            e.max_packet_size[17 + i] = if_[i].mps;
            e.interval[17 + i] = 8;
        }
    }
    usbredirparser_send_interface_info(p_, &ifc);
    usbredirparser_send_ep_info(p_, &e);
}

void Device::pump() {
    const uint64_t t = now_ms();
    for (size_t i = 0; i < if_.size(); ++i) {
        Iface& f = if_[i];
        if (!f.on || t < f.next || f.sent >= f.reports.size() * loops_) continue;
        if (f.boot && f.desc.empty() && f.protocol != 0) {
            bad("boot protocol expected on interface", static_cast<unsigned>(i));
            f.on = false;
            continue;
        }
        const Bytes& r = f.reports[f.sent++ % f.reports.size()];
        for (size_t at = 0; at < r.size(); at += f.mps) {
            const size_t n = std::min<size_t>(f.mps, r.size() - at);
            usb_redir_interrupt_packet_header h{static_cast<uint8_t>(0x81 + i), usb_redir_success, static_cast<uint16_t>(n)};
            usbredirparser_send_interrupt_packet(p_, intr_id_++, &h, const_cast<uint8_t*>(r.data()) + at, static_cast<int>(n));
        }
        f.next = t + 20;
    }
}

void Device::callbacks() {
    p_->priv = this;
    p_->log_func = [](void*, int level, const char* msg) { if (level <= usbredirparser_warning) printf("usbredir: %s\n", msg); };
    p_->read_func = [](void* v, uint8_t* d, int n) -> int {
        const ssize_t r = recv(self(v)->fd_, d, n, 0);
        return r > 0 ? static_cast<int>(r) : r < 0 && errno == EAGAIN ? 0 : -1;
    };
    p_->write_func = [](void* v, uint8_t* d, int n) -> int {
        const ssize_t r = send(self(v)->fd_, d, n, MSG_NOSIGNAL);
        return r >= 0 ? static_cast<int>(r) : errno == EAGAIN ? 0 : -1;
    };
    p_->hello_func = [](void* v, usb_redir_hello_header*) {
        Device* d = self(v);
        d->send_info();
        usb_redir_device_connect_header c{d->speed_, 0, 0, 0, 0x1D6B, 0x0105, 0x0100};
        usbredirparser_send_device_connect(d->p_, &c);
    };
    p_->reset_func = [](void* v) {
        self(v)->config_ = 0;
        for (Iface& f : self(v)->if_) f.on = false, f.protocol = 1, f.sent = 0;
    };
    p_->set_configuration_func = [](void* v, uint64_t id, usb_redir_set_configuration_header* h) {
        Device* d = self(v);
        const bool ok = h->configuration <= 1;
        if (ok) d->config_ = h->configuration;
        d->send_info();
        usb_redir_configuration_status_header s{static_cast<uint8_t>(ok ? usb_redir_success : usb_redir_stall), d->config_};
        usbredirparser_send_configuration_status(d->p_, id, &s);
    };
    p_->get_configuration_func = [](void* v, uint64_t id) {
        usb_redir_configuration_status_header s{usb_redir_success, self(v)->config_};
        usbredirparser_send_configuration_status(self(v)->p_, id, &s);
    };
    static const auto kIntr = [](void* v, uint64_t id, uint8_t ep, bool on) {
        Device* d = self(v);
        const size_t i = static_cast<size_t>(ep & 15) - 1;
        if (i < d->if_.size()) d->if_[i].on = on, d->if_[i].next = now_ms() + 100;
        usb_redir_interrupt_receiving_status_header s{usb_redir_success, ep};
        usbredirparser_send_interrupt_receiving_status(d->p_, id, &s);
    };
    p_->start_interrupt_receiving_func = [](void* v, uint64_t id, usb_redir_start_interrupt_receiving_header* h) { kIntr(v, id, h->endpoint, true); };
    p_->stop_interrupt_receiving_func = [](void* v, uint64_t id, usb_redir_stop_interrupt_receiving_header* h) { kIntr(v, id, h->endpoint, false); };
    p_->cancel_data_packet_func = [](void*, uint64_t) {};
    p_->control_packet_func = [](void* v, uint64_t id, usb_redir_control_packet_header* h, uint8_t* data, int) {
        Device* d = self(v);
        Bytes out;
        usb_redir_control_packet_header r = *h;
        const bool ok = d->control(*h, out);
        if (out.size() > h->length) out.resize(h->length);
        r.status = ok ? usb_redir_success : usb_redir_stall;
        r.length = !ok ? 0 : h->requesttype & 0x80 ? out.size() : h->length;
        usbredirparser_send_control_packet(d->p_, id, &r, out.empty() ? nullptr : out.data(), static_cast<int>(out.size()));
        usbredirparser_free_packet_data(d->p_, data);
    };
}

int Device::run() {
    p_ = usbredirparser_create();
    callbacks();
    uint32_t caps[USB_REDIR_CAPS_SIZE]{};
    for (int c : {usb_redir_cap_connect_device_version, usb_redir_cap_ep_info_max_packet_size, usb_redir_cap_64bits_ids,
                  usb_redir_cap_32bits_bulk_length}) usbredirparser_caps_set_cap(caps, c);
    usbredirparser_init(p_, "krnl usb-hid-device", caps, USB_REDIR_CAPS_SIZE, usbredirparser_fl_usb_host);
    for (bool open = true; open;) {
        pollfd w{fd_, POLLIN, 0};
        if (usbredirparser_has_data_to_write(p_)) w.events |= POLLOUT;
        if (poll(&w, 1, 5) < 0 && errno != EINTR) break;
        if (w.revents & (POLLIN | POLLHUP | POLLERR)) open = usbredirparser_do_read(p_) != usbredirparser_read_io_error;
        pump();
        if (open && usbredirparser_has_data_to_write(p_)) open = usbredirparser_do_write(p_) == 0;
    }
    usbredirparser_destroy(p_);
    for (const Iface& f : if_) printf("%s: descriptor %zu bytes, %zu reports sent\n", f.name.c_str(), f.desc.size(), f.sent);
    printf("device: %u violations\n", violations_);
    return violations_ ? 1 : 0;
}

// QEMU creates the socket while it starts.
int connect_to(const char* path) {
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    if (strlen(path) >= sizeof(a.sun_path)) return -1;
    strcpy(a.sun_path, path);
    for (int t = 0; t < 500; ++t) {
        const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0) {
            fcntl(fd, F_SETFL, O_NONBLOCK);
            return fd;
        }
        close(fd);
        usleep(20000);
    }
    return -1;
}

} // namespace

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    std::vector<Iface> ifaces;
    uint8_t speed = 1;
    uint32_t loops = 1;
    for (char* s = argc > 2 ? strtok(argv[2], ",") : nullptr; s; s = strtok(nullptr, ",")) ifaces.push_back(make(s));
    for (int i = 3; i < argc; ++i) {
        if (!strncmp(argv[i], "speed=", 6)) speed = static_cast<uint8_t>(atoi(argv[i] + 6));
        else if (!strncmp(argv[i], "loops=", 6)) loops = static_cast<uint32_t>(atoi(argv[i] + 6));
        else return fprintf(stderr, "unknown option %s\n", argv[i]), 2;
    }
    if (ifaces.empty() || ifaces.size() > 8) return fprintf(stderr, "usage: %s <usb socket> <interface>[,...] [speed=n] [loops=n]\n", argv[0]), 2;
    const int fd = connect_to(argv[1]);
    if (fd < 0) return fprintf(stderr, "cannot connect to %s\n", argv[1]), 2;
    return Device(fd, ifaces, speed, loops).run();
}
