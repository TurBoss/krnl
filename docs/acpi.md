# ACPI

`acpi-srv` owns the ACPI tables and the namespace. Drivers and tools reach them through files below
`/acpi`, so there is one AML interpreter and one owner of the event hardware.

| Directory | Contents |
|---|---|
| `acpi/core` | AML interpreter (`aml.*`), devices and resource templates (`device.*`), FADT, embedded controller (`ec.*`), events (`events.*`), interrupt routes of the PCI buses (`pci_routes.*`). Free of system calls: hardware is reached through `acpi::Machine`, so it also runs on the host. |
| `acpi/acpi-srv` | The service: table loading, hardware access (`hardware.*`), the files |
| `acpi/client` | `acpi::Client` for drivers and tools: run methods, find devices |
| `acpi/drivers/*` | Drivers of ACPI devices |

## Start

1. The HAL passes the address of the RSDP in `BootInfo::acpi_rsdp`. `/dev/acpi` shows it as `rsdp=`.
2. init starts `devmgr` and `acpi-srv` on machines with ACPI and waits until `/acpi` answers. `usb-srv` comes after
   that, because start methods may switch devices off: a MacBook Air turns five UHCI controllers off in `\_SB._INI`.
3. `acpi-srv` loads the DSDT and all SSDTs, runs `_INI`, `_REG` and `_PIC` (I/O APIC mode), takes the
   hardware over from the firmware and claims the SCI. Then it hands the interrupt routes of the PCI buses to the kernel.
4. It writes `acpi` to `/dev/drivers`. devmgr then reads `/acpi/devices` and starts the drivers of
   `kAcpiTable` (`srv/devmgr/main.cc`), which match a `_HID` or `_CID`. An entry without an id is started on
   every machine with ACPI.

The boot option `acpi=tables` leaves out the steps 3 and 4. The tables and `/acpi/eval` work then, which helps to find a
method that does harm.

The PCI scan of devmgr happens when `/dev/drivers` is first read. Interactive and GUI images do that at the end of init's
start, so SMBus, CPU temperature and power counters have their drivers without a program that asks.

## Interrupt routes

`pci_routes()` reads `_PRT` of every host bridge in segment 0 and of the bridges below it. This has to wait for `_PIC`,
since `_PRT` is usually a method that returns other lines for the I/O APIC. An entry gives a line, or names an interrupt
link (`PNP0C0F`). A link keeps the line of its `_CRS` when `_PRS` offers it; otherwise it gets the least used one
through `_SRS`.

The kernel takes the list with `kDevMapPciRoutes`. It knows no ACPI: an entry is bus, device, pin, line, trigger and
polarity. Functions behind a bridge without entries use those of the bridge, with the pin rotated by the slot. Drivers
that started earlier keep their interrupt, so their function only gets the new line for `kDevMapPciIntx`. A line stays
masked until a driver claims it, and the MADT has priority for the lines it describes.

When an interrupt comes back all the time, the kernel reads the interrupt status of the functions on the line (PCI 2.3):
- A function that has no driver for its interrupt is switched off: `[kern] irq 16: switched off in 00:19.0, which has no driver for it`.
- If no function wants one, the route or the polarity is wrong. The same goes for a function whose driver has kept
  another line. The line is then opened only every 20 ms, which is enough for the devices on it:
  `[kern] irq 19: never ends, now opened every 20 ms only`.

## Files

| File | Contents |
|---|---|
| `/acpi/devices` | One line per present device: path, `hid=`, `cid=`, `uid=`, `adr=`, `sta=` |
| `/acpi/namespace` | Every object with its type |
| `/acpi/tables/` | The raw tables |
| `/acpi/event` | Reads wait for the next `path value` of a `Notify`, or `button/power 0x80` |
| `/acpi/eval` | Superuser only: runs a method or reads an object |
| `/acpi/ec` | Superuser only: registers of the embedded controller at their offset. A write holds pairs of register and value, which no other access interrupts. Absent without a controller |

`include/abi/acpi.h` describes the encoding of requests and values, `acpi/client/value.h` writes and reads it.

```sh
acpi                                   # the devices
acpi resources '\_SB.PCI0'             # decoded _CRS
acpi eval '\_SB.PCI0._STA'
acpi eval '\_SB.PCI0.ABCD' 3 text @00ff   # integer, string and buffer arguments
acpi event
```

## Batteries and AC adapters

`acpi-battery-drv` (`acpi/drivers/battery`) serves `/dev/battery`, one line for each adapter and battery:

```
ac0 online=1 path=\_SB.PCI0.AC0
battery0 state=discharging percent=75 minutes=100 rate=1500mA remain=4100mAh full=5468mAh design=5547mAh volt=7900mV ..
battery1 state=absent path=\_SB.PCI0.BAT1
```

`state` is `charging`, `discharging`, `full`, `idle`, `absent` or `unknown` (it did not answer). Values that the battery
does not know are left out. Rates and capacities are in mA and mAh or in mW and mWh, as the battery counts them;
`minutes` is the time until it is empty or full. A read that finds values older than a second asks the hardware, so
there is no polling, and changes of the adapter, removed and nearly empty batteries are logged when the firmware
announces them.

- AC adapters (`ACPI0003`): `_PSR`.
- Control method batteries (`PNP0C0A`): `_STA`, `_BIX` or the older `_BIF`, `_BST`.
- Smart Batteries (`ACPI0002`): registers of the battery at SMBus address 0x0B, through `/dev/i2c/<n>`. With a manager
  (0x0A), it tells which of up to four batteries are present and selects one.

The SMBus of a Smart Battery is a set of registers in the embedded controller (`ACPI0001`, `ACPI0005`). `i2c-srv`
drives it as the bus `acpi-ec` (`i2c/busses/ec_smbus.cc`) through `/acpi/ec`. It does not look for sensors there, and only
the superuser with force may write to the charger, manager or battery (0x09 to 0x0B). Firmware that uses the same
SMBus from its methods is not locked out: both sides wait until no transfer runs, but a method could start one
before the result of the other is read.

A MacBook Air of 2011 has both kinds, and hides the control method battery from Darwin. Its methods report ten times the mAh as mWh.

## Writing a driver

```cpp
acpi::Client acpi(ring);
acpi.each("PNP0C0C", [&](const char* path) {
    uint64_t state;
    if (acpi.eval_int(path, "_STA", &state)) { /* .. */ }
    if (acpi.eval(path, "_CRS") == 0) { /* acpi::each_resource() over the buffer in acpi.reply() */ }
});
```

Add the driver to `kAcpiTable` in devmgr and to `ACPI_DRVS` in the `Makefile`.

## What the interpreter covers

- The operators of ACPI 6. `LoadTable` returns 0, because every SSDT is loaded at the start, and one method
  runs at a time, so mutexes and events never wait.
- Regions in memory, I/O ports, PCI configuration space and the embedded controller. Others (SMBus, GPIO,
  IPMI, CMOS, PCC) fail with an error in the method that uses them.
- `_OSI` answers yes for the Windows versions that firmware checks. On a Mac (table vendor `APPLE`) it answers
  yes for `Darwin` only: for any other system the firmware turns Thunderbolt off, with every device behind it.
- A method that loops forever ends with an error after a fixed number of steps.
- Memory that the kernel manages cannot be mapped (`kDevMapPhys`), whatever a table says.

Events:
- `_Lxx` and `_Exx` methods, `_Qxx` queries of the embedded controller, the fixed power and sleep button.
- Events that only wake the machine from sleep stay off.
- The embedded controller is found through the ECDT or `PNP0C09`.

## Limits

- x86 and x86_64 only. ACPI on ARM needs a HAL that starts from UEFI.
- The kernel still looks up `_S5` on its own when it boots, and a `_PRT` that is a package, for the drivers that start
  before `acpi-srv`.
- PCI segments other than 0 are not supported.
- Of the platform communication channels (PCCT), types 0 to 2 are supported, for `_CPC` only. AML cannot access them.
- Speed control of the CPUs: see [power-management.md](power-management.md) for what `_CPC` and `_PSS` support.
- `_PTS` is not called before power-off. There is no driver for thermal zones yet.
- The battery driver sets no trip point (`_BTP`) and does not turn the machine off when a battery is nearly empty.

## Tests

- The interpreter matches ACPICA's `acpiexec` on 22 test methods. All device objects of the 62 DSDTs in QEMU's
  test data (9183 objects) evaluate without an error.
- `scripts/test-acpi.cc` (part of `scripts/test.sh`, needs `iasl`): methods, resources, and the embedded controller
  and events against a modelled controller.
- The interrupt routes of 48 x86 DSDTs in QEMU's test data and of a MacBook Air (Sandy Bridge)
  evaluate without an error. On q35, EHCI and UHCI work on lines 16 to 19. A PCI serial card without a driver and one
  that the chipset sends to a wrong line tested the two cases of endless interrupts.
- QEMU: an extra SSDT (`-acpitable file=`) with `_PDC` and `_CST`, the power button (`system_powerdown`), and PCI
  hotplug on the `pc` machine, which arrives as `\_SB.PCI0.SE0 0x1` in `/acpi/event`.
- `scripts/test-battery.cc`: the battery values of a Surface Pro 3 and a MacBook Air, and SMBus transfers through a modelled
  embedded controller. In QEMU, an extra SSDT with a battery and an adapter tested the driver and its events.
- A Surface Pro 3 (Haswell) and a MacBook Air (Sandy Bridge) run the service, their battery and adapter methods return
  sensible values. On the MacBook Air, the battery driver reads the adapter and the Smart Battery through `acpi-ec`.
  Open there: unplugging, discharging and sleep. The Surface Pro 3 has not run the battery driver yet.
