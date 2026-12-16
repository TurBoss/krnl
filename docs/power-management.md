# Idle CPUs and CPU speed

## No tick on idle CPUs

A CPU that runs a task gets a timer interrupt every 10 ms. An idle one stops it and sets its timer for the
next deadline of a waiting task (`arm_idle_timer()` in `kern/main.cc`). If another sleeping CPU already
wakes for that deadline, it sleeps on, 20 s at most. `g_timer_ticks` follows the clock and no longer counts
interrupts, so any CPU that wakes catches up the ticks that have passed.

Anything that has to happen at a later time needs a deadline the idle timer knows: `note_task_deadline()`
for a task, `note_timer_deadline()` for the kernel itself. A value that only the tick handler compares is
noticed late on an idle machine.

`BootInfo::idle_ticks` keeps the tick of the boot CPU on boards that sample their serial port from it.

## Idle states

| | Entered with | States come from |
|---|---|---|
| Intel | `MWAIT` | CPUID leaf 5 and a table per model (`hal/common/x86_idle.h`), otherwise `_CST` or `_LPI` |
| AMD and others | `MWAIT`, I/O port read | `_CST` or `_LPI`, through `cpu-power-drv` |
| Without `MONITOR` | `HLT` | |
| aarch64 | PSCI `CPU_SUSPEND` | `idle-states` in the device tree (`hal/common/psci.h`) |
| riscv64, ppc, ppc64, mips64 | `wfi`, or the power bit of the MSR on PowerPC, or `WAIT` | one state |
| sparc64 | Polls for the timer: UltraSPARC II has no instruction to wait | |

- **Choice:** the deepest state that pays off before the next timer, unless more than half of the recent sleeps
  on this CPU were shorter. A sleep in a shallower state than the timer allows is limited, and the CPU
  chooses again.
- **Waking without an interrupt:** `MWAIT` watches `PerCpu::need_resched`, so a CPU in such a state is woken
  by a write instead of an IPI.
- **Deep states on x86** need a local APIC timer that keeps running (ARAT) and an invariant cycle counter.
  Without them only `C1` or `HLT` is used.
- **aarch64:** states that every CPU lists. Those with `local-timer-stop` need an `always-on` timer. The HAL
  saves and restores the registers of a CPU that is powered down. A state the firmware refuses becomes `WFI`.

`/proc/cpuidle` lists the states and how often and how long each CPU used them:

```
state0 C1 latency_us=2 residency_us=2
state1 C2 latency_us=100 residency_us=300
cpu0 wake=324 C1=51/90ms C2=273/18116ms
```

A driver adds a state by writing an `abi::IdleStateSpec` there (superuser).

Boot options on x86: `nomwait` uses `HLT` only, `mwait` uses `MWAIT` although CPUID does not list its states
(QEMU).

## CPU speed

With Intel HWP and AMD CPPC the CPU chooses its own speed within limits and with a preference.
`cpu-power-drv` turns this on at boot with the full range and the balanced preference.

```sh
cpupower                 # range, preference and actual speed of each CPU
cpupower performance     # or balanced, powersave, 0..255
```

The registers are written through `kDevMapCpuRegWrite` (superuser), which accepts only the few registers of
this interface (`msr_writable()` in `hal/common/x86_cpu.h`).

Older CPUs stay at the speed the firmware chose: P-states through `_PSS` are not implemented, nor is
CPPC through `_CPC` on CPUs without the registers.

## Tests

- `tasktest` in the boot test: the quietest CPU may wake up 50 times a second at most. A tick would wake it 100 times.
- `scripts/test-acpi.cc`: which idle states are taken on different CPUs.
- aarch64 in QEMU with `idle-states` added to its device tree (`-dtb`). QEMU does not power CPUs down, so the resume
  path was tested by turning CPUs off and on again at its entry.
- MWAIT states beyond `C1`, HWP and CPPC have not run on real hardware yet.

## Measurements

x86_64 in QEMU, 4 CPUs, graphical terminal, USB keyboard and USB network adapter, idle: about 20 wakeups per
second in total. There were 1870 while services and programs looked for input at fixed intervals.

What still wakes an idle machine:

| Source | Interval |
|--------|----------|
| `net-srv`: link state and timers (`net/net-srv/iface.cc`) | 500 ms |
| `usb-srv`: root ports of UHCI, OHCI and EHCI controllers; xHCI reports changes itself | 250 ms |
| `cons-srv`: UART, until its first interrupts have arrived | 1 s |

`/proc/cpuidle` counts the wakeups of each CPU (`wake=`), `/proc/perf` the switches to each task. A remote shell that
reads them adds wakeups of its own.
