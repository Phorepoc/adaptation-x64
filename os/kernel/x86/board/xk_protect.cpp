// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0
// xk_protect.cpp -- what the processor can do to keep programs out of the kernel's memory:
//   - read-only pages are read-only for the kernel too (CR0.WP). Without it a program that names an address in the ROM as the place for
//     the answer of a kernel call or of a server changes code that every program runs.
//   - the kernel never executes a page that belongs to user mode (CR4.SMEP), so a wrong function pointer cannot lead into a program.
//     The kernel's own code is part of the ROM, which the memory model maps for everybody: its pages lose the user bit here, and
//     programs can no longer read the kernel's code and constants either.
//   - the kernel reads and writes a program's memory only where it means to (CR4.SMAP, x64_useraccess.h): a pointer from a program that
//     reached the kernel unchecked ends the kernel call, it does not do the program's work with the kernel's rights.
//   - programs cannot ask for the addresses of the descriptor tables (CR4.UMIP, where the processor has it). Not in a virtual machine: a
//     hypervisor on a processor without UMIP offers it all the same and then emulates every STR, with which the kernel finds out on which
//     processor it runs (with KVM programs all but stand still).
// Runs once as an extension starts: the memory model has taken over the page tables and no program runs yet.
// Provenance: basis: Intel SDM vol. 3, chapters "Protection" and "Paging" (access rights, CR0.WP, CR4.SMEP, CR4.UMIP), CPUID leaf 7.
// derived: new code (Phorepoc).

#include <x86_mem.h>
#include "mm.h"
#include "mmu.h"
#include "x64_useraccess.h"

#ifndef XK_PROTECT
#define XK_PROTECT 1			// 0 = leaves everything as the bootstrap set it, to compare
#endif
#ifndef XK_SMAP
#define XK_SMAP 0				// 1 when the copy functions of xe_kernel.cpp open the door (x64_useraccess.h)
#endif

extern char __code_base[], __utext_base[], __utext_end[], __data_load[], __data_size[];		// ekern.lds
extern void DoTotalInvalidateTLB();															// xe_mmu.cpp

const TUint64 KCr0WriteProtect = 1u << 16, KCr4Umip = 1u << 11, KCr4Smep = 1u << 20, KCr4Smap = 1u << 21;
const TUint64 KPteNoExecute = 1ull << 63;

static inline TUint64 Cr0()				{ TUint64 v; __asm__ __volatile__("mov %0, cr0" : "=r"(v)); return v; }
static inline TUint64 Cr4()				{ TUint64 v; __asm__ __volatile__("mov %0, cr4" : "=r"(v)); return v; }
static inline void SetCr0(TUint64 v)	{ __asm__ __volatile__("mov cr0, %0" : : "r"(v) : "memory"); }
static inline void SetCr4(TUint64 v)	{ __asm__ __volatile__("mov cr4, %0" : : "r"(v) : "memory"); }

// The CR4 bits of this file that the processor knows
static TUint64 SupportedCr4()
	{
	TUint32 a = 0, b, c = 0, d;
	__asm__ __volatile__("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
	if (a < 7)
		return 0;
	a = 1; c = 0;
	__asm__ __volatile__("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
	const TBool guest = (c & (1u << 31)) != 0;
	a = 7; c = 0;
	__asm__ __volatile__("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
	return ((b & (1u << 7)) ? KCr4Smep : 0) | (XK_SMAP && (b & (1u << 20)) ? KCr4Smap : 0) | ((c & (1u << 2)) && !guest ? KCr4Umip : 0);
	}

TUint8 X64_Smap;					// x64_useraccess.h
TLinAddr X64_RomBase, X64_RomEnd;
void M::LockUserMemory()			{ X64UserOff(); }
void M::UnlockUserMemory()			{ X64UserOn(); }
#ifdef XK_SMAP_AUDIT
struct SSmapPlace { TUint64 iRip, iFrom[4]; TUint64 iAddr; volatile TUint32 iCount; };
extern SSmapPlace SmapPlaces[];
extern volatile TInt SmapPlaceCount;
static TInt SmapThread(TAny*)
	{
	for (TInt said = 0;;)
		{
		NKern::Sleep(2000);
		for (; said < SmapPlaceCount; ++said)
			{
			const SSmapPlace& p = SmapPlaces[said];
			Kern::Printf("[smap] %x from %x %x %x %x, address %x%08x, %d times", (TUint32)p.iRip, (TUint32)p.iFrom[0], (TUint32)p.iFrom[1], (TUint32)p.iFrom[2], (TUint32)p.iFrom[3],
				(TUint32)(p.iAddr >> 32), (TUint32)p.iAddr, p.iCount);
			}
		}
	}
#endif

static TPte* KernelPte(TLinAddr aAddr)
	{
	TPte* const pt = Mmu::PageTableFromPde(*Mmu::PageDirectoryEntry(KKernelOsAsid, aAddr));
	return pt ? pt + ((aAddr & KChunkMask) >> KPageShift) : 0;
	}

// Pages aFrom..aTo of the ROM: for the kernel only, and read-only
static TInt KernelOnly(TLinAddr aFrom, TLinAddr aTo)
	{
	TInt n = 0;
	for (TLinAddr a = aFrom; a < aTo; a += KPageSize)
		{
		TPte* const p = KernelPte(a);
		if (!p || !(*p & KPdePtePresent))
			continue;
		*p &= ~(TPte)(KPdePteUser | KPdePteWrite);
		++n;
		}
	return n;
	}

// The pages of one page directory that are writable and can be executed
static TInt WritableCode(const TPde* aPd, TBool aNoExecute)
	{
	TInt n = 0;
	for (TInt i = 0; i < (TInt)(KPageDirectorySize / sizeof(TPde)); ++i)
		{
		const TPte* const pt = Mmu::PageTableFromPde(aPd[i]);
		if (!pt)
			continue;
		for (TInt j = 0; j < KChunkSize / KPageSize; ++j)
			if ((pt[j] & (KPdePtePresent | KPdePteWrite)) == (KPdePtePresent | KPdePteWrite) && !(aNoExecute && (pt[j] & KPteNoExecute)))
				++n;
		}
	return n;
	}

void X64ProtectKernel()
	{
#if XK_PROTECT
	const TInt pages = KernelOnly((TLinAddr)__code_base, (TLinAddr)__utext_base)
		+ KernelOnly(((TLinAddr)__utext_end + KPageMask) & ~(TLinAddr)KPageMask, (TLinAddr)__data_load + (TLinAddr)__data_size);
	const TUint64 cr4 = SupportedCr4();
	X64_RomBase = (TLinAddr)&Epoc::RomHeader();
	X64_RomEnd = X64_RomBase + Epoc::RomHeader().iUncompressedSize;
	X64_Smap = (cr4 & KCr4Smap) != 0;	// (from here on the copy functions open the door, which is still no door)
	// An application processor that starts later takes these registers from the boot processor (xk_smp.cpp, NKern::BootAP)
	const TUint32 old = NKern::ThreadSetCpuAffinity(NKern::CurrentThread(), 0);
	for (TInt i = 0; i < NKern::NumberOfCpus(); ++i)
		{
		NKern::ThreadSetCpuAffinity(NKern::CurrentThread(), i);
		const TInt irq = NKern::DisableAllInterrupts();
		SetCr0(Cr0() | KCr0WriteProtect);
		SetCr4(Cr4() | cr4);
		DoTotalInvalidateTLB();
		NKern::RestoreInterrupts(irq);
		}
	NKern::ThreadSetCpuAffinity(NKern::CurrentThread(), old);
	Kern::Printf("[protect] %d pages of the kernel's code are its own and read-only; write protection on, SMEP %s, SMAP %s, UMIP %s", pages,
		(cr4 & KCr4Smep) ? "on" : "off", X64_Smap ? "on" : "off", (cr4 & KCr4Umip) ? "on" : "off");
#ifdef XK_SMAP_AUDIT
	SThreadCreateInfo info;
	info.iType = EThreadSupervisor; info.iFunction = SmapThread; info.iPtr = NULL; info.iSupervisorStack = NULL; info.iSupervisorStackSize = 0;
	info.iInitialThreadPriority = 20; info.iName.Set(_L("SmapAudit")); info.iTotalSize = sizeof(info);
	if (Kern::ThreadCreate(info) == KErrNone) Kern::ThreadResume(*(DThread*)info.iHandle);
#endif
#else
	Kern::Printf("[protect] off: CR0 %x, CR4 %x", (TUint32)Cr0(), (TUint32)Cr4());
#endif
	TUint32 lo, hi;
	__asm__ __volatile__("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0xC0000080u));			// EFER
	const TBool nx = (lo & (1u << 11)) != 0;
	Kern::Printf("[protect] pages that are writable and can be executed: %d of the kernel, %d shared between programs",
		WritableCode(Mmu::PageDirectory(KNumOsAsids), nx), WritableCode(Mmu::PageDirectory(KKernelOsAsid), nx));
	}
