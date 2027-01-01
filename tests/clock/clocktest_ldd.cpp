// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0
// clocktest_ldd.cpp -- the kernel's side of clocktest.exe: the computer's clocks side by side, and the processor's registers for speed, heat and
// power. Not in an image.
// Provenance: basis: Intel SDM vol. 4 (registers), MC146818 data sheet (ports 70h, 71h). derived: new code (Phorepoc).
#include <kernel/kern_priv.h>
#include "x64_root.h"
#include "xk_board.h"
#include "clocktest.h"

class DClockChannel : public DLogicalChannelBase
	{
public:
	TInt DoCreate(TInt, const TDesC8*, const TVersion&)		{ return KErrNone; }
	TInt Request(TInt aReqNo, TAny* a1, TAny* a2);
	};
class DClockDevice : public DLogicalDevice
	{
public:
	DClockDevice()											{ iVersion = TVersion(1, 0, 0); iParseMask = 0; iUnitsMask = 0; }
	TInt Install()											{ return SetName(&KClockTestName); }
	void GetCaps(TDes8&) const								{}
	TInt Create(DLogicalChannelBase*& aChannel)				{ aChannel = new DClockChannel; return aChannel ? KErrNone : KErrNoMemory; }
	};
DECLARE_STANDARD_LDD() { return new DClockDevice; }

static inline void Out(TUint16 p, TUint8 v)	{ __asm__ __volatile__("out dx, al" : : "d"(p), "a"(v)); }
static inline TUint8 In(TUint16 p)				{ TUint8 v; __asm__ __volatile__("in al, dx" : "=a"(v) : "d"(p)); return v; }
static inline TUint32 In32(TUint16 p)			{ TUint32 v; __asm__ __volatile__("in eax, dx" : "=a"(v) : "d"(p)); return v; }
static TUint8 Cmos(TUint8 r)					{ Out(0x70, r); return In(0x71); }
static TUint Bcd(TUint8 v)						{ return (v >> 4) * 10 + (v & 15); }

static void Sample(TClockSample& a, TBool aEdge)
	{
	const TUint32 w = (TUint32)Kern::SuperPage().iReserved[KX64SuperPmTmr];
	const TUint16 port = (w & KX64AcpiValid) ? (TUint16)w : 0;
	a.iPmMask = (w & (1u << 16)) ? 0xFFFFFFFFu : 0xFFFFFFu;
	if (aEdge)
		{
		// the end of an update (register A, bit 7): while it runs the registers of a real chipset read FFh
		TInt i;
		for (i = 0; i < 3000000 && !(Cmos(10) & 0x80); ++i) {}
		for (i = 0; i < 3000000 && (Cmos(10) & 0x80); ++i) {}
		}
	const TInt irq = NKern::DisableAllInterrupts();
	TUint32 l, h;
	__asm__ __volatile__("lfence; rdtsc" : "=a"(l), "=d"(h));
	a.iPm = port ? In32(port) : 0;
	a.iTick = NKern::TickCount();
	NKern::RestoreInterrupts(irq);
	a.iTsc = (TUint64)h << 32 | l;
	a.iRtc = (Bcd(Cmos(4) & 0x7F) * 60 + Bcd(Cmos(2))) * 60 + Bcd(Cmos(0));
	}

TInt DClockChannel::Request(TInt aReqNo, TAny* a1, TAny* a2)
	{
	switch (aReqNo)
		{
	case EClockSample:
		{
		TClockSample s;
		Sample(s, a2 != 0);
		kumemput(a1, &s, sizeof(s));
		return KErrNone;
		}
	case EClockRead: case EClockWrite:
		{
		TClockMsr m;
		kumemget(&m, a1, sizeof(m));
		const TUint32 old = NKern::ThreadSetCpuAffinity(NKern::CurrentThread(), (TUint32)m.iCpu);
		TInt r;
		TUint32 l = (TUint32)m.iValue, h = (TUint32)(m.iValue >> 32);
		if (aReqNo == EClockRead) { XTRAP(r, XT_DEFAULT, __asm__ __volatile__("rdmsr" : "=a"(l), "=d"(h) : "c"(m.iMsr))); }
		else { XTRAP(r, XT_DEFAULT, __asm__ __volatile__("wrmsr" : : "a"(l), "d"(h), "c"(m.iMsr))); }
		NKern::ThreadSetCpuAffinity(NKern::CurrentThread(), old);
		m.iValue = (TUint64)h << 32 | l;
		if (r == KErrNone) kumemput(a1, &m, sizeof(m));
		return r;
		}
	case EClockPin:
		NKern::ThreadSetCpuAffinity(NKern::CurrentThread(), (TInt)(TLinAddr)a1 < 0 ? KCpuAffinityAny : (TUint32)(TLinAddr)a1);
		return KErrNone;
	case EClockRestart:
		NKern::DisableAllInterrupts();
		Out(0xCF9, 2); Out(0xCF9, 6);
		for (;;) {}
		}
	return KErrNotSupported;
	}
