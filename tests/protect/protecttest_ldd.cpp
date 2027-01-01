// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0
// protecttest_ldd.cpp -- the kernel's side of protecttest.exe: does on purpose what the kernel must never do by mistake (xk_protect.cpp).
// Not in an image: a program that reaches this driver owns the machine.
// Provenance: derived: new code (Phorepoc).
#include <kernel/kern_priv.h>
#include "protecttest.h"

class DProtectChannel : public DLogicalChannelBase
	{
public:
	TInt DoCreate(TInt, const TDesC8*, const TVersion&)		{ return KErrNone; }
	TInt Request(TInt aReqNo, TAny* a1, TAny* a2);
	};

class DProtectDevice : public DLogicalDevice
	{
public:
	DProtectDevice()										{ iVersion = TVersion(1, 0, 0); iParseMask = 0; iUnitsMask = 0; }
	TInt Install()											{ return SetName(&KProtectTestName); }
	void GetCaps(TDes8&) const								{}
	TInt Create(DLogicalChannelBase*& aChannel)				{ aChannel = new DProtectChannel; return aChannel ? KErrNone : KErrNoMemory; }
	};
DECLARE_STANDARD_LDD() { return new DProtectDevice; }

enum { ESetCr0, ESetCr4 };
static void Each(TInt aWhat, TUint64 aSet, TUint64 aClear)
	{
	const TUint32 old = NKern::ThreadSetCpuAffinity(NKern::CurrentThread(), 0);
	for (TInt i = 0; i < NKern::NumberOfCpus(); ++i)
		{
		NKern::ThreadSetCpuAffinity(NKern::CurrentThread(), i);
		const TInt irq = NKern::DisableAllInterrupts();
		TUint64 v;
		if (aWhat == ESetCr0)
			{
			__asm__ __volatile__("mov %0, cr0" : "=r"(v));
			v = (v | aSet) & ~aClear;
			__asm__ __volatile__("mov cr0, %0" : : "r"(v) : "memory");
			}
		else
			{
			__asm__ __volatile__("mov %0, cr4" : "=r"(v));
			v = (v | aSet) & ~aClear;
			__asm__ __volatile__("mov cr4, %0" : : "r"(v) : "memory");
			}
		NKern::RestoreInterrupts(irq);
		}
	NKern::ThreadSetCpuAffinity(NKern::CurrentThread(), old);
	}

static __attribute__((noinline)) TInt Deep(TInt aLeft)
	{
	volatile TUint8 big[512];
	big[aLeft & 511] = (TUint8)aLeft;
	return aLeft ? Deep(aLeft - 1) + big[aLeft & 511] : 0;
	}

TInt DProtectChannel::Request(TInt aReqNo, TAny* a1, TAny* a2)
	{
	TInt r = KErrNone;
	switch (aReqNo)
		{
	case EProtectRegs:
		{
		TProtectRegs g;
		const TUint32 old = NKern::ThreadSetCpuAffinity(NKern::CurrentThread(), (TUint32)(TLinAddr)a2);
		__asm__ __volatile__("mov %0, cr0" : "=r"(g.iCr0));
		__asm__ __volatile__("mov %0, cr4" : "=r"(g.iCr4));
		TUint32 a = 7, b, c = 0, d;
		__asm__ __volatile__("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
		g.iCpuid7 = b | (TUint64)c << 32;
		__asm__ __volatile__("rdmsr" : "=a"(a), "=d"(d) : "c"(0xC0000080u));
		g.iEfer = a | (TUint64)d << 32;
		NKern::ThreadSetCpuAffinity(NKern::CurrentThread(), old);
		kumemput(a1, &g, sizeof(g));
		return KErrNone;
		}
	case EProtectWriteKernel:
		{
		volatile TUint8* const p = (volatile TUint8*)(TLinAddr)&Kern::Printf;			// (reads through the import: the function itself)
		const TUint8 was = *p;
		XTRAP(r, XT_DEFAULT, *p = was);
		return r;
		}
	case EProtectRunUser:
		XTRAP(r, XT_DEFAULT, (*(void (*)())a1)());
		return r;
	case EProtectRunData:
		{
		TUint8* const p = (TUint8*)Kern::Alloc(64);
		if (!p)
			return KErrNone;
		p[0] = 0xC3;									// "ret"
		XTRAP(r, XT_DEFAULT, (*(void (*)())p)());
		Kern::Free(p);
		return r;
		}
	case EProtectReadUser:
		XTRAP(r, XT_DEFAULT, { const TUint8 v = *(volatile TUint8*)a1; (void)v; });
		return r;
	case EProtectSetCr0Wp:
		Each(ESetCr0, a1 ? 1u << 16 : 0, a1 ? 0 : 1u << 16);
		return KErrNone;
	case EProtectSetCr4:
		Each(ESetCr4, (TUint64)(TLinAddr)a1, (TUint64)(TLinAddr)a2);
		return KErrNone;
	case EProtectPin:
		NKern::ThreadSetCpuAffinity(NKern::CurrentThread(), (TInt)(TLinAddr)a1 < 0 ? KCpuAffinityAny : (TUint32)(TLinAddr)a1);
		return KErrNone;
	case EProtectOverflow:
		Kern::Printf("[ptest] the kernel stack of this thread overflows now");
		return Deep(1000);
	case EProtectTrap:
		Kern::Printf("[ptest] exception %d now", (TInt)(TLinAddr)a1);
		if ((TLinAddr)a1 == 2) __asm__ __volatile__("int 2"); else __asm__ __volatile__("int 18");
		return KErrNone;
		}
	return KErrNotSupported;
	}
