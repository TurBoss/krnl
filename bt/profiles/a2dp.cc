// Bluetooth A2DP Source & AVDTP 1.3 Signaling / Media Streaming for krnl
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "bt/profiles/a2dp.h"

namespace bt {

namespace {

uint8_t sbc_freq_to_bit(uint32_t freq) {
    switch (freq) {
        case 16000: return kA2dpSbcFreq16000;
        case 32000: return kA2dpSbcFreq32000;
        case 44100: return kA2dpSbcFreq44100;
        case 48000: return kA2dpSbcFreq48000;
        default:    return 0;
    }
}

uint8_t sbc_mode_to_bit(SbcMode mode) {
    switch (mode) {
        case SbcMode::kMono:        return kA2dpSbcModeMono;
        case SbcMode::kDualChannel: return kA2dpSbcModeDualChannel;
        case SbcMode::kStereo:      return kA2dpSbcModeStereo;
        case SbcMode::kJointStereo: return kA2dpSbcModeJointStereo;
    }
    return 0;
}

uint8_t sbc_blocks_to_bit(uint8_t blocks) {
    switch (blocks) {
        case 4:  return kA2dpSbcBlocks4;
        case 8:  return kA2dpSbcBlocks8;
        case 12: return kA2dpSbcBlocks12;
        case 16: return kA2dpSbcBlocks16;
        default: return 0;
    }
}

uint8_t sbc_subbands_to_bit(uint8_t subbands) {
    return (subbands == 8u) ? kA2dpSbcSubbands8 : kA2dpSbcSubbands4;
}

uint8_t sbc_alloc_to_bit(SbcAlloc alloc) {
    return (alloc == SbcAlloc::kLoudness) ? kA2dpSbcAllocLoudness : kA2dpSbcAllocSnr;
}

uint8_t aptx_freq_to_bit(uint32_t freq) {
    switch (freq) {
        case 44100: return kA2dpAptxFreq44100;
        case 48000: return kA2dpAptxFreq48000;
        default:    return 0;
    }
}

uint16_t read_le16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

uint32_t read_le32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

void write_be16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[1] = static_cast<uint8_t>(v & 0xFFu);
}

void write_be32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>((v >> 24) & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[3] = static_cast<uint8_t>(v & 0xFFu);
}

} // namespace

const char* codec_name(A2dpCodec codec) {
    switch (codec) {
        case A2dpCodec::kSbc:    return "sbc";
        case A2dpCodec::kAptx:   return "aptx";
        case A2dpCodec::kAptxHd: return "aptxhd";
        case A2dpCodec::kAuto:   return "none";
    }
    return "none";
}

uint32_t A2dpSource::active_sample_rate() const {
    if (active_codec_ == A2dpCodec::kAptx || active_codec_ == A2dpCodec::kAptxHd) {
        return aptx_freq_;
    }
    if (active_codec_ == A2dpCodec::kSbc) {
        return sbc_cfg_.freq;
    }
    return 0u;
}

void A2dpSource::reset() {
    state_ = A2dpState::kIdle;
    active_codec_ = A2dpCodec::kAuto;
    pending_codec_ = A2dpCodec::kAuto;
    tx_label_ = 0;
    last_error_ = 0;
    remote_sep_count_ = 0;
    probe_sep_index_ = 0;
    candidate_count_ = 0;
    active_remote_seid_ = 0;
    tried_all_caps_ = false;
    media_connected_ = false;
    encoder_.reset();
    aptx_encoder_.reset();
    reset_media_packetizer();
    rtp_seq_ = 0;
    rtp_timestamp_ = 0;
}

void A2dpSource::set_state(A2dpState next) {
    if (state_ == next) return;
    const A2dpState prev = state_;
    state_ = next;
    if (cb_.on_state_change) {
        cb_.on_state_change(cb_.ctx, prev, next);
    }
}

uint8_t A2dpSource::next_tx_label() {
    const uint8_t lbl = tx_label_;
    tx_label_ = static_cast<uint8_t>((tx_label_ + 1u) & 0x0Fu);
    return lbl;
}

bool A2dpSource::send_sig_cmd(uint8_t sig_id, const uint8_t* params, size_t param_len) {
    if (!cb_.send_sig || param_len > 62u) return false;
    uint8_t pkt[64];
    const uint8_t lbl = next_tx_label();
    pkt[0] = static_cast<uint8_t>((lbl << 4) | (kAvdtpPktSingle << 2) | kAvdtpMsgCommand);
    pkt[1] = static_cast<uint8_t>(sig_id & 0x3Fu);
    for (size_t i = 0; i < param_len; ++i) {
        pkt[2 + i] = params[i];
    }
    return cb_.send_sig(cb_.ctx, pkt, 2 + param_len);
}

bool A2dpSource::send_sig_rsp(uint8_t tx_label, uint8_t sig_id, bool accept,
                              const uint8_t* params, size_t param_len) {
    if (!cb_.send_sig || param_len > 62u) return false;
    uint8_t pkt[64];
    const uint8_t msg = accept ? kAvdtpMsgResponseAccept : kAvdtpMsgResponseReject;
    pkt[0] = static_cast<uint8_t>(((tx_label & 0x0Fu) << 4) | (kAvdtpPktSingle << 2) | msg);
    pkt[1] = static_cast<uint8_t>(sig_id & 0x3Fu);
    for (size_t i = 0; i < param_len; ++i) {
        pkt[2 + i] = params[i];
    }
    return cb_.send_sig(cb_.ctx, pkt, 2 + param_len);
}

bool A2dpSource::start_discovery() {
    remote_sep_count_ = 0;
    probe_sep_index_ = 0;
    candidate_count_ = 0;
    active_remote_seid_ = 0;
    active_codec_ = A2dpCodec::kAuto;
    pending_codec_ = A2dpCodec::kAuto;
    tried_all_caps_ = false;
    last_error_ = 0;

    if (!send_sig_cmd(kAvdtpSigDiscover, nullptr, 0)) return false;
    set_state(A2dpState::kDiscovering);
    return true;
}

bool A2dpSource::send_start() {
    if (active_remote_seid_ == 0) return false;
    const uint8_t param = static_cast<uint8_t>(active_remote_seid_ << 2);
    if (!send_sig_cmd(kAvdtpSigStart, &param, 1)) return false;
    set_state(A2dpState::kStarting);
    return true;
}

bool A2dpSource::send_suspend() {
    if (active_remote_seid_ == 0) return false;
    flush_media();
    const uint8_t param = static_cast<uint8_t>(active_remote_seid_ << 2);
    if (!send_sig_cmd(kAvdtpSigSuspend, &param, 1)) return false;
    set_state(A2dpState::kSuspending);
    return true;
}

bool A2dpSource::send_close() {
    if (active_remote_seid_ == 0) return false;
    flush_media();
    const uint8_t param = static_cast<uint8_t>(active_remote_seid_ << 2);
    if (!send_sig_cmd(kAvdtpSigClose, &param, 1)) return false;
    set_state(A2dpState::kClosing);
    return true;
}

bool A2dpSource::send_abort() {
    if (active_remote_seid_ == 0) return false;
    const uint8_t param = static_cast<uint8_t>(active_remote_seid_ << 2);
    if (!send_sig_cmd(kAvdtpSigAbort, &param, 1)) return false;
    set_state(A2dpState::kAborting);
    return true;
}

void A2dpSource::on_sig_pdu(const uint8_t* data, size_t len) {
    if (!data || len < 2) return;

    const uint8_t hdr0     = data[0];
    const uint8_t tx_label = (hdr0 >> 4) & 0x0Fu;
    const uint8_t pkt_type = (hdr0 >> 2) & 0x03u;
    const uint8_t msg_type = hdr0 & 0x03u;

    if (pkt_type != kAvdtpPktSingle) return;

    const uint8_t sig_id = data[1] & 0x3Fu;
    const uint8_t* params = data + 2;
    const size_t param_len = len - 2;

    if (msg_type == kAvdtpMsgResponseAccept) {
        handle_response_accept(sig_id, params, param_len);
    } else if (msg_type == kAvdtpMsgResponseReject || msg_type == kAvdtpMsgGeneralReject) {
        handle_response_reject(sig_id, params, param_len);
    } else if (msg_type == kAvdtpMsgCommand) {
        handle_incoming_command(tx_label, sig_id, params, param_len);
    }
}

void A2dpSource::handle_response_accept(uint8_t sig_id, const uint8_t* params, size_t param_len) {
    switch (sig_id) {
        case kAvdtpSigDiscover: {
            remote_sep_count_ = 0;
            candidate_count_ = 0;
            for (size_t i = 0; i + 1 < param_len && remote_sep_count_ < kMaxRemoteSeps; i += 2) {
                RemoteSep sep{};
                sep.seid       = static_cast<uint8_t>((params[i] >> 2) & 0x3Fu);
                sep.in_use     = ((params[i] >> 1) & 0x01u) != 0u;
                sep.media_type = static_cast<uint8_t>((params[i + 1] >> 4) & 0x0Fu);
                sep.tsep       = static_cast<uint8_t>((params[i + 1] >> 3) & 0x01u);
                if (sep.seid >= 1u && sep.seid <= 62u) {
                    remote_seps_[remote_sep_count_++] = sep;
                }
            }
            probe_sep_index_ = 0;
            if (!probe_next_sink_sep(true)) {
                set_state(A2dpState::kIdle);
            }
            break;
        }

        case kAvdtpSigGetAllCapabilities:
        case kAvdtpSigGetCapabilities: {
            DiscoveredCodecSep sep{};
            if (parse_capabilities(active_remote_seid_, params, param_len, sep) &&
                candidate_count_ < kMaxCandidateSeps) {
                candidates_[candidate_count_++] = sep;
            }
            // Query ALL discovered Audio Sink SEPs before selecting the best codec
            ++probe_sep_index_;
            if (probe_next_sink_sep(true)) {
                break;
            }
            if (!select_and_configure_best_sep()) {
                set_state(A2dpState::kIdle);
            }
            break;
        }

        case kAvdtpSigSetConfiguration: {
            active_codec_ = pending_codec_;
            if (active_codec_ == A2dpCodec::kSbc) {
                encoder_.init(sbc_cfg_);
            } else if (active_codec_ == A2dpCodec::kAptx) {
                aptx_encoder_.init(AptxVariant::kAptx, aptx_freq_);
            } else if (active_codec_ == A2dpCodec::kAptxHd) {
                aptx_encoder_.init(AptxVariant::kAptxHd, aptx_freq_);
            }
            reset_media_packetizer();
            set_state(A2dpState::kConfigured);
            if (send_open(active_remote_seid_)) {
                set_state(A2dpState::kOpening);
            }
            break;
        }

        case kAvdtpSigOpen: {
            set_state(A2dpState::kOpen);
            if (cb_.open_media_channel) {
                cb_.open_media_channel(cb_.ctx);
            }
            break;
        }

        case kAvdtpSigStart: {
            set_state(A2dpState::kStreaming);
            break;
        }

        case kAvdtpSigSuspend: {
            reset_media_packetizer();
            set_state(A2dpState::kOpen);
            break;
        }

        case kAvdtpSigClose:
        case kAvdtpSigAbort: {
            media_connected_ = false;
            active_codec_ = A2dpCodec::kAuto;
            pending_codec_ = A2dpCodec::kAuto;
            reset_media_packetizer();
            if (cb_.close_media_channel) {
                cb_.close_media_channel(cb_.ctx);
            }
            set_state(A2dpState::kIdle);
            break;
        }

        default:
            break;
    }
}

void A2dpSource::handle_response_reject(uint8_t sig_id, const uint8_t* params, size_t param_len) {
    last_error_ = (param_len > 0) ? params[param_len - 1] : 0xFFu;

    // Older AVDTP 1.2 sinks may reject GET_ALL_CAPABILITIES (0x0C): fall back to GET_CAPABILITIES (0x02)
    if (sig_id == kAvdtpSigGetAllCapabilities && tried_all_caps_) {
        tried_all_caps_ = false;
        const uint8_t param = static_cast<uint8_t>(active_remote_seid_ << 2);
        if (send_sig_cmd(kAvdtpSigGetCapabilities, &param, 1)) {
            return;
        }
    }

    if (sig_id == kAvdtpSigGetCapabilities || sig_id == kAvdtpSigGetAllCapabilities) {
        ++probe_sep_index_;
        if (probe_next_sink_sep(true)) return;
        if (select_and_configure_best_sep()) return;
    }

    if (sig_id == kAvdtpSigSetConfiguration) {
        // Fall back to next best untried codec candidate (e.g. aptX HD -> aptX -> SBC)
        if (select_and_configure_best_sep()) return;
    }

    active_codec_ = A2dpCodec::kAuto;
    pending_codec_ = A2dpCodec::kAuto;
    set_state(A2dpState::kIdle);
}

void A2dpSource::handle_incoming_command(uint8_t tx_label, uint8_t sig_id,
                                         const uint8_t* /*params*/, size_t /*param_len*/) {
    switch (sig_id) {
        case kAvdtpSigDiscover: {
            // Advertise our local Audio Source SEP
            const uint8_t rsp[2] = {
                static_cast<uint8_t>(local_seid_ << 2),
                static_cast<uint8_t>((kAvdtpMediaAudio << 4) | (kAvdtpTsepSource << 3)),
            };
            send_sig_rsp(tx_label, sig_id, true, rsp, sizeof(rsp));
            break;
        }

        case kAvdtpSigGetCapabilities:
        case kAvdtpSigGetAllCapabilities: {
            // Advertise Media Transport + SBC Audio Source capabilities
            const uint8_t rsp[10] = {
                kAvdtpSvcMediaTransport, 0x00u,
                kAvdtpSvcMediaCodec, 0x06u,
                static_cast<uint8_t>(kAvdtpMediaAudio << 4), kA2dpCodecSbc,
                static_cast<uint8_t>(kA2dpSbcFreq16000 | kA2dpSbcFreq32000 |
                                     kA2dpSbcFreq44100 | kA2dpSbcFreq48000 |
                                     kA2dpSbcModeMono | kA2dpSbcModeDualChannel |
                                     kA2dpSbcModeStereo | kA2dpSbcModeJointStereo),
                static_cast<uint8_t>(kA2dpSbcBlocks4 | kA2dpSbcBlocks8 |
                                     kA2dpSbcBlocks12 | kA2dpSbcBlocks16 |
                                     kA2dpSbcSubbands4 | kA2dpSbcSubbands8 |
                                     kA2dpSbcAllocSnr | kA2dpSbcAllocLoudness),
                2u, 53u,
            };
            send_sig_rsp(tx_label, sig_id, true, rsp, sizeof(rsp));
            break;
        }

        case kAvdtpSigSuspend: {
            send_sig_rsp(tx_label, sig_id, true, nullptr, 0);
            reset_media_packetizer();
            if (state_ == A2dpState::kStreaming) {
                set_state(A2dpState::kOpen);
            }
            break;
        }

        case kAvdtpSigClose:
        case kAvdtpSigAbort: {
            send_sig_rsp(tx_label, sig_id, true, nullptr, 0);
            media_connected_ = false;
            active_codec_ = A2dpCodec::kAuto;
            pending_codec_ = A2dpCodec::kAuto;
            reset_media_packetizer();
            if (cb_.close_media_channel) {
                cb_.close_media_channel(cb_.ctx);
            }
            set_state(A2dpState::kIdle);
            break;
        }

        default: {
            // Unsupported command -> reject with NOT_SUPPORTED_COMMAND (0x19)
            const uint8_t err = 0x19u;
            send_sig_rsp(tx_label, sig_id, false, &err, 1);
            break;
        }
    }
}

bool A2dpSource::probe_next_sink_sep(bool use_all_caps) {
    while (probe_sep_index_ < remote_sep_count_ && candidate_count_ < kMaxCandidateSeps) {
        const RemoteSep& sep = remote_seps_[probe_sep_index_];
        if (sep.media_type == kAvdtpMediaAudio && sep.tsep == kAvdtpTsepSink && !sep.in_use) {
            active_remote_seid_ = sep.seid;
            tried_all_caps_ = use_all_caps;
            const uint8_t param = static_cast<uint8_t>(sep.seid << 2);
            const uint8_t sig = use_all_caps ? kAvdtpSigGetAllCapabilities
                                             : kAvdtpSigGetCapabilities;
            if (send_sig_cmd(sig, &param, 1)) {
                set_state(A2dpState::kGettingCapabilities);
                return true;
            }
            return false;
        }
        ++probe_sep_index_;
    }
    return false;
}

bool A2dpSource::parse_capabilities(uint8_t seid, const uint8_t* params, size_t len,
                                    DiscoveredCodecSep& out_sep) {
    out_sep = DiscoveredCodecSep{};
    out_sep.seid = seid;
    bool has_media_transport = false;

    size_t pos = 0;
    while (pos + 2 <= len) {
        const uint8_t cat  = params[pos];
        const uint8_t losc = params[pos + 1];
        pos += 2;
        if (pos + losc > len) break;

        if (cat == kAvdtpSvcMediaTransport) {
            has_media_transport = true;
        } else if (cat == kAvdtpSvcMediaCodec && losc >= 6u) {
            const uint8_t media_type = static_cast<uint8_t>((params[pos] >> 4) & 0x0Fu);
            const uint8_t codec_type = params[pos + 1];
            if (media_type == kAvdtpMediaAudio && codec_type == kA2dpCodecSbc) {
                const uint8_t ie0 = params[pos + 2];
                const uint8_t ie1 = params[pos + 3];
                out_sep.codec             = A2dpCodec::kSbc;
                out_sep.sbc.freq_mask     = static_cast<uint8_t>(ie0 & 0xF0u);
                out_sep.sbc.mode_mask     = static_cast<uint8_t>(ie0 & 0x0Fu);
                out_sep.sbc.blocks_mask   = static_cast<uint8_t>(ie1 & 0xF0u);
                out_sep.sbc.subbands_mask = static_cast<uint8_t>(ie1 & 0x0Cu);
                out_sep.sbc.alloc_mask    = static_cast<uint8_t>(ie1 & 0x03u);
                out_sep.sbc.min_bitpool   = params[pos + 4];
                out_sep.sbc.max_bitpool   = params[pos + 5];
                out_sep.sbc.valid         = true;
            } else if (media_type == kAvdtpMediaAudio && codec_type == kA2dpCodecVendor && losc >= 9u) {
                const uint32_t vendor_id = read_le32(params + pos + 2);
                const uint16_t codec_id  = read_le16(params + pos + 6);
                const uint8_t  freq_ch   = params[pos + 8];
                if (vendor_id == kA2dpVendorAptx && codec_id == kA2dpCodecIdAptx) {
                    out_sep.codec             = A2dpCodec::kAptx;
                    out_sep.aptx.freq_ch_mask = freq_ch;
                    out_sep.aptx.valid        = true;
                } else if (vendor_id == kA2dpVendorAptxHd && codec_id == kA2dpCodecIdAptxHd &&
                           losc >= 13u) {
                    out_sep.codec             = A2dpCodec::kAptxHd;
                    out_sep.aptx.freq_ch_mask = freq_ch;
                    out_sep.aptx.valid        = true;
                }
            }
        }

        pos += losc;
    }

    return has_media_transport && (out_sep.codec != A2dpCodec::kAuto);
}

bool A2dpSource::negotiate_sbc(const SbcCapabilities& remote, SbcConfig& out_cfg) const {
    if (!remote.valid) return false;
    SbcConfig cfg{};

    // 1. Sampling frequency (prefer preferred_freq_, then 44.1kHz, 48kHz, 32kHz, 16kHz)
    const uint8_t pref_bit = sbc_freq_to_bit(preferred_freq_);
    if (pref_bit != 0u && (remote.freq_mask & pref_bit) != 0u) {
        cfg.freq = preferred_freq_;
    } else if ((remote.freq_mask & kA2dpSbcFreq44100) != 0u) {
        cfg.freq = 44100;
    } else if ((remote.freq_mask & kA2dpSbcFreq48000) != 0u) {
        cfg.freq = 48000;
    } else if ((remote.freq_mask & kA2dpSbcFreq32000) != 0u) {
        cfg.freq = 32000;
    } else if ((remote.freq_mask & kA2dpSbcFreq16000) != 0u) {
        cfg.freq = 16000;
    } else {
        return false;
    }

    // 2. Channel mode (prefer JointStereo > Stereo > DualChannel > Mono)
    if ((remote.mode_mask & kA2dpSbcModeJointStereo) != 0u) {
        cfg.mode = SbcMode::kJointStereo;
    } else if ((remote.mode_mask & kA2dpSbcModeStereo) != 0u) {
        cfg.mode = SbcMode::kStereo;
    } else if ((remote.mode_mask & kA2dpSbcModeDualChannel) != 0u) {
        cfg.mode = SbcMode::kDualChannel;
    } else if ((remote.mode_mask & kA2dpSbcModeMono) != 0u) {
        cfg.mode = SbcMode::kMono;
    } else {
        return false;
    }

    // 3. Block length (prefer 16 > 12 > 8 > 4)
    if ((remote.blocks_mask & kA2dpSbcBlocks16) != 0u) {
        cfg.blocks = 16;
    } else if ((remote.blocks_mask & kA2dpSbcBlocks12) != 0u) {
        cfg.blocks = 12;
    } else if ((remote.blocks_mask & kA2dpSbcBlocks8) != 0u) {
        cfg.blocks = 8;
    } else if ((remote.blocks_mask & kA2dpSbcBlocks4) != 0u) {
        cfg.blocks = 4;
    } else {
        return false;
    }

    // 4. Subbands (prefer 8 > 4)
    if ((remote.subbands_mask & kA2dpSbcSubbands8) != 0u) {
        cfg.subbands = 8;
    } else if ((remote.subbands_mask & kA2dpSbcSubbands4) != 0u) {
        cfg.subbands = 4;
    } else {
        return false;
    }

    // 5. Allocation method (prefer Loudness > SNR)
    if ((remote.alloc_mask & kA2dpSbcAllocLoudness) != 0u) {
        cfg.alloc = SbcAlloc::kLoudness;
    } else if ((remote.alloc_mask & kA2dpSbcAllocSnr) != 0u) {
        cfg.alloc = SbcAlloc::kSnr;
    } else {
        return false;
    }

    // 6. Bitpool: intersect [2, target_max] with [remote.min_bitpool, remote.max_bitpool]
    const uint8_t target_max = (cfg.freq == 48000u) ? 51u : 53u;
    const uint8_t lo = (remote.min_bitpool > 2u) ? remote.min_bitpool : 2u;
    uint8_t hi = (remote.max_bitpool < target_max) ? remote.max_bitpool : target_max;
    if (hi < lo) hi = lo;
    if (hi > 250u) hi = 250u;
    cfg.bitpool = hi;

    if (!sbc_config_valid(cfg)) return false;
    out_cfg = cfg;
    return true;
}

bool A2dpSource::negotiate_aptx_freq(const AptxCapabilities& remote, uint32_t& out_freq) const {
    if (!remote.valid) return false;
    if ((remote.freq_ch_mask & kA2dpAptxModeStereo) == 0u) return false;

    const uint8_t pref_bit = aptx_freq_to_bit(preferred_freq_);
    if (pref_bit != 0u && (remote.freq_ch_mask & pref_bit) != 0u) {
        out_freq = preferred_freq_;
        return true;
    }
    if ((remote.freq_ch_mask & kA2dpAptxFreq44100) != 0u) {
        out_freq = 44100u;
        return true;
    }
    if ((remote.freq_ch_mask & kA2dpAptxFreq48000) != 0u) {
        out_freq = 48000u;
        return true;
    }
    return false;
}

bool A2dpSource::select_and_configure_best_sep() {
    A2dpCodec order[3]{};
    size_t order_len = 0;

    switch (preferred_codec_) {
        case A2dpCodec::kAuto:
            order[0] = A2dpCodec::kAptxHd;
            order[1] = A2dpCodec::kAptx;
            order[2] = A2dpCodec::kSbc;
            order_len = 3;
            break;
        case A2dpCodec::kAptxHd:
            order[0] = A2dpCodec::kAptxHd;
            order[1] = A2dpCodec::kSbc;
            order_len = 2;
            break;
        case A2dpCodec::kAptx:
            order[0] = A2dpCodec::kAptx;
            order[1] = A2dpCodec::kSbc;
            order_len = 2;
            break;
        case A2dpCodec::kSbc:
            order[0] = A2dpCodec::kSbc;
            order_len = 1;
            break;
    }

    for (size_t oi = 0; oi < order_len; ++oi) {
        const A2dpCodec want = order[oi];
        for (size_t ci = 0; ci < candidate_count_; ++ci) {
            DiscoveredCodecSep& cand = candidates_[ci];
            if (cand.tried || cand.codec != want) continue;
            cand.tried = true;

            if (want == A2dpCodec::kSbc) {
                SbcConfig cfg{};
                if (negotiate_sbc(cand.sbc, cfg)) {
                    sbc_cfg_ = cfg;
                    active_remote_seid_ = cand.seid;
                    pending_codec_ = A2dpCodec::kSbc;
                    if (send_set_configuration_sbc(cand.seid, cfg)) {
                        set_state(A2dpState::kConfiguring);
                        return true;
                    }
                }
            } else {
                uint32_t freq = 0;
                if (negotiate_aptx_freq(cand.aptx, freq)) {
                    aptx_freq_ = freq;
                    active_remote_seid_ = cand.seid;
                    pending_codec_ = want;
                    if (send_set_configuration_aptx(cand.seid, want, freq)) {
                        set_state(A2dpState::kConfiguring);
                        return true;
                    }
                }
            }
        }
    }

    return false;
}

bool A2dpSource::send_set_configuration_sbc(uint8_t acp_seid, const SbcConfig& cfg) {
    const uint8_t ie0 = static_cast<uint8_t>(sbc_freq_to_bit(cfg.freq) | sbc_mode_to_bit(cfg.mode));
    const uint8_t ie1 = static_cast<uint8_t>(sbc_blocks_to_bit(cfg.blocks) |
                                             sbc_subbands_to_bit(cfg.subbands) |
                                             sbc_alloc_to_bit(cfg.alloc));
    const uint8_t params[12] = {
        static_cast<uint8_t>(acp_seid << 2),
        static_cast<uint8_t>(local_seid_ << 2),
        kAvdtpSvcMediaTransport, 0x00u,
        kAvdtpSvcMediaCodec, 0x06u,
        static_cast<uint8_t>(kAvdtpMediaAudio << 4), kA2dpCodecSbc,
        ie0, ie1,
        2u, cfg.bitpool,
    };
    return send_sig_cmd(kAvdtpSigSetConfiguration, params, sizeof(params));
}

bool A2dpSource::send_set_configuration_aptx(uint8_t acp_seid, A2dpCodec codec, uint32_t freq) {
    const uint8_t freq_ch = static_cast<uint8_t>(aptx_freq_to_bit(freq) | kA2dpAptxModeStereo);
    if (codec == A2dpCodec::kAptxHd) {
        const uint8_t params[19] = {
            static_cast<uint8_t>(acp_seid << 2),
            static_cast<uint8_t>(local_seid_ << 2),
            kAvdtpSvcMediaTransport, 0x00u,
            kAvdtpSvcMediaCodec, 0x0Du,
            static_cast<uint8_t>(kAvdtpMediaAudio << 4), kA2dpCodecVendor,
            0xD7u, 0x00u, 0x00u, 0x00u, // Vendor ID 0x000000D7
            0x24u, 0x00u,               // Codec ID  0x0024 (aptX HD)
            freq_ch,
            0x00u, 0x00u, 0x00u, 0x00u, // 4 reserved zero bytes
        };
        return send_sig_cmd(kAvdtpSigSetConfiguration, params, sizeof(params));
    }

    const uint8_t params[15] = {
        static_cast<uint8_t>(acp_seid << 2),
        static_cast<uint8_t>(local_seid_ << 2),
        kAvdtpSvcMediaTransport, 0x00u,
        kAvdtpSvcMediaCodec, 0x09u,
        static_cast<uint8_t>(kAvdtpMediaAudio << 4), kA2dpCodecVendor,
        0x4Fu, 0x00u, 0x00u, 0x00u, // Vendor ID 0x0000004F
        0x01u, 0x00u,               // Codec ID  0x0001 (aptX)
        freq_ch,
    };
    return send_sig_cmd(kAvdtpSigSetConfiguration, params, sizeof(params));
}

bool A2dpSource::send_open(uint8_t acp_seid) {
    const uint8_t param = static_cast<uint8_t>(acp_seid << 2);
    return send_sig_cmd(kAvdtpSigOpen, &param, 1);
}

void A2dpSource::on_media_connected(uint16_t media_mtu) {
    media_connected_ = true;
    media_mtu_ = (media_mtu > kMaxMediaPacket) ? static_cast<uint16_t>(kMaxMediaPacket)
                                               : media_mtu;
    if (media_mtu_ < kRtpHeaderLen + kSbcPayloadHdr + 16u) {
        media_mtu_ = 672u;
    }
    reset_media_packetizer();

    if (auto_start_ && state_ == A2dpState::kOpen) {
        send_start();
    }
}

void A2dpSource::on_media_disconnected() {
    media_connected_ = false;
    active_codec_ = A2dpCodec::kAuto;
    pending_codec_ = A2dpCodec::kAuto;
    reset_media_packetizer();
    if (state_ == A2dpState::kStreaming || state_ == A2dpState::kStarting ||
        state_ == A2dpState::kOpen) {
        set_state(A2dpState::kIdle);
    }
}

void A2dpSource::reset_media_packetizer() {
    pcm_frames_buffered_ = 0;
    frames_in_pkt_ = 0;

    if (active_codec_ == A2dpCodec::kAptx) {
        // aptX Classic: raw aptX blocks directly in L2CAP payload (NO RTP header)
        media_pkt_len_ = 0u;
        size_t max_blocks = static_cast<size_t>(media_mtu_) / 4u;
        if (max_blocks == 0u) max_blocks = 1u;
        max_frames_per_pkt_ = static_cast<uint16_t>(max_blocks);
    } else if (active_codec_ == A2dpCodec::kAptxHd) {
        // aptX HD: 12-byte RTP header + raw 6-byte aptX HD blocks
        media_pkt_len_ = kRtpHeaderLen;
        size_t max_blocks = (media_mtu_ > kRtpHeaderLen)
                                ? (static_cast<size_t>(media_mtu_ - kRtpHeaderLen) / 6u)
                                : 1u;
        if (max_blocks == 0u) max_blocks = 1u;
        max_frames_per_pkt_ = static_cast<uint16_t>(max_blocks);
    } else {
        // SBC: 12-byte RTP header + 1-byte A2DP SBC payload header + SBC frames
        media_pkt_len_ = kRtpHeaderLen + kSbcPayloadHdr;
        const size_t flen = encoder_.is_initialized() ? encoder_.frame_length() : 0u;
        if (flen > 0u && media_mtu_ > kRtpHeaderLen + kSbcPayloadHdr) {
            size_t max_n = (media_mtu_ - (kRtpHeaderLen + kSbcPayloadHdr)) / flen;
            if (max_n == 0u) max_n = 1u;
            if (max_n > 15u) max_n = 15u; // 4-bit frame count in A2DP SBC payload header
            max_frames_per_pkt_ = static_cast<uint16_t>(max_n);
        } else {
            max_frames_per_pkt_ = 1u;
        }
    }
}

bool A2dpSource::emit_media_packet() {
    if (frames_in_pkt_ == 0u) return false;

    const size_t hdr_len = (active_codec_ == A2dpCodec::kAptx)
                               ? 0u
                               : ((active_codec_ == A2dpCodec::kAptxHd)
                                      ? kRtpHeaderLen
                                      : (kRtpHeaderLen + kSbcPayloadHdr));

    if (!cb_.send_media || !media_connected_) {
        media_pkt_len_ = hdr_len;
        frames_in_pkt_ = 0;
        return false;
    }

    if (active_codec_ == A2dpCodec::kAptx) {
        // Raw aptX blocks directly in L2CAP media payload (NO RTP header)
        const bool ok = cb_.send_media(cb_.ctx, media_pkt_buf_, media_pkt_len_);
        media_pkt_len_ = 0u;
        frames_in_pkt_ = 0;
        return ok;
    }

    // 12-byte RTP header (RFC 3550): V=2, P=0, X=0, CC=0, M=0, PT=96
    media_pkt_buf_[0] = 0x80u;
    media_pkt_buf_[1] = 0x60u;
    write_be16(media_pkt_buf_ + 2, rtp_seq_);
    write_be32(media_pkt_buf_ + 4, rtp_timestamp_);
    write_be32(media_pkt_buf_ + 8, rtp_ssrc_);

    uint32_t ts_advance = 0;
    if (active_codec_ == A2dpCodec::kAptxHd) {
        ts_advance = static_cast<uint32_t>(frames_in_pkt_) *
                     static_cast<uint32_t>(AptxEncoder::kFramesPerBlock);
    } else {
        // 1-byte A2DP SBC payload header: F=0, S=0, L=0, NumFrames[3:0]
        media_pkt_buf_[12] = static_cast<uint8_t>(frames_in_pkt_ & 0x0Fu);
        ts_advance = static_cast<uint32_t>(frames_in_pkt_) *
                     static_cast<uint32_t>(encoder_.pcm_frames_per_frame());
    }

    const bool ok = cb_.send_media(cb_.ctx, media_pkt_buf_, media_pkt_len_);

    ++rtp_seq_;
    rtp_timestamp_ += ts_advance;

    media_pkt_len_ = hdr_len;
    frames_in_pkt_ = 0;
    return ok;
}

size_t A2dpSource::write_pcm(const int16_t* pcm_interleaved, size_t num_frames) {
    if (!pcm_interleaved || num_frames == 0u) return 0u;
    if (state_ != A2dpState::kStreaming || !media_connected_) return 0u;

    if (active_codec_ == A2dpCodec::kAptx || active_codec_ == A2dpCodec::kAptxHd) {
        if (!aptx_encoder_.is_initialized()) return 0u;
        const size_t bpb = aptx_encoder_.bytes_per_block();
        size_t packets_sent = 0;
        size_t consumed = 0;

        while (consumed < num_frames) {
            const size_t need = AptxEncoder::kFramesPerBlock - pcm_frames_buffered_;
            const size_t avail = num_frames - consumed;
            const size_t copy_frames = (avail < need) ? avail : need;

            const size_t dst_off = pcm_frames_buffered_ * 2u;
            const size_t src_off = consumed * 2u;
            const size_t sample_cnt = copy_frames * 2u;
            for (size_t i = 0; i < sample_cnt; ++i) {
                pcm_buf_[dst_off + i] = pcm_interleaved[src_off + i];
            }

            pcm_frames_buffered_ += copy_frames;
            consumed += copy_frames;

            if (pcm_frames_buffered_ == AptxEncoder::kFramesPerBlock) {
                pcm_frames_buffered_ = 0;

                if (media_pkt_len_ + bpb > kMaxMediaPacket ||
                    media_pkt_len_ + bpb > media_mtu_) {
                    if (emit_media_packet()) ++packets_sent;
                }

                const size_t written = aptx_encoder_.encode_block(
                    pcm_buf_, media_pkt_buf_ + media_pkt_len_);
                if (written == bpb) {
                    media_pkt_len_ += written;
                    ++frames_in_pkt_;
                    if (frames_in_pkt_ >= max_frames_per_pkt_) {
                        if (emit_media_packet()) ++packets_sent;
                    }
                }
            }
        }
        return packets_sent;
    }

    if (!encoder_.is_initialized()) return 0u;

    const size_t nch = sbc_channels(sbc_cfg_);
    const size_t frames_per_sbc = encoder_.pcm_frames_per_frame();
    const size_t sbc_len = encoder_.frame_length();
    if (frames_per_sbc == 0u || sbc_len == 0u) return 0u;

    size_t packets_sent = 0;
    size_t consumed = 0;

    while (consumed < num_frames) {
        const size_t need = frames_per_sbc - pcm_frames_buffered_;
        const size_t avail = num_frames - consumed;
        const size_t copy_frames = (avail < need) ? avail : need;

        const size_t dst_off = pcm_frames_buffered_ * nch;
        const size_t src_off = consumed * nch;
        const size_t sample_cnt = copy_frames * nch;
        for (size_t i = 0; i < sample_cnt; ++i) {
            pcm_buf_[dst_off + i] = pcm_interleaved[src_off + i];
        }

        pcm_frames_buffered_ += copy_frames;
        consumed += copy_frames;

        if (pcm_frames_buffered_ == frames_per_sbc) {
            pcm_frames_buffered_ = 0;

            if (media_pkt_len_ + sbc_len > kMaxMediaPacket ||
                media_pkt_len_ + sbc_len > media_mtu_) {
                if (emit_media_packet()) ++packets_sent;
            }

            const size_t written = encoder_.encode_frame(
                pcm_buf_, media_pkt_buf_ + media_pkt_len_, kMaxMediaPacket - media_pkt_len_);
            if (written == sbc_len) {
                media_pkt_len_ += written;
                ++frames_in_pkt_;
                if (frames_in_pkt_ >= max_frames_per_pkt_) {
                    if (emit_media_packet()) ++packets_sent;
                }
            }
        }
    }

    return packets_sent;
}

bool A2dpSource::flush_media() {
    if (frames_in_pkt_ == 0u) return false;
    return emit_media_packet();
}

} // namespace bt
