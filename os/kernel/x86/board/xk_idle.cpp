// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0
// xk_idle.cpp -- the sleep of an idle processor: HLT, or a state in which its caches and the chip around it are switched off as well (MWAIT).
// The deep state saves power when all processors are in it, and takes a fraction of a millisecond to leave. So a processor enters it only when
// its idle periods have been long on average (three times the time it takes to leave, as FreeBSD does); otherwise it halts and keeps its tick,
// which ends a wrong guess after a few milliseconds.
// The state is used only where all of this holds, else everything stays as it was, with HLT:
//   - the processor runs no hypervisor's guest and is of a model whose states are documented and were tried (Intel Core, 6th to 8th generation);
//   - its local timer and its time-stamp counter go on in every state (CPUID leaf 6 EAX bit 2, leaf 80000007h EDX bit 8);
//   - it says itself how long the state takes to leave (the interrupt response times in the MSR_PKGCn_IRTL registers).
// Deeper than C8 is not used: when all processors ask for C10, the HPET of some of these computers stops, and with the screen on nothing is gained.
// Provenance: basis: Intel SDM vol. 2, MONITOR, MWAIT and CPUID leaf 5; vol. 3, chapter "Power and Thermal Management"; vol. 4, MSR_PKGCn_IRTL;
// the rule of three times the latency and the average of the last sleeps: FreeBSD's sys/dev/acpica/acpi_cpu.c (BSD-2-Clause; read, not copied).
// derived: new code (Phorepoc).
#include <kernel/kern_priv.h>

#ifndef XK_IDLE_US
#define XK_IDLE_US 0			// the longest wake-up that is accepted, microseconds (recipes/kernel.sh KIDLE=); 0 = always HLT
#endif

extern TUint32 X64_TscPerMs;		// xk_irq.cpp

struct SIdleCpu
	{
	volatile TUint64 iSince;			// TSC as the sleep began, 0 = awake
	TUint64 iAverage;					// of the last sleeps, TSC counts
	} __attribute__((aligned(64)));
static SIdleCpu Cpus[KMaxCpus];
struct SWatched { TUint8 iLine[256]; } __attribute__((aligned(256)));
static SWatched Watched[KMaxCpus];		// for MONITOR, which needs a line. Nobody writes it or a line beside it: interrupts end the sleep
static TUint32 DeepHint;				// for MWAIT; 0 = there is no deep state
static TUint64 LongEnough;				// TSC counts

static inline TUint64 Tsc()				{ TUint32 lo, hi; __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi)); return lo | (TUint64)hi << 32; }
static inline void CpuId(TUint32 aLeaf, TUint32& a, TUint32& b, TUint32& c, TUint32& d)
	{ __asm__ __volatile__("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(aLeaf), "c"(0)); }

// The time in microseconds that a package state takes to answer an interrupt, 0 = not known
static TUint32 ResponseTime(TUint32 aMsr)
	{
	TUint32 lo = 0, hi = 0;
	TInt r;
	XTRAP(r, XT_DEFAULT, __asm__ __volatile__("rdmsr" : "=a"(lo), "=d"(hi) : "c"(aMsr)));
	if (r != KErrNone || !(lo & (1u << 15)) || ((lo >> 10) & 7) > 5)
		return 0;
	return (TUint32)((((TUint64)(lo & 0x3FF) << (5 * ((lo >> 10) & 7))) + 999) / 1000);		// units of 1, 32, 1024 ... ns
	}

// Once, in a thread. The wake-up time of the state that is used, 0 = HLT only
TUint32 X64IdleStates()
	{
	TUint32 a, b, c, d, most, model;
	CpuId(0, most, b, c, d);
	if (!XK_IDLE_US || b != 0x756E6547 || most < 6)					// "Genu"ineIntel
		return 0;
	CpuId(1, model, b, c, d);
	const TUint32 family = (model >> 8) & 15;
	model = ((model >> 4) & 15) | ((model >> 12) & 0xF0);
	if ((c & (1u << 31)) || !(c & (1u << 3)) || family != 6 || !(model == 0x4E || model == 0x5E || model == 0x8E || model == 0x9E))
		return 0;
	CpuId(6, a, b, c, d);
	if (!(a & (1u << 2)))
		return 0;
	CpuId(0x80000000, a, b, c, d);
	if (a < 0x80000007)
		return 0;
	CpuId(0x80000007, a, b, c, d);
	if (!(d & (1u << 8)))
		return 0;
	static const struct { TUint8 iHint, iNibble; TUint16 iMsr; } K[] = { { 0x40, 5, 0x633 }, { 0x20, 3, 0x60B }, { 0x10, 2, 0x60A } };	// C8, C6, C3
	CpuId(5, a, b, c, d);
	for (TInt i = 0; i < (TInt)(sizeof(K) / sizeof(K[0])); ++i)
		{
		const TUint32 us = ((d >> (4 * K[i].iNibble)) & 15) ? ResponseTime(K[i].iMsr) : 0;
		if (!us || us > XK_IDLE_US)
			continue;
		LongEnough = (TUint64)us * 3 * X64_TscPerMs / 1000;
		__atomic_store_n(&DeepHint, (TUint32)K[i].iHint, __ATOMIC_SEQ_CST);
		return us;
		}
	return 0;
	}

// Idle loop, interrupts off: is this sleep worth stopping the tick for? Without a deep state always
extern "C" TBool X64_IdleExpectLong(TInt aCpu)
	{
	const SIdleCpu& c = Cpus[aCpu];
	return !DeepHint || c.iAverage >= LongEnough;
	}

// Idle loop, interrupts off on entry and exit: sleeps until an interrupt. Nothing is lost between the STI and the sleep: an interrupt is taken
// after the instruction that follows it
extern "C" void X64_IdleSleep(TInt aCpu, TBool aLong)
	{
	SIdleCpu& c = Cpus[aCpu];
	c.iSince = Tsc() | 1;
	if (aLong && DeepHint)
		{
		do	{										// MWAIT may end for no reason; the entry of an interrupt clears iSince
			__asm__ __volatile__("monitor" : : "a"(&Watched[aCpu]), "c"(0), "d"(0));
			__asm__ __volatile__("sti; mwait; cli" : : "a"(DeepHint), "c"(0) : "memory");
			} while (c.iSince);
		}
	else
		__asm__ __volatile__("sti; hlt; cli" : : : "memory");
	}

// Entry of every interrupt, interrupts off: at its end a thread may run for long before the idle loop goes on
extern "C" void X64_IdleWoken(TInt aCpu)
	{
	SIdleCpu& c = Cpus[aCpu];
	if (!c.iSince)
		return;
	const TUint64 slept = Tsc() - c.iSince;
	c.iSince = 0;
	c.iAverage = (c.iAverage * 3 + Min(slept, 4 * LongEnough)) / 4;		// (after a long rest five short sleeps are enough to change over)
	}
