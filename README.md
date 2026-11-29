# adaptation-x64

The x86-64 (amd64) LP64 kernel of Phorepoc: 64-bit pointers on the same EKA2 kernel, boards and ROM recipe as the
32-bit x86 (x32) image. It replaces adaptation-x32's kernel as that repository is retired; the x86 board and port
sources it needs are kept here as copies, so this repository builds without it.

## Layout

- `os/kernel/x64/` -- what only the 64-bit kernel has: the bootstrap `xboot.cpp` (4-level page tables, the LP64
  memory-model layout, the hand-off to the shared ROM builder), the memory-model geometry `mm/` (`mmboot.h`,
  `mmtypes.h`, `xmmu.h`), the link script `ekern.lds`, and `xk_lp64.cpp` (the hooks kernel-lp64 calls: the exit
  dump, the built-in devices).
- `os/kernel/eka/` -- whole-file overlays of `kernel/eka` files on top of kernel-lp64's, for the x86 parts of the
  kernel: the exec tables as 64-bit words (`include/kernel/execs.h`), the exception record (`x86boot.h`,
  `kernel/x86/ckernel.cpp`), the long-mode MMU (`memmodel/epoc/flexible/mmu/x86/xmmu.cpp`), the code-segment and
  stack placement (`pcodeseg.cpp`, `mkernel.cpp`) and the IPC argument handling (`kernel/sipc.cpp`).
- `os/kernel/x86/` -- the x86 kernel sources shared with the 32-bit image: `boot.S` and `grub.cfg` (Multiboot 2),
  `board/` (interrupts, SMP, the PC drivers: ATA/AHCI disk, VMware SVGA display, PS/2 and VMMDev input, ACPI power,
  AC'97 / HD Audio, serial, I2C touch) and `port/` (the amd64 nanokernel and EKA2 back end).
- `recipes/kernel.sh` -- the build: the kernel view (Symbian source, core's LP64 type model, kernel-lp64, this
  repository's overlays), the exec tables, ekern + the flexible memory model + nkernSMP, the board, the link, the
  GRUB ISO. Input: the ROM file list `romfiles64.bin` from the pdk's `tools/p64rom.py`, made from the same ROM
  recipe as the 32-bit image.

## Differences from the 32-bit x86 kernel (CPU-forced)

- 64-bit long mode with 4-level paging; the user and kernel maps sit in two 4 GiB windows above the low 4 GiB.
- Pointer-sized exec table entries, exception record fields and IPC argument slots.
- The ROM is built at boot by kernel-lp64's ROM builder from the PORF list (64-bit images are P64Image, not
  E32Image); the 32-bit image is prelinked by the pdk's `rombuild.py`.
- User thread stacks below two pages get 0x5000 bytes, the default stack is 16 KB (the 32-bit x86 values; 64-bit
  frames are larger).

## Status

The layout and the recipe are new. The kernel sources are the ones the private 64-bit amd64 bring-up booted to the
System State Manager's Normal state in VirtualBox. Open: the network (e1000) and USB host drivers are not in the
64-bit kernel yet; the low 4 GiB below the user window is not yet unmapped for the boot identity map.
