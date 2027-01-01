// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0
// hv_vmx.cpp -- phehv_vmx.pdd, "PheHv.Vmx": the back end of the virtual machine driver (kernel-lp64 os/drivers/hv/phehv_arch.h) for Intel
// processors with VT-x, extended page tables and the unrestricted guest (2010 and later). A driver file, loaded on demand: nothing
// of it is in the kernel, and VT-x itself is on only while a machine exists.
//
// One Run = a loop in the caller's thread, as on arm64: choose the interrupt to give, switch to the guest with interrupts off, come back
// (a physical interrupt always ends the run; it is taken here as soon as interrupts are open again, and the scheduler preempts
// here), then answer the exit in the kernel or hand it to the monitor. Answered here: the local APICs and the IOAPIC (vapic.h),
// CPUID (x64cpuid.h), model-specific registers, control registers, HLT.
//
// A VMCS is a processor's: Enter is the only place that touches it, with interrupts off. What the rest decides goes into members or
// into the list iPut, which the next Enter writes. A thread that comes back on another processor first clears the VMCS on the
// old one (Leave).
//
// What is not VT-x is in headers of its own, so that a back end for AMD-V can use it: vapic.h, x64insn.h, x64cpuid.h.
// Not done: XSAVE and with it AVX for the guest, hardware breakpoints of the guest (the debug registers are only remembered),
// string I/O.
// Provenance: basis: Intel SDM volume 3, chapters 24-28 and 30, appendices A-C. derived: new code (Phorepoc); the shape of the exits after
//   FreeBSD's vmm (BSD-2-Clause, sys/amd64/vmm/intel; read, not copied). not-read: KVM (GPL).
#include "phehv_arch.h"
#include "vmx_ctx.h"
#include "vmcs.h"
#include "ept.h"
#include "vapic.h"
#include "x64insn.h"
#include "x64cpuid.h"

extern "C" void send_resched_ipi(TInt aCpu);		// what the kernel exports for this driver (os/kernel/x64/ekern_additions.txt)

// ---- the processor

static inline TUint64 RdMsr(TUint32 aMsr) { TUint32 a, d; __asm__ __volatile__("rdmsr" : "=a"(a), "=d"(d) : "c"(aMsr)); return (TUint64)d << 32 | a; }
static inline void WrMsr(TUint32 aMsr, TUint64 aV) { __asm__ __volatile__("wrmsr" : : "c"(aMsr), "a"((TUint32)aV), "d"((TUint32)(aV >> 32))); }
static inline TUint64 Tsc() { TUint32 a, d; __asm__ __volatile__("rdtsc" : "=a"(a), "=d"(d)); return (TUint64)d << 32 | a; }
static inline void CpuId(TUint32 aLeaf, TUint32 aSub, THvCpuid& aR) { __asm__ __volatile__("cpuid" : "=a"(aR.iA), "=b"(aR.iB), "=c"(aR.iC), "=d"(aR.iD) : "a"(aLeaf), "c"(aSub)); }
static inline void VmWrite(TUint aField, TUint64 aV) { __asm__ __volatile__("vmwrite %0, %1" : : "r"((TUint64)aField), "r"(aV) : "cc"); }
static inline TUint64 VmRead(TUint aField) { TUint64 v = 0; __asm__ __volatile__("vmread %0, %1" : "+r"(v) : "r"((TUint64)aField) : "cc"); return v; }
static inline TBool VmClear(const TUint64& aPa) { TUint8 f; __asm__ __volatile__("vmclear %1\n setna %0" : "=q"(f) : "m"(aPa) : "cc", "memory"); return !f; }
static inline TBool VmPtrLd(const TUint64& aPa) { TUint8 f; __asm__ __volatile__("vmptrld %1\n setna %0" : "=q"(f) : "m"(aPa) : "cc", "memory"); return !f; }
struct SInvDesc { TUint64 iA, iB; };
static inline void InvEpt(TUint64 aType, TUint64 aEptp) { const SInvDesc d = { aEptp, 0 }; __asm__ __volatile__("invept %0, %1" : : "r"(aType), "m"(d) : "cc", "memory"); }
static inline void InvVpid(TUint64 aType, TUint64 aVpid) { const SInvDesc d = { aVpid, 0 }; __asm__ __volatile__("invvpid %0, %1" : : "r"(aType), "m"(d) : "cc", "memory"); }
struct STablePtr { TUint16 iLimit; TUint64 iBase; } __attribute__((packed));
static inline TUint64 Cr4() { TUint64 v; __asm__ __volatile__("mov %0, cr4" : "=r"(v)); return v; }
static inline void SetCr4(TUint64 aV) { __asm__ __volatile__("mov cr4, %0" : : "r"(aV) : "memory"); }

// whole pages of the kernel's heap
struct THvPages
	{
	TInt Alloc(TInt aCount)
		{
		iCell = Kern::AllocZ((aCount + 1) << 12);
		iLin = ((TLinAddr)iCell + 0xFFF) & ~(TLinAddr)0xFFF;
		return iCell ? KErrNone : KErrNoMemory;
		}
	void Free() { Kern::Free(iCell); iCell = NULL; }
	TLinAddr Va(TInt aI) const { return iLin + ((TLinAddr)aI << 12); }
	TUint64 Pa(TInt aI) const { return Epoc::LinearToPhysical(Va(aI)); }
	TAny* iCell;
	TLinAddr iLin;
	};

// ---- VT-x on and off. It is on while there are machines

static struct TVmx
	{
	TUint32 iPin, iProc, iProc2, iExit, iEntry;		// the controls every guest runs with
	TUint64 iCr4Allowed;
	TUint32 iRevision;
	TInt iTimerShift;								// the preemption timer counts the TSC >> this
	TUint64 iTscHz;
	TBool iInvpcid, iKnown;
	TInt iFlushL1;									// before a guest is entered: ECache...
	TBool iIbpb;									// after it has run
	} Vmx;
static DMutex* VmxLock;								// VmxUsers, VmxPages
static TInt VmxUsers;
static THvPages VmxPages;							// a region for each processor
static TUint32 VmxOnCpus;
static class DVmxVcpu* Current[KMaxCpus];			// whose VMCS is loaded there
static TUint32 LastRun[KMaxCpus];					// the vCPU (its number, never used twice) whose registers are in MSRs there
static TUint32 VcpuSerial;
static TUint32 VpidSlots;							// a bit for each machine

// What a guest could read or steer through the processor's own caches and predictors, although no address leads there.
//   - L1 Terminal Fault: on a processor without RDCL_NO a guest can read whatever the first-level data cache holds, whosever it is. The cache
//     is emptied before every entry (with new microcode the flush also clears the fill, load and store buffers: MDS). A second thread of the
//     same core can still fill it while the guest runs; only a processor without the fault, or one thread a core, closes that.
//   - Branch target injection: the predictors a guest has trained are not used by anything after it: a barrier (IBPB) after every run, and
//     the return stack is filled with harmless entries right after the exit (vmx_run.S).
// Basis: Intel SDM volume 4 (the registers) and CPUID leaf 7; what is done where is as in FreeBSD's vmm (BSD-2-Clause; read, not copied).
enum { ECacheKeep, ECacheFlush, ECacheRead };				// nothing to do; IA32_FLUSH_CMD; reading twice its size, without that command
#ifndef HV_BARRIERS
#define HV_BARRIERS 3								// bench only: 0 = none, 1 = the cache, 2 = the predictors, 5 = the cache by reading
#endif
const TInt KL1Pages = 16;
static void BarrierProbe()
	{
	THvCpuid id;
	CpuId(0, 0, id);
	if (id.iA < 7) id.iD = 0; else CpuId(7, 0, id);
	const TUint64 caps = (id.iD & 1u << 29) ? RdMsr(EMsrArchCaps) : 0;
	Vmx.iFlushL1 = (caps & 1) || (caps & 1 << 3) ? ECacheKeep : (id.iD & 1u << 28) ? ECacheFlush : ECacheRead;		// RDCL_NO; the hypervisor below does it
	Vmx.iIbpb = (id.iD & 1u << 26) != 0;
	if (!(HV_BARRIERS & 1)) Vmx.iFlushL1 = ECacheKeep;
	if (!(HV_BARRIERS & 2)) Vmx.iIbpb = FALSE;
	if ((HV_BARRIERS & 4) && Vmx.iFlushL1) Vmx.iFlushL1 = ECacheRead;
	Kern::Printf("[hv] between machines and system: level 1 cache %s, branch predictors %s", Vmx.iFlushL1 == ECacheKeep ? "not affected" : Vmx.iFlushL1 == ECacheFlush ? "flushed"
		: "displaced", Vmx.iIbpb ? "reset" : "not reset (old microcode)");
	}
static inline void FlushL1()
	{
	if (Vmx.iFlushL1 == ECacheFlush) WrMsr(EMsrFlushCmd, 1);
	else if (Vmx.iFlushL1 == ECacheRead)
		{
		const TLinAddr p = VmxPages.Va(NKern::NumberOfCpus());
		for (TInt i = 0; i < KL1Pages; ++i) (void)*(volatile TUint8*)(p + (i << 12));		// (the translations first)
		__asm__ __volatile__("lfence" : : : "memory");
		for (TInt i = 0; i < KL1Pages << 12; i += 64) (void)*(volatile TUint8*)(p + i);
		__asm__ __volatile__("lfence" : : : "memory");
		}
	}

// the controls: what is wanted must be possible; what the processor insists on is added
static TBool Controls(TUint32 aMsr, TUint32 aWant, TUint32& aValue)
	{
	const TUint64 c = RdMsr(aMsr);
	aValue = (aWant | (TUint32)c) & (TUint32)(c >> 32);
	return (aValue & aWant) == aWant;
	}

// is this processor good enough? The reason in the log when not
static TInt VmxProbe()
	{
	if (Vmx.iKnown) return KErrNone;
	THvCpuid id;
	CpuId(0, 0, id);
	if (id.iB != 0x756E6547 || id.iD != 0x49656E69) return KErrNotSupported;		// "GenuineIntel"
	CpuId(1, 0, id);
	if (!(id.iC & 1 << 5)) { Kern::Printf("[hv] the processor has no VT-x, or the firmware hides it"); return KErrNotSupported; }
	const TUint64 fc = RdMsr(EMsrFeatureControl);
	if ((fc & 1) && !(fc & 4)) { Kern::Printf("[hv] VT-x is switched off in the firmware's settings"); return KErrNotSupported; }
	const TUint64 basic = RdMsr(EMsrVmxBasic);
	if (!(basic & 1ull << 55)) { Kern::Printf("[hv] VT-x of the first generation"); return KErrNotSupported; }
	TBool ok = Controls(EMsrVmxTruePin, KPinExternal | KPinNmi | KPinTimer, Vmx.iPin);
	ok &= Controls(EMsrVmxTrueProc, KProcTscOffset | KProcHlt | KProcMwait | KProcMonitor | KProcRdpmc | KProcCr8Load | KProcCr8Store | KProcMovDr | KProcIo | KProcMsrBitmap
		| KProcSecondary, Vmx.iProc);
	ok &= !(Vmx.iProc & (KProcCr3Load | KProcCr3Store));
	if (ok)
		{
		ok = Controls(EMsrVmxProc2, KProc2Ept | KProc2Vpid | KProc2Unrestricted | KProc2Rdtscp | KProc2Wbinvd, Vmx.iProc2);
		TUint32 with;
		if (ok && Controls(EMsrVmxProc2, Vmx.iProc2 | KProc2Invpcid, with)) { Vmx.iProc2 = with; Vmx.iInvpcid = TRUE; }
		}
	ok &= Controls(EMsrVmxTrueExit, KExitHost64 | KExitSaveDebug | KExitSavePat | KExitLoadPat | KExitSaveEfer | KExitLoadEfer, Vmx.iExit);
	ok &= Controls(EMsrVmxTrueEntry, KEntryLoadDebug | KEntryLoadPat | KEntryLoadEfer, Vmx.iEntry);
	if (ok)
		{
		const TUint64 need = KEptCapWalk4 | KEptCapWb | KEptCap2M | KEptCapInvept | KEptCapInveptSingle | KEptCapInvvpid | KEptCapInvvpidSingle;
		ok = (RdMsr(EMsrVmxEptVpid) & need) == need;
		}
	if (!ok)
		{
		Kern::Printf("[hv] VT-x without what this driver needs: pin %x proc %x/%x exit %x entry %x", Vmx.iPin, Vmx.iProc, Vmx.iProc2, Vmx.iExit, Vmx.iEntry);
		return KErrNotSupported;
		}
	Vmx.iRevision = (TUint32)basic & 0x7FFFFFFF;
	Vmx.iTimerShift = (TInt)(RdMsr(EMsrVmxMisc) & 31);
	// a guest may set what the processor has, but not virtualization, safer mode, XSAVE, protection keys, 57-bit addresses, UMIP, CET
	Vmx.iCr4Allowed = RdMsr(EMsrVmxCr4Fixed1) & 0x3307FFull & ~(Vmx.iInvpcid ? 0ull : 1ull << 17);
	CpuId(0, 0, id);
	if (id.iA >= 0x15)
		{
		THvCpuid t;
		CpuId(0x15, 0, t);
		if (t.iA && t.iB && t.iC) Vmx.iTscHz = (TUint64)t.iC * t.iB / t.iA;
		}
	if (!Vmx.iTscHz) Vmx.iTscHz = NKern::TimestampFrequency();
	BarrierProbe();
	Vmx.iKnown = TRUE;
	return KErrNone;
	}

typedef void (*TCpuFunction)(TInt aCpu, TInt& aResult);
// on every processor in turn, with interrupts off. In a critical section
static TInt EachCpu(TCpuFunction aFn)
	{
	TInt r = KErrNone;
	const TInt n = NKern::NumberOfCpus();
	const TUint32 old = NKern::ThreadSetCpuAffinity(NKern::CurrentThread(), 0);
	for (TInt i = 0; i < n; ++i)
		{
		NKern::ThreadSetCpuAffinity(NKern::CurrentThread(), i);
		const TInt irq = NKern::DisableAllInterrupts();
		if (NKern::CurrentCpu() != i) r = KErrGeneral; else aFn(i, r);
		NKern::RestoreInterrupts(irq);
		}
	NKern::ThreadSetCpuAffinity(NKern::CurrentThread(), old);
	return r;
	}

static void CpuOn(TInt aCpu, TInt& aResult)
	{
	TUint64 fc = RdMsr(EMsrFeatureControl);
	if (!(fc & 1)) { WrMsr(EMsrFeatureControl, fc | 5); fc = RdMsr(EMsrFeatureControl); }
	TUint64 cr0;
	__asm__ __volatile__("mov %0, cr0" : "=r"(cr0));
	const TUint64 must = RdMsr(EMsrVmxCr0Fixed0);
	if ((fc & 5) != 5 || (cr0 & must) != must) { aResult = KErrNotSupported; return; }
	if (Cr4() & KCr4Vmxe) { aResult = KErrInUse; return; }
	*(TUint32*)VmxPages.Va(aCpu) = Vmx.iRevision;
	const TUint64 pa = VmxPages.Pa(aCpu);
	SetCr4(Cr4() | KCr4Vmxe);
	TUint8 failed;
	__asm__ __volatile__("vmxon %1\n setna %0" : "=q"(failed) : "m"(pa) : "cc", "memory");
	if (failed) { SetCr4(Cr4() & ~KCr4Vmxe); aResult = KErrInUse; return; }
	InvEpt(2, 0);
	InvVpid(2, 0);
	Current[aCpu] = NULL; LastRun[aCpu] = 0;
	VmxOnCpus |= 1u << aCpu;
	}

static void CpuOff(TInt aCpu, TInt&)
	{
	if (!(VmxOnCpus & 1u << aCpu)) return;
	__asm__ __volatile__("vmxoff" : : : "cc", "memory");
	SetCr4(Cr4() & ~KCr4Vmxe);
	VmxOnCpus &= ~(1u << aCpu);
	}

static TInt VmxUse()
	{
	Kern::MutexWait(*VmxLock);
	TInt r = KErrNone;
	if (!VmxUsers)
		{
		r = VmxPages.Alloc(NKern::NumberOfCpus() + (Vmx.iFlushL1 == ECacheRead ? KL1Pages : 0));
		if (r == KErrNone)
			{
			r = EachCpu(&CpuOn);
			if (r != KErrNone) { Kern::Printf("[hv] VT-x does not start: %d, processors %x", r, VmxOnCpus); EachCpu(&CpuOff); VmxPages.Free(); }
			}
		}
	if (r == KErrNone) ++VmxUsers;
	Kern::MutexSignal(*VmxLock);
	return r;
	}

static void VmxDrop()
	{
	Kern::MutexWait(*VmxLock);
	if (!--VmxUsers) { EachCpu(&CpuOff); VmxPages.Free(); }
	Kern::MutexSignal(*VmxLock);
	}

// ---- the classes

class DVmxMachine;
class DVmxVcpu : public DHvVcpu
	{
public:
	DVmxVcpu(DVmxMachine* aVm, TInt aIndex) : iVm(aVm), iIndex(aIndex), iRunningCpu(-1), iActiveCpu(-1), iHostCpu(-1) {}
	~DVmxVcpu();
	TInt Construct();
	TInt Run(THvExit& aExit);
	void Kick() { __atomic_store_n(&iKick, 1, __ATOMIC_SEQ_CST); Poke(); }
	TInt SetReg(TUint aReg, TUint64 aValue);
	TInt GetReg(TUint aReg, TUint64& aValue);
	void Stats(THvStats& aStats) { aStats = iStats; }
	void Poke();									// something changed for this vCPU: make it look
private:
	enum TWhy { EExit, EAgain, EMoved, ENotEntered };
	struct TLast									// the exit, read while the VMCS was at hand
		{
		TUint32 iReason, iLength, iIntr, iIntrCode;
		TUint64 iQual, iGpa;
		};
	struct TPut { TUint32 iField; TUint64 iValue; };
	enum { KMaxPut = 24 };
	enum { EMsrsStar, EMsrsLstar, EMsrsCstar, EMsrsSfmask, EMsrsTscAux, EMsrsKernelGs, KMsrs };
	static const TUint32 KMsrName[KMsrs];

	TWhy Enter();
	void Leave();									// the VMCS is no processor's any more
	TBool Release();								// the same, when it is this processor's. Interrupts off
	void WriteHost(TInt aCpu);
	void WriteControls();
	void WriteGuest();								// the state a processor starts with
	void Inject(TUint64 aNow);
	void Put(TUint aField, TUint64 aV);
	void Skip(TInt aLength);
	void Exception(TInt aVector, TInt aCode);		// aCode < 0: none
	void Start(TInt aPage);
	void Idle();
	TBool Exit(THvExit& aExit);						// TRUE = for the monitor
	TBool CrAccess();
	void DrAccess();
	TBool PortIo(THvExit& aExit);
	TBool Msr(TBool aWrite);
	TBool ReadMsr(TUint32 aMsr, TUint64& aV);
	TBool WriteMsr(TUint32 aMsr, TUint64 aV);
	TBool SetCr0(TUint64 aV);
	TBool Mmio(THvExit& aExit);
	TBool MmioRead(THvExit& aExit);
	TBool MmioWrite(THvExit& aExit, TUint64 aV);
	TBool MmioValue(THvExit& aExit, TUint64 aV);	// what the device answered
	TBool Guest(TUint64 aGpa, TAny* aTo, TInt aLen);
	TBool Walk(TUint64 aLin, TUint64& aGpa);
	TInt Code(TUint8* aTo, TInt aLen);
	TBool Fail(THvExit& aExit, TUint64 aAddr);
	TBool Long() const { return (iEfer & KEferLma) != 0; }
	TBool Code64() const { return Long() && (iCsAr & 0x2000); }
public:
	DVmxMachine* iVm;
	TInt iIndex;
private:
	THvPages iMem;									// the VMCS, the context
	TUint64 iVmcsPa;
	SVmxCtx* iC;
	DSemaphore* iSem;
	volatile TUint32 iKick, iWaiting;
	volatile TInt iRunningCpu;
	TInt iActiveCpu;								// the processor that holds the VMCS, -1 = none
	TInt iHostCpu;									// whose host state is in it
	TUint32 iSerial;
	TBool iLaunched, iReady, iStart;				// controls written; WriteGuest is due
	// the guest's state as of the last exit
	TUint64 iRip, iRflags, iRsp, iCr0, iCr3, iCr4, iEfer, iCsBase;
	TUint32 iBlocked, iCsAr;
	TInt iStartPage;								// -1: started by the monitor, else the page a start-up interrupt named
	TBool iRipNew, iRflagsNew;
	TLast iLast;
	TUint32 iEvent, iEventCode, iEventLength;		// to give with the next entry (an exception, or what an exit interrupted)
	TUint32 iProcNow;
	TUint64 iTimerNow, iHostCr3, iHostGs;
	TInt iPuts;
	TPut iPut[KMaxPut];
	TUint64 iMsrs[KMsrs];
	TUint64 iDr[8], iMtrrFix[11], iMtrrDef;
	// an access the monitor is answering
	THvInsn iInsn;
	TUint64 iInsnGpa;
	TBool iInsnWaits;
	TInt iPortWaits;								// its size
	TBool iCallWaits;
	TInt iOdd;										// unknown MSRs told so far
	THvStats iStats;
	};
const TUint32 DVmxVcpu::KMsrName[KMsrs] = { KMsrStar, KMsrLstar, KMsrCstar, KMsrSfmask, KMsrTscAux, KMsrKernelGsBase };

class DVmxMachine : public DHvMachine
	{
public:
	DVmxMachine() : iLock(TSpinLock::EOrderGenericIrqLow0), iSlot(-1) {}
	~DVmxMachine();
	TInt Construct(TUint64 aRamBytes);
	TInt MapMemory(TUint64 aGpa, const TPhysAddr* aPages, TInt aNumPages, TUint aFlags);
	void SyncMemory(TLinAddr aLin, TUint aSize) { iRamLin = aLin; iRamSize = aSize; }		// (caches are coherent; the exits need to read the guest's code)
	TInt NewVcpu(TInt aIndex, DHvVcpu*& aVcpu);
	TInt SetIrq(TUint aLine, TBool aLevel);
	void Notify(TUint32 aCpus, DVmxVcpu* aSelf);
	TUint64 Now() const { return Tsc() + iTscOffset; }
public:
	TSpinLock iLock;								// iApic
	TVApic iApic;
	THvEpt iEpt;
	TUint32 iEptCpus;								// where old translations of the tables' place are gone
	TUint64 iTscOffset;
	TUint64 iRamBase, iRamSize;
	TLinAddr iRamLin;								// in the monitor's process
	DVmxVcpu* iVcpus[KHvMaxVcpus];
	TInt iCount;
	TInt iSlot;
	THvPages iBitmap;
private:
	TBool iOn, iMapped;
	THvPages iPool;
	SEptPage* iPages;
	};

class DVmxArch : public DHvArch
	{
public:
	void Caps(THvCaps& aCaps);
	DHvMachine* NewMachine(TUint64 aRamBytes, TInt& aError);
	};

void DVmxArch::Caps(THvCaps& aCaps)
	{
	memclr(&aCaps, sizeof(aCaps));
	aCaps.iVersion = KHvVersion;
	aCaps.iArch = EHvArchVmx;
	aCaps.iMaxVcpus = KHvMaxVcpus;
	aCaps.iPhysBits = 39;
	aCaps.iIrqLines = KIoApicPins;
	}

DHvMachine* DVmxArch::NewMachine(TUint64 aRamBytes, TInt& aError)
	{
	aError = VmxProbe();
	if (aError != KErrNone) return NULL;
	DVmxMachine* m = new DVmxMachine;
	aError = m ? m->Construct(aRamBytes) : KErrNoMemory;
	if (aError != KErrNone) { delete m; m = NULL; }
	return m;
	}

// ---- the machine

TInt DVmxMachine::Construct(TUint64 aRamBytes)
	{
	const TInt n = THvEpt::PagesFor(aRamBytes);
	iPages = (SEptPage*)Kern::AllocZ(n * sizeof(SEptPage));
	if (!iPages || iPool.Alloc(n) != KErrNone || iBitmap.Alloc(1) != KErrNone) return KErrNoMemory;
	for (TInt i = 0; i < n; ++i) { iPages[i].iVa = (THvU64*)iPool.Va(i); iPages[i].iPa = iPool.Pa(i); }
	iEpt.Init(iPages, aRamBytes);
	NKern::LockSystem();
	for (TInt i = 0; i < 32 && iSlot < 0; ++i)
		if (!(VpidSlots & 1u << i)) { VpidSlots |= 1u << i; iSlot = i; }
	NKern::UnlockSystem();
	if (iSlot < 0) return KErrInUse;
	// the MSRs a guest reads and writes itself: what the VMCS or Enter switches. 1 = an exit
	TUint8* b = (TUint8*)iBitmap.Va(0);
	memset(b, 0xFF, 4096);
	static const TUint32 KBoth[] = { KMsrFsBase, KMsrGsBase, KMsrKernelGsBase, KMsrEfer, EMsrSysenterCs, EMsrSysenterEsp, EMsrSysenterEip, EMsrPat };
	static const TUint32 KRead[] = { KMsrStar, KMsrLstar, KMsrCstar, KMsrSfmask, KMsrTscAux, EMsrTsc };
	for (TUint i = 0; i < sizeof(KBoth) / 4; ++i)
		{
		const TUint32 m = KBoth[i], at = (m >> 31 ? 0x400 : 0) + (m >> 3 & 0x3FF);
		b[at] &= ~(1 << (m & 7)); b[at + 0x800] &= ~(1 << (m & 7));
		}
	for (TUint i = 0; i < sizeof(KRead) / 4; ++i) { const TUint32 m = KRead[i]; b[(m >> 31 ? 0x400 : 0) + (m >> 3 & 0x3FF)] &= ~(1 << (m & 7)); }
	iTscOffset = 0 - Tsc();
	iApic.Init(1);
	const TInt r = VmxUse();
	iOn = r == KErrNone;
	return r;
	}

DVmxMachine::~DVmxMachine()
	{
	if (iOn) VmxDrop();
	if (iSlot >= 0) { NKern::LockSystem(); VpidSlots &= ~(1u << iSlot); NKern::UnlockSystem(); }
	iBitmap.Free();
	iPool.Free();
	Kern::Free(iPages);
	}

TInt DVmxMachine::MapMemory(TUint64 aGpa, const TPhysAddr* aPages, TInt aNumPages, TUint aFlags)
	{
	if (!iMapped) { iMapped = TRUE; iRamBase = aGpa; }
	for (TInt i = 0; i < aNumPages; )
		{
		TInt n = 1;							// physically contiguous runs, for the 2 MB pages
		while (i + n < aNumPages && aPages[i + n] == aPages[i] + ((TPhysAddr)n << 12)) ++n;
		const TInt r = iEpt.Map(aGpa + ((TUint64)i << 12), aPages[i], (TUint64)n << 12, (aFlags & EHvMemReadOnly) != 0);
		if (r != KErrNone) return r;
		i += n;
		}
	return KErrNone;
	}

TInt DVmxMachine::NewVcpu(TInt aIndex, DHvVcpu*& aVcpu)
	{
	if (aIndex < 0 || aIndex >= KHvMaxVcpus) return KErrArgument;
	if (iVcpus[aIndex]) return KErrAlreadyExists;
	if (aIndex != iCount) return KErrArgument;
	DVmxVcpu* v = new DVmxVcpu(this, aIndex);
	const TInt r = v ? v->Construct() : KErrNoMemory;
	if (r != KErrNone) { delete v; return r; }
	iVcpus[aIndex] = v;
	iApic.Init(++iCount);					// (all vCPUs are made before the first Run)
	aVcpu = v;
	return KErrNone;
	}

void DVmxMachine::Notify(TUint32 aCpus, DVmxVcpu* aSelf)
	{
	for (TInt i = 0; i < KHvMaxVcpus && aCpus >> i; ++i)
		if ((aCpus & 1u << i) && iVcpus[i] && iVcpus[i] != aSelf) iVcpus[i]->Poke();
	}

TInt DVmxMachine::SetIrq(TUint aLine, TBool aLevel)
	{
	if (aLine >= (TUint)KIoApicPins) return KErrArgument;
	const TInt irq = __SPIN_LOCK_IRQSAVE(iLock);
	const TUint32 who = iApic.SetLine((TInt)aLine, aLevel != 0);
	__SPIN_UNLOCK_IRQRESTORE(iLock, irq);
	Notify(who, NULL);
	return KErrNone;
	}

// ---- a virtual processor

TInt DVmxVcpu::Construct()
	{
	iSerial = __atomic_add_fetch(&VcpuSerial, 1, __ATOMIC_SEQ_CST);
	if (iMem.Alloc(2) != KErrNone) return KErrNoMemory;
	iVmcsPa = iMem.Pa(0);
	*(TUint32*)iMem.Va(0) = Vmx.iRevision;
	iC = (SVmxCtx*)iMem.Va(1);
	iRflags = 2; iCr0 = KCr0Et; iRip = 0xFFF0; iStartPage = -1;
	iDr[6] = 0xFFFF0FF0; iDr[7] = 0x400;
	for (TUint i = 0; i < sizeof(iMtrrFix) / 8; ++i) iMtrrFix[i] = 0x0606060606060606ull;
	iMtrrDef = 0xC06;
	*(TUint16*)iC->iFx = 0x37F;								// FCW and MXCSR as after FNINIT
	*(TUint32*)(iC->iFx + 24) = 0x1F80;
	iStart = TRUE;
	_LIT(KName, "PheHvVcpu");
	return Kern::SemaphoreCreate(iSem, KName, 0);
	}

DVmxVcpu::~DVmxVcpu()
	{
	if (iC) Leave();
	if (iSem) iSem->Close(NULL);
	iMem.Free();
	}

// the start state. A processor with CR0.PE set begins with flat segments (code 10h, data 18h), in 64-bit mode when EFER.LME and CR0.PG are too
TInt DVmxVcpu::SetReg(TUint aReg, TUint64 aValue)
	{
	if (aReg < 16) { iC->iRegs[aReg] = aValue; return KErrNone; }
	switch (aReg)
		{
		case EHvX64Rip: iRip = aValue; iRipNew = TRUE; break;
		case EHvX64Rflags: iRflags = (aValue & 0x3F7FD7) | 2; iRflagsNew = TRUE; break;
		case EHvX64Cr0: if ((aValue & KCr0Pg) && !(aValue & KCr0Pe)) return KErrArgument; iCr0 = (aValue & 0xE005003F) | KCr0Et; iStart = TRUE; break;
		case EHvX64Cr3: iCr3 = aValue & 0x7FFFFFFFFFull; iStart = TRUE; break;
		case EHvX64Cr4: if (aValue & ~Vmx.iCr4Allowed) return KErrArgument; iCr4 = aValue; iStart = TRUE; break;
		case EHvX64Efer: if (aValue & ~(KEferSce | KEferLme | KEferLma | KEferNxe)) return KErrArgument; iEfer = aValue; iStart = TRUE; break;
		default: return KErrArgument;
		}
	return KErrNone;
	}

TInt DVmxVcpu::GetReg(TUint aReg, TUint64& aValue)
	{
	if (aReg < 16) { aValue = iC->iRegs[aReg]; return KErrNone; }
	switch (aReg)
		{
		case EHvX64Rip: aValue = iRip; break;
		case EHvX64Rflags: aValue = iRflags; break;
		case EHvX64Cr0: aValue = iCr0; break;
		case EHvX64Cr3: aValue = iCr3; break;
		case EHvX64Cr4: aValue = iCr4; break;
		case EHvX64Efer: aValue = iEfer; break;
		default: return KErrArgument;
		}
	return KErrNone;
	}

void DVmxVcpu::Poke()
	{
	const TInt cpu = __atomic_load_n(&iRunningCpu, __ATOMIC_SEQ_CST);
	if (cpu >= 0) send_resched_ipi(cpu);		// any physical interrupt ends the run
	if (__atomic_exchange_n(&iWaiting, 0, __ATOMIC_SEQ_CST)) Kern::SemaphoreSignal(*iSem);
	}

void DVmxVcpu::Put(TUint aField, TUint64 aV)
	{
	for (TInt i = 0; i < iPuts; ++i) if (iPut[i].iField == aField) { iPut[i].iValue = aV; return; }
	if (iPuts == KMaxPut) { Kern::Printf("[hv] too many changes"); return; }
	iPut[iPuts].iField = aField; iPut[iPuts++].iValue = aV;
	}

void DVmxVcpu::Skip(TInt aLength)
	{
	iRip += aLength;
	if (!Long()) iRip &= 0xFFFFFFFF;
	iRipNew = TRUE;
	if (iBlocked & (KBlockedBySti | KBlockedByMovSs)) { iBlocked &= ~(KBlockedBySti | KBlockedByMovSs); Put(EVmGuestInterruptibility, iBlocked); }
	}

void DVmxVcpu::Exception(TInt aVector, TInt aCode)
	{
	iEvent = KIntrValid | KIntrHardException | aVector | (aCode >= 0 && (iCr0 & KCr0Pe) ? KIntrHasCode : 0);		// (real mode has no error codes)
	iEventCode = aCode >= 0 ? aCode : 0;
	}

// ---- with interrupts off, the VMCS loaded

void DVmxVcpu::WriteHost(TInt aCpu)
	{
	STablePtr g, i;
	TUint16 tr;
	TUint64 cr0;
	__asm__ __volatile__("sgdt %0\n sidt %1\n str %2\n mov %3, cr0" : "=m"(g), "=m"(i), "=r"(tr), "=r"(cr0));
	const TUint64* d = (const TUint64*)(TLinAddr)(g.iBase + (tr & 0xFFF8));
	VmWrite(EVmHostTrBase, (d[0] >> 16 & 0xFFFFFF) | (d[0] >> 56 & 0xFF) << 24 | d[1] << 32);
	VmWrite(EVmHostTr, tr);
	VmWrite(EVmHostGdtrBase, g.iBase); VmWrite(EVmHostIdtrBase, i.iBase);
	VmWrite(EVmHostCr0, cr0); VmWrite(EVmHostCr4, Cr4());
	VmWrite(EVmHostCs, 0x08); VmWrite(EVmHostSs, 0x10); VmWrite(EVmHostDs, 0x10); VmWrite(EVmHostEs, 0x10); VmWrite(EVmHostFs, 0); VmWrite(EVmHostGs, 0);
	VmWrite(EVmHostFsBase, RdMsr(KMsrFsBase));
	VmWrite(EVmHostSysenterCs, 0); VmWrite(EVmHostSysenterEsp, 0); VmWrite(EVmHostSysenterEip, 0);
	VmWrite(EVmHostPat, RdMsr(EMsrPat)); VmWrite(EVmHostEfer, RdMsr(KMsrEfer));
	VmWrite(EVmHostRip, (TUint64)(TLinAddr)&VmxExitPoint);
	iHostCr3 = iHostGs = ~(TUint64)0;
	InvVpid(1, iVm->iSlot * KHvMaxVcpus + iIndex + 1);		// (it may have run here before, then elsewhere)
	iHostCpu = aCpu;
	}

void DVmxVcpu::WriteControls()
	{
	iProcNow = Vmx.iProc;
	VmWrite(EVmPinControls, Vmx.iPin); VmWrite(EVmProcControls, iProcNow); VmWrite(EVmProcControls2, Vmx.iProc2);
	VmWrite(EVmExitControls, Vmx.iExit);
	// #DB (the debug registers are not the real ones), #AC (an endless one would stop this processor), #MC (the kernel's)
	VmWrite(EVmExceptionBitmap, 1u << 1 | 1u << 17 | 1u << 18);
	VmWrite(EVmPageFaultMask, 0); VmWrite(EVmPageFaultMatch, 0); VmWrite(EVmCr3Targets, 0);
	VmWrite(EVmExitMsrStoreCount, 0); VmWrite(EVmExitMsrLoadCount, 0); VmWrite(EVmEntryMsrLoadCount, 0);
	VmWrite(EVmVpid, iVm->iSlot * KHvMaxVcpus + iIndex + 1);
	VmWrite(EVmEptp, iVm->iEpt.Pointer());
	VmWrite(EVmMsrBitmap, iVm->iBitmap.Pa(0));
	VmWrite(EVmTscOffset, iVm->iTscOffset);
	VmWrite(EVmLinkPointer, ~(TUint64)0);
	VmWrite(EVmCr0Mask, KCr0Ne | KCr0Cd | KCr0Nw);
	VmWrite(EVmCr4Mask, ~Vmx.iCr4Allowed);
	VmWrite(EVmEntryIntrInfo, 0);
	iTimerNow = ~(TUint64)0;
	}

void DVmxVcpu::WriteGuest()
	{
	const TBool prot = (iCr0 & KCr0Pe) != 0;
	if (!(iCr0 & KCr0Pg)) iEfer &= ~KEferLma; else if (iEfer & KEferLme) iEfer |= KEferLma;
	const TUint64 page = iStartPage < 0 ? 0 : iStartPage;
	iCsBase = prot ? 0 : page << 12; iCsAr = !prot ? 0x9B : Long() ? 0xA09B : 0xC09B;
	VmWrite(EVmGuestCs, prot ? 0x10 : page << 8); VmWrite(EVmGuestCsBase, iCsBase);
	VmWrite(EVmGuestCsLimit, prot ? 0xFFFFFFFF : 0xFFFF); VmWrite(EVmGuestCsAr, iCsAr);
	for (TInt i = 0; i < 6; ++i)				// es, (cs), ss, ds, fs, gs
		{
		if (i == 1) continue;
		VmWrite(EVmGuestEs + 2 * i, prot ? 0x18 : 0); VmWrite(EVmGuestEsBase + 2 * i, 0);
		VmWrite(EVmGuestEsLimit + 2 * i, prot ? 0xFFFFFFFF : 0xFFFF); VmWrite(EVmGuestEsAr + 2 * i, prot ? 0xC093 : 0x93);
		}
	VmWrite(EVmGuestLdtr, 0); VmWrite(EVmGuestLdtrBase, 0); VmWrite(EVmGuestLdtrLimit, 0xFFFF); VmWrite(EVmGuestLdtrAr, 0x82);
	VmWrite(EVmGuestTr, 0); VmWrite(EVmGuestTrBase, 0); VmWrite(EVmGuestTrLimit, 0xFFFF); VmWrite(EVmGuestTrAr, 0x8B);
	VmWrite(EVmGuestGdtrBase, 0); VmWrite(EVmGuestGdtrLimit, prot ? 0 : 0xFFFF);
	VmWrite(EVmGuestIdtrBase, 0); VmWrite(EVmGuestIdtrLimit, prot ? 0 : 0xFFFF);
	VmWrite(EVmCr0Shadow, iCr0); VmWrite(EVmGuestCr0, (iCr0 | KCr0Ne | KCr0Et) & ~(KCr0Cd | KCr0Nw));
	VmWrite(EVmCr4Shadow, iCr4); VmWrite(EVmGuestCr4, iCr4 | KCr4Vmxe);
	VmWrite(EVmGuestCr3, iCr3);
	VmWrite(EVmGuestEfer, iEfer); VmWrite(EVmGuestPat, 0x0007040600070406ull);
	VmWrite(EVmEntryControls, Vmx.iEntry | (Long() ? KEntryLong : 0));
	VmWrite(EVmGuestDr7, 0x400); VmWrite(EVmGuestDebugCtl, 0); VmWrite(EVmGuestPendingDebug, 0);
	VmWrite(EVmGuestSysenterCs, 0); VmWrite(EVmGuestSysenterEsp, 0); VmWrite(EVmGuestSysenterEip, 0);
	VmWrite(EVmGuestActivity, 0); VmWrite(EVmGuestInterruptibility, 0);
	iBlocked = 0;
	iRipNew = iRflagsNew = TRUE;
	iRsp = ~iC->iRegs[4];
	iStart = FALSE;
	}

// what this entry brings with it: an event that is due, else an NMI, else the APIC's interrupt. iLock held
void DVmxVcpu::Inject(TUint64 aNow)
	{
	TVApic& a = iVm->iApic;
	a.TimerPoll(iIndex, aNow);
	TUint32 proc = Vmx.iProc;
	const TInt v = a.Pending(iIndex);
	if (iEvent)
		{
		VmWrite(EVmEntryIntrInfo, iEvent);
		if (iEvent & KIntrHasCode) VmWrite(EVmEntryErrorCode, iEventCode);
		const TUint32 type = iEvent & KIntrTypeMask;
		if (type == KIntrSoftInterrupt || type == KIntrSoftException || type == KIntrPrivSoftException) VmWrite(EVmEntryInstrLen, iEventLength);
		iEvent = 0;
		if (v >= 0) proc |= KProcIntWindow;
		}
	else if (a.HasNmi(iIndex) && !(iBlocked & (KBlockedByNmi | KBlockedByMovSs | KBlockedBySti)))
		{
		a.TakeNmi(iIndex);
		VmWrite(EVmEntryIntrInfo, KIntrValid | KIntrNmi | 2);
		if (v >= 0) proc |= KProcIntWindow;
		}
	else if (v >= 0)
		{
		if ((iRflags & 0x200) && !(iBlocked & (KBlockedBySti | KBlockedByMovSs)))
			{
			a.Accept(iIndex, v);
			VmWrite(EVmEntryIntrInfo, KIntrValid | KIntrExternal | v);
			}
		else proc |= KProcIntWindow;
		}
	if (proc != iProcNow) { iProcNow = proc; VmWrite(EVmProcControls, proc); }
	// the run ends when the guest's timer is due
	const TUint64 next = a.TimerNext(iIndex);
	TUint64 t = 0xFFFFFFFF;
	if (next) t = next <= aNow ? 0 : Min((next - aNow) >> Vmx.iTimerShift, (TUint64)0xFFFFFFFF);
	if (t != iTimerNow) { iTimerNow = t; VmWrite(EVmPreemptionTimer, t); }
	}

DVmxVcpu::TWhy DVmxVcpu::Enter()
	{
	const TInt irq = NKern::DisableAllInterrupts();
	const TInt cpu = NKern::CurrentCpu();
	__atomic_store_n(&iRunningCpu, cpu, __ATOMIC_SEQ_CST);		// from here on Poke sends an IPI, which ends the run at once
	const TBool moved = iActiveCpu >= 0 && iActiveCpu != cpu;
	if (moved || __atomic_load_n(&iKick, __ATOMIC_SEQ_CST))
		{
		__atomic_store_n(&iRunningCpu, -1, __ATOMIC_SEQ_CST);
		NKern::RestoreInterrupts(irq);
		return moved ? EMoved : EAgain;
		}
	TBool ok = TRUE;
	if (Current[cpu] != this)
		{
		if (!iReady) ok = VmClear(iVmcsPa);			// (a new one)
		ok = ok && VmPtrLd(iVmcsPa);
		if (ok) { Current[cpu] = this; iActiveCpu = cpu; }
		}
	TInt failed = 1;
	if (ok)
		{
		if (!iReady) { WriteControls(); iReady = TRUE; }
		const TBool here = iHostCpu == cpu;					// the last run was on this processor
		if (!here) WriteHost(cpu);
		if (!(__atomic_fetch_or(&iVm->iEptCpus, 1u << cpu, __ATOMIC_SEQ_CST) & 1u << cpu)) InvEpt(1, iVm->iEpt.Pointer());
		if (iStart) WriteGuest();
		for (TInt i = 0; i < iPuts; ++i) VmWrite(iPut[i].iField, iPut[i].iValue);
		iPuts = 0;
		TUint64 cr3;
		__asm__ __volatile__("mov %0, cr3" : "=r"(cr3));
		if (cr3 != iHostCr3) { iHostCr3 = cr3; VmWrite(EVmHostCr3, cr3); }
		const TUint64 gs = RdMsr(KMsrGsBase);
		if (gs != iHostGs) { iHostGs = gs; VmWrite(EVmHostGsBase, gs); }
		if (!here || LastRun[cpu] != iSerial)				// (SWAPGS may have changed one elsewhere since it ran here)
			{
			LastRun[cpu] = iSerial;
			for (TInt i = 0; i < KMsrs; ++i) WrMsr(KMsrName[i], iMsrs[i]);		// (the kernel uses none of them)
			}
		__SPIN_LOCK(iVm->iLock);
		Inject(iVm->Now());
		__SPIN_UNLOCK(iVm->iLock);
		if (iRipNew) { iRipNew = FALSE; VmWrite(EVmGuestRip, iRip); }
		if (iRflagsNew) { iRflagsNew = FALSE; VmWrite(EVmGuestRflags, iRflags); }
		if (iC->iRegs[4] != iRsp) { iRsp = iC->iRegs[4]; VmWrite(EVmGuestRsp, iRsp); }
		STablePtr gdt, idt;
		__asm__ __volatile__("sgdt %0\n sidt %1" : "=m"(gdt), "=m"(idt));
		__asm__ __volatile__("fxsave64 [%0]\n fxrstor64 [%1]" : : "r"(iC->iHostFx), "r"(iC->iFx) : "memory");
		FlushL1();
		failed = VmxRun(iC, iLaunched);
		if (Vmx.iIbpb) WrMsr(EMsrPredCmd, 1);
		__asm__ __volatile__("fxsave64 [%0]\n fxrstor64 [%1]" : : "r"(iC->iFx), "r"(iC->iHostFx) : "memory");
		__asm__ __volatile__("lgdt %0\n lidt %1" : : "m"(gdt), "m"(idt));		// (an exit leaves both limits at FFFFh)
		}
	if (!failed)
		{
		iLaunched = TRUE;
		iMsrs[EMsrsKernelGs] = RdMsr(KMsrKernelGsBase);			// (SWAPGS changes it without an exit)
		iLast.iReason = (TUint32)VmRead(EVmExitReason);
		iRip = VmRead(EVmGuestRip);
		iRflags = VmRead(EVmGuestRflags);
		iC->iRegs[4] = iRsp = VmRead(EVmGuestRsp);
		iBlocked = (TUint32)VmRead(EVmGuestInterruptibility);
		const TUint32 vect = (TUint32)VmRead(EVmIdtInfo);
		if (vect & KIntrValid)					// the exit came while an event was being delivered: it is given again
			{
			iEvent = vect & ~(1u << 12);
			if (vect & KIntrHasCode) iEventCode = (TUint32)VmRead(EVmIdtErrorCode);
			iEventLength = (TUint32)VmRead(EVmExitInstrLen);
			if ((vect & KIntrTypeMask) == KIntrNmi) Put(EVmGuestInterruptibility, iBlocked &= ~KBlockedByNmi);
			}
		const TUint32 why = iLast.iReason;
		if (why != EExitExternal && why != EExitPreemptionTimer && why != EExitIntWindow)
			{
			iLast.iLength = (TUint32)VmRead(EVmExitInstrLen);
			iLast.iQual = VmRead(EVmExitQualification);
			iEfer = VmRead(EVmGuestEfer);
			if (why != EExitHlt && why != EExitWrmsr && why != EExitRdmsr && why != EExitCpuid)
				{
				iLast.iGpa = VmRead(EVmGuestPhysAddr);
				iLast.iIntr = (TUint32)VmRead(EVmExitIntrInfo); iLast.iIntrCode = (TUint32)VmRead(EVmExitIntrErrorCode);
				const TUint64 cr0 = VmRead(EVmGuestCr0), shadow = VmRead(EVmCr0Shadow), own = KCr0Ne | KCr0Cd | KCr0Nw;
				iCr0 = (cr0 & ~own) | (shadow & own);
				iCr3 = VmRead(EVmGuestCr3); iCr4 = VmRead(EVmGuestCr4) & ~KCr4Vmxe;
				iCsBase = VmRead(EVmGuestCsBase); iCsAr = (TUint32)VmRead(EVmGuestCsAr);
				}
			}
		// the kernel's own, which the exit has already taken from the processor
		if (why == EExitException && (iLast.iIntr & KIntrTypeMask) == KIntrNmi) __asm__ __volatile__("int 2");
		if (why == EExitMachineCheck || (why == EExitException && (iLast.iIntr & 0xFF) == 18)) __asm__ __volatile__("int 18");
		}
	else iLast.iReason = ok ? (TUint32)VmRead(EVmInstructionError) : 0;
	__atomic_store_n(&iRunningCpu, -1, __ATOMIC_SEQ_CST);
	NKern::RestoreInterrupts(irq);						// the interrupt that ended the run is taken here
	++iStats.iRuns;
	return failed ? ENotEntered : EExit;
	}

TBool DVmxVcpu::Release()
	{
	const TInt cpu = NKern::CurrentCpu();
	if (iActiveCpu != cpu) return FALSE;
	VmClear(iVmcsPa);
	iLaunched = FALSE;
	if (Current[cpu] == this) Current[cpu] = NULL;
	iActiveCpu = -1;
	return TRUE;
	}

void DVmxVcpu::Leave()
	{
	NKern::ThreadEnterCS();
	while (iActiveCpu >= 0)
		{
		const TUint32 old = NKern::ThreadSetCpuAffinity(NKern::CurrentThread(), iActiveCpu);
		const TInt irq = NKern::DisableAllInterrupts();
		Release();
		NKern::RestoreInterrupts(irq);
		NKern::ThreadSetCpuAffinity(NKern::CurrentThread(), old);
		}
	NKern::ThreadLeaveCS();
	}

// ---- between the runs

// wait until the guest has something to do: an interrupt, its timer, a kick, its start
void DVmxVcpu::Idle()
	{
	// the thread may come back on another processor: giving the VMCS back now is cheaper than later
	TInt irq = NKern::DisableAllInterrupts();
	Release();
	NKern::RestoreInterrupts(irq);
	__atomic_store_n(&iWaiting, 1, __ATOMIC_SEQ_CST);
	TInt ticks = 0;							// for ever
	TBool wait = !__atomic_load_n(&iKick, __ATOMIC_SEQ_CST);
	if (wait)
		{
		TVApic& a = iVm->iApic;
		irq = __SPIN_LOCK_IRQSAVE(iVm->iLock);
		const TUint64 now = iVm->Now();
		a.TimerPoll(iIndex, now);
		const TUint64 next = a.TimerNext(iIndex);
		const TVApic::TCpuState s = a.State(iIndex);
		if (s.iInit || s.iStart) wait = FALSE;
		else if (!s.iWait) wait = !a.HasNmi(iIndex) && !((iRflags & 0x200) && a.Pending(iIndex) >= 0);
		__SPIN_UNLOCK_IRQRESTORE(iVm->iLock, irq);
		if (wait && next)
			{
			const TUint64 us = next > now ? (next - now) / Max((TUint64)1, Vmx.iTscHz / 1000000) : 0;
			ticks = us > 1000000000 ? 0 : (TInt)(us / NKern::TickPeriod()) + 1;
			}
		}
	if (wait)
		{
		++iStats.iIdles;
		if (Kern::SemaphoreWait(*iSem, ticks) == KErrNone) return;		// Poke took iWaiting
		}
	if (!__atomic_exchange_n(&iWaiting, 0, __ATOMIC_SEQ_CST))
		Kern::SemaphoreWait(*iSem, 0);		// a Poke crossed: its signal is there or on its way
	}

// INIT, and then a start-up interrupt: real mode at the page it names
void DVmxVcpu::Start(TInt aPage)
	{
	memclr(iC->iRegs, sizeof(iC->iRegs));
	iC->iRegs[2] = 0x600;					// rdx: a processor of family 6
	iRip = 0; iRflags = 2; iCr0 = KCr0Et | KCr0Cd | KCr0Nw; iCr3 = iCr4 = iEfer = 0;
	iStartPage = aPage;
	iEvent = 0; iPuts = 0;
	iInsnWaits = FALSE; iPortWaits = 0; iCallWaits = FALSE;
	iStart = TRUE;
	}

TBool DVmxVcpu::Fail(THvExit& aExit, TUint64 aAddr)
	{
	aExit.iReason = EHvExitFail;
	aExit.iAddr = aAddr;
	aExit.iData = iLast.iReason | iLast.iQual << 32;
	return TRUE;
	}

// the guest's memory, as its monitor has it
TBool DVmxVcpu::Guest(TUint64 aGpa, TAny* aTo, TInt aLen)
	{
	if (!iVm->iRamLin || aGpa < iVm->iRamBase || iVm->iRamSize < (TUint64)aLen || aGpa - iVm->iRamBase > iVm->iRamSize - aLen) return FALSE;
	TInt gone = KErrGeneral;
	XTRAP(gone, XT_DEFAULT, kumemget(aTo, (TAny*)(iVm->iRamLin + (TLinAddr)(aGpa - iVm->iRamBase)), aLen));
	return gone == KErrNone;
	}

// the guest's own page tables: linear -> guest physical
TBool DVmxVcpu::Walk(TUint64 aLin, TUint64& aGpa)
	{
	if (!(iCr0 & KCr0Pg)) { aGpa = aLin & 0xFFFFFFFF; return TRUE; }
	if (!(iCr4 & KCr4Pae))
		{
		TUint32 e = 0;
		if (!Guest((iCr3 & 0xFFFFF000) + (aLin >> 22 & 0x3FF) * 4, &e, 4) || !(e & 1)) return FALSE;
		if ((e & 0x80) && (iCr4 & KCr4Pse)) { aGpa = (e & 0xFFC00000) | (TUint64)(e >> 13 & 0xFF) << 32 | (aLin & 0x3FFFFF); return TRUE; }
		if (!Guest((e & 0xFFFFF000) + (aLin >> 12 & 0x3FF) * 4, &e, 4) || !(e & 1)) return FALSE;
		aGpa = (e & 0xFFFFF000) | (aLin & 0xFFF);
		return TRUE;
		}
	TUint64 table = Long() ? iCr3 & 0xFFFFFFFFFF000ull : iCr3 & 0xFFFFFFE0;
	for (TInt shift = Long() ? 39 : 30; shift >= 12; shift -= 9)
		{
		TUint64 e = 0;
		const TUint64 index = shift == 30 && !Long() ? aLin >> 30 & 3 : aLin >> shift & 511;
		if (!Guest(table + index * 8, &e, 8) || !(e & 1)) return FALSE;
		if (shift == 12 || ((e & 0x80) && (shift == 21 || (shift == 30 && Long()))))
			{
			const TUint64 mask = ((TUint64)1 << shift) - 1;
			aGpa = (e & 0xFFFFFFFFFF000ull & ~mask) | (aLin & mask);
			return TRUE;
			}
		table = e & 0xFFFFFFFFFF000ull;
		}
	return FALSE;
	}

// the bytes at RIP; how many
TInt DVmxVcpu::Code(TUint8* aTo, TInt aLen)
	{
	TUint64 lin = Code64() ? iRip : (iCsBase + iRip) & 0xFFFFFFFF;
	TInt n = 0;
	while (n < aLen)
		{
		TUint64 gpa;
		const TInt part = Min(aLen - n, 0x1000 - (TInt)(lin & 0xFFF));
		if (!Walk(lin, gpa) || !Guest(gpa, aTo + n, part)) break;
		n += part; lin += part;
		}
	return n;
	}

// ---- device accesses

TBool DVmxVcpu::Mmio(THvExit& aExit)
	{
	const TUint64 q = iLast.iQual;
	if ((q & 4) || !(q & 0x80) || !(q & 0x100) || iEvent) return Fail(aExit, iLast.iGpa);		// a fetch, its page tables or its stack are no memory
	TUint8 code[15];
	memclr(code, sizeof(code));
	const TInt n = Code(code, sizeof(code));
	if (!iInsn.Decode(code, n, Code64() ? 8 : iCsAr & 0x4000 ? 4 : 2))
		{
		Kern::Printf("[hv] vCPU %d: an instruction this driver does not know at a device: %02x %02x %02x %02x %02x %02x %02x %02x (%d)", iIndex, code[0], code[1], code[2], code[3],
			code[4], code[5], code[6], code[7], n);
		return Fail(aExit, iLast.iGpa);
		}
	iInsnGpa = iLast.iGpa;
	Skip(iInsn.iLength);
	return iInsn.iOp == EInsnStore ? MmioWrite(aExit, iInsn.Source(iC->iRegs)) : MmioRead(aExit);
	}

TBool DVmxVcpu::MmioRead(THvExit& aExit)
	{
	const TUint64 a = iInsnGpa;
	TVApic& p = iVm->iApic;
	const TBool local = (a & ~(TUint64)0xFFF) == KApicGpa, io = (a & ~(TUint64)0xFFF) == KIoApicGpa;
	if (local || io)
		{
		++iStats.iMmioKernel;
		const TInt irq = __SPIN_LOCK_IRQSAVE(iVm->iLock);
		TUint32 v = local ? p.Read(iIndex, (TUint32)a & 0xFF0, iVm->Now()) : p.IoRead((TUint32)a & 0xFC);
		if (local && (p.Base(iIndex) & KApicBaseX2)) v = ~0u;
		__SPIN_UNLOCK_IRQRESTORE(iVm->iLock, irq);
		return MmioValue(aExit, v >> 8 * (a & 3));
		}
	++iStats.iMmioUser;
	iInsnWaits = TRUE;
	aExit.iReason = EHvExitMmio; aExit.iAddr = a; aExit.iData = 0; aExit.iSize = (TUint8)iInsn.iSize; aExit.iWrite = 0;
	return TRUE;
	}

TBool DVmxVcpu::MmioWrite(THvExit& aExit, TUint64 aV)
	{
	const TUint64 a = iInsnGpa;
	TVApic& p = iVm->iApic;
	const TBool local = (a & ~(TUint64)0xFFF) == KApicGpa, io = (a & ~(TUint64)0xFFF) == KIoApicGpa;
	if (local || io)
		{
		++iStats.iMmioKernel;
		TUint32 who = 0;
		const TInt irq = __SPIN_LOCK_IRQSAVE(iVm->iLock);
		if (io) who = p.IoWrite((TUint32)a & 0xFC, (TUint32)aV);
		else if (!(p.Base(iIndex) & KApicBaseX2)) who = p.Write(iIndex, (TUint32)a & 0xFF0, (TUint32)aV, iVm->Now());
		__SPIN_UNLOCK_IRQRESTORE(iVm->iLock, irq);
		iVm->Notify(who, this);
		return FALSE;
		}
	++iStats.iMmioUser;
	aExit.iReason = EHvExitMmio; aExit.iAddr = a; aExit.iData = aV; aExit.iSize = (TUint8)iInsn.iSize; aExit.iWrite = 1;
	return TRUE;
	}

TBool DVmxVcpu::MmioValue(THvExit& aExit, TUint64 aV)
	{
	TUint64* r = iC->iRegs;
	if (iInsn.iOp == EInsnLoad) { iInsn.PutLoad(r, aV); return FALSE; }
	if (iInsn.iOp == EInsnExchange) { const TUint64 out = iInsn.Source(r); iInsn.PutResult(r, THvInsn::Cut(aV, iInsn.iSize)); return MmioWrite(aExit, out); }
	THvU64 flags = iRflags;
	const TUint64 result = iInsn.Calc(aV, r, flags);
	iRflags = flags; iRflagsNew = TRUE;
	if (iInsn.iOp == EInsnCmp || iInsn.iOp == EInsnTest) return FALSE;
	if (iInsn.iToMemory) return MmioWrite(aExit, result);
	iInsn.PutResult(r, result);
	return FALSE;
	}

TBool DVmxVcpu::PortIo(THvExit& aExit)
	{
	const TUint64 q = iLast.iQual;
	const TUint port = (TUint)(q >> 16) & 0xFFFF;
	const TInt size = (TInt)(q & 7) + 1;
	if (q & 0x10) return Fail(aExit, port);				// INS, OUTS
	Skip(iLast.iLength);
	if (!(q & 8) && (port == 0x80 || port == 0xED)) return FALSE;		// the delay ports
	++iStats.iMmioUser;
	aExit.iReason = EHvExitPortIo; aExit.iAddr = port; aExit.iSize = (TUint8)size;
	aExit.iWrite = !(q & 8);
	aExit.iData = aExit.iWrite ? THvInsn::Cut(iC->iRegs[0], size) : 0;
	if (!aExit.iWrite) iPortWaits = size;
	return TRUE;
	}

// ---- registers

// MOV to CR0 that changes a bit the host owns (NE, CD, NW), perhaps others with it. FALSE: a general protection fault
TBool DVmxVcpu::SetCr0(TUint64 aV)
	{
	if (((aV & KCr0Pg) && !(aV & KCr0Pe)) || ((aV & KCr0Nw) && !(aV & KCr0Cd)) || aV >> 32) return FALSE;
	const TBool paging = (aV & KCr0Pg) != 0, was = (iCr0 & KCr0Pg) != 0;
	if (paging && !was)
		{
		if (iEfer & KEferLme)
			{
			if (!(iCr4 & KCr4Pae)) return FALSE;
			iEfer |= KEferLma;
			}
		else if (iCr4 & KCr4Pae)
			for (TInt i = 0; i < 4; ++i)
				{
				TUint64 e;
				if (!Guest((iCr3 & 0xFFFFFFE0) + 8 * i, &e, 8)) return FALSE;
				Put(EVmGuestPdpte0 + 2 * i, e);
				}
		}
	if (!paging) iEfer &= ~KEferLma;
	if (paging != was) { Put(EVmGuestEfer, iEfer); Put(EVmEntryControls, Vmx.iEntry | (Long() ? KEntryLong : 0)); }
	iCr0 = aV | KCr0Et;
	Put(EVmCr0Shadow, iCr0);
	Put(EVmGuestCr0, (iCr0 | KCr0Ne) & ~(KCr0Cd | KCr0Nw));
	return TRUE;
	}

TBool DVmxVcpu::CrAccess()				// FALSE: not known
	{
	++iStats.iSysregs;
	const TUint64 q = iLast.iQual;
	const TInt cr = (TInt)(q & 15), type = (TInt)(q >> 4 & 3);
	TUint64& r = iC->iRegs[q >> 8 & 15];
	if (type > 1) return FALSE;
	if (cr == 8)
		{
		const TInt irq = __SPIN_LOCK_IRQSAVE(iVm->iLock);
		if (type) r = iVm->iApic.Tpr(iIndex) >> 4; else iVm->iApic.Write(iIndex, 0x80, (TUint32)(r & 15) << 4, 0);
		__SPIN_UNLOCK_IRQRESTORE(iVm->iLock, irq);
		}
	else if (type) return FALSE;
	else if (cr == 0) { if (!SetCr0(r)) { Exception(13, 0); return TRUE; } }
	else if (cr == 4) { Exception(13, 0); return TRUE; }			// (only a bit it may not have gets here)
	else return FALSE;
	Skip(iLast.iLength);
	return TRUE;
	}

void DVmxVcpu::DrAccess()
	{
	++iStats.iSysregs;
	const TUint64 q = iLast.iQual;
	TInt n = (TInt)(q & 7);
	if (n == 4 || n == 5) n += 2;
	TUint64& r = iC->iRegs[q >> 8 & 15];
	if (q & 0x10) r = iDr[n];
	else iDr[n] = n == 6 ? (r & 0xE00F) | 0xFFFF0FF0 : n == 7 ? (r & 0xFFFF2BFF) | 0x400 : r;
	Skip(iLast.iLength);
	}

TBool DVmxVcpu::ReadMsr(TUint32 aMsr, TUint64& aV)
	{
	TVApic& a = iVm->iApic;
	if (aMsr >= EMsrX2Apic && aMsr <= EMsrX2ApicLast)
		{
		const TInt irq = __SPIN_LOCK_IRQSAVE(iVm->iLock);
		THvU64 v = 0;
		const TBool ok = a.ReadMsr(iIndex, aMsr, iVm->Now(), v);
		__SPIN_UNLOCK_IRQRESTORE(iVm->iLock, irq);
		aV = v;
		return ok;
		}
	switch (aMsr)
		{
		case EMsrApicBase: aV = a.Base(iIndex); return TRUE;
		case EMsrTscDeadline: aV = a.TscDeadline(iIndex); return TRUE;
		case EMsrFeatureControl: aV = 1; return TRUE;				// locked, no VT-x in here
		case EMsrPlatformId: case EMsrMcgCap: case EMsrMcgStatus: aV = 0; return TRUE;
		case EMsrBiosSignId: aV = RdMsr(EMsrBiosSignId); return TRUE;
		case EMsrMiscEnable: aV = 1 | 1 << 11 | 1 << 12; return TRUE;		// fast strings; no branch trace, no PEBS
		case EMsrMtrrCap: aV = 1 << 8 | 1 << 10; return TRUE;			// the fixed ranges and write combining, no variable ones
		case EMsrMtrrDefType: aV = iMtrrDef; return TRUE;
		case EMsrMtrrFix64k: aV = iMtrrFix[0]; return TRUE;
		case EMsrMtrrFix16k: case EMsrMtrrFix16k + 1: aV = iMtrrFix[1 + aMsr - EMsrMtrrFix16k]; return TRUE;
		default:
			if (aMsr >= EMsrMtrrFix4k && aMsr < EMsrMtrrFix4k + 8) { aV = iMtrrFix[3 + aMsr - EMsrMtrrFix4k]; return TRUE; }
			return FALSE;
		}
	}

TBool DVmxVcpu::WriteMsr(TUint32 aMsr, TUint64 aV)
	{
	TVApic& a = iVm->iApic;
	if (aMsr == EMsrTscDeadline || aMsr == EMsrApicBase || (aMsr >= EMsrX2Apic && aMsr <= EMsrX2ApicLast))
		{
		THvU32 who = 0;
		TBool ok = TRUE;
		const TInt irq = __SPIN_LOCK_IRQSAVE(iVm->iLock);
		if (aMsr == EMsrTscDeadline) a.SetTscDeadline(iIndex, aV);
		else if (aMsr == EMsrApicBase) ok = a.SetBase(iIndex, aV);
		else ok = a.WriteMsr(iIndex, aMsr, aV, iVm->Now(), who);
		__SPIN_UNLOCK_IRQRESTORE(iVm->iLock, irq);
		iVm->Notify(who, this);
		return ok;
		}
	for (TInt i = 0; i < EMsrsKernelGs; ++i)
		if (aMsr == KMsrName[i])
			{
			if ((i == EMsrsLstar || i == EMsrsCstar) && (TInt64)(aV << 16) >> 16 != (TInt64)aV) return FALSE;		// (not canonical: loading it would fault here)
			if ((i == EMsrsTscAux || i == EMsrsSfmask) && aV >> 32) return FALSE;
			iMsrs[i] = aV;
			for (TInt c = 0; c < KMaxCpus; ++c)		// loaded with the next entry, wherever that is
				{
				TUint32 me = iSerial;
				__atomic_compare_exchange_n(&LastRun[c], &me, 0, FALSE, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
				}
			return TRUE;
			}
	switch (aMsr)
		{
		case EMsrTsc: case EMsrBiosSignId: case EMsrMiscEnable: case EMsrMcgStatus: return TRUE;		// (no effect)
		case EMsrMtrrDefType: iMtrrDef = aV & 0xCFF; return TRUE;
		case EMsrMtrrFix64k: iMtrrFix[0] = aV; return TRUE;
		case EMsrMtrrFix16k: case EMsrMtrrFix16k + 1: iMtrrFix[1 + aMsr - EMsrMtrrFix16k] = aV; return TRUE;
		default:
			if (aMsr >= EMsrMtrrFix4k && aMsr < EMsrMtrrFix4k + 8) { iMtrrFix[3 + aMsr - EMsrMtrrFix4k] = aV; return TRUE; }
			return FALSE;
		}
	}

TBool DVmxVcpu::Msr(TBool aWrite)
	{
	++iStats.iSysregs;
	TUint64* r = iC->iRegs;
	const TUint32 m = (TUint32)r[1];
	TUint64 v = (TUint32)r[0] | r[2] << 32;
	const TBool ok = aWrite ? WriteMsr(m, v) : ReadMsr(m, v);
	if (!ok)
		{
		if (++iOdd <= 20) Kern::Printf("[hv] vCPU %d: %s MSR %x refused (rip %08x%08x)", iIndex, aWrite ? "WRMSR to" : "RDMSR of", m, (TUint32)(iRip >> 32), (TUint32)iRip);
		Exception(13, 0);
		return FALSE;
		}
	if (!aWrite) { r[0] = (TUint32)v; r[2] = v >> 32; }
	Skip(iLast.iLength);
	return FALSE;
	}

TBool DVmxVcpu::Exit(THvExit& aExit)
	{
	TUint64* r = iC->iRegs;
	switch (iLast.iReason)
		{
		case EExitExternal: ++iStats.iIrqExits; return FALSE;
		case EExitPreemptionTimer: case EExitIntWindow: case EExitNmiWindow: case EExitMachineCheck: return FALSE;
		case EExitCpuid:
			{
			const TUint32 leaf = HvCpuidLeaf((TUint32)r[0]), sub = (TUint32)r[1];
			THvCpuid c;
			CpuId(leaf, sub, c);
			const THvCpuidInfo i = { iIndex, iVm->iCount, Vmx.iTscHz, Vmx.iInvpcid != 0, 39 };
			HvCpuid(leaf, sub, i, c);
			r[0] = c.iA; r[3] = c.iB; r[1] = c.iC; r[2] = c.iD;
			Skip(iLast.iLength);
			return FALSE;
			}
		case EExitHlt: Skip(iLast.iLength); Idle(); return FALSE;
		case EExitRdmsr: return Msr(FALSE);
		case EExitWrmsr: return Msr(TRUE);
		case EExitCrAccess: return CrAccess() ? FALSE : Fail(aExit, 0);
		case EExitDrAccess: DrAccess(); return FALSE;
		case EExitIo: return PortIo(aExit);
		case EExitEptViolation: return Mmio(aExit);
		case EExitVmcall:
			if ((iCsAr >> 5 & 3) == 3) break;
			Skip(iLast.iLength);
			iCallWaits = TRUE;
			aExit.iReason = EHvExitUnknownCall; aExit.iAddr = r[0]; aExit.iData = r[3];
			return TRUE;
		case EExitWbinvd: case EExitInvd: Skip(iLast.iLength); return FALSE;
		case EExitRdpmc: Exception(13, 0); return FALSE;
		case EExitException:
			{
			const TInt vector = iLast.iIntr & 0xFF;
			if ((iLast.iIntr & KIntrTypeMask) == KIntrNmi || vector == 18) return FALSE;
			if (vector == 1) { iDr[6] = 0xFFFF0FF0 | (iLast.iQual & 0xE00F); iDr[7] &= ~(TUint64)0x2000; }
			iEvent = iLast.iIntr & (KIntrValid | KIntrTypeMask | KIntrHasCode | 0xFF);
			iEventCode = iLast.iIntrCode; iEventLength = iLast.iLength;
			return FALSE;
			}
		case EExitGetsec: case EExitMwait: case EExitMonitor: case EExitXsetbv: case EExitInvept: case EExitInvvpid: break;
		default:
			if (iLast.iReason > EExitVmcall && iLast.iReason <= EExitVmxon) break;			// the VMX instructions
			return Fail(aExit, iLast.iReason == EExitTripleFault ? 0 : iLast.iGpa);
		}
	Exception(6, -1);
	return FALSE;
	}

TInt DVmxVcpu::Run(THvExit& aExit)
	{
	aExit.iVcpu = iIndex;
	if (iPortWaits)
		{
		if (iPortWaits == 4) iC->iRegs[0] = (TUint32)aExit.iData; else THvInsn::Put(iC->iRegs[0], aExit.iData, iPortWaits);
		iPortWaits = 0;
		}
	if (iCallWaits) { iCallWaits = FALSE; iC->iRegs[0] = aExit.iData; }
	TBool out = FALSE;
	if (iInsnWaits) { iInsnWaits = FALSE; out = MmioValue(aExit, aExit.iData); }
	while (!out)
		{
		if (__atomic_exchange_n(&iKick, 0, __ATOMIC_SEQ_CST)) { aExit.iReason = EHvExitKicked; break; }
		TVApic& a = iVm->iApic;
		const TVApic::TCpuState s = a.State(iIndex);
		if (s.iInit || s.iWait)
			{
			TInt page = -1;
			const TInt irq = __SPIN_LOCK_IRQSAVE(iVm->iLock);
			a.TakeInit(iIndex);
			const TBool go = a.TakeStart(iIndex, page);
			__SPIN_UNLOCK_IRQRESTORE(iVm->iLock, irq);
			if (!go) { Idle(); continue; }
			Start(page);
			}
		switch (Enter())
			{
			case EExit: out = Exit(aExit); break;
			case EAgain: break;
			case EMoved: Leave(); break;
			default:
				Kern::Printf("[hv] vCPU %d: the processor refuses the guest: error %d", iIndex, iLast.iReason);
				iLast.iQual = 0;
				out = Fail(aExit, 0);
			}
		}
	aExit.iPc = iRip;
	return KErrNone;
	}

// ---- the driver

class DHvVmxDevice : public DPhysicalDevice
	{
public:
	DHvVmxDevice() { iVersion = TVersion(KHvVersion, 0, 0); }
	~DHvVmxDevice() { if (VmxLock) VmxLock->Close(NULL); }			// (no channel is left, so no machine: VT-x is off)
	TInt Install()
		{
		_LIT(KLock, "PheHvVmx");
		const TInt r = Kern::MutexCreate(VmxLock, KLock, KMutexOrdGeneral1);
		_LIT(KName, "PheHv.Vmx");
		return r == KErrNone ? SetName(&KName) : r;
		}
	void GetCaps(TDes8& aDes) const { TPckgBuf<TVersion> b(iVersion); Kern::InfoCopy(aDes, b); }
	TInt Create(DBase*& aChannel, TInt, const TDesC8*, const TVersion&) { aChannel = new DVmxArch; return aChannel ? KErrNone : KErrNoMemory; }
	TInt Validate(TInt, const TDesC8*, const TVersion&) { return VmxProbe(); }
	};

DECLARE_STANDARD_PDD() { return new DHvVmxDevice; }
