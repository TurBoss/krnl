// Tables of test-acpi.cc
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
DefinitionBlock ("", "DSDT", 2, "KRNL", "ECTEST", 1)
{
  Name (LOG, 0)
  Scope (\_GPE) {
    Method (_L03) { LOG = LOG * 16 + 3 }
    Method (_E05) { LOG = LOG * 16 + 5 }
    Method (_L08) { LOG = LOG * 16 + 8 }
  }
  Device (\_SB.BED0) { Name (_HID, "KRNL0003") Name (_PRW, Package () { 8, 4 }) }
  Device (\_SB.EC0) {
    Name (_HID, EisaId ("PNP0C09"))
    Name (_GPE, 0x17)
    OperationRegion (ERAM, EmbeddedControl, 0, 0xFF)
    Field (ERAM, ByteAcc, Lock, Preserve) { Offset (0x10), BSTA, 8, TMP0, 16, , 3, BIT3, 1 }
    Method (_Q05) { LOG = LOG * 16 + 0xE Notify (EC0, TMP0) }
    Method (_Q1A) { LOG = LOG * 16 + 0xA BIT3 = 1 }
    Method (RD) { Return (TMP0) }
  }
  Device (\_SB.DEV0) {
    Name (_HID, "KRNL0001")
    Name (_CID, Package () { EisaId ("PNP0C02"), "KRNL0002" })
    Name (_CRS, ResourceTemplate () {
      IRQ (Level, ActiveLow, Shared) {5}
      IO (Decode16, 0x300, 0x300, 1, 8)
      Memory32Fixed (ReadWrite, 0xFED00000, 0x400)
      Register (FFixedHW, 1, 2, 0x20, 3)
    })
    Method (FIB, 1, Serialized) {
      If (Arg0 < 2) { Return (Arg0) }
      Return (FIB (Arg0 - 1) + FIB (Arg0 - 2))
    }
    Method (SWAP, 2) {
      Local0 = Package (2) { }
      Local0 [0] = Arg1
      Local0 [1] = Arg0
      Return (DerefOf (Local0 [0]))
    }
    Method (SPIN) { While (1) { } Return (0) }
  }
}
