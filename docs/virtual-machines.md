# Virtual machines on PCs

A PC with an Intel processor can run another operating system beside Phorepoc. The design, the interface and the monitor program are the ones of the arm64 kernel (adaptation-arm64, `docs/virtual-machines.md`); this document names what is different here. Linux for x86-64 runs on a Core m3-7Y30 notebook: several machines at once, more than one processor each, disks, network, console.

## What the processor must have

VT-x with extended page tables, the unrestricted guest and the preemption timer: Intel processors since 2010. The firmware must not have locked VT-x away. `phevmm --caps` says what is missing. AMD processors are not supported yet; the parts that do not depend on VT-x (`vapic.h`, `x64insn.h`, `x64cpuid.h`) are in headers of their own for a second back end, `phehv_svm.pdd`.

## Where things are

| Where | What | Code |
|---|---|---|
| Kernel image | nothing resident; the kernel exports its functions by ordinal so that drivers can be files | `os/kernel/x64/ekern_additions.txt`, `recipes/driver.sh` |
| Driver, architecture | VMXON on every processor while a machine exists, VMCS, entry and exit, EPT, local APICs and IOAPIC, CPUID, model-specific registers | `os/drivers/hv/` -> `phehv_vmx.pdd` |
| Driver, neutral | handles, guest memory, processor threads, the capability check | kernel-lp64 `os/drivers/hv/` -> `phehv.ldd` |
| User | the monitor `phevmm`: loads the kernel, writes the ACPI tables, virtio devices, serial port, clock | core `os/src/phevmm` |

## What a guest finds

- **Start:** a Linux kernel (bzImage, 64-bit boot protocol) with an initial RAM disk. There is no firmware for PCs yet, so installers and ready disk images do not start by themselves.
- **Interrupts:** local APICs as xAPIC or x2APIC with the TSC deadline timer, one IOAPIC with 24 pins. No 8259, no 8254, no HPET.
- **Devices:** described by ACPI tables of a hardware-reduced machine: virtio over MMIO for disks, network, console, screen and input, and one 16550 serial port.
- **Processor:** the features of the host without VT-x, XSAVE, AVX and the performance counters.

A guest's processor runs as an ordinary thread. A physical interrupt always ends the run, and the preemption timer ends it when the guest's own timer is due. HLT blocks the thread.

## Security

Opening the device needs the capability WriteDeviceData, as on arm64. A guest reaches its own memory and nothing else; each machine has its own EPT and its own VPIDs. Known gaps: the first-level data cache is not flushed before a guest is entered (L1 Terminal Fault, processors before 2019), and the branch predictors are not flushed between a guest and the system. Until both are done a guest has to be trusted.

## Tests

- `tests/hv/run.sh`: the APIC model, the decoder, CPUID and the page tables, on any computer.
- `HV_TEST=1` with `recipes/hv.sh` adds `phehvtest.ldd`, and `phevmm --selftest` runs a small guest of its own: device access, ports, CPUID, faults, timer, a second processor, x2APIC, moves between processors, FP registers, a guest that never exits.

An image recipe calls `recipes/hv.sh` for the drivers and programs.
