# ACPI

`acpi-srv` owns the ACPI tables and the namespace. Drivers and tools reach them through files below
`/acpi`, so there is one AML interpreter and one owner of the event hardware.

| Directory | Contents |
|---|---|
| `acpi/core` | AML interpreter (`aml.*`), devices and resource templates (`device.*`), FADT, embedded controller (`ec.*`), events (`events.*`). Free of system calls: hardware is reached through `acpi::Machine`, so it also runs on the host. |
| `acpi/acpi-srv` | The service: table loading, hardware access (`hardware.*`), the files |
| `acpi/client` | `acpi::Client` for drivers and tools: run methods, find devices |
| `acpi/drivers/*` | Drivers of ACPI devices |

## Start

1. The HAL passes the address of the RSDP in `BootInfo::acpi_rsdp`. `/dev/acpi` shows it as `rsdp=`.
2. init starts `devmgr` and `acpi-srv` on machines with ACPI and waits until `/acpi` answers. `usb-srv` comes after
   that, because start methods may switch devices off: a MacBook Air turns five UHCI controllers off in `\_SB._INI`.
3. `acpi-srv` loads the DSDT and all SSDTs, runs `_INI`, `_REG` and `_PIC` (I/O APIC mode), takes the
   hardware over from the firmware and claims the SCI.
4. It writes `acpi` to `/dev/drivers`. devmgr then reads `/acpi/devices` and starts the drivers of
   `kAcpiTable` (`srv/devmgr/main.cc`), which match a `_HID` or `_CID`. An entry without an id is started on
   every machine with ACPI.

The boot option `acpi=tables` leaves out the steps 3 and 4. The tables and `/acpi/eval` work then, which helps to find a
method that does harm.

The PCI scan of devmgr happens when `/dev/drivers` is first read, as before.

## Files

| File | Contents |
|---|---|
| `/acpi/devices` | One line per present device: path, `hid=`, `cid=`, `uid=`, `adr=`, `sta=` |
| `/acpi/namespace` | Every object with its type |
| `/acpi/tables/` | The raw tables |
| `/acpi/event` | Reads wait for the next `path value` of a `Notify`, or `button/power 0x80` |
| `/acpi/eval` | Superuser only: runs a method or reads an object |

`include/abi/acpi.h` describes the encoding of requests and values, `acpi/client/value.h` writes and reads it.

```sh
acpi                                   # the devices
acpi resources '\_SB.PCI0'             # decoded _CRS
acpi eval '\_SB.PCI0._STA'
acpi eval '\_SB.PCI0.ABCD' 3 text @00ff   # integer, string and buffer arguments
acpi event
```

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
- The kernel still looks up `_S5` and `_PRT` on its own when it boots, before any service runs.
- Of the platform communication channels (PCCT), types 0 to 2 are supported, for `_CPC` only. AML cannot access them.
- Speed control of the CPUs: see [power-management.md](power-management.md) for what `_CPC` and `_PSS` support.
- `_PTS` is not called before power-off. There are no drivers for batteries, AC adapters and thermal zones yet.

## Tests

- The interpreter matches ACPICA's `acpiexec` on 22 test methods. All device objects of the 62 DSDTs in QEMU's
  test data (9183 objects) evaluate without an error.
- `scripts/test-acpi.cc` (part of `scripts/test.sh`, needs `iasl`): methods, resources, and the embedded controller
  and events against a modelled controller.
- QEMU: an extra SSDT (`-acpitable file=`) with `_PDC` and `_CST`, the power button (`system_powerdown`), and PCI
  hotplug on the `pc` machine, which arrives as `\_SB.PCI0.SE0 0x1` in `/acpi/event`.
- Not tested on real machines yet.
