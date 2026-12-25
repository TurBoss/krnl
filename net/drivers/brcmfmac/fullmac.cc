// Broadcom FullMAC firmware behind SDPCM: BCDC commands, events, scan, association, keys and Ethernet frames
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/brcmfmac/fullmac.h"

#include "common/klog.h"
#include "drivers/brcmfmac/firmware.h"

namespace net::brcm {
namespace {

using namespace usr;
using namespace wifi;

// Linux brcmfmac/bcdc.c:34-70
constexpr uint32_t kDcmdBytes = 16u, kDcmdError = 1u << 0, kDcmdSet = 1u << 1, kDcmdMaxBytes = 1518u;
constexpr uint32_t kDataHeader = 4u;
constexpr uint8_t kDataVersion = 2u << 4;
constexpr uint32_t kCommandMs = 2500u;

// Events, brcmfmac/fweh.h
constexpr uint32_t kEventSetSsid = 0, kEventDeauth = 5, kEventDeauthInd = 6, kEventDisassocInd = 12, kEventLink = 16;
constexpr uint32_t kEventIf = 54, kEventScanResult = 69;
constexpr uint32_t kStatusSuccess = 0, kStatusNoNetworks = 3, kStatusAbort = 4, kStatusPartial = 8;
constexpr uint32_t kEventMsg = 24u, kEventData = kEventMsg + 48u; // after the Ethernet and the Broadcom header
constexpr uint16_t kEtherTypeBroadcom = 0x886Cu, kLinkUp = 1u << 0;

constexpr uint32_t kWpaDisabled = 0u, kWpaPsk = 0x04u, kWpa2Psk = 0x80u;      // brcmu_wifi.h:217
constexpr uint32_t kWsecWep = 1u, kWsecTkip = 2u, kWsecAes = 4u;              // brcmu_wifi.h:205
constexpr uint32_t kAlgoWep40 = 1u, kAlgoTkip = 2u, kAlgoWep104 = 3u, kAlgoAesCcm = 4u;
constexpr uint32_t kPrimaryKey = 2u;                                         // fwil_types.h:75
constexpr uint32_t kRadioOff = 1u, kRadioMask = 1u << 16;
constexpr uint32_t kWlcScan = 50u;

// From NVRAM without an address, common.c:36
constexpr uint8_t kDefaultMac[6] = {0x00, 0x90, 0x4C, 0xC5, 0x12, 0x38};

constexpr uint32_t kLoadRetryMs = 500u, kLoadTries = 60u, kRestarts = 3u;

uint32_t wsec_of(WifiCipher c) {
    switch (c) {
    case WifiCipher::kWep40:
    case WifiCipher::kWep104: return kWsecWep;
    case WifiCipher::kTkip:   return kWsecTkip;
    case WifiCipher::kCcmp:   return kWsecAes;
    default:                  return 0;
    }
}

// 802.1d priority of a frame from its DSCP
uint8_t priority_of(const uint8_t* frame, size_t len) {
    if (len < 16u) return 0;
    const uint16_t type = abi::rd_be16(frame + 12);
    if (type == 0x0800u) return frame[15] >> 5;
    if (type == 0x86DDu) return (frame[14] & 0xFu) >> 1;
    return 0;
}

} // namespace

const FullmacOps SdioFullmac::kOps = {
    .scan = [](void* c, const uint8_t* ssid, size_t len) { return self(c)->scan(ssid, len); },
    .join = [](void* c, const FullmacJoin& j) { return self(c)->join(j); },
    .leave = [](void* c, const uint8_t* bssid, uint16_t reason) { self(c)->leave(bssid, reason); },
    .set_key = [](void* c, const FullmacKey& k) { return self(c)->set_key(k); },
    .tx_eth = [](void* c, const uint8_t* frame, size_t len) { return self(c)->tx_eth(frame, len); },
    .poll = [](void* c, WifiSta& sta, uint32_t now) { return self(c)->poll(sta, now); },
    .rssi = [](void* c) { return self(c)->rssi(); },
};

// --- Firmware ---

bool SdioFullmac::start(SdioHost* host, const char* board, uint8_t mac[6]) {
    board_ = board;
    bus_.chip.attach(host);
    SdioChip& chip = bus_.chip;
    if (!chip.start()) {
        KlogLine(ring_).s("brcmfmac: ").s(chip.error()).s(", chip 0x").x(chip.id(), 4);
        return false;
    }
    KlogLine(ring_).s("brcmfmac: Broadcom SDIO Wi-Fi ").s(chip.info()->name).s(" rev=").u(chip.revision());
    mac_given_ = nic_mac_valid(mac);
    if (mac_given_) __builtin_memcpy(mac_, mac, 6);
    (void)load();
    if (!nic_mac_valid(mac_)) nic_set_fallback_mac(mac_, 0x45u);
    __builtin_memcpy(mac, mac_, 6);
    return true;
}

bool SdioFullmac::load() {
    SdioChip& chip = bus_.chip;
    ++load_tries_;
    load_at_ = static_cast<uint32_t>(clock_us(ring_) / 1000u) + kLoadRetryMs;
    const FirmwareResult r = chip.load(board_);
    if (r == FirmwareResult::kNoFile) {
        if (!told_missing_)
            KlogLine(ring_).s("brcmfmac: ").s(chip.info()->name).s(" waits for /lib/firmware/brcm/").s(chip.info()->firmware).s(".bin");
        told_missing_ = true;
        return false;
    }
    if (r == FirmwareResult::kFailed) {
        KlogLine(ring_).s("brcmfmac: ").s(chip.info()->name).s(": ").s(chip.error());
        failed_ = true;
        return false;
    }
    KlogLine(ring_).s("brcmfmac: ").s(chip.info()->name).s(" firmware loaded (").u(chip.firmware_bytes()).s(" bytes, ")
        .s(chip.have_nvram() ? "nvram ok" : "no nvram").s(")");
    bus_.restart();
    scanning_ = false;
    running_ = true;
    if (!set_up()) {
        KlogLine(ring_).s("brcmfmac: ").s(chip.info()->name).s(" firmware does not answer");
        running_ = false;
        failed_ = true;
        return false;
    }
    const SdioHost* host = chip.card().host();
    if (host->irq) (void)chip.card().host()->enable_card_irq(true);
    return true;
}

// Channels that are allowed where, for chips whose firmware comes without them
void SdioFullmac::send_clm() {
    Vec<char> clm;
    if (!bus_.chip.find_file(board_, ".clm_blob", clm)) return;
    const bool ok = send_blob("clmload", reinterpret_cast<const uint8_t*>(clm.data()), clm.size(), [&](const uint8_t* req, size_t n) {
        return command(kWlcSetVar, true, req, static_cast<uint32_t>(n), nullptr, 0);
    });
    if (!ok) KlogLine(ring_).s("brcmfmac: the firmware refuses its regulatory data (clm_blob)");
}

// brcmf_sdio_bus_preinit, brcmf_c_preinit_dcmds and brcmf_config_dongle
bool SdioFullmac::set_up() {
    (void)set_var32("bus:txglom", 0); // no superframes from the chip
    uint8_t mac[6]{};
    if (!mac_given_ && get_var("cur_etheraddr", mac, 6) && nic_mac_valid(mac) &&
        __builtin_memcmp(mac, kDefaultMac, 6) != 0) {
        __builtin_memcpy(mac_, mac, 6);
    }
    if (!nic_mac_valid(mac_)) nic_set_fallback_mac(mac_, 0x45u);
    if (!set_var("cur_etheraddr", mac_, 6)) return false;
    send_clm();

    char version[256]{};
    if (get_var("ver", version, sizeof(version) - 1u)) {
        for (char& c : version) if (c == '\n' || c == '\r') c = '\0';
        KlogLine(ring_).s("brcmfmac: ").s(version);
    }
    uint8_t d11[4]{};
    d11_ = command(kWlcGetVersion, false, d11, 4, d11, 4) && abi::rd_le32(d11) == 2u ? 2u : 1u;

    uint8_t events[16]{};
    (void)get_var("event_msgs", events, sizeof(events));
    constexpr uint32_t kWanted[] = {kEventSetSsid, kEventDeauth, kEventDeauthInd, kEventDisassocInd, kEventLink, kEventIf, kEventScanResult};
    for (const uint32_t e : kWanted)
        events[e / 8u] = static_cast<uint8_t>(events[e / 8u] | 1u << (e % 8u));
    if (!set_var("event_msgs", events, sizeof(events))) return false;

    (void)set_var32("mpc", 1);
    (void)set32(kWlcSetScanChannelTime, 40);
    (void)set32(kWlcSetScanUnassocTime, 40);
    (void)set32(kWlcSetScanPassiveTime, 120);
    (void)set32(kWlcUp, 1);
    (void)set32(kWlcSetPm, 0);
    (void)set_var32("roam_off", 1); // WifiSta chooses the AP
    (void)set_var32("bcn_timeout", 4);
    (void)set32(kWlcSetFakeFrag, 1);
    return set32(kWlcSetInfra, 1);
}

// Requests of the user look for the firmware once more.
bool SdioFullmac::ready() { return running_ || (!failed_ && load()); }

uint32_t SdioFullmac::down(WifiSta& sta, uint32_t now_ms) {
    if (running_) {
        running_ = false;
        KlogLine(ring_).s("brcmfmac: ").s(bus_.chip.info()->name).s(" firmware stopped, rx errors ").u(bus_.rx_errors)
            .s(" tx errors ").u(bus_.tx_errors);
        sta.fullmac_link_lost("firmware");
        SdioHost* host = bus_.chip.card().host();
        if (host->irq) (void)host->enable_card_irq(false);
        bus_.rx.clear();
        load_at_ = now_ms + kLoadRetryMs;
        load_tries_ = 0;
        failed_ = ++restarts_ > kRestarts;
        return kLoadRetryMs;
    }
    if (failed_ || load_tries_ >= kLoadTries) return 0;
    if (static_cast<int32_t>(now_ms - load_at_) < 0) return load_at_ - now_ms;
    if (restarts_ && !bus_.chip.start(true)) {
        KlogLine(ring_).s("brcmfmac: restart: ").s(bus_.chip.error());
        failed_ = true;
        return 0;
    }
    return load() ? 1u : kLoadRetryMs;
}

// --- Commands ---

bool SdioFullmac::command(uint32_t cmd, bool set, const void* out, uint32_t out_len, void* in, uint32_t in_len, int32_t* status) {
    if (status) *status = 0;
    if (!running_ || bus_.stopped()) return false;
    const uint32_t len = out_len > in_len ? out_len : in_len;
    const uint32_t carried = kDcmdBytes + len < kDcmdMaxBytes ? len : kDcmdMaxBytes - kDcmdBytes;
    if (out_len > carried) return false;
    SdpcmFrame* f = SdpcmBus::make_frame(SdpcmChannel::kControl, kDcmdBytes + carried);
    if (!f) return false;
    const uint16_t id = ++request_;
    uint8_t* p = f->data();
    abi::wr_le32(p, cmd);
    abi::wr_le32(p + 4, len);
    abi::wr_le32(p + 8, static_cast<uint32_t>(id) << 16 | (set ? kDcmdSet : 0u));
    abi::wr_le32(p + 12, 0u);
    if (out_len) __builtin_memcpy(p + kDcmdBytes, out, out_len);
    const bool sent = bus_.send_control(f, kCommandMs);
    usr::free(f);
    while (sent) {
        SdpcmFrame* r = bus_.wait_control(kCommandMs);
        if (!r) break;
        const uint8_t* d = r->data();
        const uint32_t flags = r->len >= kDcmdBytes ? abi::rd_le32(d + 8) : 0u;
        // answers to requests that were given up
        if (r->len < kDcmdBytes || flags >> 16 != id) {
            usr::free(r);
            continue;
        }
        const bool ok = !(flags & kDcmdError);
        if (!ok && status) *status = static_cast<int32_t>(abi::rd_le32(d + 12));
        if (ok && in_len) {
            const uint32_t have = r->len - kDcmdBytes;
            __builtin_memcpy(in, d + kDcmdBytes, have < in_len ? have : in_len);
        }
        usr::free(r);
        return ok;
    }
    return false;
}

bool SdioFullmac::set32(uint32_t cmd, uint32_t val) {
    uint8_t b[4];
    abi::wr_le32(b, val);
    return command(cmd, true, b, sizeof(b), nullptr, 0);
}

bool SdioFullmac::set_var(const char* name, const void* data, uint32_t len) {
    Vec<uint8_t> req;
    return req.append(reinterpret_cast<const uint8_t*>(name), cstr_len(name) + 1u) && req.append(static_cast<const uint8_t*>(data), len) &&
           command(kWlcSetVar, true, req.data(), static_cast<uint32_t>(req.size()), nullptr, 0);
}

bool SdioFullmac::set_var32(const char* name, uint32_t val) {
    uint8_t b[4];
    abi::wr_le32(b, val);
    return set_var(name, b, sizeof(b));
}

bool SdioFullmac::get_var(const char* name, void* data, uint32_t len) {
    Vec<uint8_t> req;
    return req.append(reinterpret_cast<const uint8_t*>(name), cstr_len(name) + 1u) && req.resize(req.size() + len) &&
           command(kWlcGetVar, false, req.data(), static_cast<uint32_t>(req.size()), data, len);
}

// --- Channels, brcmutil/d11.c ---

uint16_t SdioFullmac::chanspec(uint16_t freq_mhz) const {
    const uint8_t ch = freq_to_channel(freq_mhz);
    const bool high = freq_mhz >= 5000u;
    if (d11_ == 2u) return static_cast<uint16_t>(ch | 0x1000u | (high ? 0xC000u : 0u));
    return static_cast<uint16_t>(ch | 0x0800u | 0x0300u | (high ? 0x1000u : 0x2000u));
}

// Of the control channel
uint16_t SdioFullmac::chanspec_freq(uint16_t spec) const {
    int32_t ch = spec & 0xFFu;
    bool high = false;
    if (d11_ == 2u) {
        high = (spec & 0xC000u) == 0xC000u;
        const uint32_t width = spec & 0x3800u;
        const int32_t sub = (spec & 0x0700u) >> 8;
        if (width == 0x1800u) ch += sub ? 2 : -2;
        else if (width == 0x2000u) ch += sub * 4 - 6;
    } else {
        high = (spec & 0xF000u) == 0x1000u;
        if ((spec & 0x0C00u) == 0x0C00u) ch += (spec & 0x0300u) == 0x0100u ? -2 : 2;
    }
    return channel_to_freq(static_cast<uint8_t>(ch), high ? WifiBand::k5Ghz : WifiBand::k2Ghz);
}

// --- Events and frames ---

void SdioFullmac::end_scan() {
    if (!scanning_) return;
    scanning_ = false;
    (void)set_var32("mpc", 1);
}

void SdioFullmac::scan_result(WifiSta& sta, uint32_t status, const uint8_t* data, uint32_t len) {
    if (!scanning_ || status == kStatusAbort) return;
    // buflen, version, sync_id, bss_count, then the networks: fwil_types.h:470,317
    if (status == kStatusPartial) {
        if (len < 12u || abi::rd_le16(data + 8) != scan_id_) return;
        uint32_t at = 12u;
        for (uint32_t n = abi::rd_le16(data + 10); n && at + 128u <= len; --n) {
            const uint8_t* b = data + at;
            const uint32_t size = abi::rd_le32(b + 4), ie_at = abi::rd_le16(b + 116), ie_len = abi::rd_le32(b + 120);
            if (size < 128u || size > len - at || ie_at > size || ie_len > size - ie_at) return;
            const uint16_t freq = chanspec_freq(abi::rd_le16(b + 72));
            if (freq) sta.fullmac_bss(b + 8, abi::rd_le16(b + 16), freq, b + ie_at, ie_len, static_cast<int16_t>(abi::rd_le16(b + 78)));
            at += size;
        }
        return;
    }
    end_scan();
    sta.fullmac_scan_done();
}

void SdioFullmac::event(WifiSta& sta, const uint8_t* p, uint32_t len) {
    constexpr uint8_t kOui[3] = {0x00, 0x10, 0x18};
    if (len < kEventData || abi::rd_be16(p + 12) != kEtherTypeBroadcom || __builtin_memcmp(p + 19, kOui, 3) != 0 ||
        abi::rd_be16(p + 22) != 1u)
        return;
    const uint8_t* m = p + kEventMsg;
    const uint16_t flags = abi::rd_be16(m + 2);
    const uint32_t type = abi::rd_be32(m + 4), status = abi::rd_be32(m + 8), size = abi::rd_be32(m + 20);
    if (size > len - kEventData) return;
    switch (type) { // brcmf_is_linkup, linkdown and nonetwork, cfg80211.c:6095-6170
    case kEventSetSsid:
        if (status == kStatusSuccess) sta.fullmac_joined();
        else sta.fullmac_link_lost(status == kStatusNoNetworks ? "no_ap" : "assoc_failed");
        break;
    case kEventLink:
        if (status == kStatusNoNetworks) sta.fullmac_link_lost("no_ap");
        else if (!(flags & kLinkUp) && sta.state != WifiState::kAssoc) sta.fullmac_link_lost("link");
        break;
    case kEventDeauth:
    case kEventDeauthInd:
    case kEventDisassocInd:
        // the end of the previous association can come after the start of the next one
        if (sta.state != WifiState::kAssoc) sta.fullmac_link_lost("deauth");
        break;
    case kEventScanResult:
        scan_result(sta, status, p + kEventData, size);
        break;
    default:
        break;
    }
}

void SdioFullmac::handle(WifiSta& sta, SdpcmFrame* f) {
    const uint8_t* p = f->data();
    if (f->len < kDataHeader || (p[0] & 0xF0u) != kDataVersion) return;
    const uint32_t skip = kDataHeader + p[3] * 4u;
    if (skip >= f->len) return;
    const uint32_t len = f->len - skip;
    p += skip;
    // never from the data channel: the sender there is anybody
    if (f->channel == SdpcmChannel::kEvent) event(sta, p, len);
    else sta.fullmac_rx_eth(p, len);
}

uint32_t SdioFullmac::poll(WifiSta& sta, uint32_t now_ms) {
    if (!running_ || bus_.stopped()) {
        const uint32_t next = down(sta, now_ms);
        if (!running_) return next;
    }
    __builtin_memcpy(sta.radio.mac, mac_, 6);
    if (bus_.pending() || bus_.unsent()) bus_.service();
    while (sta.fullmac_rx_room()) {
        SdpcmFrame* f = bus_.rx.pop();
        if (!f) break;
        handle(sta, f);
        usr::free(f);
    }
    if (bus_.stopped() || bus_.rx.front()) return 1u;
    if (bus_.unsent()) return 5u;
    bus_.idle();
    return bus_.clock_held() ? 100u : 0u;
}

// --- Requests ---

bool SdioFullmac::scan(const uint8_t* ssid, size_t ssid_len) {
    if (!ready() || ssid_len > 32u) return false;
    // brcmf_scan_params_le at 8: fwil_types.h:409-435
    uint8_t req[72]{};
    uint8_t* s = req + 8;
    const auto fill = [&](uint32_t probes, uint32_t channels) {
        __builtin_memset(s + 36, 0xFF, 6);
        s[42] = 2u; // any kind of network
        abi::wr_le32(s + 44, probes);
        __builtin_memset(s + 48, 0xFF, 12);
        abi::wr_le32(s + 60, channels);
    };
    if (scanning_) { // cfg80211.c:1197: a scan of the channel -1 ends the one that is on
        uint8_t abort[66]{};
        fill(1u, 1u);
        __builtin_memcpy(abort, s, 64);
        abi::wr_le16(abort + 64, 0xFFFFu);
        (void)command(kWlcScan, true, abort, sizeof(abort), nullptr, 0);
        end_scan();
    }
    __builtin_memset(req, 0, sizeof(req));
    abi::wr_le32(req, 1u);
    abi::wr_le16(req + 4, 1u); // start
    abi::wr_le16(req + 6, ++scan_id_);
    abi::wr_le32(s, static_cast<uint32_t>(ssid_len));
    if (ssid_len) __builtin_memcpy(s + 4, ssid, ssid_len);
    fill(0xFFFFFFFFu, 0u);
    (void)set_var32("mpc", 0);
    scanning_ = true;
    if (set_var("escan", req, sizeof(req))) return true;
    end_scan();
    return false;
}

// brcmf_cfg80211_connect, cfg80211.c:2380
bool SdioFullmac::join(const FullmacJoin& j) {
    if (!ready() || j.ssid_len > 32u) return false;
    end_scan();
    __builtin_memcpy(bssid_, j.bssid, 6);
    const bool wpa = j.sec == WifiSec::kWpa || j.sec == WifiSec::kWpa2;
    (void)set_var("wpaie", j.ie, wpa ? static_cast<uint32_t>(j.ie_len) : 0u);
    if (!set_var32("wpa_auth", !wpa ? kWpaDisabled : j.sec == WifiSec::kWpa2 ? kWpa2Psk : kWpaPsk) || !set_var32("auth", 0) ||
        !set_var32("wsec", wsec_of(j.pairwise) | wsec_of(j.group)))
        return false;
    if (j.sec == WifiSec::kWep) {
        const FullmacKey key{j.pairwise, 0, nullptr, j.wep_key, j.wep_key_len, 0};
        if (!set_key(key)) return false;
    }
    uint8_t req[70]{};
    const uint16_t spec = chanspec(j.freq_mhz);
    abi::wr_le32(req, static_cast<uint32_t>(j.ssid_len));
    __builtin_memcpy(req + 4, j.ssid, j.ssid_len);
    req[36] = 0xFFu;
    abi::wr_le32(req + 40, 320u / 20u); // probes, and ms on the channel: cfg80211.c:79
    abi::wr_le32(req + 44, 320u);
    abi::wr_le32(req + 48, 400u);
    abi::wr_le32(req + 52, 0xFFFFFFFFu);
    __builtin_memcpy(req + 56, j.bssid, 6);
    abi::wr_le32(req + 64, 1u);
    abi::wr_le16(req + 68, spec);
    if (set_var("join", req, sizeof(req))) return true;
    // older firmware: SSID and the address and channel of the AP
    uint8_t old[50]{};
    __builtin_memcpy(old, req, 36);
    __builtin_memcpy(old + 36, req + 56, 14);
    return command(kWlcSetSsid, true, old, sizeof(old), nullptr, 0);
}

void SdioFullmac::leave(const uint8_t bssid[6], uint16_t reason) {
    if (!running_) return;
    uint8_t req[12]{}; // brcmf_scb_val_le
    abi::wr_le32(req, reason);
    __builtin_memcpy(req + 4, bssid, 6);
    (void)command(kWlcDisassoc, true, req, sizeof(req), nullptr, 0);
}

// brcmf_wsec_key_le, fwil_types.h
bool SdioFullmac::set_key(const FullmacKey& key) {
    if (!running_ || key.len > 32u) return false;
    // message 4 of the handshake goes out without the key
    if (!bus_.drain(950u)) return false;
    uint8_t req[164]{};
    abi::wr_le32(req, key.index);
    abi::wr_le32(req + 4, static_cast<uint32_t>(key.len));
    __builtin_memcpy(req + 8, key.key, key.len);
    abi::wr_le32(req + 112, key.cipher == WifiCipher::kWep40 ? kAlgoWep40 : key.cipher == WifiCipher::kWep104 ? kAlgoWep104
                            : key.cipher == WifiCipher::kTkip ? kAlgoTkip : kAlgoAesCcm);
    const bool wep = wsec_of(key.cipher) == kWsecWep;
    if (key.peer || wep) abi::wr_le32(req + 116, kPrimaryKey);
    if (!wep) {
        abi::wr_le32(req + 132, 1u);
        abi::wr_le32(req + 140, static_cast<uint32_t>(key.rx_pn >> 16));
        abi::wr_le16(req + 144, static_cast<uint16_t>(key.rx_pn));
    }
    if (key.peer) __builtin_memcpy(req + 156, key.peer, 6);
    return set_var("wsec_key", req, sizeof(req));
}

bool SdioFullmac::tx_eth(const uint8_t* frame, size_t len) {
    if (!running_ || len < 14u || len > kEthMaxFrame) return false;
    SdpcmFrame* f = SdpcmBus::make_frame(SdpcmChannel::kData, kDataHeader + static_cast<uint32_t>(len));
    if (!f) return false;
    uint8_t* p = f->data();
    f->priority = priority_of(frame, len);
    p[0] = kDataVersion;
    p[1] = f->priority;
    __builtin_memcpy(p + kDataHeader, frame, len);
    return bus_.send_data(f);
}

bool SdioFullmac::set_radio(bool on) {
    if (!ready()) return false;
    if (!on) end_scan();
    return set32(on ? kWlcUp : kWlcDown, 1) && set32(kWlcSetRadio, kRadioMask | (on ? 0u : kRadioOff));
}

int16_t SdioFullmac::rssi() {
    uint8_t v[12]{};
    __builtin_memcpy(v + 4, bssid_, 6);
    return command(kWlcGetRssi, false, v, sizeof(v), v, sizeof(v)) ? static_cast<int16_t>(abi::rd_le32(v)) : int16_t{0};
}

uint16_t SdioFullmac::rate() {
    uint8_t v[4]{};
    return command(kWlcGetRate, false, v, sizeof(v), v, sizeof(v)) ? static_cast<uint16_t>(abi::rd_le32(v) / 2u) : uint16_t{0};
}

void SdioFullmac::diag(char* buf, size_t len) {
    Vec<char> t;
    if (!t.fmt("%s %s rx_err=%u tx_err=%u rx_drop=%u restarts=%u", bus_.chip.info()->name, running_ ? "running" : "no firmware",
               bus_.rx_errors, bus_.tx_errors, bus_.rx_dropped, restarts_) || !len) return;
    const size_t n = t.size() < len - 1u ? t.size() : len - 1u;
    __builtin_memcpy(buf, t.data(), n);
    buf[n] = '\0';
}

void SdioFullmac::stop() {
    SdioHost* host = bus_.chip.card().host();
    if (running_) (void)set32(kWlcDown, 1);
    if (host->irq) (void)host->enable_card_irq(false);
    running_ = false;
    failed_ = true;
}

WifiRadio SdioFullmac::radio(const uint8_t mac[6]) {
    WifiRadio r{};
    r.name = "brcmfmac";
    __builtin_memcpy(r.mac, mac, 6);
    r.caps = kWifiCap2Ghz | kWifiCap5Ghz | kWifiCapHwCrypto;
    r.prefer_5ghz = true;
    r.irq = bus_.chip.card().host()->irq;
    r.ctx = this;
    r.fullmac = &kOps;
    r.set_radio = [](void* c, bool on) { return self(c)->set_radio(on); };
    r.rx_has_pending = [](void* c) { return self(c)->running_ && (self(c)->bus_.rx.front() || self(c)->bus_.pending()); };
    r.tx_poll = [](void* c) { if (self(c)->running_ && self(c)->bus_.unsent()) self(c)->bus_.service(); };
    r.tx_rate = [](void* c) { return self(c)->rate(); };
    r.diag = [](void* c, char* buf, size_t len) { self(c)->diag(buf, len); };
    r.stop = [](void* c) { self(c)->stop(); };
    return r;
}

} // namespace net::brcm
