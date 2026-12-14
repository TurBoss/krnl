// IEEE 1394 FireWire, IEEE 1212 Config ROM, and SBP-2 protocol ABI definitions
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace abi {

// PCI Class / Subclass / Prog-IF for IEEE 1394 OHCI 1.1 Host Controllers
constexpr uint8_t kPciSubFirewire     = 0x00u; // Serial Bus (0x0C), Subclass 0x00 = FireWire (IEEE 1394)
constexpr uint8_t kPciProgIfFwOhci    = 0x10u; // OpenHCI (OHCI 1.0/1.1)

// IEEE 1394 Asynchronous Transaction Codes (tcode, 4 bits)
constexpr uint8_t kFwTcodeWriteQuadletReq = 0x0u;
constexpr uint8_t kFwTcodeWriteBlockReq   = 0x1u;
constexpr uint8_t kFwTcodeWriteResp       = 0x2u;
constexpr uint8_t kFwTcodeReadQuadletReq  = 0x4u;
constexpr uint8_t kFwTcodeReadBlockReq    = 0x5u;
constexpr uint8_t kFwTcodeReadQuadletResp = 0x6u;
constexpr uint8_t kFwTcodeReadBlockResp   = 0x7u;
constexpr uint8_t kFwTcodeCycleStart      = 0x8u;
constexpr uint8_t kFwTcodeLockReq         = 0x9u;
constexpr uint8_t kFwTcodeIsoData         = 0xAu;
constexpr uint8_t kFwTcodeLockResp        = 0xBu;
constexpr uint8_t kFwTcodePhyPacket       = 0xEu;

// IEEE 1394 Lock Extended Transaction Codes (ext_tcode, 16 bits)
constexpr uint16_t kFwExtTcodeMaskSwap    = 0x0001u;
constexpr uint16_t kFwExtTcodeCompareSwap = 0x0002u;
constexpr uint16_t kFwExtTcodeFetchAdd    = 0x0003u;
constexpr uint16_t kFwExtTcodeLittleAdd   = 0x0004u;
constexpr uint16_t kFwExtTcodeBoundedAdd  = 0x0005u;
constexpr uint16_t kFwExtTcodeWrapAdd     = 0x0006u;

// IEEE 1394 Response Codes (rcode, 4 bits)
constexpr uint8_t kFwRcodeComplete        = 0x0u;
constexpr uint8_t kFwRcodeConflictError   = 0x4u;
constexpr uint8_t kFwRcodeDataError       = 0x5u;
constexpr uint8_t kFwRcodeTypeError       = 0x6u;
constexpr uint8_t kFwRcodeAddressError    = 0x7u;

// IEEE 1394 Acknowledge Codes & OHCI Event Codes (5 bits)
constexpr uint8_t kFwAckComplete          = 0x01u;
constexpr uint8_t kFwAckPending           = 0x02u;
constexpr uint8_t kFwAckBusyX             = 0x04u;
constexpr uint8_t kFwAckBusyA             = 0x05u;
constexpr uint8_t kFwAckBusyB             = 0x06u;
constexpr uint8_t kFwAckTardy             = 0x0Bu;
constexpr uint8_t kFwAckDataError         = 0x0Du;
constexpr uint8_t kFwAckTypeError         = 0x0Eu;
// OHCI-specific synthetic event codes (bits 4:0 of xferStatus)
constexpr uint8_t kFwEvtNoStatus          = 0x00u;
constexpr uint8_t kFwEvtLongPacket        = 0x02u;
constexpr uint8_t kFwEvtMissingAck        = 0x03u;
constexpr uint8_t kFwEvtUnderrun          = 0x04u;
constexpr uint8_t kFwEvtOverrun           = 0x05u;
constexpr uint8_t kFwEvtDescRead          = 0x06u;
constexpr uint8_t kFwEvtDataRead          = 0x07u;
constexpr uint8_t kFwEvtDataWrite         = 0x08u;
constexpr uint8_t kFwEvtBusReset          = 0x09u;
constexpr uint8_t kFwEvtTimeout           = 0x0Au;
constexpr uint8_t kFwEvtTcodeErr          = 0x0Bu;
constexpr uint8_t kFwEvtUnknown           = 0x0Eu;
constexpr uint8_t kFwEvtFlushed           = 0x0Fu;
constexpr uint8_t kFwEvtAckComplete       = 0x11u;
constexpr uint8_t kFwEvtAckPending        = 0x12u;
constexpr uint8_t kFwEvtAckBusyX          = 0x14u;
constexpr uint8_t kFwEvtAckBusyA          = 0x15u;
constexpr uint8_t kFwEvtAckBusyB          = 0x16u;
constexpr uint8_t kFwEvtAckTardy          = 0x1Bu;
constexpr uint8_t kFwEvtAckDataError      = 0x1Du;
constexpr uint8_t kFwEvtAckTypeError      = 0x1Eu;

// IEEE 1394 PHY / Wire Speeds
constexpr uint8_t kFwSpeedS100            = 0u; // 100 Mbps
constexpr uint8_t kFwSpeedS200            = 1u; // 200 Mbps
constexpr uint8_t kFwSpeedS400            = 2u; // 400 Mbps
constexpr uint8_t kFwSpeedS800            = 3u; // 800 Mbps (1394b)

// IEEE 1394 Node & Bus IDs
constexpr uint16_t kFwLocalBusId          = 0x3FFu;
constexpr uint8_t  kFwBroadcastPhyId      = 0x3Fu;
constexpr uint16_t kFwBroadcastNodeId     = 0xFFFFu;
constexpr uint8_t  kFwMaxNodes            = 63u; // 0..62 (63 is broadcast)

// IEEE 1212 / 1394 Core CSR Register Addresses (48-bit address space)
constexpr uint64_t kFwCsrBase             = 0xFFFFF0000000ULL;
constexpr uint64_t kFwCsrStateClear       = 0xFFFFF0000000ULL;
constexpr uint64_t kFwCsrStateSet         = 0xFFFFF0000004ULL;
constexpr uint64_t kFwCsrNodeIds          = 0xFFFFF0000008ULL;
constexpr uint64_t kFwCsrResetStart       = 0xFFFFF000000CULL;
constexpr uint64_t kFwCsrSplitTimeoutHi   = 0xFFFFF0000018ULL;
constexpr uint64_t kFwCsrSplitTimeoutLo   = 0xFFFFF000001CULL;
constexpr uint64_t kFwCsrCycleTime        = 0xFFFFF0000200ULL;
constexpr uint64_t kFwCsrBusTime          = 0xFFFFF0000204ULL;
constexpr uint64_t kFwCsrBusyTimeout      = 0xFFFFF0000210ULL;
constexpr uint64_t kFwCsrBusManagerId     = 0xFFFFF000021CULL;
constexpr uint64_t kFwCsrBandwidthAvail   = 0xFFFFF0000220ULL;
constexpr uint64_t kFwCsrChannelsAvailHi  = 0xFFFFF0000224ULL;
constexpr uint64_t kFwCsrChannelsAvailLo  = 0xFFFFF0000228ULL;
constexpr uint64_t kFwCsrConfigRom        = 0xFFFFF0000400ULL;
constexpr uint64_t kFwCsrConfigRomEnd     = 0xFFFFF0000800ULL;

// IEEE 1394 Bus Info Block Magic ("1394" in ASCII, big-endian)
constexpr uint32_t kFwBusInfoMagic        = 0x31333934u;

// IEEE 1212 Configuration ROM Entry Key Types (bits 31:30 of directory entry)
constexpr uint8_t kFwRomTypeImmediate     = 0x0u; // 24-bit immediate value
constexpr uint8_t kFwRomTypeCsrOffset     = 0x1u; // CSR offset = CSR_BASE + 4 * value
constexpr uint8_t kFwRomTypeLeaf          = 0x2u; // Relative quadlet offset to leaf
constexpr uint8_t kFwRomTypeDirectory     = 0x3u; // Relative quadlet offset to subdirectory

// IEEE 1212 Configuration ROM Full Keys (type[7:6] | key_id[5:0])
constexpr uint8_t kFwRomKeyTextDesc       = 0x81u; // Leaf: textual descriptor
constexpr uint8_t kFwRomKeyVendorId       = 0x03u; // Immediate: 24-bit OUI
constexpr uint8_t kFwRomKeyHwVersion      = 0x04u; // Immediate: hardware version
constexpr uint8_t kFwRomKeyNodeCaps       = 0x0Cu; // Immediate: node capabilities
constexpr uint8_t kFwRomKeySpecifierId    = 0x12u; // Immediate: unit specifier ID
constexpr uint8_t kFwRomKeyVersion        = 0x13u; // Immediate: unit software version
constexpr uint8_t kFwRomKeyLun            = 0x14u; // Immediate: SBP-2 Logical Unit Number
constexpr uint8_t kFwRomKeyModelId        = 0x17u; // Immediate: 24-bit model ID
constexpr uint8_t kFwRomKeyFirmwareRev    = 0x3Cu; // Immediate: SBP-2 firmware revision
constexpr uint8_t kFwRomKeyUnitChars      = 0x3Au; // Immediate: SBP-2 unit characteristics
constexpr uint8_t kFwRomKeyCommandSetSpec = 0x38u; // Immediate: SBP-2 command set spec ID
constexpr uint8_t kFwRomKeyCommandSet     = 0x39u; // Immediate: SBP-2 command set
constexpr uint8_t kFwRomKeyReconnectTo    = 0x3Du; // Immediate: SBP-2 reconnect timeout
constexpr uint8_t kFwRomKeyMgmtAgent      = 0x54u; // CSR Offset: SBP-2 Management Agent
constexpr uint8_t kFwRomKeyUnitDir        = 0xD1u; // Directory: Unit Directory
constexpr uint8_t kFwRomKeyLunDir         = 0xD4u; // Directory: Logical Unit Directory

// SBP-2 (ANSI NCITS 325-1998) Constants
constexpr uint32_t kSbp2SpecifierId       = 0x00609Eu; // 1394 Trade Association OUI
constexpr uint32_t kSbp2Version           = 0x010483u; // SBP-2 revision 1.0
constexpr uint32_t kSbp2CmdSetScsi2       = 0x0104D8u; // SCSI Primary/Block/MMC Command Set

// SBP-2 Management ORB Functions (4 bits)
constexpr uint8_t kSbp2FuncLogin          = 0x0u;
constexpr uint8_t kSbp2FuncQueryLogins    = 0x1u;
constexpr uint8_t kSbp2FuncReconnect      = 0x3u;
constexpr uint8_t kSbp2FuncSetPassword    = 0x4u;
constexpr uint8_t kSbp2FuncLogout         = 0x7u;
constexpr uint8_t kSbp2FuncAbortTask      = 0xBu;
constexpr uint8_t kSbp2FuncAbortTaskSet   = 0xCu;
constexpr uint8_t kSbp2FuncLogicalUnitRst = 0xEu;
constexpr uint8_t kSbp2FuncTargetReset    = 0xFu;

// SBP-2 Fetch Agent CSR Register Offsets (relative to command_block_agent)
constexpr uint64_t kSbp2RegAgentState     = 0x00ULL;
constexpr uint64_t kSbp2RegAgentReset     = 0x04ULL;
constexpr uint64_t kSbp2RegOrbPointer     = 0x08ULL; // 8 bytes
constexpr uint64_t kSbp2RegDoorbell       = 0x10ULL;
constexpr uint64_t kSbp2RegUnsolStatusEn  = 0x14ULL;

// SBP-2 Status Block Response Codes (resp, 2 bits)
constexpr uint8_t kSbp2RespRequestComplete   = 0x0u;
constexpr uint8_t kSbp2RespTransportFailure  = 0x1u;
constexpr uint8_t kSbp2RespIllegalRequest    = 0x2u;
constexpr uint8_t kSbp2RespVendorDependent   = 0x3u;

// SBP-2 Status Block sbp_status Codes (8 bits)
constexpr uint8_t kSbp2StatusOk              = 0x00u;
constexpr uint8_t kSbp2StatusReqTypeUnsupp   = 0x01u;
constexpr uint8_t kSbp2StatusSpeedUnsupp     = 0x02u;
constexpr uint8_t kSbp2StatusPageSizeUnsupp  = 0x03u;
constexpr uint8_t kSbp2StatusAccessDenied    = 0x04u;
constexpr uint8_t kSbp2StatusLunNotSupp      = 0x05u;
constexpr uint8_t kSbp2StatusMaxPayloadSmall = 0x06u;
constexpr uint8_t kSbp2StatusResUnavailable  = 0x08u;
constexpr uint8_t kSbp2StatusFuncRejected    = 0x09u;
constexpr uint8_t kSbp2StatusLoginIdInvalid  = 0x0Au;
constexpr uint8_t kSbp2StatusDummyOrbComp    = 0x0Bu;
constexpr uint8_t kSbp2StatusRequestAborted  = 0x0Cu;
constexpr uint8_t kSbp2StatusUnspecifiedErr  = 0xFFu;

// SBP-2 Null ORB Pointer (bit 63 = 1)
constexpr uint64_t kSbp2NullOrbPtr           = 0x8000000000000000ULL;

// Helper to pack 16-bit FireWire node ID + 48-bit offset into 64-bit SBP-2 address
constexpr uint64_t fw_make_addr(uint16_t node_id, uint64_t offset48) {
    return (static_cast<uint64_t>(node_id) << 48) | (offset48 & 0x0000FFFFFFFFFFFFULL);
}

} // namespace abi
