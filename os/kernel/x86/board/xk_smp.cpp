// Portions Copyright (c) Nokia Corporation and/or its subsidiary(-ies)
// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// xk_smp.cpp -- Phorepoc amd64/x32 kernel image: application-processor bring-up.
// amd64 sibling of nkernsmp/x86/nccpu.cpp NKern::BootAP + the AP half of k_entry. The generic
// kernel drives it (kernel/x86/cinit.cpp A::InitAPs -> K::InitAP): for every CPU the variant
// reported it creates that CPU's initial (idle) thread and calls NKern::BootAP(info) with the
// thread's supervisor stack and iMain = ApMainGeneric; BootAP must get the CPU to call
// iMain(info) on that stack, in the kernel's address space, in a state equivalent to the boot CPU's.
// ApMainGeneric then does NKern::Init -> NThread::Create(initial) (the subscheduler comes to life),
// M::Init2AP, A::Init2AP (-> our variant starts this CPU's tick) and idles.

#include <x86_mem.h>
#include "../port/x64ekern/x64_root.h"

extern "C" {
extern const TUint8 xk_ap_tramp_start[], xk_ap_tramp_end[], xk_ap_params[];		// xk_aptramp.S
extern TSubScheduler* SubSchedulerLookupTable[256];
}
extern TUint8 X64_CpuOfApic[256];												// xk_entry.cpp
void X64_InstallDescriptorTables(TInt aCpu, TLinAddr aKernelStackTop);
TInt X64_AllocTrapStacks(TInt aCpu);
void X64_EnableFpu();
extern "C" TUint32 X64_LapicCountsPerMs();									// xk_irq.cpp

struct SX64ApParams			// the block at the end of the trampoline (xk_aptramp.S p_*)
	{
#ifdef __LP64__
	TUint32 iCr3, iCr4, iCr0, iEfer;		// x86-64 LP64 : entry/stack/info are high-half addresses
	TUint64 iEntry, iStack, iInfo;
#else
	TUint32 iCr3, iEntry, iStack, iInfo, iCr4, iCr0, iEfer;
#endif
	volatile TUint32 iAlive;
	};

// The trampoline runs at physical KX64ApTrampPhys (SIPI vector 0x08), identity-mapped in the AP's own root while it
// switches to long mode; the boot CPU writes it through its kernel mapping KX64ApTrampLin (x64_root.h).
static volatile TUint32 ApAlive;			// set by the AP once it runs in the high half

static inline TUint32 LapicRd(TUint aReg)				{ return *(volatile TUint32*)(KX64LapicLin+aReg); }
static inline void LapicWr(TUint aReg, TUint32 aVal)	{ *(volatile TUint32*)(KX64LapicLin+aReg) = aVal; }

static void SendInitIpi(TUint32 aApicId, TUint32 aIcrLow)
	{
	LapicWr(0x310, aApicId<<24);
	LapicWr(0x300, aIcrLow);
	for (TInt i=0; i<100000 && (LapicRd(0x300) & 0x1000); ++i) {}		// delivery status
	}

// First code an AP runs in the high half: on its initial thread's supervisor stack, interrupts
// off, on its own PML4 (= the kernel's address space).
TUint32 X64ProcessorSpeed();					// xk_speed.cpp
extern "C" void X64_ApEntry(volatile SAPBootInfo* aInfo)
	{
	TInt cpu = X64_CpuOfApic[LapicRd(0x20)>>24];
	// the identity entries (the low PD at PDPT[0] and [3]) only carried this CPU across its switch to the high half:
	// drop them from its root, so a NULL or low pointer faults here as on the boot CPU
	X64_CpuRoot[cpu].iPdpt[0] = 0;
	X64_CpuRoot[cpu].iPdpt[3] = 0;
	__asm__ __volatile__("mov rax, cr3; mov cr3, rax" : : : "rax");
	X64_InstallDescriptorTables(cpu, (TLinAddr)aInfo->iInitStackBase + aInfo->iInitStackSize);
	X64_EnableFpu();
	X64ProcessorSpeed();
	LapicWr(0xF0, 0x1FF);						// software-enable this local APIC (spurious = 0xFF)
	LapicWr(0x80, 0);							// task priority 0: accept everything
	ApAlive = 1;
	(*aInfo->iMain)(aInfo);						// ApMainGeneric: never returns
	for (;;) { __asm__ __volatile__("cli; hlt"); }
	}

TInt NKern::BootAP(volatile SAPBootInfo* aInfo)
	{
	const TInt cpu = TheScheduler.iNumCpus;		// the number NThread::Create(initial) will hand out next
	const TUint32 apic = aInfo->iCpu;
	const SSuperPageBase& s = Kern::SuperPage();
	Kern::Printf("[smp] BootAP: cpu %d, APIC id %d, initial stack %08x+%x", cpu, apic, aInfo->iInitStackBase, aInfo->iInitStackSize);
	if (cpu >= KMaxCpus || cpu >= KX64MaxBootCpus)
		return KErrNotSupported;
	if (X64_AllocTrapStacks(cpu) != KErrNone)
		return KErrNoMemory;
	X64_LapicCountsPerMs();					// calibrate now: the AP starts its tick (Init2AP) before our Init3 runs

	// This CPU's long-mode root (xboot.cpp made every root a copy of the kernel's address space).
	const TUint32 rootPhys = (TUint32)s.iReserved[KX64SuperRootPhys] + cpu*0x2000;
	const TLinAddr rootLin = KX64RootAreaLin + cpu*0x2000;
	X64_CpuRoot[cpu].iPml4Phys = rootPhys;
	X64_CpuRoot[cpu].iPdpt = (TUint64*)(rootLin + 0x1000);
	X64_CpuOfApic[apic & 0xFF] = (TUint8)cpu;

	// The AP's own root still has the identity entries that carry it across its CR0.PG flip (it drops them in
	// X64_ApEntry). We write the trampoline through its kernel mapping, from the kernel's address space (true for
	// the boot-time supervisor thread).
	TUint64 cr3;
	__asm__ __volatile__("mov %0, cr3" : "=r"(cr3));
	if (((TUint32)cr3 & ~0xFFFu) != (TUint32)X64_CpuRoot[0].iPml4Phys || !X64_CpuRoot[cpu].iPdpt[0])
		{
		Kern::Printf("[smp] BootAP: not in the kernel address space -- refusing");
		return KErrGeneral;
		}
#ifndef __LP64__	// x86-64 LP64: VA 0..64 MB stays identity-mapped (xboot LowPd) and PD 0 maps the user window at 4 GB
	TPde* pd = (TPde*)KPageDirectoryBase;
	pd[0] = 0x000000u | KPdePtePresent | KPdePteWrite | KPdeLargePage;		// not global: dies with the next CR3 load
	__asm__ __volatile__("mov rax, cr3; mov cr3, rax" : : : "rax");
#endif

	const TUint size = (TUint)(xk_ap_tramp_end - xk_ap_tramp_start);
	memcpy((TAny*)KX64ApTrampLin, xk_ap_tramp_start, size);
	SX64ApParams& p = *(SX64ApParams*)(KX64ApTrampLin + (xk_ap_params - xk_ap_tramp_start));
	TUint64 cr0, cr4;
	__asm__ __volatile__("mov %0, cr0" : "=r"(cr0));
	__asm__ __volatile__("mov %0, cr4" : "=r"(cr4));
	TUint32 eferLo, eferHi;
	__asm__ __volatile__("rdmsr" : "=a"(eferLo), "=d"(eferHi) : "c"(0xC0000080u));
	p.iCr3 = rootPhys;
	p.iEntry = (TLinAddr)&X64_ApEntry;				// (TLinAddr: 32-bit under x32, the high half under LP64)
	p.iStack = ((TLinAddr)aInfo->iInitStackBase + (TLinAddr)aInfo->iInitStackSize) & ~(TLinAddr)0xF;
	p.iInfo = (TLinAddr)aInfo;
	p.iCr4 = (TUint32)cr4;
	p.iCr0 = (TUint32)cr0 & ~0x8u;				// never start with TS set
	p.iEfer = eferLo & ~0x400u;					// LMA is read-only status
	ApAlive = 0;

	// INIT, 10 ms, then two STARTUP IPIs 200 us apart (the MP specification's universal algorithm).
	SendInitIpi(apic, 0x00004500);
	Kern::NanoWait(10000000);
	for (TInt i=0; i<2 && !ApAlive; ++i)
		{
		SendInitIpi(apic, 0x00004600 | (KX64ApTrampPhys>>12));
		Kern::NanoWait(200000);
		}
	for (TInt i=0; i<1000 && !ApAlive; ++i)
		Kern::NanoWait(1000000);				// up to ~1 s

#ifndef __LP64__
	pd[0] = 0;
	__asm__ __volatile__("mov rax, cr3; mov cr3, rax" : : : "rax");
#endif
	if (!ApAlive)
		{
		Kern::Printf("[smp] BootAP: cpu %d (APIC %d) did not start", cpu, apic);
		return KErrTimedOut;
		}
	Kern::Printf("[smp] BootAP: cpu %d is running in the high half", cpu);
	return KErrNone;
	}
