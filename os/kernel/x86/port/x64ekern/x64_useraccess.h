// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0
// x64_useraccess.h -- the kernel may touch the memory of programs only between X64UserOn and X64UserOff (CR4.SMAP; xk_protect.cpp sets X64_Smap
// where the processor has it). An interrupt or a fault in between closes the door for its handler and opens it again when it returns
// (RFLAGS.AC is in the saved flags); the way out through an exception trap leaves it closed. Nothing in between may wait.
// Provenance: basis: Intel SDM vol. 3 "Paging" (access rights, SMAP), vol. 2 (STAC, CLAC). derived: new code (Phorepoc).
#ifndef X64_USERACCESS_H
#define X64_USERACCESS_H
extern TUint8 X64_Smap;
extern TLinAddr X64_RomBase, X64_RomEnd;		// what everybody may read: see RomRead in xk_irq.cpp
static __inline__ __attribute__((always_inline)) void X64UserOn()	{ if (X64_Smap) __asm__ __volatile__("stac" : : : "cc", "memory"); }
static __inline__ __attribute__((always_inline)) void X64UserOff()	{ if (X64_Smap) __asm__ __volatile__("clac" : : : "cc", "memory"); }
#endif
