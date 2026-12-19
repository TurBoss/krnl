// Bluetooth A2DP Source & AVDTP 1.3 Signaling / Media Streaming for krnl
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "bt/profiles/sbc.h"

#include <stddef.h>
#include <stdint.h>

namespace bt {

// AVDTP 1.3 Packet Types (bits [3:2] of byte 0)
constexpr uint8_t kAvdtpPktSingle   = 0x00u;
constexpr uint8_t kAvdtpPktStart    = 0x01u;
constexpr uint8_t kAvdtpPktContinue = 0x02u;
constexpr uint8_t kAvdtpPktEnd      = 0x03u;

// AVDTP 1.3 Message Types (bits [1:0] of byte 0)
constexpr uint8_t kAvdtpMsgCommand        = 0x00u;
constexpr uint8_t kAvdtpMsgGeneralReject  = 0x01u;
constexpr uint8_t kAvdtpMsgResponseAccept = 0x02u;
constexpr uint8_t kAvdtpMsgResponseReject = 0x03u;

// AVDTP 1.3 Signal Identifiers (bits [5:0] of byte 1)
constexpr uint8_t kAvdtpSigDiscover           = 0x01u;
constexpr uint8_t kAvdtpSigGetCapabilities    = 0x02u;
constexpr uint8_t kAvdtpSigSetConfiguration   = 0x03u;
constexpr uint8_t kAvdtpSigGetConfiguration   = 0x04u;
constexpr uint8_t kAvdtpSigReconfigure        = 0x05u;
constexpr uint8_t kAvdtpSigOpen               = 0x06u;
constexpr uint8_t kAvdtpSigStart              = 0x07u;
constexpr uint8_t kAvdtpSigClose              = 0x08u;
constexpr uint8_t kAvdtpSigSuspend            = 0x09u;
constexpr uint8_t kAvdtpSigAbort              = 0x0Au;
constexpr uint8_t kAvdtpSigGetAllCapabilities = 0x0Cu;

// AVDTP Service Categories
constexpr uint8_t kAvdtpSvcMediaTransport = 0x01u;
constexpr uint8_t kAvdtpSvcMediaCodec     = 0x07u;

// AVDTP Media & Endpoint types
constexpr uint8_t kAvdtpMediaAudio = 0x00u;
constexpr uint8_t kAvdtpTsepSource = 0x00u;
constexpr uint8_t kAvdtpTsepSink   = 0x01u;
constexpr uint8_t kA2dpCodecSbc    = 0x00u;

// A2DP SBC Codec Information Element bitmasks
constexpr uint8_t kA2dpSbcFreq16000       = 0x80u;
constexpr uint8_t kA2dpSbcFreq32000       = 0x40u;
constexpr uint8_t kA2dpSbcFreq44100       = 0x20u;
constexpr uint8_t kA2dpSbcFreq48000       = 0x10u;
constexpr uint8_t kA2dpSbcModeMono        = 0x08u;
constexpr uint8_t kA2dpSbcModeDualChannel = 0x04u;
constexpr uint8_t kA2dpSbcModeStereo      = 0x02u;
constexpr uint8_t kA2dpSbcModeJointStereo = 0x01u;
constexpr uint8_t kA2dpSbcBlocks4         = 0x80u;
constexpr uint8_t kA2dpSbcBlocks8         = 0x40u;
constexpr uint8_t kA2dpSbcBlocks12        = 0x20u;
constexpr uint8_t kA2dpSbcBlocks16        = 0x10u;
constexpr uint8_t kA2dpSbcSubbands4       = 0x08u;
constexpr uint8_t kA2dpSbcSubbands8       = 0x04u;
constexpr uint8_t kA2dpSbcAllocSnr        = 0x02u;
constexpr uint8_t kA2dpSbcAllocLoudness   = 0x01u;

enum class A2dpState : uint8_t {
    kIdle = 0,
    kDiscovering,
    kGettingCapabilities,
    kConfiguring,
    kConfigured,
    kOpening,
    kOpen,
    kStarting,
    kStreaming,
    kSuspending,
    kClosing,
    kAborting,
};

struct RemoteSep {
    uint8_t seid       = 0;
    bool    in_use     = false;
    uint8_t media_type = 0;
    uint8_t tsep       = 0;
};

struct SbcCapabilities {
    uint8_t freq_mask     = 0;
    uint8_t mode_mask     = 0;
    uint8_t blocks_mask   = 0;
    uint8_t subbands_mask = 0;
    uint8_t alloc_mask    = 0;
    uint8_t min_bitpool   = 2;
    uint8_t max_bitpool   = 53;
    bool    valid         = false;
};

// Decoupled L2CAP transport & lifecycle callbacks for A2DP Source
struct A2dpCallbacks {
    void* ctx = nullptr;

    // Send AVDTP signaling PDU over L2CAP signaling channel (PSM 0x0019)
    bool (*send_sig)(void* ctx, const uint8_t* data, size_t len) = nullptr;
    // Send RTP+SBC media packet over L2CAP media channel (second PSM 0x0019)
    bool (*send_media)(void* ctx, const uint8_t* data, size_t len) = nullptr;

    // Called when AVDTP OPEN is accepted; transport should open the media L2CAP channel
    // and then invoke A2dpSource::on_media_connected(mtu).
    bool (*open_media_channel)(void* ctx) = nullptr;
    // Optional: called when AVDTP CLOSE or ABORT completes.
    void (*close_media_channel)(void* ctx) = nullptr;

    // Optional state transition notification
    void (*on_state_change)(void* ctx, A2dpState old_state, A2dpState new_state) = nullptr;
};

class A2dpSource {
public:
    static constexpr size_t kMaxRemoteSeps  = 16;
    static constexpr size_t kMaxMediaPacket = 1024;
    static constexpr size_t kRtpHeaderLen   = 12;
    static constexpr size_t kSbcPayloadHdr  = 1;

    A2dpSource() = default;
    explicit A2dpSource(const A2dpCallbacks& cb) : cb_(cb) {}

    void set_callbacks(const A2dpCallbacks& cb) { cb_ = cb; }
    void set_preferred_freq(uint32_t freq) { preferred_freq_ = freq; }
    void set_auto_start(bool auto_start) { auto_start_ = auto_start; }
    void set_local_seid(uint8_t seid) { local_seid_ = (seid >= 1 && seid <= 62) ? seid : 1u; }
    void set_ssrc(uint32_t ssrc) { rtp_ssrc_ = ssrc; }

    void reset();

    // State & negotiated parameters
    A2dpState state() const { return state_; }
    bool is_streaming() const { return state_ == A2dpState::kStreaming; }
    uint8_t remote_seid() const { return active_remote_seid_; }
    const SbcConfig& sbc_config() const { return sbc_cfg_; }
    uint16_t media_mtu() const { return media_mtu_; }
    uint8_t last_error_code() const { return last_error_; }

    // AVDTP Source signaling triggers
    bool start_discovery(); // Sends DISCOVER (0x01) -> auto-negotiates up to OPEN
    bool send_start();      // Sends START (0x07)
    bool send_suspend();    // Sends SUSPEND (0x09)
    bool send_close();      // Sends CLOSE (0x08)
    bool send_abort();      // Sends ABORT (0x0A)

    // Inbound AVDTP signaling PDU (from L2CAP signaling channel, PSM 0x0019)
    void on_sig_pdu(const uint8_t* data, size_t len);

    // Media transport channel notifications
    void on_media_connected(uint16_t media_mtu = 672);
    void on_media_disconnected();

    // Audio streaming: buffers interleaved PCM frames (2 samples/frame for stereo/dual/joint,
    // 1 sample/frame for mono), SBC-encodes, packetizes with RTP + A2DP SBC header,
    // and transmits via send_media(). Returns number of media packets transmitted.
    size_t write_pcm(const int16_t* pcm_interleaved, size_t num_frames);
    bool   flush_media();

private:
    void set_state(A2dpState next);
    uint8_t next_tx_label();

    bool send_sig_cmd(uint8_t sig_id, const uint8_t* params, size_t param_len);
    bool send_sig_rsp(uint8_t tx_label, uint8_t sig_id, bool accept,
                      const uint8_t* params, size_t param_len);

    void handle_response_accept(uint8_t sig_id, const uint8_t* params, size_t param_len);
    void handle_response_reject(uint8_t sig_id, const uint8_t* params, size_t param_len);
    void handle_incoming_command(uint8_t tx_label, uint8_t sig_id,
                                 const uint8_t* params, size_t param_len);

    bool probe_next_sink_sep(bool use_all_caps);
    bool parse_capabilities(const uint8_t* params, size_t len, SbcCapabilities& out_sbc);
    bool negotiate_sbc(const SbcCapabilities& remote, SbcConfig& out_cfg) const;
    bool send_set_configuration(uint8_t acp_seid, const SbcConfig& cfg);
    bool send_open(uint8_t acp_seid);

    void reset_media_packetizer();
    bool emit_media_packet();

    A2dpCallbacks cb_{};
    A2dpState     state_ = A2dpState::kIdle;
    uint32_t      preferred_freq_ = 44100;
    bool          auto_start_ = true;
    uint8_t       local_seid_ = 1;
    uint8_t       tx_label_ = 0;
    uint8_t       last_error_ = 0;

    // Remote SEP discovery state
    RemoteSep     remote_seps_[kMaxRemoteSeps]{};
    size_t        remote_sep_count_ = 0;
    size_t        probe_sep_index_ = 0;
    uint8_t       active_remote_seid_ = 0;
    bool          tried_all_caps_ = false;

    // Negotiated SBC encoder & media channel state
    SbcConfig     sbc_cfg_{};
    SbcEncoder    encoder_{};
    uint16_t      media_mtu_ = 672;
    bool          media_connected_ = false;

    // PCM staging buffer (up to 16 blocks * 8 subbands * 2 channels = 256 samples)
    int16_t       pcm_buf_[128 * 2]{};
    size_t        pcm_frames_buffered_ = 0;

    // RTP + SBC packet assembly buffer
    uint8_t       media_pkt_buf_[kMaxMediaPacket]{};
    size_t        media_pkt_len_ = 0;
    uint8_t       frames_in_pkt_ = 0;
    uint8_t       max_frames_per_pkt_ = 1;
    uint16_t      rtp_seq_ = 0;
    uint32_t      rtp_timestamp_ = 0;
    uint32_t      rtp_ssrc_ = 0x4B524E4Cu; // "KRNL"
};

} // namespace bt
