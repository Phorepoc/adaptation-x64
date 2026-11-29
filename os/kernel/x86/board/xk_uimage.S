/* Copyright The Phorepoc Authors
 * SPDX-License-Identifier: Apache-2.0 */

/* xk_uimage.S -- Phorepoc amd64/x32 kernel image: carries the statically linked user EXE
 * (os/kernel/x86/uexe/, flat binary linked for ROM linear 0x80400000) inside the ROM.
 * ekern.lds pins this section to that address; xboot.cpp reads the 32-byte header at its start
 * and describes it to the kernel as the ROM's secondary. UIMAGE_BIN comes from make_ekern.sh;
 * without it the window stays empty and the asm minisec is the secondary. */
/* UIMAGE_SECTION_ROMFILES (the amd64 LP64 build, 2026-11-27): the PORF list goes to .romfiles, which its ekern.lds
 * places after the ROM (bootstrap-only data); .uimage keeps one zero word. */
#ifdef UIMAGE_SECTION_ROMFILES
    .section .uimage, "a"
    .long 0
    .section .romfiles, "a"
    .incbin UIMAGE_BIN
#else
    .section .uimage, "a"
#ifdef UIMAGE_BIN
    .incbin UIMAGE_BIN
#else
    .long 0
#endif
#endif
    .section .note.GNU-stack, "", @progbits
