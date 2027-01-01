// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0
// selftest.cpp -- phehvtest.ldd, the test of the VT-x back end (phevmm --selftest; not in a normal image), loaded in place of
// phehv.ldd: runs selftest_guest.S on 1 and on 2 vCPUs straight through phehv_arch.h, with no monitor program. It checks device and port exits, CPUID, the APIC's timer,
// FP state, the start of a second processor, interrupts between vCPUs and that a guest that never exits loses its processor at the end of its timeslice.
// "[hv] SELFTEST PASS" in the kernel's log at the end.
// Provenance: derived: new code (Phorepoc).
#include "phehv_arch.h"
#include <platform.h>

extern "C" const TUint8 hv_guest1_start[], hv_guest1_end[];
static void kputs(const char* s) { Kern::Printf("%s", s); }
static DHvArch* Arch;

const TInt KRam = 0x100000;
const TUint64 KGpa = 0, KStart = 0x10000, KTables = 0x1000;
static DHvVcpu* Vcpus[2];
static volatile TInt Ended, Hog, Hogged, HogMark, HogSpan, Pin, LastCpu;
static char Line[160]; static TInt LineLen;
static TInt Passes, Fails;

static TInt IrqMark, IrqSpan;
static TInt IrqExits() { THvStats s; Vcpus[0]->Stats(s); return (TInt)s.iIrqExits; }

static void Char(char c)
	{
	if (c != '\n' && LineLen < (TInt)sizeof(Line) - 2) { Line[LineLen++] = c; return; }
	Line[LineLen] = 0;
	TInt ok = 0, bad = 0;
	for (TInt i = 0; i + 3 <= LineLen; ++i)
		{
		if (Line[i] == ' ' && Line[i+1] == 'O' && Line[i+2] == 'K') ok = 1;
		if (Line[i] == 'F' && Line[i+1] == 'A' && Line[i+2] == 'I' && Line[i+3] == 'L') bad = 1;
		}
	Passes += ok; Fails += bad;
	// with one vCPU, the guest spins 250 ms with no exit of its own between these two lines
	if (LineLen > 5 && Line[3] == 'F' && Line[4] == 'P') { HogMark = Hogged; IrqMark = IrqExits(); }
	if (LineLen > 5 && Line[3] == 'D' && Line[4] == 'O') { HogSpan = Hogged - HogMark; IrqSpan = IrqExits() - IrqMark; }
	kputs(Line);
	LineLen = 0;
	}

// 10 ms: shares a CPU with the threads of its own priority (kernel threads have no timeslice of their own)
// with Pin the guest and the hog share the last CPU, which has no system tick (CPU 0 has): only the timeslice timer
// can take the CPU from a guest that does not exit
static void Slice() { if (Pin) NKern::ThreadSetCpuAffinity(NKern::CurrentThread(), LastCpu); NKern::ThreadSetTimeslice(NKern::CurrentThread(), NKern::TimesliceTicks(10000)); }

static TInt VcpuThread(TAny* aVcpu)
	{
	DHvVcpu* v = (DHvVcpu*)aVcpu;
	Slice();
	THvExit e;
	memclr(&e, sizeof(e));
	for (;;)
		{
		v->Run(e);
		if (e.iReason == EHvExitMmio)
			{
			if (e.iWrite) { if (e.iAddr == 0x09000000) Char((char)e.iData); }
			else e.iData = e.iAddr == 0x09000018 ? 0xCAFE : e.iAddr == 0x09000020 ? 0x80 : 0;
			continue;
			}
		if (e.iReason == EHvExitPortIo)
			{
			if (e.iWrite) { if (e.iAddr == 0x3F8) Char((char)e.iData); }
			else e.iData = e.iAddr == 0x5005 ? 0x5A : 0xFF;
			continue;
			}
		if (e.iReason == EHvExitUnknownCall && e.iAddr == 2 && e.iData == 0x1000) { e.iData = 0x1234; continue; }
		if (e.iReason == EHvExitUnknownCall && e.iAddr == 3)			// the guest goes on on another processor; FFFFh: as before
			{
			NKern::ThreadSetCpuAffinity(NKern::CurrentThread(), e.iData != 0xFFFF ? (TUint32)(e.iData % NKern::NumberOfCpus()) : Pin ? (TUint32)LastCpu : KCpuAffinityAny);
			continue;
			}
		if (e.iReason == EHvExitKicked) { if (Ended) break; continue; }
		if (e.iReason != EHvExitUnknownCall || e.iAddr != 1)
			{
			Kern::Printf("[hv] vCPU %d: exit %d addr %x data %x/%x pc %x", e.iVcpu, e.iReason, (TUint32)e.iAddr, (TUint32)e.iData, (TUint32)(e.iData >> 32), (TUint32)e.iPc);
			++Fails;
			}
		break;
		}
	THvStats s;
	v->Stats(s);
	Kern::Printf("[hv] vCPU %d: runs %d irq %d apic %d device %d idle %d registers %d", e.iVcpu,
		(TInt)s.iRuns, (TInt)s.iIrqExits, (TInt)s.iMmioKernel, (TInt)s.iMmioUser, (TInt)s.iIdles, (TInt)s.iSysregs);
	__atomic_add_fetch(&Ended, 1, __ATOMIC_SEQ_CST);
	for (TInt i = 0; i < 2; ++i) if (Vcpus[i] && Vcpus[i] != v) Vcpus[i]->Kick();
	Kern::Exit(0);
	return 0;
	}

// competes with the vCPUs for every CPU: their timeslices have to end
static TInt HogThread(TAny*) { Slice(); while (!Hog) ++Hogged; __atomic_add_fetch(&Ended, 1, __ATOMIC_SEQ_CST); Kern::Exit(0); return 0; }

static TInt Start(TThreadFunction aFn, TAny* aArg, const TDesC& aName)
	{
	SThreadCreateInfo i;
	memclr(&i, sizeof(i));
	i.iType = EThreadSupervisor; i.iFunction = aFn; i.iPtr = aArg; i.iSupervisorStackSize = 0x2000;
	i.iInitialThreadPriority = 12; i.iName.Set(aName); i.iTotalSize = sizeof(i);
	TInt r = Kern::ThreadCreate(i);
	if (r == KErrNone) Kern::ThreadResume(*(DThread*)i.iHandle);
	return r;
	}

static TInt One(TInt aCpus, TLinAddr aRam, TPhysAddr* aPages)
	{
	TInt r;
	DHvMachine* m = Arch->NewMachine(KRam, r);
	if (!m) return r;
	memclr((TAny*)aRam, KRam);
	memcpy((TAny*)(aRam + KStart), hv_guest1_start, hv_guest1_end - hv_guest1_start);
	TUint64* t = (TUint64*)(aRam + KTables);					// 4 GB one to one, in 2 MB pages
	t[0] = (KTables + 0x1000) | 3;
	for (TInt i = 0; i < 4; ++i) t[512 + i] = (KTables + 0x2000 + (i << 12)) | 3;
	for (TUint64 i = 0; i < 2048; ++i) t[1024 + i] = i << 21 | 0x83;
	r = m->MapMemory(KGpa, aPages, KRam >> 12, 0);
	m->SyncMemory(aRam, KRam);
	Vcpus[0] = Vcpus[1] = NULL;
	for (TInt i = 0; i < aCpus && r == KErrNone; ++i) r = m->NewVcpu(i, Vcpus[i]);
	if (r == KErrNone)
		{
		static const struct { TUint iReg; TUint64 iValue; } KInit[] = { { EHvX64Rip, KStart }, { EHvX64Rax + 4, 0x90000 }, { EHvX64Cr0, 0x80000033 }, { EHvX64Cr3, KTables },
			{ EHvX64Cr4, 0x620 }, { EHvX64Efer, 0x500 } };
		for (TUint i = 0; i < sizeof(KInit) / sizeof(KInit[0]); ++i) r |= Vcpus[0]->SetReg(KInit[i].iReg, KInit[i].iValue);
		Ended = 0; Hog = 0; Pin = aCpus == 1;
		_LIT(KV0, "hv0"); _LIT(KV1, "hv1"); 
		for (TInt i = 0; i < 5; ++i) { TBuf<8> n; n.Append('h'); n.Append((TText)('0' + i)); n.Append((TText)('0' + aCpus)); r |= Start(&HogThread, NULL, n); }
		Start(&VcpuThread, Vcpus[0], KV0);
		if (aCpus > 1) Start(&VcpuThread, Vcpus[1], KV1);
		TInt t = 0;
		for (; Ended < aCpus && t < 400; ++t) NKern::Sleep(50);
		Hog = 1;
		for (TInt k = 0; Ended < aCpus + 5 && k < 40; ++k) NKern::Sleep(50);
		if (Ended != aCpus + 5) { Kern::Printf("[hv] only %d threads ended", Ended); r = KErrTimedOut; }
		}
	if (r == KErrNone)
		{
		for (TInt i = 0; i < aCpus; ++i) delete Vcpus[i];
		delete m;
		}
	return r;
	}

static TInt Test()
	{
	THvCaps c;
	Arch->Caps(c);
	Kern::Printf("[hv] caps: arch %d vcpus %d physbits %d lines %d", c.iArch, c.iMaxVcpus, c.iPhysBits, c.iIrqLines);
	Passes = Fails = LineLen = 0;
	TAny* mem = Kern::AllocZ(KRam + 0x1000);
	TPhysAddr* pages = (TPhysAddr*)Kern::Alloc((KRam >> 12) * sizeof(TPhysAddr));
	if (!mem || !pages) { Kern::Free(mem); Kern::Free(pages); return KErrNoMemory; }
	LastCpu = NKern::NumberOfCpus() - 1;
	// this thread's wake-ups stay off the last CPU
	const TUint32 old = NKern::ThreadSetCpuAffinity(NKern::CurrentThread(), LastCpu > 1 ? 1 : 0);
	const TLinAddr ram = ((TLinAddr)mem + 0xFFF) & ~(TLinAddr)0xFFF;
	for (TInt i = 0; i < (KRam >> 12); ++i) pages[i] = Epoc::LinearToPhysical(ram + (i << 12));
	const TInt r1 = One(1, ram, pages), p1 = Passes;
	const TInt span = HogSpan, irqs = IrqSpan;
	Kern::Printf("[hv] a thread on the guest's CPU ran %d loops while the guest spun, which %d interrupts stopped", span, irqs);
	const TInt r2 = One(2, ram, pages);
	Kern::Printf("[hv] one vCPU: %d, %d checks; two vCPUs: %d, %d checks; failures %d", r1, p1, r2, Passes - p1, Fails);
	NKern::ThreadSetCpuAffinity(NKern::CurrentThread(), old);
	const TBool ok = r1 == 0 && r2 == 0 && p1 == 7 && Passes == 15 && span > 0 && irqs >= 2 && !Fails;
	kputs(ok ? "[hv] SELFTEST PASS" : "[hv] SELFTEST BAD");
	// (threads that did not end may still use the memory)
	if (r1 != KErrTimedOut && r2 != KErrTimedOut) { Kern::Free(mem); Kern::Free(pages); }
	return ok ? KErrNone : KErrGeneral;
	}

static TInt Run()
	{
	static TUint32 busy;		// (its state is static; after a run that hung it stays busy)
	if (__atomic_exchange_n(&busy, 1, __ATOMIC_SEQ_CST)) return KErrInUse;
	const TInt r = Test();
	if (Ended == 0 || Ended >= 6 || r != KErrGeneral) __atomic_store_n(&busy, 0, __ATOMIC_SEQ_CST);
	return r;
	}

class DHvTestChannel : public DLogicalChannelBase
	{
public:
	TInt DoCreate(TInt, const TDesC8*, const TVersion&)
		{ return Kern::CurrentThreadHasCapability(ECapabilityWriteDeviceData, __PLATSEC_DIAGNOSTIC_STRING("Checked by PheHvTest")) ? KErrNone : KErrPermissionDenied; }
	TInt Request(TInt, TAny*, TAny*)
		{
		NKern::ThreadEnterCS();
		Arch = (DHvArch*)iPdd;
		const TInt r = Run();
		NKern::ThreadLeaveCS();
		return r;
		}
	};

class DHvTestDevice : public DLogicalDevice
	{
public:
	DHvTestDevice() { iVersion = TVersion(KHvVersion, 0, 0); iParseMask = KDeviceAllowPhysicalDevice; }
	TInt Install() { return SetName(&KPheHvName); }
	void GetCaps(TDes8& aDes) const { TPckgBuf<TVersion> b(iVersion); Kern::InfoCopy(aDes, b); }
	TInt Create(DLogicalChannelBase*& aChannel) { aChannel = new DHvTestChannel; return aChannel ? KErrNone : KErrNoMemory; }
	};

DECLARE_STANDARD_LDD() { return new DHvTestDevice; }
