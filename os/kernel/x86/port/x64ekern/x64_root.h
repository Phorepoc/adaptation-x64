// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later
// x64_root.h -- the per-CPU long-mode root tables.
#ifndef X64_ROOT_H
#define X64_ROOT_H

struct SX64CpuRoot
	{
	TUint64*	iPdpt;			// linear address of this CPU's PDPT page (kernel mapping)
	TUint64		iPml4Phys;		// physical address of this CPU's PML4 (the CR3 value)
	};
extern SX64CpuRoot X64_CpuRoot[KMaxCpus];

// Which user memory a CPU can have in its TLB. A change to one process's page tables concerns only the CPUs that have its address space
// loaded, and those on which a thread looks into another process through the IPC alias window (InvalidateTLBForAsid, xmmu.cpp).
// Each CPU writes its own entry only.
struct SX64CpuSpace
	{
	volatile TUint32 iLoaded;		// os asid of the loaded address space + 1; 0 = unknown (start-up, or in the middle of a switch)
	volatile TUint32 iAliases;		// threads of this CPU with a live alias; changed under the MMU lock by threads frozen to the CPU
	} __attribute__((aligned(64)));
extern SX64CpuSpace X64_CpuSpace[KMaxCpus];
TBool X64_LeaveAddressSpaceIfIdle();			// xe_mmu.cpp

// Bootstrap hand-over (xboot.cpp): SSuperPageBase::iReserved[0] = physical address of the root area; CPU n
// owns two pages there: PML4 at +n*0x2000, PDPT at +n*0x2000+0x1000.
const TInt KX64SuperRootPhys = 0;

// The kernel mappings xboot.cpp makes for what the boot identity map used to reach (the free range between the
// page-array segments and the page directories, mmboot.h). Low addresses are unmapped once a CPU runs in the high
// half: the boot CPU drops its identity entries in X64_KernelEntry, each AP in X64_ApEntry.
const TLinAddr KX64IoApicLin	= 0xFFFFFF80F2000000ull;	// IOAPIC registers, physical 0xFEC00000 (uncached)
const TLinAddr KX64LapicLin		= 0xFFFFFF80F2001000ull;	// local APIC registers, physical 0xFEE00000 (uncached)
const TLinAddr KX64ApTrampLin	= 0xFFFFFF80F2002000ull;	// the AP start-up trampoline page, physical 0x8000
const TLinAddr KX64RootAreaLin	= 0xFFFFFF80F2010000ull;	// the root area (CPU n's PML4 at +n*0x2000, its PDPT at +0x1000)
const TUint32  KX64ApTrampPhys	= 0x8000u;					// SIPI vector 0x08
// ... and the processors the firmware reported (ACPI MADT, enabled local APICs; boot CPU first):
// iReserved[2] = count (0 = no MADT found: uniprocessor), iReserved[3+n] = local APIC id of CPU n.
const TInt KX64SuperCpuCount = 2;
const TInt KX64SuperCpuApicId = 3;
const TInt KX64MaxBootCpus   = 8;

#endif
