// Intel PRO/Wireless 2100 (ipw2100) and 2200BG / 2915ABG (ipw2200) Mini-PCI Wi-Fi driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/intel-wifi/common.h"

namespace net::iwl {
namespace {

// =========================================================================
// Shared IPW2x00 CSR Registers & Bit Definitions (Linux ipw2100.h / ipw2200.h)
// =========================================================================
constexpr uint32_t kIpwInta                 = 0x0008u; // IPW_INTA_RW / IPW_REG_INTA
constexpr uint32_t kIpwIntaMask             = 0x000Cu; // IPW_INTA_MASK_R / IPW_REG_INTA_MASK
constexpr uint32_t kIpwIndirectAddr         = 0x0010u; // IPW_INDIRECT_ADDR
constexpr uint32_t kIpwIndirectData         = 0x0014u; // IPW_INDIRECT_DATA
constexpr uint32_t kIpwAutoincAddr          = 0x0018u; // IPW_AUTOINC_ADDR
constexpr uint32_t kIpwAutoincData          = 0x001Cu; // IPW_AUTOINC_DATA
constexpr uint32_t kIpwResetReg             = 0x0020u; // IPW_RESET_REG
constexpr uint32_t kIpwGpCntrl              = 0x0024u; // IPW_GP_CNTRL_RW
constexpr uint32_t kIpwGpioReg              = 0x0030u; // IPW_REG_GPIO (RF-kill & LEDs)
constexpr uint32_t kIpwDoaDebugStart        = 0x0090u; // IPW2100 DOA debug area / IPW2200 flush read
constexpr uint32_t kIpwDoaDebugEnd          = 0x00FFu;
constexpr uint32_t kIpwDoaDebugValue        = 0xD55555D5u;
constexpr uint32_t kIpwSharedLowerBound     = 0x0200u;
constexpr uint32_t kIpwReadIntReg           = 0x0FF4u; // IPW2200 PLL activation
constexpr uint32_t kIpwDomain1End           = 0x1000u;

// Shared internal SRAM/peripheral registers (accessed indirectly)
constexpr uint32_t kIpwInternalCmdEvent     = 0x00300004u;
constexpr uint32_t kIpwMemHaltAndReset      = 0x003000E0u;
constexpr uint32_t kIpwHaltResetOn          = 0x80000000u;
constexpr uint32_t kIpwHaltResetOff         = 0x00000000u;

// Shared RESET_REG bits
constexpr uint32_t kIpwResetPrinceton       = 1u << 0;
constexpr uint32_t kIpwResetSwReset         = 1u << 7;
constexpr uint32_t kIpwResetMasterDisabled  = 1u << 8;
constexpr uint32_t kIpwResetStopMaster      = 1u << 9;

// Shared GP_CNTRL bits
constexpr uint32_t kIpwGpClockReady         = 1u << 0;
constexpr uint32_t kIpwGpHostAllowsStandby  = 1u << 1;
constexpr uint32_t kIpwGpInitDone           = 1u << 2;

// Shared GPIO / INTA bits
constexpr uint32_t kIpwGpioRfKill           = 0x00010000u;
constexpr uint32_t kIpwIntaFwInitDone       = 0x01000000u;
constexpr uint32_t kIpwIntaFatalError       = 0x40000000u;
constexpr uint32_t kIpwIntaParityError      = 0x80000000u;

// =========================================================================
// Shared IPW2x00 Indirect SRAM Accessors (Endian-Independent)
// =========================================================================
inline uint32_t ipw_read_indirect32(uintptr_t mmio, uint32_t addr) {
    w32(mmio, kIpwIndirectAddr, addr & ~3u);
    return r32(mmio, kIpwIndirectData);
}

inline void ipw_write_indirect32(uintptr_t mmio, uint32_t addr, uint32_t val) {
    w32(mmio, kIpwIndirectAddr, addr & ~3u);
    w32(mmio, kIpwIndirectData, val);
}

inline uint16_t ipw_read_indirect16(uintptr_t mmio, uint32_t addr) {
    w32(mmio, kIpwIndirectAddr, addr & ~3u);
    return r16(mmio, kIpwIndirectData + (addr & 2u));
}

inline void ipw_write_indirect16(uintptr_t mmio, uint32_t addr, uint16_t val) {
    w32(mmio, kIpwIndirectAddr, addr & ~3u);
    w16(mmio, kIpwIndirectData + (addr & 2u), val);
}

inline uint8_t ipw_read_indirect8(uintptr_t mmio, uint32_t addr) {
    w32(mmio, kIpwIndirectAddr, addr & ~3u);
    const uint32_t word = r32(mmio, kIpwIndirectData);
    return static_cast<uint8_t>((word >> ((addr & 3u) * 8u)) & 0xFFu);
}

inline void ipw_write_indirect8(uintptr_t mmio, uint32_t addr, uint8_t val) {
    w32(mmio, kIpwIndirectAddr, addr & ~3u);
    w8(mmio, kIpwIndirectData + (addr & 3u), val);
}

void ipw_write_sram_block(uintptr_t mmio, uint32_t addr, const uint8_t* data, uint32_t len) {
    if (!len) return;
    uint32_t aligned = addr & ~3u;
    const uint32_t diff = addr - aligned;
    if (diff) {
        w32(mmio, kIpwIndirectAddr, aligned);
        for (uint32_t i = diff; i < 4u && len > 0u; ++i, --len, ++data) {
            w8(mmio, kIpwIndirectData + i, *data);
        }
        aligned += 4u;
    }
    if (len >= 4u) {
        w32(mmio, kIpwAutoincAddr, aligned);
        for (; len >= 4u; len -= 4u, data += 4u, aligned += 4u) {
            w32(mmio, kIpwAutoincData, abi::rd_le32(data));
        }
    }
    if (len > 0u) {
        w32(mmio, kIpwIndirectAddr, aligned);
        for (uint32_t i = 0u; len > 0u; ++i, --len, ++data) {
            w8(mmio, kIpwIndirectData + i, *data);
        }
    }
}

void ipw_read_sram_block(uintptr_t mmio, uint32_t addr, uint8_t* out, uint32_t len) {
    if (!len) return;
    uint32_t aligned = addr & ~3u;
    const uint32_t diff = addr - aligned;
    if (diff) {
        w32(mmio, kIpwIndirectAddr, aligned);
        for (uint32_t i = diff; i < 4u && len > 0u; ++i, --len, ++out) {
            *out = r8(mmio, kIpwIndirectData + i);
        }
        aligned += 4u;
    }
    if (len >= 4u) {
        w32(mmio, kIpwAutoincAddr, aligned);
        for (; len >= 4u; len -= 4u, out += 4u, aligned += 4u) {
            abi::wr_le32(out, r32(mmio, kIpwAutoincData));
        }
    }
    if (len > 0u) {
        w32(mmio, kIpwIndirectAddr, aligned);
        for (uint32_t i = 0u; len > 0u; ++i, --len, ++out) {
            *out = r8(mmio, kIpwIndirectData + i);
        }
    }
}

void ipw_zero_sram(uintptr_t mmio, uint32_t start, uint32_t bytes) {
    uint32_t words = bytes >> 2;
    if (!words) return;
    w32(mmio, kIpwAutoincAddr, start);
    while (words--) w32(mmio, kIpwAutoincData, 0u);
}

bool ipw_stop_master(uintptr_t mmio, uint32_t timeout_us) {
    set_bits(mmio, kIpwResetReg, kIpwResetStopMaster);
    return poll_bit(mmio, kIpwResetReg, kIpwResetMasterDisabled, kIpwResetMasterDisabled, timeout_us);
}

// =========================================================================
// IPW2100 Specific Definitions (Linux ipw2100.h / ipw2100.c)
// =========================================================================
constexpr uint32_t kIpw2100TxBdBase         = kIpwSharedLowerBound + 0x00u;
constexpr uint32_t kIpw2100TxBdSize         = kIpwSharedLowerBound + 0x04u;
constexpr uint32_t kIpw2100RxBdBase         = kIpwSharedLowerBound + 0x40u;
constexpr uint32_t kIpw2100RxStatusBase     = kIpwSharedLowerBound + 0x44u;
constexpr uint32_t kIpw2100RxBdSize         = kIpwSharedLowerBound + 0x48u;
constexpr uint32_t kIpw2100TxReadIdx        = kIpwSharedLowerBound + 0x80u;
constexpr uint32_t kIpw2100RxReadIdx        = kIpwSharedLowerBound + 0xA0u;
constexpr uint32_t kIpw2100OrdTable1        = kIpwSharedLowerBound + 0x180u;
constexpr uint32_t kIpw2100OrdTable2        = kIpwSharedLowerBound + 0x184u;
constexpr uint32_t kIpw2100TxWriteIdx       = kIpwSharedLowerBound + 0xD80u;        // 0x0F80
constexpr uint32_t kIpw2100RxWriteIdx       = kIpwSharedLowerBound + 0xD80u + 0x20u; // 0x0FA0

constexpr uint32_t kIpw2100ControlReg       = 0x00220000u;
constexpr uint32_t kIpw2100ControlPhyOff    = 0x00000008u;
constexpr uint32_t kIpw2100CmdPhyOff        = 0x00000001u;

constexpr uint32_t kIpw2100Gpio1Mask        = 0x0000000Cu;
constexpr uint32_t kIpw2100Gpio3Mask        = 0x000000C0u;
constexpr uint32_t kIpw2100Gpio1Enable      = 0x00000008u;
constexpr uint32_t kIpw2100GpioLedOff       = 0x00002000u;

constexpr uint32_t kIpw2100IntaTxXfer       = 0x00000001u;
constexpr uint32_t kIpw2100IntaRxXfer       = 0x00000002u;
constexpr uint32_t kIpw2100IntaTxComplete   = 0x00000004u;
constexpr uint32_t kIpw2100IntaMaskAll      = 0xC1010013u;

// IPW2100 Host Commands
constexpr uint32_t kIpw2100CmdHostComplete  = 2u;
constexpr uint32_t kIpw2100CmdSystemConfig  = 6u;
constexpr uint32_t kIpw2100CmdMandatoryBssid= 9u;
constexpr uint32_t kIpw2100CmdAdapterAddr   = 11u;
constexpr uint32_t kIpw2100CmdPortType      = 12u;
constexpr uint32_t kIpw2100CmdChannel       = 14u;
constexpr uint32_t kIpw2100CmdRtsThreshold  = 15u;
constexpr uint32_t kIpw2100CmdPowerMode     = 17u;
constexpr uint32_t kIpw2100CmdTxRates       = 18u;
constexpr uint32_t kIpw2100CmdBasicTxRates  = 19u;
constexpr uint32_t kIpw2100CmdSend          = 33u;
constexpr uint32_t kIpw2100CmdCardDisable   = 44u;
constexpr uint32_t kIpw2100CmdSetScanOpts   = 46u;
constexpr uint32_t kIpw2100CmdPrePowerDown  = 58u;
constexpr uint32_t kIpw2100CmdCardDisPhyOff = 61u;
constexpr uint32_t kIpw2100CmdMsduTxRates   = 62u;

// IPW2100 Port Types & System Config Bits
constexpr uint32_t kIpw2100PortBss          = 1u;
constexpr uint32_t kIpw2100CfgMonitor       = 0x00004u;
constexpr uint32_t kIpw2100CfgPreambleAuto  = 0x00010u;
constexpr uint32_t kIpw2100Cfg8021xEnable   = 0x04000u;
constexpr uint32_t kIpw2100CfgBssMask       = 0x08000u;
constexpr uint32_t kIpw2100CfgIbssMask      = 0x10000u;
constexpr uint32_t kIpw2100RegChanMask      = 0x00003FFFu;
constexpr uint32_t kIpw2100ScanNoAssociate  = 1u << 0;
constexpr uint32_t kIpw2100StateRfKill      = 1u << 8;

// IPW2100 BD Status & RX Status Types
constexpr uint8_t  kIpw2100BdTx8023         = 0x00u;
constexpr uint8_t  kIpw2100BdNotLastFrag    = 0x01u;
constexpr uint8_t  kIpw2100BdTxCommand      = 0x02u;
constexpr uint8_t  kIpw2100BdTx80211        = 0x04u;
constexpr uint8_t  kIpw2100BdIntEnable      = 0x08u;

constexpr uint16_t kIpw2100StatTypeMask     = 0x000Fu;
constexpr uint16_t kIpw2100StatCmdStatus    = 0u;
constexpr uint16_t kIpw2100StatStatusChange = 1u;
constexpr uint16_t kIpw2100StatP80211Data   = 2u;
constexpr uint16_t kIpw2100StatP8023Data    = 3u;
constexpr uint16_t kIpw2100StatHostNotif    = 4u;
constexpr uint8_t  kIpw2100StatFlagCrcErr   = 1u << 2;

// IPW2100 Ordinals
constexpr uint32_t kIpw2100OrdPersDbLock    = 120u;
constexpr uint32_t kIpw2100OrdCardDisabled  = 157u;
constexpr uint32_t kIpw2100OrdEepromDbAddr  = 204u;
constexpr uint32_t kIpw2100OrdEepromIbssCh  = 207u;
constexpr uint32_t kIpw2100OrdTab2Start     = 1000u;
constexpr uint32_t kIpw2100OrdAdapterMac    = 1001u;

constexpr uint32_t kIpw2100RxRing           = 64u;
constexpr uint32_t kIpw2100TxRing           = 64u;
constexpr uint32_t kIpw2100RxBufStride      = 2560u;
constexpr uint32_t kIpw2100RxNicBufLen      = 2340u; // 2312 + 24 + 4
constexpr uint32_t kIpw2100TxBufStride      = 2048u;

struct [[gnu::packed]] Ipw2100Bd {
    uint32_t host_addr;
    uint32_t buf_length;
    uint8_t  status;
    uint8_t  num_fragments;
    uint8_t  reserved[6];
};
static_assert(sizeof(Ipw2100Bd) == 16);

struct [[gnu::packed]] Ipw2100Status {
    uint32_t frame_size;
    uint16_t status_fields;
    uint8_t  flags;
    uint8_t  rssi;
};
static_assert(sizeof(Ipw2100Status) == 8);

struct [[gnu::packed]] Ipw2100CmdHeader {
    uint32_t host_command_reg;
    uint32_t host_command_reg1;
    uint32_t sequence;
    uint32_t host_command_len_reg;
    uint32_t host_command_params_reg[100];
    uint32_t cmd_status_reg;
    uint32_t cmd_status_params_reg[3];
    uint32_t rxq_base_ptr;
    uint32_t rxq_next_ptr;
    uint32_t rxq_host_ptr;
    uint32_t txq_base_ptr;
    uint32_t txq_next_ptr;
    uint32_t txq_host_ptr;
    uint32_t tx_status_reg;
    uint32_t reserved;
    uint32_t status_change_reg;
    uint32_t reserved1[3];
    uint32_t ordinal1_ptr;
    uint32_t ordinal2_ptr;
};
static_assert(sizeof(Ipw2100CmdHeader) == 488);

struct [[gnu::packed]] Ipw2100DataHeader {
    uint32_t host_command_reg;
    uint32_t host_command_reg1;
    uint8_t  encrypted;
    uint8_t  needs_encryption;
    uint8_t  wep_index;
    uint8_t  key_size;
    uint8_t  key[16];
    uint8_t  reserved[10];
    uint8_t  src_addr[6];
    uint8_t  dst_addr[6];
    uint16_t fragment_size;
};
static_assert(sizeof(Ipw2100DataHeader) == 52);

// =========================================================================
// IPW2200BG / 2915ABG Specific Definitions (Linux ipw2200.h / ipw2200.c)
// =========================================================================
constexpr uint32_t kIpw2200BitIntHostSramRd = 1u << 29;
constexpr uint32_t kIpw2200SramUpperBound   = 0x00030000u;
constexpr uint32_t kIpw2200SramDmaControl   = 0x00027000u;
constexpr uint32_t kIpw2200DmaICbBase       = 0x003000A0u;
constexpr uint32_t kIpw2200DmaIDmaControl   = 0x003000A4u;
constexpr uint32_t kIpw2200DmaICurrentCb    = 0x003000D0u;
constexpr uint32_t kIpw2200DmaCtrlConst     = 0x00540000u;
constexpr uint32_t kIpw2200DmaCbStart       = 0x00000100u;
constexpr uint32_t kIpw2200DmaCbStopAbort   = 0x00000C00u;
constexpr uint32_t kIpw2200CbMaxLength      = 0x1FFFu;
constexpr uint32_t kIpw2200CbMaxElems       = 64u;

constexpr uint32_t kIpw2200CbValid          = 0x80000000u;
constexpr uint32_t kIpw2200CbSrcLe          = 0x08000000u;
constexpr uint32_t kIpw2200CbDestLe         = 0x04000000u;
constexpr uint32_t kIpw2200CbSrcAutoinc     = 0x00800000u;
constexpr uint32_t kIpw2200CbSrcIoGated     = 0x00400000u;
constexpr uint32_t kIpw2200CbSrcSizeLong    = 0x00200000u;
constexpr uint32_t kIpw2200CbDestAutoinc    = 0x00080000u;
constexpr uint32_t kIpw2200CbDestSizeLong   = 0x00020000u;

// Dino/Baseband registers
constexpr uint32_t kIpw2200BbCtrlStatus     = 0x00200000u;
constexpr uint32_t kIpw2200BbRxFifoRead     = 0x00200004u;
constexpr uint32_t kIpw2200BbCtrlStore      = 0x00200010u;
constexpr uint8_t  kIpw2200DinoEnableSys    = 0x80u;
constexpr uint8_t  kIpw2200DinoEnableCs     = 0x40u;
constexpr uint8_t  kIpw2200DinoRxFifoData   = 0x01u;

// Microwire EEPROM registers
constexpr uint32_t kIpw2200EepromAccess     = 0x00300040u;
constexpr uint32_t kIpw2200EepromLoadDis    = kIpwSharedLowerBound + 0x81Cu;
constexpr uint32_t kIpw2200EepromData       = kIpwSharedLowerBound + 0x820u;
constexpr uint32_t kIpw2200EepromMacOff     = 0x21u * 2u; // EEPROM_MAC_ADDRESS
constexpr uint32_t kIpw2200EepromVerOff     = 0x24u * 2u + 1u;
constexpr uint32_t kIpw2200EepromSk         = 1u << 0;
constexpr uint32_t kIpw2200EepromCs         = 1u << 1;
constexpr uint32_t kIpw2200EepromDi         = 1u << 2;
constexpr uint32_t kIpw2200EepromDo         = 1u << 4;

// Queue CSR registers
constexpr uint32_t kIpw2200TxCmdBdBase      = 0x0200u;
constexpr uint32_t kIpw2200TxCmdBdSize      = 0x0204u;
constexpr uint32_t kIpw2200TxQ0BdBase       = 0x0208u;
constexpr uint32_t kIpw2200TxQ0BdSize       = 0x020Cu;
constexpr uint32_t kIpw2200TxQ1BdBase       = 0x0210u;
constexpr uint32_t kIpw2200TxQ1BdSize       = 0x0214u;
constexpr uint32_t kIpw2200TxQ2BdBase       = 0x0218u;
constexpr uint32_t kIpw2200TxQ2BdSize       = 0x021Cu;
constexpr uint32_t kIpw2200TxQ3BdBase       = 0x0220u;
constexpr uint32_t kIpw2200TxQ3BdSize       = 0x0224u;
constexpr uint32_t kIpw2200TxCmdReadIdx     = 0x0280u;
constexpr uint32_t kIpw2200TxQ0ReadIdx      = 0x0284u;
constexpr uint32_t kIpw2200TxQ1ReadIdx      = 0x0288u;
constexpr uint32_t kIpw2200TxQ2ReadIdx      = 0x028Cu;
constexpr uint32_t kIpw2200TxQ3ReadIdx      = 0x0290u;
constexpr uint32_t kIpw2200RxReadIdx        = 0x02A0u;
constexpr uint32_t kIpw2200RfdsTableLower   = 0x0500u;
constexpr uint32_t kIpw2200TxCmdWriteIdx    = 0x0F80u;
constexpr uint32_t kIpw2200TxQ0WriteIdx     = 0x0F84u;
constexpr uint32_t kIpw2200TxQ1WriteIdx     = 0x0F88u;
constexpr uint32_t kIpw2200TxQ2WriteIdx     = 0x0F8Cu;
constexpr uint32_t kIpw2200TxQ3WriteIdx     = 0x0F90u;
constexpr uint32_t kIpw2200RxWriteIdx       = 0x0FA0u;

// IPW2200 Interrupt Bits
constexpr uint32_t kIpw2200IntaTxCmdQueue   = 0x00000800u;
constexpr uint32_t kIpw2200IntaTxQ1         = 0x00001000u;
constexpr uint32_t kIpw2200IntaTxQ2         = 0x00002000u;
constexpr uint32_t kIpw2200IntaTxQ3         = 0x00004000u;
constexpr uint32_t kIpw2200IntaTxQ4         = 0x00008000u;
constexpr uint32_t kIpw2200IntaRfKillDone   = 0x04000000u;
constexpr uint32_t kIpw2200IntaMaskAll      = 0xC731F832u;

// IPW2200 Host Commands
constexpr uint8_t  kIpw2200CmdHostComplete  = 2u;
constexpr uint8_t  kIpw2200CmdSystemConfig  = 6u;
constexpr uint8_t  kIpw2200CmdAdapterAddr   = 11u;
constexpr uint8_t  kIpw2200CmdRtsThreshold  = 15u;
constexpr uint8_t  kIpw2200CmdPowerMode     = 17u;
constexpr uint8_t  kIpw2200CmdAssociate     = 21u;
constexpr uint8_t  kIpw2200CmdSuppRates     = 22u;
constexpr uint8_t  kIpw2200CmdScanAbort     = 23u;
constexpr uint8_t  kIpw2200CmdScanReqExt    = 26u;
constexpr uint8_t  kIpw2200CmdCardDisable   = 33u;
constexpr uint8_t  kIpw2200CmdSeedNumber    = 34u;
constexpr uint8_t  kIpw2200CmdTxPower       = 35u;
constexpr uint8_t  kIpw2200CmdRetryLimit    = 51u;

// IPW2200 Frame & TFD constants
constexpr uint8_t  kIpw2200ModeA            = 0u;
constexpr uint8_t  kIpw2200ModeB            = 1u;
constexpr uint8_t  kIpw2200ModeG            = 2u;
constexpr uint8_t  kIpw2200DinoCmdTx        = 0x0Bu;
constexpr uint8_t  kIpw2200TxFrameType      = 0x00u;
constexpr uint8_t  kIpw2200TxHostCmdType    = 0x01u;
constexpr uint8_t  kIpw2200RxNotifType      = 0x03u;
constexpr uint8_t  kIpw2200RxFrameType      = 0x09u;
constexpr uint8_t  kIpw2200TfdNeedIrq       = 0x04u;
constexpr uint8_t  kIpw2200DctNoWep         = 0x20u;
constexpr uint8_t  kIpw2200DctAckReqd       = 0x80u;
constexpr uint8_t  kIpw2200DctExtCck        = 0x01u;
constexpr uint8_t  kIpw2200DctExtOfdm       = 0x00u;
constexpr uint8_t  kIpw2200NotifScanDone    = 13u;

constexpr uint32_t kIpw2200CmdRing          = 8u;
constexpr uint32_t kIpw2200TxRing           = 64u;
constexpr uint32_t kIpw2200AuxTxRing        = 8u;
constexpr uint32_t kIpw2200RxRing           = 32u;
constexpr uint32_t kIpw2200RxBufStride      = 3072u; // >= IPW_RX_BUF_SIZE (3000)
constexpr uint32_t kIpw2200TxBufStride      = 2048u;

struct [[gnu::packed]] Ipw2200TxRxCtrl {
    uint8_t message_type;
    uint8_t rx_seq_num;
    uint8_t control_bits;
    uint8_t reserved;
};
static_assert(sizeof(Ipw2200TxRxCtrl) == 4);

struct [[gnu::packed]] Ipw2200TfdCmd {
    uint8_t  index;
    uint8_t  length;
    uint16_t reserved;
    uint8_t  payload[120];
};
static_assert(sizeof(Ipw2200TfdCmd) == 124);

struct [[gnu::packed]] Ipw2200TfdData {
    uint32_t work_area_ptr;
    uint8_t  station_number;
    uint8_t  reserved1;
    uint16_t reserved2;
    uint8_t  cmd_id;
    uint8_t  seq_num;
    uint16_t len;
    uint8_t  priority;
    uint8_t  tx_flags;
    uint8_t  tx_flags_ext;
    uint8_t  key_index;
    uint8_t  wepkey[16];
    uint8_t  rate;
    uint8_t  antenna;
    uint16_t next_packet_duration;
    uint16_t next_frag_len;
    uint16_t back_off_counter;
    uint8_t  retrylimit;
    uint16_t cwcurrent;
    uint8_t  reserved3;
    uint8_t  mchdr_area[40]; // 24..32 byte 802.11 header + uivplaceholder/pad
    uint32_t num_chunks;
    uint32_t chunk_ptr[6];
    uint16_t chunk_len[6];
};
static_assert(sizeof(Ipw2200TfdData) == 124);

struct [[gnu::packed]] Ipw2200TfdFrame {
    Ipw2200TxRxCtrl ctrl;
    union {
        Ipw2200TfdData data;
        Ipw2200TfdCmd  cmd;
        uint8_t        raw[124];
    } u;
};
static_assert(sizeof(Ipw2200TfdFrame) == 128);

struct [[gnu::packed]] Ipw2200RxFrame {
    uint32_t reserved1;
    uint8_t  parent_tsf[4];
    uint8_t  received_channel;
    uint8_t  frame_status;
    uint8_t  rate;
    uint8_t  rssi;
    uint8_t  agc;
    uint8_t  rssi_dbm;
    uint16_t signal;
    uint16_t noise;
    uint8_t  antenna_and_phy;
    uint8_t  control;
    uint8_t  rtscts_rate;
    uint8_t  rtscts_seen;
    uint16_t length;
};
static_assert(sizeof(Ipw2200RxFrame) == 24);

constexpr uint32_t kIpw2200RxFrameHdrSize = sizeof(Ipw2200TxRxCtrl) + sizeof(Ipw2200RxFrame);
static_assert(kIpw2200RxFrameHdrSize == 28);

struct [[gnu::packed]] Ipw2200SysConfig {
    uint8_t bt_coexistence;
    uint8_t reserved1;
    uint8_t answer_broadcast_ssid_probe;
    uint8_t accept_all_data_frames;
    uint8_t accept_non_directed_frames;
    uint8_t exclude_unicast_unencrypted;
    uint8_t disable_unicast_decryption;
    uint8_t exclude_multicast_unencrypted;
    uint8_t disable_multicast_decryption;
    uint8_t antenna_diversity;
    uint8_t pass_crc_to_host;
    uint8_t dot11g_auto_detection;
    uint8_t enable_cts_to_self;
    uint8_t enable_multicast_filtering;
    uint8_t bt_coexist_collision_thr;
    uint8_t silence_threshold;
    uint8_t accept_all_mgmt_bcpr;
    uint8_t accept_all_mgmt_frames;
    uint8_t pass_noise_stats_to_host;
    uint8_t reserved3;
};
static_assert(sizeof(Ipw2200SysConfig) == 20);

struct [[gnu::packed]] Ipw2200ScanRequestExt {
    uint32_t full_scan_index;
    uint8_t  channels_list[54];
    uint8_t  scan_type[27];
    uint8_t  reserved;
    uint16_t dwell_time[5];
};
static_assert(sizeof(Ipw2200ScanRequestExt) == 96);

struct [[gnu::packed]] Ipw2200Associate {
    uint8_t  channel;
    uint8_t  auth_type_key; // low 4 bits = auth_type, high 4 bits = auth_key
    uint8_t  assoc_type;
    uint8_t  reserved;
    uint16_t policy_support;
    uint8_t  preamble_length;
    uint8_t  ieee_mode;
    uint8_t  bssid[6];
    uint32_t assoc_tsf_msw;
    uint32_t assoc_tsf_lsw;
    uint16_t capability;
    uint16_t listen_interval;
    uint16_t beacon_interval;
    uint8_t  dest[6];
    uint16_t atim_window;
    uint8_t  smr;
    uint8_t  reserved1;
    uint16_t reserved2;
};
static_assert(sizeof(Ipw2200Associate) == 40);

struct [[gnu::packed]] Ipw2200SupportedRates {
    uint8_t ieee_mode;
    uint8_t num_rates;
    uint8_t purpose;
    uint8_t reserved;
    uint8_t supported_rates[12];
};
static_assert(sizeof(Ipw2200SupportedRates) == 16);

struct [[gnu::packed]] Ipw2200ChanTxPower {
    uint8_t channel_number;
    int8_t  tx_power;
};

struct [[gnu::packed]] Ipw2200TxPower {
    uint8_t            num_channels;
    uint8_t            ieee_mode;
    Ipw2200ChanTxPower channels[37];
};
static_assert(sizeof(Ipw2200TxPower) == 76);

// =========================================================================
// Unified IPW2x00 Driver State
// =========================================================================
struct Ipw2x00Dev {
    const ChipInfo* chip = nullptr;
    uintptr_t       mmio = 0;
    uint32_t        bdf = 0;
    uint32_t        irq = 0;
    uint8_t         mac[6]{};
    uint8_t         cur_bssid[6]{};
    uint16_t        cur_freq_mhz = 2412u;
    uint8_t         cur_channel = 1u;
    bool            promisc_mgmt = true;
    bool            radio_on = true;
    bool            rf_killed = false;
    bool            is_2100 = false;
    bool            fw_running = false;
    bool            scanning = false;
    bool            adapter_enabled = false;

    // IPW2100 ordinal table & HW features
    uint32_t        ord_tab1_addr = 0;
    uint32_t        ord_tab1_size = 0;
    uint32_t        ord_tab2_addr = 0;
    uint32_t        ord_tab2_size = 0;
    bool            has_rfkill_hw = false;
    uint16_t        ipw2100_fw_ver = 0;

    // IPW2200 EEPROM & firmware info
    uint8_t         eeprom[256]{};
    uint32_t        ipw2200_fw_ver = 0;
    uint32_t        scan_seq = 0;
    uint8_t         tx_seq = 0;

    // Shared / family-specific DMA ring pointers
    // IPW2100 rings
    volatile Ipw2100Bd*     rx21_bd = nullptr;
    uint64_t                rx21_bd_pa = 0;
    volatile Ipw2100Status* rx21_st = nullptr;
    uint64_t                rx21_st_pa = 0;
    uint8_t*                rx21_bufs = nullptr;
    uint64_t                rx21_bufs_pa = 0;
    uint32_t                rx21_cur = 0;
    uint32_t                rx21_write = 0;

    volatile Ipw2100Bd*     tx21_bd = nullptr;
    uint64_t                tx21_bd_pa = 0;
    uint8_t*                tx21_bufs = nullptr;
    uint64_t                tx21_bufs_pa = 0;
    Ipw2100DataHeader*      tx21_hdrs = nullptr;
    uint64_t                tx21_hdrs_pa = 0;
    Ipw2100CmdHeader*       tx21_cmd = nullptr;
    uint64_t                tx21_cmd_pa = 0;
    uint32_t                tx21_next = 0;
    uint32_t                tx21_oldest = 0;
    uint32_t                tx21_cmd_seq = 0;

    // IPW2200 rings
    volatile Ipw2200TfdFrame* cmd22_bd = nullptr;
    uint64_t                  cmd22_bd_pa = 0;
    uint32_t                  cmd22_write = 0;
    uint32_t                  cmd22_read = 0;

    volatile Ipw2200TfdFrame* tx22_bd = nullptr;
    uint64_t                  tx22_bd_pa = 0;
    uint8_t*                  tx22_bufs = nullptr;
    uint64_t                  tx22_bufs_pa = 0;
    uint32_t                  tx22_write = 0;
    uint32_t                  tx22_read = 0;

    uint8_t*                  aux22_bd = nullptr; // Queues 1..3 minimal rings
    uint64_t                  aux22_bd_pa = 0;

    uint8_t*                  rx22_bufs = nullptr;
    uint64_t                  rx22_bufs_pa = 0;
    uint32_t                  rx22_read = 0;
    uint32_t                  rx22_write = 0;
    uint8_t                   rx22_slot_buf[kIpw2200RxRing]{};
    uint8_t                   rx22_free_pool[kIpw2200RxRing]{};
    uint32_t                  rx22_free_head = 0;
    uint32_t                  rx22_free_tail = 0;
    uint32_t                  rx22_free_count = 0;

    // Diagnostic counters
    uint32_t irq_count = 0;
    uint32_t rx_ok = 0;
    uint32_t rx_drop = 0;
    uint32_t tx_ok = 0;
    uint32_t tx_drop = 0;
    uint32_t cmd_ok = 0;
    uint32_t cmd_err = 0;
    uint32_t fw_errors = 0;
};

// =========================================================================
// Shared Helpers (RF-Kill, BSSID check)
// =========================================================================
bool is_zero_mac(const uint8_t m[6]) {
    return (m[0] | m[1] | m[2] | m[3] | m[4] | m[5]) == 0u;
}

bool ipw_rf_kill_active(Ipw2x00Dev* d) {
    if (d->is_2100) {
        if (!d->has_rfkill_hw) {
            d->rf_killed = false;
            return false;
        }
        uint32_t val = 0u;
        for (uint32_t i = 0u; i < 5u; ++i) {
            delay_us(40u);
            const uint32_t reg = r32(d->mmio, kIpwGpioReg);
            val = (val << 1) | ((reg & kIpwGpioRfKill) ? 0u : 1u);
        }
        d->rf_killed = (val == 0u);
        return d->rf_killed;
    }
    // IPW2200/2915: bit 16 == 0 means hardware RF kill is active
    d->rf_killed = ((r32(d->mmio, kIpwGpioReg) & kIpwGpioRfKill) == 0u);
    return d->rf_killed;
}

// =========================================================================
// IPW2100 Implementation
// =========================================================================
bool ipw2100_sw_reset_and_clock(uintptr_t mmio) {
    w32(mmio, kIpwResetReg, kIpwResetSwReset);
    if (!poll_bit(mmio, kIpwResetReg, kIpwResetPrinceton, kIpwResetPrinceton, 10000u)) {
        return false;
    }
    w32(mmio, kIpwGpCntrl, kIpwGpInitDone);
    if (!poll_bit(mmio, kIpwGpCntrl, kIpwGpClockReady, kIpwGpClockReady, 200000u)) {
        return false;
    }
    set_bits(mmio, kIpwGpCntrl, kIpwGpHostAllowsStandby);
    return true;
}

bool ipw2100_verify_hw(uintptr_t mmio) {
    for (uint32_t addr = kIpwDoaDebugStart; addr < kIpwDoaDebugEnd; addr += 4u) {
        if (r32(mmio, addr) != kIpwDoaDebugValue) return false;
    }
    constexpr uint32_t kTest1 = 0x76543210u;
    constexpr uint32_t kTest2 = 0xFEDCBA98u;
    for (uint32_t i = 0u; i < 5u; ++i) {
        w32(mmio, kIpwSharedLowerBound + 0x30u, kTest1);
        w32(mmio, kIpwSharedLowerBound + 0x34u, kTest2);
        if (r32(mmio, kIpwSharedLowerBound + 0x30u) == kTest1 &&
            r32(mmio, kIpwSharedLowerBound + 0x34u) == kTest2) {
            return true;
        }
    }
    return false;
}

bool ipw2100_load_ucode(uintptr_t mmio, const uint8_t* uc, uint32_t uc_size) {
    if (!uc || uc_size < 2u || (uc_size & 1u) != 0u) return false;

    // Symbol control
    ipw_write_indirect16(mmio, kIpw2100ControlReg, 0x0703u); (void)r32(mmio, 0u);
    ipw_write_indirect16(mmio, kIpw2100ControlReg, 0x0707u); (void)r32(mmio, 0u);

    // HW config: FIFO width = 16
    ipw_write_indirect8(mmio, 0x00210014u, 0x72u); (void)r32(mmio, 0u);
    ipw_write_indirect8(mmio, 0x00210014u, 0x72u); (void)r32(mmio, 0u);

    // EN_CS_ACCESS reset control store pointer
    ipw_write_indirect8(mmio, 0x00210000u, 0x40u); (void)r32(mmio, 0u);
    ipw_write_indirect8(mmio, 0x00210000u, 0x00u); (void)r32(mmio, 0u);
    ipw_write_indirect8(mmio, 0x00210000u, 0x40u); (void)r32(mmio, 0u);

    // Stream microcode into Symbol baseband
    for (uint32_t i = 0u; i < uc_size; i += 2u) {
        ipw_write_indirect8(mmio, 0x00210010u, uc[i]);
        ipw_write_indirect8(mmio, 0x00210010u, uc[i + 1u]);
    }

    // Reset CS pointer & first enable (flushes garbage in RX FIFO)
    ipw_write_indirect8(mmio, 0x00210000u, 0x00u); (void)r32(mmio, 0u);
    ipw_write_indirect8(mmio, 0x00210000u, 0x00u); (void)r32(mmio, 0u);
    ipw_write_indirect8(mmio, 0x00210000u, 0x80u); (void)r32(mmio, 0u);

    // Reset external baseband reg & re-apply HW config
    ipw_write_indirect16(mmio, kIpw2100ControlReg, 0x0703u); (void)r32(mmio, 0u);
    ipw_write_indirect16(mmio, kIpw2100ControlReg, 0x0707u); (void)r32(mmio, 0u);
    ipw_write_indirect8(mmio, 0x00210014u, 0x72u); (void)r32(mmio, 0u);
    ipw_write_indirect8(mmio, 0x00210014u, 0x72u); (void)r32(mmio, 0u);

    // Second enable
    ipw_write_indirect8(mmio, 0x00210000u, 0x00u); (void)r32(mmio, 0u);
    ipw_write_indirect8(mmio, 0x00210000u, 0x80u);

    // Wait for Symbol enabled bit
    bool enabled = false;
    for (uint32_t i = 0u; i < 20u; ++i) {
        delay_us(10u);
        if (ipw_read_indirect8(mmio, 0x00210000u) & 0x01u) {
            enabled = true;
            break;
        }
    }
    if (!enabled) return false;

    // Read 28-byte symbol_alive_response (14 LE 16-bit words from 0x210004)
    uint8_t resp[28]{};
    for (uint32_t i = 0u; i < 30u; ++i) {
        for (uint32_t j = 0u; j < 14u; ++j) {
            abi::wr_le16(resp + j * 2u, ipw_read_indirect16(mmio, 0x00210004u));
        }
        // byte 0 = cmd_id (1), byte 27 = ucode_valid (1)
        if (resp[0] == 1u && resp[27] == 1u) return true;
        delay_us(10u);
    }
    return false;
}

bool ipw2100_load_fw_chunks(uintptr_t mmio, const uint8_t* fw, uint32_t fw_size) {
    uint32_t off = 0u;
    while (off < fw_size) {
        if (fw_size - off < 6u) return false;
        const uint32_t addr = abi::rd_le32(fw + off);
        const uint16_t len = abi::rd_le16(fw + off + 4u);
        off += 6u;
        if (len > 32u || len > fw_size - off) return false;
        ipw_write_sram_block(mmio, addr, fw + off, len);
        off += len;
    }
    return true;
}

void ipw2100_init_ordinals(Ipw2x00Dev* d) {
    d->ord_tab1_addr = r32(d->mmio, kIpw2100OrdTable1);
    d->ord_tab2_addr = r32(d->mmio, kIpw2100OrdTable2);
    if (d->ord_tab1_addr) d->ord_tab1_size = ipw_read_indirect32(d->mmio, d->ord_tab1_addr);
    if (d->ord_tab2_addr) d->ord_tab2_size = ipw_read_indirect32(d->mmio, d->ord_tab2_addr) & 0xFFFFu;
}

bool ipw2100_get_ordinal(const Ipw2x00Dev* d, uint32_t ord, void* out, uint32_t* len) {
    if (!d->ord_tab1_addr || !out || !len) return false;
    if (ord >= 1u && ord < d->ord_tab1_size) {
        if (*len < 4u) return false;
        const uint32_t addr = ipw_read_indirect32(d->mmio, d->ord_tab1_addr + (ord << 2));
        const uint32_t val = ipw_read_indirect32(d->mmio, addr);
        __builtin_memcpy(out, &val, sizeof(val));
        *len = 4u;
        return true;
    }
    if (ord >= kIpw2100OrdTab2Start && ord < kIpw2100OrdTab2Start + d->ord_tab2_size) {
        const uint32_t idx = ord - kIpw2100OrdTab2Start;
        const uint32_t addr = ipw_read_indirect32(d->mmio, d->ord_tab2_addr + (idx << 3));
        const uint32_t finfo = ipw_read_indirect32(d->mmio, d->ord_tab2_addr + (idx << 3) + 4u);
        const uint32_t field_len = finfo & 0xFFFFu;
        const uint32_t field_cnt = (finfo >> 16) & 0xFFFFu;
        const uint32_t total = field_len * field_cnt;
        if (total > *len) return false;
        *len = total;
        if (total > 0u) ipw_read_sram_block(d->mmio, addr, static_cast<uint8_t*>(out), total);
        return true;
    }
    return false;
}

bool ipw2100_set_ordinal(const Ipw2x00Dev* d, uint32_t ord, uint32_t val) {
    if (!d->ord_tab1_addr || ord < 1u || ord >= d->ord_tab1_size) return false;
    const uint32_t addr = ipw_read_indirect32(d->mmio, d->ord_tab1_addr + (ord << 2));
    ipw_write_indirect32(d->mmio, addr, val);
    return true;
}

void ipw2100_reclaim_tx(Ipw2x00Dev* d) {
    const uint32_t hw_r = r32(d->mmio, kIpw2100TxReadIdx);
    if (hw_r < kIpw2100TxRing) d->tx21_oldest = hw_r;
}

uint32_t ipw2100_tx_free_bds(const Ipw2x00Dev* d) {
    return (d->tx21_oldest + kIpw2100TxRing - d->tx21_next - 1u) % kIpw2100TxRing;
}

void ipw2100_init_queues_hw(Ipw2x00Dev* d) {
    // Initialize RX BD ring & status ring
    for (uint32_t i = 0u; i < kIpw2100RxRing; ++i) {
        const uint32_t buf_pa = static_cast<uint32_t>(d->rx21_bufs_pa + static_cast<uint64_t>(i) * kIpw2100RxBufStride);
        d->rx21_bd[i].host_addr = abi::cpu_to_le32(buf_pa);
        d->rx21_bd[i].buf_length = abi::cpu_to_le32(kIpw2100RxNicBufLen);
        d->rx21_bd[i].status = 0u;
        d->rx21_bd[i].num_fragments = 0u;
        d->rx21_st[i].frame_size = 0u;
        d->rx21_st[i].status_fields = 0u;
        d->rx21_st[i].flags = 0u;
        d->rx21_st[i].rssi = 0u;
    }
    d->rx21_cur = 0u;
    d->rx21_write = kIpw2100RxRing - 1u;
    d->tx21_next = 0u;
    d->tx21_oldest = 0u;
    nic_dma_wmb();

    // TX queue CSRs
    w32(d->mmio, kIpw2100TxBdBase, static_cast<uint32_t>(d->tx21_bd_pa));
    w32(d->mmio, kIpw2100TxBdSize, kIpw2100TxRing);
    w32(d->mmio, kIpw2100TxReadIdx, 0u);
    w32(d->mmio, kIpw2100TxWriteIdx, 0u);

    // RX queue & status queue CSRs
    w32(d->mmio, kIpw2100RxBdBase, static_cast<uint32_t>(d->rx21_bd_pa));
    w32(d->mmio, kIpw2100RxBdSize, kIpw2100RxRing);
    w32(d->mmio, kIpw2100RxReadIdx, 0u);
    w32(d->mmio, kIpw2100RxWriteIdx, d->rx21_write);
    w32(d->mmio, kIpw2100RxStatusBase, static_cast<uint32_t>(d->rx21_st_pa));
}

bool ipw2100_send_cmd(Ipw2x00Dev* d, uint32_t cmd_id, const void* params, uint32_t param_len,
                      uint32_t timeout_ms = 500u) {
    if (!d->fw_running || param_len > sizeof(d->tx21_cmd->host_command_params_reg)) return false;

    ipw2100_reclaim_tx(d);
    if (ipw2100_tx_free_bds(d) < 3u) {
        ++d->cmd_err;
        return false;
    }

    __builtin_memset(d->tx21_cmd, 0, sizeof(Ipw2100CmdHeader));
    d->tx21_cmd->host_command_reg = abi::cpu_to_le32(cmd_id);
    d->tx21_cmd->host_command_reg1 = 0u;
    d->tx21_cmd->sequence = abi::cpu_to_le32(++d->tx21_cmd_seq);
    d->tx21_cmd->host_command_len_reg = abi::cpu_to_le32(param_len);
    if (params && param_len > 0u) {
        __builtin_memcpy(d->tx21_cmd->host_command_params_reg, params, param_len);
    }

    const uint32_t idx = d->tx21_next;
    volatile Ipw2100Bd& bd = d->tx21_bd[idx];
    bd.host_addr = abi::cpu_to_le32(static_cast<uint32_t>(d->tx21_cmd_pa));
    bd.buf_length = abi::cpu_to_le32(sizeof(Ipw2100CmdHeader));
    bd.num_fragments = 1u;
    bd.status = kIpw2100BdTxCommand | kIpw2100BdIntEnable;

    d->tx21_next = (idx + 1u) % kIpw2100TxRing;
    nic_dma_wmb();
    w32(d->mmio, kIpw2100TxWriteIdx, d->tx21_next);

    // Poll RX ring for COMMAND_STATUS_VAL completion (and reclaim TX)
    bool done = false;
    for (uint32_t elapsed = 0u; elapsed < timeout_ms * 1000u; elapsed += 50u) {
        const uint32_t inta = r32(d->mmio, kIpwInta);
        if (inta && inta != 0xFFFFFFFFu) {
            if (inta & (kIpwIntaFatalError | kIpwIntaParityError)) {
                w32(d->mmio, kIpwInta, inta & (kIpwIntaFatalError | kIpwIntaParityError));
                ++d->fw_errors;
                ++d->cmd_err;
                return false;
            }
            if (inta & (kIpw2100IntaTxXfer | kIpw2100IntaTxComplete | kIpw2100IntaRxXfer)) {
                w32(d->mmio, kIpwInta, inta & (kIpw2100IntaTxXfer | kIpw2100IntaTxComplete | kIpw2100IntaRxXfer));
            }
        }

        ipw2100_reclaim_tx(d);

        // Drain non-data RX entries looking for COMMAND_STATUS_VAL
        const uint32_t hw_rx = r32(d->mmio, kIpw2100RxReadIdx);
        if (hw_rx < kIpw2100RxRing) {
            while (d->rx21_cur != hw_rx) {
                nic_dma_rmb();
                const uint16_t st = abi::le16_to_cpu(d->rx21_st[d->rx21_cur].status_fields) & kIpw2100StatTypeMask;
                if (st == kIpw2100StatCmdStatus) {
                    done = true;
                }
                if (st == kIpw2100StatP80211Data || st == kIpw2100StatP8023Data) {
                    // Preserve received 802.11 frames if command already completed via TX read index
                    if (d->tx21_oldest == d->tx21_next) {
                        done = true;
                        break;
                    }
                }
                d->rx21_bd[d->rx21_cur].status = 0u;
                d->rx21_write = d->rx21_cur;
                d->rx21_cur = (d->rx21_cur + 1u) % kIpw2100RxRing;
                nic_dma_wmb();
                w32(d->mmio, kIpw2100RxWriteIdx, d->rx21_write);
                if (done) break;
            }
        }
        if (done) break;
        delay_us(50u);
    }

    if (done) {
        ++d->cmd_ok;
        delay_us(2000u); // IPW2100 firmware command settle delay
        return true;
    }
    ++d->cmd_err;
    return false;
}

bool ipw2100_wait_card_state(Ipw2x00Dev* d, uint32_t want_disabled) {
    for (uint32_t us = 0u; us < 100000u; us += 100u) {
        uint32_t st = 0u;
        uint32_t len = sizeof(st);
        if (ipw2100_get_ordinal(d, kIpw2100OrdCardDisabled, &st, &len)) {
            if (st == want_disabled) {
                d->adapter_enabled = (want_disabled == 0u);
                return true;
            }
        }
        delay_us(100u);
    }
    return false;
}

bool ipw2100_disable_adapter(Ipw2x00Dev* d) {
    if (!d->adapter_enabled) return true;
    if (!ipw2100_send_cmd(d, kIpw2100CmdCardDisable, nullptr, 0u)) return false;
    return ipw2100_wait_card_state(d, 1u);
}

bool ipw2100_enable_adapter(Ipw2x00Dev* d) {
    if (d->adapter_enabled) return true;
    if (ipw_rf_kill_active(d)) return false;
    if (!ipw2100_send_cmd(d, kIpw2100CmdHostComplete, nullptr, 0u)) return false;
    return ipw2100_wait_card_state(d, 0u);
}

bool ipw2100_send_sys_config(Ipw2x00Dev* d, bool batch_mode) {
    if (!batch_mode) (void)ipw2100_disable_adapter(d);

    uint32_t ibss_mask = 0x87FFu;
    uint32_t len = sizeof(ibss_mask);
    (void)ipw2100_get_ordinal(d, kIpw2100OrdEepromIbssCh, &ibss_mask, &len);

    uint32_t cfg[3];
    uint32_t flags = kIpw2100CfgBssMask | kIpw2100CfgIbssMask | kIpw2100Cfg8021xEnable | kIpw2100CfgPreambleAuto;
    if (d->promisc_mgmt) flags |= kIpw2100CfgMonitor;
    cfg[0] = abi::cpu_to_le32(flags);
    cfg[1] = abi::cpu_to_le32(kIpw2100RegChanMask);
    cfg[2] = abi::cpu_to_le32(kIpw2100RegChanMask & ibss_mask);

    const bool ok = ipw2100_send_cmd(d, kIpw2100CmdSystemConfig, cfg, sizeof(cfg));
    if (!batch_mode) (void)ipw2100_enable_adapter(d);
    return ok;
}

bool ipw2100_set_channel_hw(Ipw2x00Dev* d, uint8_t ch, bool batch_mode) {
    if (ch < 1u || ch > 14u) return false;
    if (!batch_mode) (void)ipw2100_disable_adapter(d);
    const uint32_t p = abi::cpu_to_le32(ch);
    const bool ok = ipw2100_send_cmd(d, kIpw2100CmdChannel, &p, sizeof(p));
    if (ok) d->cur_channel = ch;
    if (!batch_mode) (void)ipw2100_enable_adapter(d);
    return ok;
}

bool ipw2100_boot(Ipw2x00Dev* d, abi::IoRing& ring, NicDev* dma_nic, const uint8_t* raw, size_t raw_len) {
    if (raw_len < 12u) {
        usr::KlogLine(ring).s("ipw2100: firmware too small (").u(static_cast<uint32_t>(raw_len)).s(")");
        return false;
    }
    const uint16_t ver = abi::rd_le16(raw + 0u);
    const uint16_t mode = abi::rd_le16(raw + 2u);
    const uint32_t fw_size = abi::rd_le32(raw + 4u);
    const uint32_t uc_size = abi::rd_le32(raw + 8u);
    (void)mode;

    if (((ver & 0xFFu) != 1u && ver != 2u) ||
        static_cast<uint64_t>(12u) + fw_size + uc_size > raw_len) {
        usr::KlogLine(ring).s("ipw2100: bad fw header ver=0x").x(ver, 4)
                           .s(" fw=").u(fw_size).s(" uc=").u(uc_size);
        return false;
    }
    d->ipw2100_fw_ver = ver;

    const uint8_t* fw_data = raw + 12u;
    const uint8_t* uc_data = fw_data + fw_size;

    // Allocate persistent DMA rings & buffers
    const uintptr_t rx_bd_va = nic_dma_alloc(dma_nic, ring, kIpw2100RxRing * sizeof(Ipw2100Bd), &d->rx21_bd_pa, kDma32);
    const uintptr_t rx_st_va = nic_dma_alloc(dma_nic, ring, kIpw2100RxRing * sizeof(Ipw2100Status), &d->rx21_st_pa, kDma32);
    const uintptr_t rx_bf_va = nic_dma_alloc(dma_nic, ring, kIpw2100RxRing * kIpw2100RxBufStride, &d->rx21_bufs_pa, kDma32);
    const uintptr_t tx_bd_va = nic_dma_alloc(dma_nic, ring, kIpw2100TxRing * sizeof(Ipw2100Bd), &d->tx21_bd_pa, kDma32);
    const uintptr_t tx_bf_va = nic_dma_alloc(dma_nic, ring, kIpw2100TxRing * kIpw2100TxBufStride, &d->tx21_bufs_pa, kDma32);
    const uintptr_t tx_hd_va = nic_dma_alloc(dma_nic, ring, kIpw2100TxRing * sizeof(Ipw2100DataHeader), &d->tx21_hdrs_pa, kDma32);
    const uintptr_t tx_cm_va = nic_dma_alloc(dma_nic, ring, sizeof(Ipw2100CmdHeader), &d->tx21_cmd_pa, kDma32);
    if (!rx_bd_va || !rx_st_va || !rx_bf_va || !tx_bd_va || !tx_bf_va || !tx_hd_va || !tx_cm_va) {
        usr::KlogLine(ring).s("ipw2100: DMA ring allocation failed");
        return false;
    }
    d->rx21_bd = reinterpret_cast<volatile Ipw2100Bd*>(rx_bd_va);
    d->rx21_st = reinterpret_cast<volatile Ipw2100Status*>(rx_st_va);
    d->rx21_bufs = reinterpret_cast<uint8_t*>(rx_bf_va);
    d->tx21_bd = reinterpret_cast<volatile Ipw2100Bd*>(tx_bd_va);
    d->tx21_bufs = reinterpret_cast<uint8_t*>(tx_bf_va);
    d->tx21_hdrs = reinterpret_cast<Ipw2100DataHeader*>(tx_hd_va);
    d->tx21_cmd = reinterpret_cast<Ipw2100CmdHeader*>(tx_cm_va);

    // Disable interrupts during firmware boot
    w32(d->mmio, kIpwIntaMask, 0u);

    // 1. SW reset & clock stabilization
    if (!ipw2100_sw_reset_and_clock(d->mmio)) {
        usr::KlogLine(ring).s("ipw2100: sw_reset_and_clock failed");
        return false;
    }
    if (!ipw2100_verify_hw(d->mmio)) {
        usr::KlogLine(ring).s("ipw2100: hardware verify failed");
        return false;
    }

    // 2. Hold ARC & load microcode into Symbol baseband
    ipw_write_indirect32(d->mmio, kIpwMemHaltAndReset, kIpwHaltResetOn);
    w32(d->mmio, kIpwResetReg, 0u);
    if (!ipw2100_load_ucode(d->mmio, uc_data, uc_size)) {
        usr::KlogLine(ring).s("ipw2100: microcode load failed");
        return false;
    }

    // 3. Release ARC halt & reset/clock again before firmware upload
    ipw_write_indirect32(d->mmio, kIpwMemHaltAndReset, kIpwHaltResetOff);
    if (!ipw2100_sw_reset_and_clock(d->mmio)) {
        usr::KlogLine(ring).s("ipw2100: second sw_reset_and_clock failed");
        return false;
    }

    // 4. Upload firmware chunks to SRAM
    if (!ipw2100_load_fw_chunks(d->mmio, fw_data, fw_size)) {
        usr::KlogLine(ring).s("ipw2100: firmware chunk upload failed");
        return false;
    }

    // 5. Zero out Domain 1 shared SRAM regions (silicon requirement)
    ipw_zero_sram(d->mmio, 0x0002F200u, 0x0002F510u - 0x0002F200u);
    ipw_zero_sram(d->mmio, 0x0002F610u, 0x0002F630u - 0x0002F610u);
    ipw_zero_sram(d->mmio, 0x0002FA00u, 0x0002FA20u - 0x0002FA00u);
    ipw_zero_sram(d->mmio, 0x0002FC00u, 0x0002FC10u - 0x0002FC00u);
    ipw_zero_sram(d->mmio, 0x0002FF80u, 0x00030000u - 0x0002FF80u);

    // 6. Initialize DMA queues & GPIO, then release ARC
    ipw2100_init_queues_hw(d);
    w32(d->mmio, kIpwGpioReg, kIpw2100Gpio3Mask | kIpw2100Gpio1Enable | kIpw2100GpioLedOff);
    w32(d->mmio, kIpwResetReg, 0u);

    // 7. Wait for FW_INIT_DONE
    bool init_done = false;
    for (uint32_t ms = 0u; ms < 2000u; ms += 10u) {
        const uint32_t inta = r32(d->mmio, kIpwInta);
        if (inta & kIpwIntaFwInitDone) {
            w32(d->mmio, kIpwInta, kIpwIntaFwInitDone);
            init_done = true;
            break;
        }
        if (inta & (kIpwIntaFatalError | kIpwIntaParityError)) {
            w32(d->mmio, kIpwInta, inta & (kIpwIntaFatalError | kIpwIntaParityError));
        }
        delay_us(10000u);
    }
    if (!init_done) {
        usr::KlogLine(ring).s("ipw2100: firmware init timeout");
        return false;
    }

    // Clear any pending interrupts & allow FW GPIO1/GPIO3 writes
    const uint32_t pend = r32(d->mmio, kIpwInta) & kIpw2100IntaMaskAll;
    if (pend) w32(d->mmio, kIpwInta, pend);
    set_bits(d->mmio, kIpwGpioReg, kIpw2100Gpio1Mask | kIpw2100Gpio3Mask);

    d->fw_running = true;
    ipw2100_init_ordinals(d);

    // Check HW RF-kill feature bit from EEPROM SRAM block
    uint32_t eep_addr = 0u;
    uint32_t len = sizeof(eep_addr);
    if (ipw2100_get_ordinal(d, kIpw2100OrdEepromDbAddr, &eep_addr, &len) && eep_addr != 0u) {
        const uint32_t feat = ipw_read_indirect32(d->mmio, eep_addr + 0x20u);
        d->has_rfkill_hw = (((feat >> 24) & 0x01u) == 0u); // reverse polarity in EEPROM
    }

    // Clear persistent DB lock
    (void)ipw2100_set_ordinal(d, kIpw2100OrdPersDbLock, 0u);

    // Read MAC from ordinal IPW_ORD_STAT_ADAPTER_MAC
    uint32_t mac_len = 6u;
    if (!ipw2100_get_ordinal(d, kIpw2100OrdAdapterMac, d->mac, &mac_len) || !nic_mac_valid(d->mac)) {
        nic_set_fallback_mac(d->mac, 0x21u);
    }

    // Enable interrupts & configure adapter
    w32(d->mmio, kIpwIntaMask, kIpw2100IntaMaskAll);

    // Batch configuration before HOST_COMPLETE
    (void)ipw2100_send_cmd(d, kIpw2100CmdAdapterAddr, d->mac, 6u);
    const uint32_t port_type = abi::cpu_to_le32(kIpw2100PortBss);
    (void)ipw2100_send_cmd(d, kIpw2100CmdPortType, &port_type, sizeof(port_type));
    (void)ipw2100_send_sys_config(d, true);

    const uint32_t rates = abi::cpu_to_le32(0x0Fu); // 1, 2, 5.5, 11 Mbps
    (void)ipw2100_send_cmd(d, kIpw2100CmdBasicTxRates, &rates, sizeof(rates));
    (void)ipw2100_send_cmd(d, kIpw2100CmdTxRates, &rates, sizeof(rates));
    (void)ipw2100_send_cmd(d, kIpw2100CmdMsduTxRates, &rates, sizeof(rates));

    const uint32_t pwr_cam = abi::cpu_to_le32(0u);
    (void)ipw2100_send_cmd(d, kIpw2100CmdPowerMode, &pwr_cam, sizeof(pwr_cam));
    const uint32_t rts = abi::cpu_to_le32(2304u);
    (void)ipw2100_send_cmd(d, kIpw2100CmdRtsThreshold, &rts, sizeof(rts));
    const uint32_t scan_opts[2] = {abi::cpu_to_le32(kIpw2100ScanNoAssociate), abi::cpu_to_le32(kIpw2100RegChanMask)};
    (void)ipw2100_send_cmd(d, kIpw2100CmdSetScanOpts, scan_opts, sizeof(scan_opts));
    (void)ipw2100_set_channel_hw(d, 1u, true);

    // Enable adapter if RF kill is not active
    if (!ipw_rf_kill_active(d)) {
        (void)ipw2100_enable_adapter(d);
    }
    return true;
}

bool ipw2100_tx_frame(Ipw2x00Dev* d, const uint8_t* frame, size_t len, bool is_mgmt) {
    if (!d->fw_running || !d->radio_on || d->rf_killed || len < 10u || len > kIpw2100TxBufStride) {
        ++d->tx_drop;
        return false;
    }
    ipw2100_reclaim_tx(d);

    const uint16_t fc = abi::rd_le16(frame);
    const size_t hdr_len = wifi::ieee80211_hdr_len(fc);
    const bool use_8023_bridge = (!is_mgmt && (fc & wifi::kFcTypeMask) == wifi::kFcTypeData && len > hdr_len && hdr_len >= 24u);
    const uint32_t need_bds = use_8023_bridge ? 2u : 1u;

    if (ipw2100_tx_free_bds(d) < need_bds + 2u) {
        ++d->tx_drop;
        return false;
    }

    if (use_8023_bridge) {
        const uint32_t idx0 = d->tx21_next;
        const uint32_t idx1 = (idx0 + 1u) % kIpw2100TxRing;
        Ipw2100DataHeader& dh = d->tx21_hdrs[idx0];
        __builtin_memset(&dh, 0, sizeof(dh));
        dh.host_command_reg = abi::cpu_to_le32(kIpw2100CmdSend);
        dh.host_command_reg1 = 0u;
        dh.encrypted = ((fc & wifi::kFcProtected) != 0u) ? 1u : 0u;
        dh.needs_encryption = 0u;
        __builtin_memcpy(dh.src_addr, frame + 10u, 6u); // Addr2 = SA
        __builtin_memcpy(dh.dst_addr, frame + 16u, 6u); // Addr3 = DA

        const uint32_t pay_len = static_cast<uint32_t>(len - hdr_len);
        uint8_t* dst = d->tx21_bufs + static_cast<size_t>(idx1) * kIpw2100TxBufStride;
        nic_fast_copy(dst, frame + hdr_len, pay_len);

        volatile Ipw2100Bd& bd0 = d->tx21_bd[idx0];
        bd0.host_addr = abi::cpu_to_le32(static_cast<uint32_t>(d->tx21_hdrs_pa + static_cast<uint64_t>(idx0) * sizeof(Ipw2100DataHeader)));
        bd0.buf_length = abi::cpu_to_le32(sizeof(Ipw2100DataHeader));
        bd0.num_fragments = 2u;
        bd0.status = kIpw2100BdTx8023 | kIpw2100BdNotLastFrag;

        volatile Ipw2100Bd& bd1 = d->tx21_bd[idx1];
        bd1.host_addr = abi::cpu_to_le32(static_cast<uint32_t>(d->tx21_bufs_pa + static_cast<uint64_t>(idx1) * kIpw2100TxBufStride));
        bd1.buf_length = abi::cpu_to_le32(pay_len);
        bd1.num_fragments = 0u;
        bd1.status = kIpw2100BdTx8023 | kIpw2100BdIntEnable;

        d->tx21_next = (idx1 + 1u) % kIpw2100TxRing;
    } else {
        const uint32_t idx = d->tx21_next;
        uint8_t* dst = d->tx21_bufs + static_cast<size_t>(idx) * kIpw2100TxBufStride;
        nic_fast_copy(dst, frame, len);

        volatile Ipw2100Bd& bd = d->tx21_bd[idx];
        bd.host_addr = abi::cpu_to_le32(static_cast<uint32_t>(d->tx21_bufs_pa + static_cast<uint64_t>(idx) * kIpw2100TxBufStride));
        bd.buf_length = abi::cpu_to_le32(static_cast<uint32_t>(len));
        bd.num_fragments = 1u;
        bd.status = kIpw2100BdTx80211 | kIpw2100BdIntEnable;

        d->tx21_next = (idx + 1u) % kIpw2100TxRing;
    }

    nic_dma_wmb();
    w32(d->mmio, kIpw2100TxWriteIdx, d->tx21_next);
    ++d->tx_ok;
    return true;
}

bool ipw2100_rx_has_pending(Ipw2x00Dev* d) {
    if (!d->fw_running) return false;
    const uint32_t hw_r = r32(d->mmio, kIpw2100RxReadIdx);
    return hw_r < kIpw2100RxRing && hw_r != d->rx21_cur;
}

void ipw2100_rx_repost(Ipw2x00Dev* d, uint32_t slot) {
    if (slot >= kIpw2100RxRing) return;
    d->rx21_bd[slot].status = 0u;
    d->rx21_st[slot].status_fields = 0u;
    d->rx21_write = slot;
    nic_dma_wmb();
    w32(d->mmio, kIpw2100RxWriteIdx, d->rx21_write);
}

bool ipw2100_rx_80211(Ipw2x00Dev* d, const uint8_t** frame_out, uint32_t* len_out,
                      int16_t* rssi_dbm_out, uint32_t* token_out) {
    if (!d->fw_running) return false;
    const uint32_t hw_r = r32(d->mmio, kIpw2100RxReadIdx);
    if (hw_r >= kIpw2100RxRing) return false;

    while (d->rx21_cur != hw_r) {
        const uint32_t slot = d->rx21_cur;
        d->rx21_cur = (slot + 1u) % kIpw2100RxRing;
        nic_dma_rmb();

        const uint32_t flen = abi::le32_to_cpu(d->rx21_st[slot].frame_size);
        const uint16_t st_type = abi::le16_to_cpu(d->rx21_st[slot].status_fields) & kIpw2100StatTypeMask;
        const uint8_t flags = d->rx21_st[slot].flags;
        const uint8_t rssi_raw = d->rx21_st[slot].rssi;

        const uint8_t* buf = d->rx21_bufs + static_cast<size_t>(slot) * kIpw2100RxBufStride;
        if (st_type == kIpw2100StatStatusChange && flen >= 4u) {
            const uint32_t st = abi::rd_le32(buf);
            if (st & kIpw2100StateRfKill) d->rf_killed = true;
        } else if (st_type == kIpw2100StatCmdStatus || st_type == kIpw2100StatHostNotif) {
            // Firmware control / notification packet — repost immediately
        } else if ((st_type == kIpw2100StatP80211Data || st_type == kIpw2100StatP8023Data) &&
            (flags & kIpw2100StatFlagCrcErr) == 0u &&
            flen >= 10u && flen <= kIpw2100RxNicBufLen) {
            const uint16_t fc = abi::rd_le16(buf);
            if ((fc & wifi::kFcTypeMask) != wifi::kFcTypeCtrl) {
                ++d->rx_ok;
                *frame_out = buf;
                *len_out = flen;
                *rssi_dbm_out = static_cast<int16_t>(rssi_raw) - 98;
                *token_out = slot;
                return true;
            }
        } else if (st_type == kIpw2100StatP80211Data || st_type == kIpw2100StatP8023Data) {
            ++d->rx_drop;
        }
        ipw2100_rx_repost(d, slot);
    }
    return false;
}

void ipw2100_stop_hw(Ipw2x00Dev* d) {
    if (!d->mmio) return;
    if (d->fw_running && d->fw_errors == 0u) {
        (void)ipw2100_send_cmd(d, kIpw2100CmdCardDisPhyOff, nullptr, 0u, 100u);
        for (uint32_t i = 0u; i < 20u; ++i) {
            const uint32_t c = ipw_read_indirect32(d->mmio, kIpw2100ControlReg);
            const uint32_t e = ipw_read_indirect32(d->mmio, kIpwInternalCmdEvent);
            if ((c & kIpw2100ControlPhyOff) && (e & kIpw2100CmdPhyOff)) break;
            delay_us(5000u);
        }
        (void)ipw2100_send_cmd(d, kIpw2100CmdPrePowerDown, nullptr, 0u, 100u);
    }
    w32(d->mmio, kIpwIntaMask, 0u);
    w32(d->mmio, kIpwGpioReg, kIpw2100Gpio3Mask | kIpw2100Gpio1Enable | kIpw2100GpioLedOff);
    (void)ipw_stop_master(d->mmio, 1000u);
    w32(d->mmio, kIpwResetReg, kIpwResetSwReset);
    d->fw_running = false;
    d->adapter_enabled = false;
}

// =========================================================================
// IPW2200BG / 2915ABG Implementation
// =========================================================================
void ipw2200_disable_interrupts(uintptr_t mmio) {
    w32(mmio, kIpwIntaMask, ~kIpw2200IntaMaskAll);
}

void ipw2200_enable_interrupts(uintptr_t mmio) {
    w32(mmio, kIpwIntaMask, kIpw2200IntaMaskAll);
}

bool ipw2200_stop_nic(uintptr_t mmio) {
    w32(mmio, kIpwResetReg, kIpwResetStopMaster);
    const bool ok = poll_bit(mmio, kIpwResetReg, kIpwResetMasterDisabled, kIpwResetMasterDisabled, 500000u);
    set_bits(mmio, kIpwResetReg, kIpwResetPrinceton);
    return ok;
}

void ipw2200_start_nic(uintptr_t mmio) {
    clear_bits(mmio, kIpwResetReg, kIpwResetMasterDisabled | kIpwResetStopMaster | kIpwResetPrinceton);
    set_bits(mmio, kIpwGpCntrl, kIpwGpHostAllowsStandby);
}

bool ipw2200_init_nic(uintptr_t mmio) {
    set_bits(mmio, kIpwGpCntrl, kIpwGpInitDone);
    w32(mmio, kIpwReadIntReg, kIpw2200BitIntHostSramRd);
    if (!poll_bit(mmio, kIpwGpCntrl, kIpwGpClockReady, kIpwGpClockReady, 250000u)) {
        return false;
    }
    set_bits(mmio, kIpwResetReg, kIpwResetSwReset);
    delay_us(10u);
    set_bits(mmio, kIpwGpCntrl, kIpwGpInitDone);
    return true;
}

void ipw2200_eeprom_write_reg(uintptr_t mmio, uint32_t data) {
    ipw_write_indirect32(mmio, kIpw2200EepromAccess, data);
    delay_us(2u);
}

void ipw2200_eeprom_write_bit(uintptr_t mmio, uint8_t bit) {
    const uint32_t d = bit ? kIpw2200EepromDi : 0u;
    ipw2200_eeprom_write_reg(mmio, kIpw2200EepromCs | d);
    ipw2200_eeprom_write_reg(mmio, kIpw2200EepromCs | d | kIpw2200EepromSk);
}

uint16_t ipw2200_eeprom_read_u16(uintptr_t mmio, uint8_t addr) {
    // Chip select
    ipw2200_eeprom_write_reg(mmio, 0u);
    ipw2200_eeprom_write_reg(mmio, kIpw2200EepromCs);
    ipw2200_eeprom_write_reg(mmio, kIpw2200EepromCs | kIpw2200EepromSk);
    ipw2200_eeprom_write_reg(mmio, kIpw2200EepromCs);

    // Start bit (1) + READ opcode (0x2 = 10b) + 8-bit word address
    ipw2200_eeprom_write_bit(mmio, 1u);
    ipw2200_eeprom_write_bit(mmio, 1u);
    ipw2200_eeprom_write_bit(mmio, 0u);
    for (int i = 7; i >= 0; --i) {
        ipw2200_eeprom_write_bit(mmio, static_cast<uint8_t>((addr >> i) & 1u));
    }

    // Dummy bit
    ipw2200_eeprom_write_reg(mmio, kIpw2200EepromCs);

    uint16_t r = 0u;
    for (int i = 0; i < 16; ++i) {
        ipw2200_eeprom_write_reg(mmio, kIpw2200EepromCs | kIpw2200EepromSk);
        ipw2200_eeprom_write_reg(mmio, kIpw2200EepromCs);
        const uint32_t v = ipw_read_indirect32(mmio, kIpw2200EepromAccess);
        r = static_cast<uint16_t>((r << 1) | ((v & kIpw2200EepromDo) ? 1u : 0u));
    }

    // Deselect
    ipw2200_eeprom_write_reg(mmio, 0u);
    ipw2200_eeprom_write_reg(mmio, kIpw2200EepromCs);
    ipw2200_eeprom_write_reg(mmio, 0u);
    ipw2200_eeprom_write_reg(mmio, kIpw2200EepromSk);
    return r;
}

void ipw2200_read_and_init_eeprom(Ipw2x00Dev* d) {
    for (uint32_t i = 0u; i < 128u; ++i) {
        const uint16_t w = ipw2200_eeprom_read_u16(d->mmio, static_cast<uint8_t>(i));
        abi::wr_le16(d->eeprom + i * 2u, w);
    }
    if (d->eeprom[kIpw2200EepromVerOff] != 0u) {
        for (uint32_t i = 0u; i < 256u; ++i) {
            w8(d->mmio, kIpw2200EepromData + i, d->eeprom[i]);
        }
        w32(d->mmio, kIpw2200EepromLoadDis, 0u);
    } else {
        w32(d->mmio, kIpw2200EepromLoadDis, 1u);
    }
    __builtin_memcpy(d->mac, d->eeprom + kIpw2200EepromMacOff, 6u);
    if (!nic_mac_valid(d->mac)) nic_set_fallback_mac(d->mac, 0x22u);
}

bool ipw2200_load_ucode(uintptr_t mmio, const uint8_t* data, uint32_t len) {
    if (!data || len < 2u || (len & 1u) != 0u) return false;
    if (!ipw_stop_master(mmio, 100000u)) return false;

    for (uint32_t addr = kIpwSharedLowerBound; addr < kIpwDomain1End; addr += 4u) {
        w32(mmio, addr, 0u);
    }

    // Halt ARC, release Princeton reset, unhalt ARC
    ipw_write_indirect32(mmio, kIpwMemHaltAndReset, kIpwHaltResetOn);
    delay_us(5000u);
    clear_bits(mmio, kIpwResetReg, kIpwResetPrinceton);
    delay_us(5000u);
    ipw_write_indirect32(mmio, kIpwMemHaltAndReset, kIpwHaltResetOff);
    delay_us(1000u);

    // Reset baseband PHY
    ipw_write_indirect32(mmio, kIpwInternalCmdEvent, 1u);
    delay_us(1000u);
    ipw_write_indirect32(mmio, kIpwInternalCmdEvent, 0u);
    delay_us(1000u);

    // Enable DINO control store
    ipw_write_indirect8(mmio, kIpw2200BbCtrlStatus, 0u);
    ipw_write_indirect8(mmio, kIpw2200BbCtrlStatus, kIpw2200DinoEnableCs);
    delay_us(1000u);

    // Write ucode 16-bit word by word (must rewrite indirect addr each word per hardware errata)
    for (uint32_t i = 0u; i < len; i += 2u) {
        ipw_write_indirect16(mmio, kIpw2200BbCtrlStore, abi::rd_le16(data + i));
    }

    // Enable DINO system
    ipw_write_indirect8(mmio, kIpw2200BbCtrlStatus, 0u);
    ipw_write_indirect8(mmio, kIpw2200BbCtrlStatus, kIpw2200DinoEnableSys);

    // Wait for alive response in RX FIFO
    bool ready = false;
    for (uint32_t i = 0u; i < 100u; ++i) {
        if (ipw_read_indirect8(mmio, kIpw2200BbCtrlStatus) & kIpw2200DinoRxFifoData) {
            ready = true;
            break;
        }
        delay_us(1000u);
    }

    bool ok = false;
    if (ready) {
        uint8_t alive[28]{};
        for (uint32_t i = 0u; i < 7u; ++i) {
            abi::wr_le32(alive + i * 4u, ipw_read_indirect32(mmio, kIpw2200BbRxFifoRead));
        }
        // alive_command (offset 0) == 1 && ucode_valid (offset 25) == 1
        ok = (alive[0] == 1u && alive[25] == 1u);
    }

    // Disable DINO before firmware launch (hardware requirement)
    ipw_write_indirect8(mmio, kIpw2200BbCtrlStatus, 0u);
    return ok;
}

bool ipw2200_load_firmware_dma(uintptr_t mmio, uint8_t* stage_va, uint64_t stage_pa, size_t stage_cap,
                               const uint8_t* data, uint32_t len) {
    // Reset SRAM DMA command block table
    ipw_zero_sram(mmio, kIpw2200SramDmaControl, kIpw2200CbMaxElems * 16u);
    ipw_write_indirect32(mmio, kIpw2200DmaICbBase, kIpw2200SramDmaControl);

    uint32_t cb_count = 0u;
    uint32_t stage_off = 0u;
    uint32_t off = 0u;

    while (off < len) {
        if (len - off < 8u) return false;
        const uint32_t dest_base = abi::rd_le32(data + off);
        const uint32_t chunk_len = abi::rd_le32(data + off + 4u);
        off += 8u;
        if (chunk_len > len - off) return false;

        uint32_t rem = chunk_len;
        uint32_t dest = dest_base;
        const uint8_t* src = data + off;
        while (rem > 0u) {
            const uint32_t slice = (rem > kIpw2200CbMaxLength) ? kIpw2200CbMaxLength : rem;
            if (cb_count >= kIpw2200CbMaxElems) return false;
            const uint32_t aligned_off = (stage_off + 3u) & ~3u;
            if (aligned_off + slice > stage_cap) return false;

            nic_fast_copy(stage_va + aligned_off, src, slice);
            const uint32_t src_pa = static_cast<uint32_t>(stage_pa + aligned_off);
            const uint32_t ctrl = kIpw2200CbValid | kIpw2200CbSrcLe | kIpw2200CbDestLe |
                                  kIpw2200CbSrcAutoinc | kIpw2200CbSrcIoGated |
                                  kIpw2200CbDestAutoinc | kIpw2200CbSrcSizeLong |
                                  kIpw2200CbDestSizeLong | slice;
            const uint32_t status = ctrl ^ src_pa ^ dest;

            const uint32_t cb_addr = kIpw2200SramDmaControl + cb_count * 16u;
            ipw_write_indirect32(mmio, cb_addr + 0u, ctrl);
            ipw_write_indirect32(mmio, cb_addr + 4u, src_pa);
            ipw_write_indirect32(mmio, cb_addr + 8u, dest);
            ipw_write_indirect32(mmio, cb_addr + 12u, status);

            ++cb_count;
            stage_off = aligned_off + slice;
            src += slice;
            dest += slice;
            rem -= slice;
        }
        off += chunk_len;
    }

    if (cb_count == 0u) return false;
    nic_dma_wmb();

    // Enable DMA in CSR and kick DMA engine
    clear_bits(mmio, kIpwResetReg, kIpwResetMasterDisabled | kIpwResetStopMaster);
    ipw_write_indirect32(mmio, kIpw2200DmaIDmaControl, kIpw2200DmaCtrlConst | kIpw2200DmaCbStart);

    // Wait for DMA engine to advance past all command blocks
    uint32_t cur_idx = 0u;
    uint32_t prev_idx = 0u;
    uint32_t watchdog = 0u;
    for (;;) {
        const uint32_t cur_cb = ipw_read_indirect32(mmio, kIpw2200DmaICurrentCb);
        cur_idx = (cur_cb >= kIpw2200SramDmaControl) ? ((cur_cb - kIpw2200SramDmaControl) / 16u) : 0u;
        if (cur_idx >= cb_count) break;
        delay_us(50u);
        if (cur_idx > prev_idx) {
            prev_idx = cur_idx;
            watchdog = 0u;
        } else if (++watchdog > 400u) {
            ipw_write_indirect32(mmio, kIpw2200DmaIDmaControl, kIpw2200DmaCtrlConst | kIpw2200DmaCbStopAbort);
            return false;
        }
    }

    // Stop DMA engine and re-gate bus master until ARC starts
    ipw_write_indirect32(mmio, kIpw2200DmaIDmaControl, kIpw2200DmaCtrlConst | kIpw2200DmaCbStopAbort);
    set_bits(mmio, kIpwResetReg, kIpwResetMasterDisabled | kIpwResetStopMaster);
    return true;
}

void ipw2200_init_tx_queue_hw(uintptr_t mmio, uint32_t base_reg, uint32_t size_reg,
                              uint32_t read_reg, uint32_t write_reg, uint64_t pa, uint32_t count) {
    w32(mmio, base_reg, static_cast<uint32_t>(pa));
    w32(mmio, size_reg, count);
    w32(mmio, read_reg, 0u);
    w32(mmio, write_reg, 0u);
    (void)r32(mmio, kIpwDoaDebugStart);
}

void ipw2200_init_queues_hw(Ipw2x00Dev* d) {
    d->cmd22_write = d->cmd22_read = 0u;
    d->tx22_write = d->tx22_read = 0u;

    ipw2200_init_tx_queue_hw(d->mmio, kIpw2200TxCmdBdBase, kIpw2200TxCmdBdSize,
                             kIpw2200TxCmdReadIdx, kIpw2200TxCmdWriteIdx, d->cmd22_bd_pa, kIpw2200CmdRing);
    ipw2200_init_tx_queue_hw(d->mmio, kIpw2200TxQ0BdBase, kIpw2200TxQ0BdSize,
                             kIpw2200TxQ0ReadIdx, kIpw2200TxQ0WriteIdx, d->tx22_bd_pa, kIpw2200TxRing);

    const uint32_t aux_stride = kIpw2200AuxTxRing * sizeof(Ipw2200TfdFrame);
    ipw2200_init_tx_queue_hw(d->mmio, kIpw2200TxQ1BdBase, kIpw2200TxQ1BdSize,
                             kIpw2200TxQ1ReadIdx, kIpw2200TxQ1WriteIdx, d->aux22_bd_pa + 0u * aux_stride, kIpw2200AuxTxRing);
    ipw2200_init_tx_queue_hw(d->mmio, kIpw2200TxQ2BdBase, kIpw2200TxQ2BdSize,
                             kIpw2200TxQ2ReadIdx, kIpw2200TxQ2WriteIdx, d->aux22_bd_pa + 1u * aux_stride, kIpw2200AuxTxRing);
    ipw2200_init_tx_queue_hw(d->mmio, kIpw2200TxQ3BdBase, kIpw2200TxQ3BdSize,
                             kIpw2200TxQ3ReadIdx, kIpw2200TxQ3WriteIdx, d->aux22_bd_pa + 2u * aux_stride, kIpw2200AuxTxRing);
}

void ipw2200_rx_restock(Ipw2x00Dev* d) {
    uint32_t orig_w = d->rx22_write;
    while (d->rx22_free_count > 0u) {
        int32_t space = static_cast<int32_t>(d->rx22_read) - static_cast<int32_t>(d->rx22_write);
        if (space <= 0) space += static_cast<int32_t>(kIpw2200RxRing);
        if (space <= 2) break;

        const uint8_t buf_idx = d->rx22_free_pool[d->rx22_free_head];
        d->rx22_free_head = (d->rx22_free_head + 1u) % kIpw2200RxRing;
        --d->rx22_free_count;

        const uint32_t pa = static_cast<uint32_t>(d->rx22_bufs_pa + static_cast<uint64_t>(buf_idx) * kIpw2200RxBufStride);
        d->rx22_slot_buf[d->rx22_write] = buf_idx;
        w32(d->mmio, kIpw2200RfdsTableLower + d->rx22_write * 4u, pa);
        d->rx22_write = (d->rx22_write + 1u) % kIpw2200RxRing;
    }
    if (d->rx22_write != orig_w) {
        nic_dma_wmb();
        w32(d->mmio, kIpw2200RxWriteIdx, d->rx22_write);
    }
}

void ipw2200_init_rx_ring_hw(Ipw2x00Dev* d) {
    d->rx22_read = 0u;
    d->rx22_write = 0u;
    d->rx22_free_head = 0u;
    d->rx22_free_tail = 0u;
    d->rx22_free_count = kIpw2200RxRing;
    for (uint32_t i = 0u; i < kIpw2200RxRing; ++i) {
        d->rx22_free_pool[i] = static_cast<uint8_t>(i);
    }
    ipw2200_rx_restock(d);
    w32(d->mmio, kIpw2200RxReadIdx, 0u);
}

void ipw2200_reclaim_tx(Ipw2x00Dev* d) {
    const uint32_t hw_cmd_r = r32(d->mmio, kIpw2200TxCmdReadIdx);
    if (hw_cmd_r < kIpw2200CmdRing) d->cmd22_read = hw_cmd_r;
    const uint32_t hw_tx_r = r32(d->mmio, kIpw2200TxQ0ReadIdx);
    if (hw_tx_r < kIpw2200TxRing) d->tx22_read = hw_tx_r;
}

uint32_t ipw2200_queue_space(uint32_t read_idx, uint32_t write_idx, uint32_t n_bd) {
    int32_t s = static_cast<int32_t>(read_idx) - static_cast<int32_t>(write_idx);
    if (s <= 0) s += static_cast<int32_t>(n_bd);
    s -= 2;
    return (s > 0) ? static_cast<uint32_t>(s) : 0u;
}

bool ipw2200_send_cmd(Ipw2x00Dev* d, uint8_t cmd_id, const void* payload, uint8_t len,
                      uint32_t timeout_ms = 500u) {
    if (!d->fw_running || len > sizeof(Ipw2200TfdCmd::payload)) return false;

    ipw2200_reclaim_tx(d);
    if (ipw2200_queue_space(d->cmd22_read, d->cmd22_write, kIpw2200CmdRing) == 0u) {
        ++d->cmd_err;
        return false;
    }

    const uint32_t slot = d->cmd22_write;
    Ipw2200TfdFrame tfd{};
    tfd.ctrl.message_type = kIpw2200TxHostCmdType;
    tfd.ctrl.control_bits = kIpw2200TfdNeedIrq;
    tfd.u.cmd.index = cmd_id;
    tfd.u.cmd.length = len;
    if (payload && len > 0u) {
        __builtin_memcpy(tfd.u.cmd.payload, payload, len);
    }
    __builtin_memcpy(const_cast<Ipw2200TfdFrame*>(&d->cmd22_bd[slot]), &tfd, sizeof(tfd));

    const uint32_t next_w = (slot + 1u) % kIpw2200CmdRing;
    d->cmd22_write = next_w;
    nic_dma_wmb();
    w32(d->mmio, kIpw2200TxCmdWriteIdx, next_w);
    (void)r32(d->mmio, kIpwDoaDebugStart);

    for (uint32_t elapsed = 0u; elapsed < timeout_ms * 1000u; elapsed += 50u) {
        const uint32_t inta = r32(d->mmio, kIpwInta);
        if (inta && inta != 0xFFFFFFFFu) {
            if (inta & (kIpwIntaFatalError | kIpwIntaParityError)) {
                w32(d->mmio, kIpwInta, inta & (kIpwIntaFatalError | kIpwIntaParityError));
                ++d->fw_errors;
                ++d->cmd_err;
                return false;
            }
            if (inta & kIpw2200IntaRfKillDone) {
                w32(d->mmio, kIpwInta, kIpw2200IntaRfKillDone);
                d->rf_killed = true;
                ++d->cmd_err;
                return false;
            }
            if (inta & kIpw2200IntaTxCmdQueue) {
                w32(d->mmio, kIpwInta, kIpw2200IntaTxCmdQueue);
                ipw2200_reclaim_tx(d);
                ++d->cmd_ok;
                return true;
            }
        }
        ipw2200_reclaim_tx(d);
        if (d->cmd22_read == next_w) {
            ++d->cmd_ok;
            return true;
        }
        delay_us(50u);
    }

    ++d->cmd_err;
    return false;
}

bool ipw2200_send_sys_config(Ipw2x00Dev* d) {
    Ipw2200SysConfig cfg{};
    cfg.accept_all_data_frames = 1u;
    cfg.accept_non_directed_frames = 1u;
    cfg.exclude_unicast_unencrypted = 0u;
    cfg.disable_unicast_decryption = 1u;
    cfg.exclude_multicast_unencrypted = 0u;
    cfg.disable_multicast_decryption = 1u;
    cfg.antenna_diversity = 0u; // BOTH
    cfg.pass_crc_to_host = 0u;
    cfg.dot11g_auto_detection = 1u;
    cfg.enable_cts_to_self = 0u;
    cfg.enable_multicast_filtering = 0u;
    cfg.silence_threshold = 0x1Eu;
    cfg.accept_all_mgmt_bcpr = 1u;
    cfg.accept_all_mgmt_frames = d->promisc_mgmt ? 1u : 0u;
    cfg.pass_noise_stats_to_host = 1u;
    return ipw2200_send_cmd(d, kIpw2200CmdSystemConfig, &cfg, sizeof(cfg));
}

bool ipw2200_send_tx_power(Ipw2x00Dev* d) {
    Ipw2200TxPower pwr{};
    // 2.4 GHz (G then B)
    pwr.ieee_mode = kIpw2200ModeG;
    pwr.num_channels = 13u;
    for (uint8_t i = 0u; i < 13u; ++i) {
        pwr.channels[i].channel_number = static_cast<uint8_t>(i + 1u);
        pwr.channels[i].tx_power = 20; // 20 dBm default
    }
    if (!ipw2200_send_cmd(d, kIpw2200CmdTxPower, &pwr, sizeof(pwr))) return false;
    pwr.ieee_mode = kIpw2200ModeB;
    if (!ipw2200_send_cmd(d, kIpw2200CmdTxPower, &pwr, sizeof(pwr))) return false;

    if (d->chip->has_5ghz) {
        static constexpr uint8_t k5gChans[24] = {
            36, 40, 44, 48, 52, 56, 60, 64,
            100, 104, 108, 112, 116, 120, 124, 128, 132, 136, 140,
            149, 153, 157, 161, 165
        };
        __builtin_memset(&pwr, 0, sizeof(pwr));
        pwr.ieee_mode = kIpw2200ModeA;
        pwr.num_channels = 24u;
        for (uint8_t i = 0u; i < 24u; ++i) {
            pwr.channels[i].channel_number = k5gChans[i];
            pwr.channels[i].tx_power = 20;
        }
        if (!ipw2200_send_cmd(d, kIpw2200CmdTxPower, &pwr, sizeof(pwr))) return false;
    }
    return true;
}

bool ipw2200_send_supported_rates(Ipw2x00Dev* d, bool is_5ghz) {
    Ipw2200SupportedRates r{};
    r.purpose = 1u; // IPW_RATE_CAPABILITIES
    if (is_5ghz) {
        static constexpr uint8_t kRatesA[8] = {0x8Cu, 0x12u, 0x98u, 0x24u, 0xB0u, 0x48u, 0x60u, 0x6Cu};
        r.ieee_mode = kIpw2200ModeA;
        r.num_rates = 8u;
        __builtin_memcpy(r.supported_rates, kRatesA, 8u);
    } else {
        static constexpr uint8_t kRatesBg[12] = {
            0x82u, 0x84u, 0x0Bu, 0x16u, 0x0Cu, 0x12u, 0x18u, 0x24u, 0x30u, 0x48u, 0x60u, 0x6Cu
        };
        r.ieee_mode = kIpw2200ModeG;
        r.num_rates = 12u;
        __builtin_memcpy(r.supported_rates, kRatesBg, 12u);
    }
    return ipw2200_send_cmd(d, kIpw2200CmdSuppRates, &r, sizeof(r));
}

bool ipw2200_tune_channel(Ipw2x00Dev* d, uint16_t freq_mhz, uint8_t ch) {
    if (!d->fw_running || !d->radio_on || d->rf_killed) return false;

    if (d->scanning) {
        (void)ipw2200_send_cmd(d, kIpw2200CmdScanAbort, nullptr, 0u, 150u);
        d->scanning = false;
    }

    const bool is_5g = (freq_mhz >= 5000u);
    if (!is_zero_mac(d->cur_bssid)) {
        // Tune & bind channel + BSSID via IPW_CMD_ASSOCIATE
        Ipw2200Associate assoc{};
        assoc.channel = ch;
        assoc.auth_type_key = 0u; // AUTH_OPEN
        assoc.assoc_type = 0u;    // HC_ASSOCIATE
        assoc.ieee_mode = is_5g ? kIpw2200ModeA : kIpw2200ModeG;
        __builtin_memcpy(assoc.bssid, d->cur_bssid, 6u);
        __builtin_memcpy(assoc.dest, d->cur_bssid, 6u);
        assoc.capability = abi::cpu_to_le16(0x0001u); // ESS
        assoc.listen_interval = abi::cpu_to_le16(10u);
        assoc.beacon_interval = abi::cpu_to_le16(100u);
        return ipw2200_send_cmd(d, kIpw2200CmdAssociate, &assoc, sizeof(assoc), 250u);
    }

    // Passive listen on single channel (Linux ipw2200 monitor/scan dwell pattern)
    Ipw2200ScanRequestExt scan{};
    scan.full_scan_index = abi::cpu_to_le32(++d->scan_seq);
    const uint8_t band_hdr = static_cast<uint8_t>(((is_5g ? kIpw2200ModeA : kIpw2200ModeB) << 6) | 1u);
    scan.channels_list[0] = band_hdr;
    scan.channels_list[1] = ch;
    // ipw_set_scan_type(&scan, 1, IPW_SCAN_PASSIVE_FULL_DWELL_SCAN (1)): odd index => low nibble of scan_type[0]
    scan.scan_type[0] = 1u;
    scan.dwell_time[1] = abi::cpu_to_le16(2000u);

    if (ipw2200_send_cmd(d, kIpw2200CmdScanReqExt, &scan, sizeof(scan), 250u)) {
        d->scanning = true;
        return true;
    }
    return false;
}

bool ipw2200_boot(Ipw2x00Dev* d, abi::IoRing& ring, NicDev* dma_nic, const uint8_t* raw, size_t raw_len) {
    if (raw_len < 16u) {
        usr::KlogLine(ring).s("ipw2200: firmware too small (").u(static_cast<uint32_t>(raw_len)).s(")");
        return false;
    }
    const uint32_t ver = abi::rd_le32(raw + 0u);
    const uint32_t boot_size = abi::rd_le32(raw + 4u);
    const uint32_t ucode_size = abi::rd_le32(raw + 8u);
    const uint32_t fw_size = abi::rd_le32(raw + 12u);

    if (static_cast<uint64_t>(16u) + boot_size + ucode_size + fw_size > raw_len ||
        boot_size == 0u || ucode_size == 0u || fw_size == 0u) {
        usr::KlogLine(ring).s("ipw2200: invalid fw header ver=0x").x(ver, 8)
                           .s(" boot=").u(boot_size).s(" uc=").u(ucode_size).s(" fw=").u(fw_size);
        return false;
    }
    d->ipw2200_fw_ver = ver;

    const uint8_t* boot_img = raw + 16u;
    const uint8_t* ucode_img = boot_img + boot_size;
    const uint8_t* fw_img = ucode_img + ucode_size;

    // Allocate persistent TX/CMD/RX DMA rings
    const uintptr_t cmd_va = nic_dma_alloc(dma_nic, ring, kIpw2200CmdRing * sizeof(Ipw2200TfdFrame), &d->cmd22_bd_pa, kDma32);
    const uintptr_t tx_va = nic_dma_alloc(dma_nic, ring, kIpw2200TxRing * sizeof(Ipw2200TfdFrame), &d->tx22_bd_pa, kDma32);
    const uintptr_t aux_va = nic_dma_alloc(dma_nic, ring, 3u * kIpw2200AuxTxRing * sizeof(Ipw2200TfdFrame), &d->aux22_bd_pa, kDma32);
    const uintptr_t txb_va = nic_dma_alloc(dma_nic, ring, kIpw2200TxRing * kIpw2200TxBufStride, &d->tx22_bufs_pa, kDma32);
    const uintptr_t rxb_va = nic_dma_alloc(dma_nic, ring, kIpw2200RxRing * kIpw2200RxBufStride, &d->rx22_bufs_pa, kDma32);
    if (!cmd_va || !tx_va || !aux_va || !txb_va || !rxb_va) {
        usr::KlogLine(ring).s("ipw2200: DMA ring allocation failed");
        return false;
    }
    d->cmd22_bd = reinterpret_cast<volatile Ipw2200TfdFrame*>(cmd_va);
    d->tx22_bd = reinterpret_cast<volatile Ipw2200TfdFrame*>(tx_va);
    d->aux22_bd = reinterpret_cast<uint8_t*>(aux_va);
    d->tx22_bufs = reinterpret_cast<uint8_t*>(txb_va);
    d->rx22_bufs = reinterpret_cast<uint8_t*>(rxb_va);

    // Temporary DMA staging buffer for firmware upload (freed immediately after boot)
    auto* stage_nic = static_cast<NicDev*>(usr::malloc(sizeof(NicDev)));
    if (!stage_nic) return false;
    new (stage_nic) NicDev{};

    uint32_t stage_bytes = (boot_size > fw_size) ? boot_size : fw_size;
    stage_bytes = (stage_bytes + 4096u + 4095u) & ~4095u;
    if (stage_bytes > 512u * 1024u) stage_bytes = 512u * 1024u;
    uint64_t stage_pa = 0u;
    const uintptr_t stage_va = nic_dma_alloc(stage_nic, ring, stage_bytes, &stage_pa, kDma32);
    if (!stage_va) {
        nic_free(stage_nic);
        usr::KlogLine(ring).s("ipw2200: staging DMA alloc failed");
        return false;
    }
    auto* stage_ptr = reinterpret_cast<uint8_t*>(stage_va);

    bool booted = false;
    for (uint32_t attempt = 0u; attempt < 3u; ++attempt) {
        ipw2200_disable_interrupts(d->mmio);
        w32(d->mmio, kIpwInta, kIpw2200IntaMaskAll);

        (void)ipw2200_stop_nic(d->mmio);
        if (!ipw2200_init_nic(d->mmio)) {
            usr::KlogLine(ring).s("ipw2200: init_nic failed");
            break;
        }

        ipw_zero_sram(d->mmio, 0u, kIpw2200SramUpperBound);

        // 1. DMA boot firmware & wait for FW_INITIALIZATION_DONE
        if (!ipw2200_load_firmware_dma(d->mmio, stage_ptr, stage_pa, stage_bytes, boot_img, boot_size)) {
            usr::KlogLine(ring).s("ipw2200: boot fw DMA failed");
            break;
        }
        ipw2200_start_nic(d->mmio);
        if (!poll_bit(d->mmio, kIpwInta, kIpwIntaFwInitDone, kIpwIntaFwInitDone, 500000u)) {
            usr::KlogLine(ring).s("ipw2200: boot fw init timeout");
            break;
        }
        w32(d->mmio, kIpwInta, kIpwIntaFwInitDone);

        // 2. Load DINO baseband microcode
        if (!ipw2200_load_ucode(d->mmio, ucode_img, ucode_size)) {
            usr::KlogLine(ring).s("ipw2200: ucode load failed");
            break;
        }

        // 3. Stop NIC & DMA main BSS firmware
        (void)ipw2200_stop_nic(d->mmio);
        if (!ipw2200_load_firmware_dma(d->mmio, stage_ptr, stage_pa, stage_bytes, fw_img, fw_size)) {
            usr::KlogLine(ring).s("ipw2200: main fw DMA failed");
            break;
        }

        w32(d->mmio, kIpw2200EepromLoadDis, 0u);
        ipw2200_init_queues_hw(d);
        ipw2200_disable_interrupts(d->mmio);
        w32(d->mmio, kIpwInta, kIpw2200IntaMaskAll);

        ipw2200_start_nic(d->mmio);
        if (r32(d->mmio, kIpwInta) & kIpwIntaParityError) {
            continue; // retry on parity error (Linux ipw_load behavior)
        }

        if (!poll_bit(d->mmio, kIpwInta, kIpwIntaFwInitDone, kIpwIntaFwInitDone, 500000u)) {
            usr::KlogLine(ring).s("ipw2200: main fw init timeout");
            break;
        }
        w32(d->mmio, kIpwInta, kIpwIntaFwInitDone);
        booted = true;
        break;
    }

    nic_free(stage_nic);
    if (!booted) return false;

    // Read Microwire EEPROM & copy into shared SRAM
    ipw2200_read_and_init_eeprom(d);

    // Enable interrupts & populate RX RFD ring
    ipw2200_enable_interrupts(d->mmio);
    ipw2200_init_rx_ring_hw(d);
    w32(d->mmio, kIpwInta, kIpw2200IntaMaskAll);

    d->fw_running = true;

    // Configure firmware (mirrors Linux ipw_config)
    if (!ipw_rf_kill_active(d)) {
        (void)ipw2200_send_tx_power(d);
        (void)ipw2200_send_cmd(d, kIpw2200CmdAdapterAddr, d->mac, 6u);
        (void)ipw2200_send_sys_config(d);
        (void)ipw2200_send_supported_rates(d, false);

        uint8_t rts[4]{};
        abi::wr_le16(rts, 2304u);
        (void)ipw2200_send_cmd(d, kIpw2200CmdRtsThreshold, rts, sizeof(rts));

        uint8_t retry[4] = {7u, 4u, 0u, 0u};
        (void)ipw2200_send_cmd(d, kIpw2200CmdRetryLimit, retry, sizeof(retry));

        uint8_t pwr_mode[4]{}; // CAM (0)
        (void)ipw2200_send_cmd(d, kIpw2200CmdPowerMode, pwr_mode, sizeof(pwr_mode));

        uint32_t seed = abi::cpu_to_le32(0x13572468u ^ (static_cast<uint32_t>(d->mac[4]) << 8) ^ d->mac[5]);
        (void)ipw2200_send_cmd(d, kIpw2200CmdSeedNumber, &seed, sizeof(seed));

        if (ipw2200_send_cmd(d, kIpw2200CmdHostComplete, nullptr, 0u)) {
            d->adapter_enabled = true;
            (void)ipw2200_tune_channel(d, 2412u, 1u);
        }
    }
    return true;
}

bool ipw2200_tx_frame(Ipw2x00Dev* d, const uint8_t* frame, size_t len, bool is_mgmt) {
    if (!d->fw_running || !d->radio_on || d->rf_killed || len < 10u || len > kIpw2200TxBufStride) {
        ++d->tx_drop;
        return false;
    }

    ipw2200_reclaim_tx(d);
    if (ipw2200_queue_space(d->tx22_read, d->tx22_write, kIpw2200TxRing) == 0u) {
        ++d->tx_drop;
        return false;
    }

    const uint16_t fc = abi::rd_le16(frame);
    size_t hdr_len = wifi::ieee80211_hdr_len(fc);
    if (hdr_len > len) hdr_len = len;
    if (hdr_len > 32u) hdr_len = 32u;
    const uint32_t payload_len = static_cast<uint32_t>(len - hdr_len);

    const uint32_t slot = d->tx22_write;
    Ipw2200TfdFrame tfd{};
    tfd.ctrl.message_type = kIpw2200TxFrameType;
    tfd.ctrl.control_bits = kIpw2200TfdNeedIrq;
    tfd.u.data.station_number = 0u;
    tfd.u.data.cmd_id = kIpw2200DinoCmdTx;
    tfd.u.data.seq_num = ++d->tx_seq;
    tfd.u.data.len = abi::cpu_to_le16(static_cast<uint16_t>(payload_len));

    uint8_t tx_flags = kIpw2200DctNoWep; // WifiSta handles WEP/TKIP/CCMP in software
    const bool multicast = (len >= 10u) ? ((frame[4] & 1u) != 0u) : true;
    if (!multicast) tx_flags |= kIpw2200DctAckReqd;
    tfd.u.data.tx_flags = tx_flags;

    const bool use_cck = (d->cur_freq_mhz < 5000u) && is_mgmt;
    tfd.u.data.tx_flags_ext = use_cck ? kIpw2200DctExtCck : kIpw2200DctExtOfdm;

    // Copy 802.11 MAC header into TFD header area (clear MoreFrag bit per Linux ipw_tx_skb)
    __builtin_memcpy(tfd.u.data.mchdr_area, frame, hdr_len);
    if (hdr_len >= 2u) {
        abi::wr_le16(tfd.u.data.mchdr_area, static_cast<uint16_t>(fc & ~wifi::kFcMoreFrag));
    }

    if (payload_len > 0u) {
        uint8_t* dst = d->tx22_bufs + static_cast<size_t>(slot) * kIpw2200TxBufStride;
        nic_fast_copy(dst, frame + hdr_len, payload_len);
        const uint32_t pay_pa = static_cast<uint32_t>(d->tx22_bufs_pa + static_cast<uint64_t>(slot) * kIpw2200TxBufStride);
        tfd.u.data.num_chunks = abi::cpu_to_le32(1u);
        tfd.u.data.chunk_ptr[0] = abi::cpu_to_le32(pay_pa);
        tfd.u.data.chunk_len[0] = abi::cpu_to_le16(static_cast<uint16_t>(payload_len));
    } else {
        tfd.u.data.num_chunks = 0u;
    }

    __builtin_memcpy(const_cast<Ipw2200TfdFrame*>(&d->tx22_bd[slot]), &tfd, sizeof(tfd));
    d->tx22_write = (slot + 1u) % kIpw2200TxRing;
    nic_dma_wmb();
    w32(d->mmio, kIpw2200TxQ0WriteIdx, d->tx22_write);
    ++d->tx_ok;
    return true;
}

bool ipw2200_rx_has_pending(Ipw2x00Dev* d) {
    if (!d->fw_running) return false;
    const uint32_t hw_r = r32(d->mmio, kIpw2200RxReadIdx);
    return hw_r < kIpw2200RxRing && hw_r != d->rx22_read;
}

void ipw2200_rx_repost(Ipw2x00Dev* d, uint32_t buf_idx) {
    if (buf_idx >= kIpw2200RxRing || d->rx22_free_count >= kIpw2200RxRing) return;
    d->rx22_free_pool[d->rx22_free_tail] = static_cast<uint8_t>(buf_idx);
    d->rx22_free_tail = (d->rx22_free_tail + 1u) % kIpw2200RxRing;
    ++d->rx22_free_count;
    ipw2200_rx_restock(d);
}

bool ipw2200_rx_80211(Ipw2x00Dev* d, const uint8_t** frame_out, uint32_t* len_out,
                      int16_t* rssi_dbm_out, uint32_t* token_out) {
    if (!d->fw_running) return false;
    const uint32_t hw_r = r32(d->mmio, kIpw2200RxReadIdx);
    if (hw_r >= kIpw2200RxRing) return false;

    while (d->rx22_read != hw_r) {
        const uint32_t slot = d->rx22_read;
        const uint8_t buf_idx = d->rx22_slot_buf[slot];
        d->rx22_read = (slot + 1u) % kIpw2200RxRing;
        nic_dma_rmb();

        const uint8_t* pkt = d->rx22_bufs + static_cast<size_t>(buf_idx) * kIpw2200RxBufStride;
        const uint8_t msg_type = pkt[0];

        if (msg_type == kIpw2200RxNotifType) {
            // Ipw2200RxNotification: 4-byte header + 8-byte reserved + subtype at offset 12
            const uint8_t subtype = pkt[12];
            if (subtype == kIpw2200NotifScanDone) d->scanning = false;
            ipw2200_rx_repost(d, buf_idx);
            continue;
        }

        if (msg_type == kIpw2200RxFrameType) {
            Ipw2200RxFrame rf{};
            __builtin_memcpy(&rf, pkt + sizeof(Ipw2200TxRxCtrl), sizeof(rf));
            const uint32_t flen = abi::le16_to_cpu(rf.length);
            if (flen >= 10u && flen <= kIpw2200RxBufStride - kIpw2200RxFrameHdrSize) {
                const uint8_t* fdata = pkt + kIpw2200RxFrameHdrSize;
                const uint16_t fc = abi::rd_le16(fdata);
                if ((fc & wifi::kFcTypeMask) != wifi::kFcTypeCtrl) {
                    ++d->rx_ok;
                    *frame_out = fdata;
                    *len_out = flen;
                    *rssi_dbm_out = static_cast<int16_t>(rf.rssi_dbm) - 112;
                    *token_out = buf_idx;
                    return true;
                }
            } else {
                ++d->rx_drop;
            }
        }
        ipw2200_rx_repost(d, buf_idx);
    }
    return false;
}

void ipw2200_stop_hw(Ipw2x00Dev* d) {
    if (!d->mmio) return;
    if (d->fw_running && d->adapter_enabled) {
        if (d->scanning) {
            (void)ipw2200_send_cmd(d, kIpw2200CmdScanAbort, nullptr, 0u, 100u);
            d->scanning = false;
        }
        const uint32_t phy_off = 0u;
        (void)ipw2200_send_cmd(d, kIpw2200CmdCardDisable, &phy_off, sizeof(phy_off), 100u);
    }
    ipw2200_disable_interrupts(d->mmio);
    (void)ipw2200_stop_nic(d->mmio);
    d->fw_running = false;
    d->adapter_enabled = false;
}

// =========================================================================
// Unified WifiRadio Callbacks
// =========================================================================
bool ipw_set_freq(void* ctx, uint16_t freq_mhz) {
    auto* d = static_cast<Ipw2x00Dev*>(ctx);
    if (!d || !d->fw_running) return false;
    const uint8_t ch = freq_to_channel(freq_mhz);
    if (ch == 0u) return false;
    if (freq_mhz >= 5000u && !d->chip->has_5ghz) return false;

    d->cur_freq_mhz = freq_mhz;
    d->cur_channel = ch;
    if (d->is_2100) {
        return ipw2100_set_channel_hw(d, ch, false);
    }
    return ipw2200_tune_channel(d, freq_mhz, ch);
}

void ipw_set_bssid(void* ctx, const uint8_t bssid[6]) {
    auto* d = static_cast<Ipw2x00Dev*>(ctx);
    if (!d || !d->fw_running) return;
    if (bssid) {
        __builtin_memcpy(d->cur_bssid, bssid, 6u);
    } else {
        __builtin_memset(d->cur_bssid, 0, 6u);
    }

    if (d->is_2100) {
        (void)ipw2100_disable_adapter(d);
        if (is_zero_mac(d->cur_bssid)) {
            (void)ipw2100_send_cmd(d, kIpw2100CmdMandatoryBssid, nullptr, 0u);
        } else {
            (void)ipw2100_send_cmd(d, kIpw2100CmdMandatoryBssid, d->cur_bssid, 6u);
        }
        (void)ipw2100_enable_adapter(d);
        return;
    }

    // IPW2200: re-apply channel + BSSID association/listen state
    if (d->cur_channel != 0u) {
        (void)ipw2200_tune_channel(d, d->cur_freq_mhz, d->cur_channel);
    }
}

void ipw_set_filter(void* ctx, bool promisc_mgmt) {
    auto* d = static_cast<Ipw2x00Dev*>(ctx);
    if (!d || !d->fw_running || d->promisc_mgmt == promisc_mgmt) return;
    d->promisc_mgmt = promisc_mgmt;
    if (d->is_2100) {
        (void)ipw2100_send_sys_config(d, false);
    } else {
        (void)ipw2200_send_sys_config(d);
    }
}

bool ipw_set_radio(void* ctx, bool on) {
    auto* d = static_cast<Ipw2x00Dev*>(ctx);
    if (!d || !d->fw_running) return false;
    d->radio_on = on;
    if (d->is_2100) {
        return on ? ipw2100_enable_adapter(d) : ipw2100_disable_adapter(d);
    }
    if (!on) {
        if (d->scanning) {
            (void)ipw2200_send_cmd(d, kIpw2200CmdScanAbort, nullptr, 0u, 150u);
            d->scanning = false;
        }
        const uint32_t phy_off = abi::cpu_to_le32(1u);
        d->adapter_enabled = false;
        return ipw2200_send_cmd(d, kIpw2200CmdCardDisable, &phy_off, sizeof(phy_off), 200u);
    }
    if (ipw_rf_kill_active(d)) return false;
    if (!d->adapter_enabled) {
        if (!ipw2200_send_cmd(d, kIpw2200CmdHostComplete, nullptr, 0u, 250u)) return false;
        d->adapter_enabled = true;
    }
    return ipw2200_tune_channel(d, d->cur_freq_mhz, d->cur_channel);
}

bool ipw_tx_80211(void* ctx, const uint8_t* frame, size_t len, bool is_mgmt) {
    auto* d = static_cast<Ipw2x00Dev*>(ctx);
    if (!d) return false;
    return d->is_2100 ? ipw2100_tx_frame(d, frame, len, is_mgmt)
                      : ipw2200_tx_frame(d, frame, len, is_mgmt);
}

bool ipw_rx_has_pending(void* ctx) {
    auto* d = static_cast<Ipw2x00Dev*>(ctx);
    if (!d) return false;
    return d->is_2100 ? ipw2100_rx_has_pending(d) : ipw2200_rx_has_pending(d);
}

bool ipw_rx_80211(void* ctx, const uint8_t** frame_out, uint32_t* len_out,
                  int16_t* rssi_dbm_out, uint32_t* token_out) {
    auto* d = static_cast<Ipw2x00Dev*>(ctx);
    if (!d) return false;
    return d->is_2100 ? ipw2100_rx_80211(d, frame_out, len_out, rssi_dbm_out, token_out)
                      : ipw2200_rx_80211(d, frame_out, len_out, rssi_dbm_out, token_out);
}

void ipw_rx_repost(void* ctx, uint32_t token) {
    auto* d = static_cast<Ipw2x00Dev*>(ctx);
    if (!d) return;
    if (d->is_2100) ipw2100_rx_repost(d, token);
    else ipw2200_rx_repost(d, token);
}

void ipw_ack_irq(void* ctx) {
    auto* d = static_cast<Ipw2x00Dev*>(ctx);
    if (!d || !d->mmio) return;
    const uint32_t inta = r32(d->mmio, kIpwInta);
    if (inta == 0u || inta == 0xFFFFFFFFu) return;

    w32(d->mmio, kIpwInta, inta);
    ++d->irq_count;

    if (inta & (kIpwIntaFatalError | kIpwIntaParityError)) {
        ++d->fw_errors;
    }
    if (d->is_2100) {
        if (inta & (kIpw2100IntaTxXfer | kIpw2100IntaTxComplete)) {
            ipw2100_reclaim_tx(d);
        }
    } else {
        if (inta & kIpw2200IntaRfKillDone) {
            d->rf_killed = true;
        }
        if (inta & (kIpw2200IntaTxCmdQueue | kIpw2200IntaTxQ1 | kIpw2200IntaTxQ2 |
                    kIpw2200IntaTxQ3 | kIpw2200IntaTxQ4)) {
            ipw2200_reclaim_tx(d);
        }
    }
}

void ipw_tx_poll(void* ctx) {
    auto* d = static_cast<Ipw2x00Dev*>(ctx);
    if (!d || !d->fw_running) return;
    if (d->is_2100) ipw2100_reclaim_tx(d);
    else ipw2200_reclaim_tx(d);
}

void ipw_diag(void* ctx, char* buf, size_t max_len) {
    auto* d = static_cast<Ipw2x00Dev*>(ctx);
    if (!d || !d->mmio || max_len < 32u) return;
    size_t n = 0u;
    auto app_s = [&](const char* s) {
        while (*s && n + 1u < max_len) buf[n++] = *s++;
    };
    auto app_u = [&](uint32_t v) {
        char tmp[12];
        size_t k = 0u;
        do { tmp[k++] = static_cast<char>('0' + (v % 10u)); v /= 10u; } while (v);
        while (k && n + 1u < max_len) buf[n++] = tmp[--k];
    };
    auto app_x = [&](uint32_t v, int digs) {
        static constexpr char kHex[] = "0123456789abcdef";
        for (int i = digs - 1; i >= 0 && n + 1u < max_len; --i) {
            buf[n++] = kHex[(v >> (i * 4)) & 0xFu];
        }
    };

    app_s(d->is_2100 ? "ipw2100" : "ipw2200");
    app_s(" ch="); app_u(d->cur_channel);
    app_s(" rfk="); app_u(d->rf_killed ? 1u : 0u);
    app_s(" inta="); app_x(r32(d->mmio, kIpwInta), 8);
    app_s(" rx="); app_u(d->rx_ok); app_s("/"); app_u(d->rx_drop);
    app_s(" tx="); app_u(d->tx_ok); app_s("/"); app_u(d->tx_drop);
    app_s(" cmd="); app_u(d->cmd_ok); app_s("/"); app_u(d->cmd_err);
    app_s(" irq="); app_u(d->irq_count);
    app_s(" err="); app_u(d->fw_errors);
    buf[n] = '\0';
}

void ipw_stop(void* ctx) {
    auto* d = static_cast<Ipw2x00Dev*>(ctx);
    if (!d) return;
    if (d->is_2100) ipw2100_stop_hw(d);
    else ipw2200_stop_hw(d);
}

void ipw_destroy(void* ctx) {
    if (ctx) usr::free(ctx);
}

} // namespace

// =========================================================================
// Public Entry Point
// =========================================================================
NicDev* probe_ipw2x00(abi::IoRing& ring, const abi::PciDevInfo& pinfo, const ChipInfo& chip) {
    const uintptr_t mmio = abi::pci_bar_va(pinfo, 0);
    if (!mmio) return nullptr;

    usr::init_heap(&ring);

    // Load exact Linux firmware image via shared loader
    FwImage fw{};
    if (!load_iwl_firmware(ring, chip, fw)) {
        if (fw.raw.empty() && chip.fw_prefix) {
            (void)load_fw_file(ring, chip.fw_prefix, fw.raw);
        }
    }
    if (fw.raw.empty()) {
        usr::KlogLine(ring).s(chip.name ? chip.name : "ipw2x00")
                           .s(": missing firmware '")
                           .s(chip.fw_prefix ? chip.fw_prefix : "?")
                           .s("'");
        return nullptr;
    }

    auto* d = static_cast<Ipw2x00Dev*>(usr::malloc(sizeof(Ipw2x00Dev)));
    if (!d) return nullptr;
    new (d) Ipw2x00Dev{};
    d->chip = &chip;
    d->mmio = mmio;
    d->bdf = abi::pci_encode_bdf(pinfo.bus, pinfo.slot, pinfo.func);
    d->irq = pinfo.irq;
    d->is_2100 = (chip.family == Family::kIpw2100);

    usr::pci_dma_on(ring, d->bdf);

    // Temporary NicDev collects DMA allocations until real MAC is read and wifi_create_nic succeeds
    auto* tmp_nic = static_cast<NicDev*>(usr::malloc(sizeof(NicDev)));
    if (!tmp_nic) {
        usr::free(d);
        return nullptr;
    }
    new (tmp_nic) NicDev{};

    const auto* raw_bytes = reinterpret_cast<const uint8_t*>(fw.raw.data());
    const bool ok = d->is_2100 ? ipw2100_boot(d, ring, tmp_nic, raw_bytes, fw.raw.size())
                               : ipw2200_boot(d, ring, tmp_nic, raw_bytes, fw.raw.size());
    fw.reset();

    if (!ok) {
        ipw_stop(d);
        nic_free(tmp_nic);
        usr::free(d);
        return nullptr;
    }

    wifi::WifiRadio radio{};
    radio.name = d->is_2100 ? "ipw2100" : "ipw2200";
    __builtin_memcpy(radio.mac, d->mac, 6u);
    radio.caps = wifi::kWifiCap2Ghz | (chip.has_5ghz ? wifi::kWifiCap5Ghz : 0u);
    if (chip.has_5ghz) {
        radio.freqs = kFreqsDual;
        radio.freq_count = sizeof(kFreqsDual) / sizeof(kFreqsDual[0]);
    } else {
        radio.freqs = kFreqs2Ghz;
        radio.freq_count = sizeof(kFreqs2Ghz) / sizeof(kFreqs2Ghz[0]);
    }
    radio.irq = pinfo.irq;
    radio.ctx = d;
    radio.set_freq = ipw_set_freq;
    radio.set_bssid = ipw_set_bssid;
    radio.set_filter = ipw_set_filter;
    radio.set_radio = ipw_set_radio;
    radio.tx_80211 = ipw_tx_80211;
    radio.rx_has_pending = ipw_rx_has_pending;
    radio.rx_80211 = ipw_rx_80211;
    radio.rx_repost = ipw_rx_repost;
    radio.ack_irq = ipw_ack_irq;
    radio.tx_poll = ipw_tx_poll;
    radio.diag = ipw_diag;
    radio.stop = ipw_stop;
    radio.destroy = ipw_destroy;

    NicDev* nic = wifi::wifi_create_nic(ring, radio);
    if (!nic) {
        ipw_stop(d);
        nic_free(tmp_nic);
        usr::free(d);
        return nullptr;
    }

    // Transfer DMA allocations cleanly to the final NicDev (zero leaks)
    nic->dma = tmp_nic->dma;
    tmp_nic->dma = nullptr;
    nic_free(tmp_nic);

    usr::KlogLine(ring).s(radio.name).s(": ").s(chip.name ? chip.name : "Intel PRO/Wireless")
                       .s(" mac=").x(d->mac[0], 2).s(":").x(d->mac[1], 2).s(":").x(d->mac[2], 2)
                       .s(":").x(d->mac[3], 2).s(":").x(d->mac[4], 2).s(":").x(d->mac[5], 2)
                       .s(" 5g=").u(chip.has_5ghz ? 1u : 0u)
                       .s(" rfk=").u(d->rf_killed ? 1u : 0u)
                       .s(" fw=0x").x(d->is_2100 ? static_cast<uint32_t>(d->ipw2100_fw_ver) : d->ipw2200_fw_ver, 8)
                       .s(" irq=").u(pinfo.irq);
    return nic;
}

} // namespace net::iwl
