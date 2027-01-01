// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0
// vapic.h -- a PC guest's interrupt controllers in software: a local APIC for each processor (xAPIC registers in memory and the
// x2APIC's as MSRs, one-shot, periodic and TSC-deadline timer) and one IOAPIC with 24 pins. Pure logic: no kernel calls and
// no device access, so the host test (tests/hv) compiles this file; the caller holds the machine's lock around every call, asks for
// the vector to give before a run, and wakes the processors whose bits a call returns.
//
// Time is the guest's TSC. The timer counts at TSC / 64 before its own divider (KTimerShift); CPUID leaf 15h tells the guest.
// There is no 8259 and no 8254: a guest finds them absent in its ACPI tables.
// Provenance: basis: Intel SDM volume 3, chapter 11 (local APIC, x2APIC, IPIs, the timer); Intel 82093AA IOAPIC datasheet.
//   derived: new code (Phorepoc); read for its shape, nothing copied: FreeBSD's vlapic.c and vioapic.c (BSD-2-Clause). not-read: KVM (GPL).
#ifndef __PHE_HV_VAPIC_H__
#define __PHE_HV_VAPIC_H__

typedef unsigned long long THvU64;
typedef unsigned int THvU32;

const int KApicMaxCpus = 8, KIoApicPins = 24, KTimerShift = 6;
const THvU64 KApicGpa = 0xFEE00000, KIoApicGpa = 0xFEC00000;		// where a guest finds them
const THvU64 KApicBaseBsp = 0x100, KApicBaseX2 = 0x400, KApicBaseOn = 0x800;

class TVApic
	{
public:
	void Init(int aCpus)
		{
		unsigned char* p = (unsigned char*)this;
		for (unsigned i = 0; i < sizeof(*this); ++i) p[i] = 0;
		iCpus = aCpus;
		for (int c = 0; c < KApicMaxCpus; ++c)
			{
			iCpu[c].iBase = KApicGpa | KApicBaseOn | (c ? 0 : KApicBaseBsp);
			Reset(c);
			iCpu[c].iWait = c != 0;
			}
		for (int i = 0; i < KIoApicPins; ++i) iPin[i].iEntry = KMasked;
		}

	// what INIT does to a processor's APIC
	void Reset(int aCpu)
		{
		TCpu& l = iCpu[aCpu];
		const THvU64 base = l.iBase;
		const bool wait = l.iWait;
		const int sipi = l.iSipi;
		unsigned char* p = (unsigned char*)&l;
		for (unsigned i = 0; i < sizeof(l); ++i) p[i] = 0;
		l.iBase = base; l.iWait = wait; l.iSipi = sipi;
		l.iDfr = ~0u; l.iSvr = 0xFF;
		for (int i = 0; i < KLvts; ++i) l.iLvt[i] = KMasked;
		}

	// ---- registers: aOff = the offset in the xAPIC page (an x2APIC MSR: (msr - 800h) << 4)

	THvU32 Read(int aCpu, THvU32 aOff, THvU64 aNow) const
		{
		const TCpu& l = iCpu[aCpu];
		if (aOff >= 0x100 && aOff < 0x280)
			{
			const THvU32* set = aOff < 0x180 ? l.iIsr : aOff < 0x200 ? l.iTmr : l.iIrr;
			return set[aOff >> 4 & 7];
			}
		switch (aOff)
			{
			case 0x020: return X2(l) ? (THvU32)aCpu : (THvU32)aCpu << 24;
			case 0x030: return (KLvts - 1) << 16 | 0x14;
			case 0x080: return l.iTpr;
			case 0x0A0: return Ppr(l);
			case 0x0D0: return X2(l) ? X2Ldr(aCpu) : l.iLdr;
			case 0x0E0: return l.iDfr;
			case 0x0F0: return l.iSvr;
			case 0x280: return l.iEsr;
			case 0x300: return l.iIcrLow;
			case 0x310: return l.iIcrHigh;
			case 0x320: case 0x330: case 0x340: case 0x350: case 0x360: case 0x370: return l.iLvt[(aOff - 0x320) >> 4];
			case 0x380: return l.iCount;
			case 0x390:
				{
				if (!l.iDeadline || Mode(l) == KTscDeadline || l.iDeadline <= aNow) return 0;
				return (THvU32)((l.iDeadline - aNow + (1ull << Shift(l)) - 1) >> Shift(l));		// (rounded up: 0 only when it is over)
				}
			case 0x3E0: return l.iDivide;
			default: return 0;
			}
		}

	// returns the processors that have to look (bits)
	THvU32 Write(int aCpu, THvU32 aOff, THvU32 aValue, THvU64 aNow)
		{
		TCpu& l = iCpu[aCpu];
		switch (aOff)
			{
			case 0x080: l.iTpr = aValue & 0xFF; break;
			case 0x0B0: return Eoi(l);
			case 0x0D0: if (!X2(l)) l.iLdr = aValue & 0xFF000000; break;
			case 0x0E0: if (!X2(l)) l.iDfr = aValue | 0x0FFFFFFF; break;
			case 0x0F0:
				l.iSvr = aValue & 0x1FF;
				if (!(aValue & 0x100)) for (int i = 0; i < KLvts; ++i) l.iLvt[i] |= KMasked;
				break;
			case 0x280: l.iEsr = 0; break;
			case 0x300: l.iIcrLow = aValue & ~0x1000u; return Ipi(aCpu, X2(l) ? l.iIcrHigh : l.iIcrHigh >> 24, l.iIcrLow);
			case 0x310: l.iIcrHigh = aValue; break;
			case 0x320:
				{
				const int mode = Mode(l);
				l.iLvt[0] = (aValue & 0x700FF) | (l.iSvr & 0x100 ? 0 : KMasked);
				if (Mode(l) != mode) l.iDeadline = 0;
				break;
				}
			case 0x330: case 0x340: case 0x350: case 0x360: case 0x370:
				l.iLvt[(aOff - 0x320) >> 4] = (aValue & 0x1A7FF) | (l.iSvr & 0x100 ? 0 : KMasked);
				break;
			case 0x380:
				if (Mode(l) == KTscDeadline) break;
				l.iCount = aValue;
				l.iDeadline = aValue ? aNow + ((THvU64)aValue << Shift(l)) : 0;
				break;
			case 0x3E0:
				{
				const THvU32 left = Read(aCpu, 0x390, aNow);
				l.iDivide = aValue & 11;
				if (l.iDeadline && Mode(l) != KTscDeadline) l.iDeadline = aNow + ((THvU64)left << Shift(l));
				break;
				}
			case 0x3F0: if (X2(l)) return Deliver(aCpu, aValue & 0xFF, false); break;		// self IPI
			default: break;
			}
		return 0;
		}

	// the x2APIC's: false = the guest gets a general protection fault
	bool ReadMsr(int aCpu, THvU32 aMsr, THvU64 aNow, THvU64& aValue) const
		{
		const TCpu& l = iCpu[aCpu];
		const THvU32 off = (aMsr - 0x800) << 4;
		if (!X2(l) || off >= 0x400 || off == 0x310 || off == 0xB0 || off == 0xE0) return false;
		aValue = Read(aCpu, off, aNow);
		if (off == 0x300) aValue |= (THvU64)l.iIcrHigh << 32;
		return true;
		}
	bool WriteMsr(int aCpu, THvU32 aMsr, THvU64 aValue, THvU64 aNow, THvU32& aWho)
		{
		TCpu& l = iCpu[aCpu];
		const THvU32 off = (aMsr - 0x800) << 4;
		if (!X2(l) || off >= 0x400 || off == 0x310 || off == 0xE0 || off < 0x80 || (off >= 0x100 && off < 0x280)) return false;
		if ((off == 0xB0 || off == 0x280) && aValue) return false;
		if (off == 0x300) l.iIcrHigh = (THvU32)(aValue >> 32);
		aWho = Write(aCpu, off, (THvU32)aValue, aNow);
		return true;
		}

	THvU64 Base(int aCpu) const { return iCpu[aCpu].iBase; }
	bool SetBase(int aCpu, THvU64 aValue)
		{
		TCpu& l = iCpu[aCpu];
		const THvU64 mode = aValue & (KApicBaseX2 | KApicBaseOn);
		if ((aValue & ~(THvU64)0xFFF) != KApicGpa || mode == KApicBaseX2) return false;			// (it cannot be moved)
		if (X2(l) && mode == KApicBaseOn) return false;
		if (mode == 0) Reset(aCpu);
		l.iBase = KApicGpa | mode | (aCpu ? 0 : KApicBaseBsp);
		return true;
		}
	THvU32 Tpr(int aCpu) const { return iCpu[aCpu].iTpr; }

	// ---- the timer

	void SetTscDeadline(int aCpu, THvU64 aTsc) { TCpu& l = iCpu[aCpu]; if (Mode(l) == KTscDeadline) l.iDeadline = aTsc; }
	THvU64 TscDeadline(int aCpu) const { const TCpu& l = iCpu[aCpu]; return Mode(l) == KTscDeadline ? l.iDeadline : 0; }
	// when it goes off next, 0 = never
	THvU64 TimerNext(int aCpu) const { const TCpu& l = iCpu[aCpu]; return l.iLvt[0] & KMasked ? 0 : l.iDeadline; }
	void TimerPoll(int aCpu, THvU64 aNow)
		{
		TCpu& l = iCpu[aCpu];
		if (!l.iDeadline || l.iDeadline > aNow) return;
		if (Mode(l) == KPeriodic && l.iCount)
			{
			const THvU64 period = (THvU64)l.iCount << Shift(l);
			l.iDeadline += period;
			if (l.iDeadline <= aNow) l.iDeadline = aNow + period - (aNow - l.iDeadline) % period;	// (ticks that were missed are not made up)
			}
		else l.iDeadline = 0;
		if (!(l.iLvt[0] & KMasked)) Deliver(aCpu, l.iLvt[0] & 0xFF, false);
		}

	// ---- what a processor is given

	// the vector to give now, -1 = none
	int Pending(int aCpu) const
		{
		const TCpu& l = iCpu[aCpu];
		if (!(l.iSvr & 0x100) || !(l.iBase & KApicBaseOn)) return -1;
		const int v = Highest(l.iIrr);
		return v >= 0 && (THvU32)(v >> 4) > Ppr(l) >> 4 ? v : -1;
		}
	void Accept(int aCpu, int aVector)
		{
		TCpu& l = iCpu[aCpu];
		l.iIrr[aVector >> 5] &= ~(1u << (aVector & 31));
		l.iIsr[aVector >> 5] |= 1u << (aVector & 31);
		}
	bool HasNmi(int aCpu) const { return iCpu[aCpu].iNmi; }
	void TakeNmi(int aCpu) { iCpu[aCpu].iNmi = false; }

	// a processor that waits for its start (all but the first; INIT puts it back). Started: aVector = the page it starts in
	struct TCpuState { bool iInit, iWait, iStart; };
	TCpuState State(int aCpu) const { const TCpu& l = iCpu[aCpu]; const TCpuState s = { l.iInit, l.iWait, l.iWait && l.iSipi }; return s; }
	bool TakeStart(int aCpu, int& aVector)
		{
		TCpu& l = iCpu[aCpu];
		if (!l.iWait || !l.iSipi) return false;
		aVector = l.iSipi & 0xFF;
		l.iSipi = 0; l.iWait = false;
		return true;
		}
	bool TakeInit(int aCpu) { const bool r = iCpu[aCpu].iInit; if (r) Reset(aCpu); return r; }		// (clears it)

	// ---- the IOAPIC

	THvU32 IoRead(THvU32 aOff) const
		{
		if (aOff == 0) return iSelect;
		if (aOff != 0x10) return 0;
		if (iSelect == 0) return 0;
		if (iSelect == 1) return (KIoApicPins - 1) << 16 | 0x11;
		const int i = (int)(iSelect - 0x10) >> 1;
		if (iSelect < 0x10 || i >= KIoApicPins) return 0;
		return (THvU32)(iPin[i].iEntry >> (iSelect & 1 ? 32 : 0));
		}
	THvU32 IoWrite(THvU32 aOff, THvU32 aValue)
		{
		if (aOff == 0) { iSelect = aValue & 0xFF; return 0; }
		const int i = (int)(iSelect - 0x10) >> 1;
		if (aOff != 0x10 || iSelect < 0x10 || i >= KIoApicPins) return 0;
		THvU64& e = iPin[i].iEntry;
		if (iSelect & 1) e = (e & 0xFFFFFFFF) | (THvU64)(aValue & 0xFF000000) << 32;
		else
			{
			e = (e & ~(THvU64)0xFFFFFFFF) | (e & KRemoteIrr) | (aValue & 0x1AFFF);
			if (!(e & KLevel)) e &= ~KRemoteIrr;
			}
		return e & KLevel ? Service(i) : 0;
		}
	THvU32 SetLine(int aPin, bool aLevel)
		{
		if (aPin < 0 || aPin >= KIoApicPins) return 0;
		TPin& p = iPin[aPin];
		const bool rise = aLevel && !p.iLine;
		p.iLine = aLevel;
		return p.iEntry & KLevel ? Service(aPin) : rise && !(p.iEntry & KMasked) ? Send(p.iEntry) : 0;
		}

private:
	enum { KLvts = 6, KTscDeadline = 2, KPeriodic = 1 };
	static const THvU32 KMasked = 1u << 16;
	static const THvU64 KLevel = 1u << 15, KRemoteIrr = 1u << 14;

	struct TCpu
		{
		THvU64 iBase, iDeadline;
		THvU32 iTpr, iLdr, iDfr, iSvr, iEsr, iIcrLow, iIcrHigh, iCount, iDivide;
		THvU32 iLvt[KLvts];
		THvU32 iIrr[8], iIsr[8], iTmr[8];
		int iSipi;				// 100h | vector
		bool iNmi, iInit, iWait;
		};
	struct TPin { THvU64 iEntry; bool iLine; };

	static bool X2(const TCpu& aL) { return (aL.iBase & KApicBaseX2) != 0; }
	static THvU32 X2Ldr(int aCpu) { return (THvU32)(aCpu >> 4) << 16 | 1u << (aCpu & 15); }
	static int Mode(const TCpu& aL) { return aL.iLvt[0] >> 17 & 3; }
	static int Shift(const TCpu& aL) { const int d = (aL.iDivide & 3) | (aL.iDivide & 8) >> 1; return KTimerShift + (d == 7 ? 0 : d + 1); }
	static int Highest(const THvU32* aSet)
		{
		for (int i = 7; i >= 0; --i) if (aSet[i]) return 32 * i + 31 - __builtin_clz(aSet[i]);
		return -1;
		}
	static THvU32 Ppr(const TCpu& aL)
		{
		const int v = Highest(aL.iIsr);
		const THvU32 isr = v < 0 ? 0 : v & 0xF0;
		return (aL.iTpr & 0xF0) >= isr ? aL.iTpr : isr;
		}

	THvU32 Deliver(int aCpu, int aVector, bool aLevel)
		{
		TCpu& l = iCpu[aCpu];
		if (aVector < 16) { l.iEsr |= 0x40; return 0; }
		if (!(l.iSvr & 0x100) || !(l.iBase & KApicBaseOn)) return 0;
		const THvU32 bit = 1u << (aVector & 31);
		l.iIrr[aVector >> 5] |= bit;
		if (aLevel) l.iTmr[aVector >> 5] |= bit; else l.iTmr[aVector >> 5] &= ~bit;
		return 1u << aCpu;
		}

	// the processors a destination means
	THvU32 Targets(THvU32 aDest, bool aLogical) const
		{
		THvU32 who = 0;
		for (int c = 0; c < iCpus; ++c)
			{
			const TCpu& l = iCpu[c];
			bool hit;
			if (X2(l))
				hit = aDest == 0xFFFFFFFF || aDest == 0xFF || (aLogical ? (aDest >> 16) == (THvU32)(c >> 4) && (aDest & 1u << (c & 15)) : aDest == (THvU32)c);
			else if (aDest == 0xFF || aDest == 0xFFFFFFFF) hit = true;
			else if (!aLogical) hit = aDest == (THvU32)c;
			else if (l.iDfr >> 28 == 0xF) hit = (aDest & l.iLdr >> 24) != 0;
			else hit = (aDest >> 4) == l.iLdr >> 28 && (aDest & l.iLdr >> 24 & 15);
			if (hit) who |= 1u << c;
			}
		return who;
		}

	THvU32 Ipi(int aCpu, THvU32 aDest, THvU32 aIcr)
		{
		const THvU32 all = (1u << iCpus) - 1, self = 1u << aCpu;
		THvU32 who;
		switch (aIcr >> 18 & 3)
			{
			case 1: who = self; break;
			case 2: who = all; break;
			case 3: who = all & ~self; break;
			default: who = Targets(aDest, (aIcr & 0x800) != 0);
			}
		return Start(who, aIcr >> 8 & 7, aIcr & 0xFF, false, (aIcr & 0xC000) == 0x8000);
		}

	THvU32 Start(THvU32 aWho, int aMode, int aVector, bool aLevel, bool aDeassert)
		{
		THvU32 look = 0;
		for (int c = 0; c < iCpus; ++c)
			{
			if (!(aWho & 1u << c)) continue;
			TCpu& l = iCpu[c];
			switch (aMode)
				{
				case 1:						// lowest priority: one of them
				case 0:
					look |= Deliver(c, aVector, aLevel);
					if (aMode == 1 && look) return look;
					break;
				case 4: l.iNmi = true; look |= 1u << c; break;
				case 5:
					if (aDeassert) break;
					l.iInit = l.iWait = true; l.iSipi = 0;
					look |= 1u << c;
					break;
				case 6: if (l.iWait && !l.iSipi) { l.iSipi = 0x100 | aVector; look |= 1u << c; } break;
				default: break;
				}
			}
		return look;
		}

	THvU32 Send(THvU64 aEntry)
		{
		return Start(Targets((THvU32)(aEntry >> 56), (aEntry & 0x800) != 0), (int)(aEntry >> 8 & 7), (int)(aEntry & 0xFF), (aEntry & KLevel) != 0, false);
		}
	THvU32 Service(int aPin)				// a level-triggered pin
		{
		TPin& p = iPin[aPin];
		if (!p.iLine || p.iEntry & (KMasked | KRemoteIrr)) return 0;
		p.iEntry |= KRemoteIrr;
		return Send(p.iEntry);
		}
	THvU32 Eoi(TCpu& aL)
		{
		const int v = Highest(aL.iIsr);
		if (v < 0) return 0;
		const THvU32 bit = 1u << (v & 31);
		aL.iIsr[v >> 5] &= ~bit;
		THvU32 look = 0;
		if (aL.iTmr[v >> 5] & bit)
			for (int i = 0; i < KIoApicPins; ++i)
				if ((iPin[i].iEntry & (KLevel | KRemoteIrr)) == (KLevel | KRemoteIrr) && (int)(iPin[i].iEntry & 0xFF) == v)
					{ iPin[i].iEntry &= ~KRemoteIrr; look |= Service(i); }
		return look;
		}

	TCpu iCpu[KApicMaxCpus];
	TPin iPin[KIoApicPins];
	THvU32 iSelect;
	int iCpus;
	};
#endif
