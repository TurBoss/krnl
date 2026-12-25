// Broadcom FullMAC firmware behind SDPCM: BCDC commands, events, scan, association, keys and Ethernet frames
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/brcmfmac/sdio_bus.h"
#include "wifi/wifi.h"

namespace net::brcm {

class SdioFullmac {
public:
    explicit SdioFullmac(abi::IoRing& ring) : ring_(ring), bus_(ring) {}

    // `board`: name in the NVRAM file, or null
    bool start(usr::SdioHost* host, const char* board, uint8_t mac[6]);
    wifi::WifiRadio radio(const uint8_t mac[6]);

private:
    // Firmware
    bool load();
    bool set_up();
    bool ready();
    void send_clm();
    uint32_t down(wifi::WifiSta& sta, uint32_t now_ms);

    // BCDC commands; `status`: what the firmware says to a refused one
    bool command(uint32_t cmd, bool set, const void* out, uint32_t out_len, void* in, uint32_t in_len, int32_t* status = nullptr);
    bool set32(uint32_t cmd, uint32_t val);
    bool set_var(const char* name, const void* data, uint32_t len);
    bool set_var32(const char* name, uint32_t val);
    bool get_var(const char* name, void* data, uint32_t len);

    void handle(wifi::WifiSta& sta, SdpcmFrame* f);
    void event(wifi::WifiSta& sta, const uint8_t* frame, uint32_t len);
    void scan_result(wifi::WifiSta& sta, uint32_t status, const uint8_t* data, uint32_t len);
    void end_scan();
    uint16_t chanspec(uint16_t freq_mhz) const;
    uint16_t chanspec_freq(uint16_t spec) const;

    // wifi::FullmacOps
    bool scan(const uint8_t* ssid, size_t ssid_len);
    bool join(const wifi::FullmacJoin& join);
    void leave(const uint8_t bssid[6], uint16_t reason);
    bool set_key(const wifi::FullmacKey& key);
    bool tx_eth(const uint8_t* frame, size_t len);
    uint32_t poll(wifi::WifiSta& sta, uint32_t now_ms);
    bool set_radio(bool on);
    int16_t rssi();
    uint16_t rate();
    void diag(char* buf, size_t len);
    void stop();

    static SdioFullmac* self(void* ctx) { return static_cast<SdioFullmac*>(ctx); }
    static const wifi::FullmacOps kOps;

    abi::IoRing& ring_;
    SdpcmBus bus_;
    const char* board_ = nullptr;
    uint8_t mac_[6]{};
    uint8_t bssid_[6]{};
    uint32_t d11_ = 0;       // 1: channel numbers of 802.11n, 2: 802.11ac
    uint32_t load_at_ = 0;   // ms, next try to find the firmware
    uint32_t load_tries_ = 0;
    uint32_t restarts_ = 0;
    uint16_t request_ = 0, scan_id_ = 0;
    bool running_ = false, scanning_ = false, told_missing_ = false, failed_ = false;
    bool mac_given_ = false; // it is not the one of the chip
};

} // namespace net::brcm
