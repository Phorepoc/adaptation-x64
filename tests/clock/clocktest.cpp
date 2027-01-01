// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0
// clocktest.cpp -- clocktest.exe: does the kernel's clock go at the right speed, and the processor?
// The kernel's ticks against the real-time clock, the ACPI PM timer and the processor's counter: right after the start in steps of half a second,
// then over a minute (asleep, busy, many short waits). Then the processor's speed registers, its real frequency, heat and power, busy and asleep.
// Needs clocktest.ldd. Started instead of the normal start-up program of a small ROM; the computer restarts at the end.
// Provenance: derived: new code (Phorepoc).
#include <e32std.h>
#include <e32debug.h>
#include "clocktest.h"

#ifndef CLOCK_RESTART
#define CLOCK_RESTART 1
#endif
static RClockTest Dev;

static TClockSample Now(TBool aEdge)	{ TClockSample s; Dev.Control(EClockSample, &s, (TAny*)(TLinAddr)aEdge); return s; }
static TUint64 Msr(TUint32 aMsr, TInt aCpu = 0, TInt* aResult = 0)
	{
	TClockMsr m = { aCpu, aMsr, 0 };
	const TInt r = Dev.Control(EClockRead, &m);
	if (aResult) *aResult = r;
	return r == KErrNone ? m.iValue : 0;
	}
// ticks per million of the PM timer's milliseconds
static void Compare(const char* aWhat, const TClockSample& a, const TClockSample& b, TBool aRtc)
	{
	const TInt ticks = (TInt)(b.iTick - a.iTick);
	const TUint64 pmUs = (TUint64)((b.iPm - a.iPm) & a.iPmMask) * 1000000 / 3579545;
	const TUint64 tsc = b.iTsc - a.iTsc;
	TInt rtc = (TInt)(b.iRtc - a.iRtc); if (rtc < 0) rtc += 43200;
	if (aRtc)
		RDebug::Printf("[clock] %s: real-time clock %d s, kernel %d ms, error %d ms, counter %d kHz, counter %d per kernel ms, system management interrupts %d", aWhat, rtc, ticks, ticks - rtc * 1000,
			rtc ? (TInt)(tsc / rtc / 1000) : 0, ticks ? (TInt)(tsc / ticks) : 0, (TInt)Msr(0x34));
	else
		RDebug::Printf("[clock] %s: kernel %d ms, PM timer %d us, counter %d per kernel ms", aWhat, ticks, (TInt)pmUs, ticks ? (TInt)(tsc / ticks) : 0);
	}

// A program computes on one processor and nothing else runs: does the clock go on meanwhile? It ends by the processor's counter, as the clock
// may stand still. aPerMs = the counter per millisecond
static inline TUint64 Tsc() { TUint32 a, d; __asm__ __volatile__("lfence; rdtsc" : "=a"(a), "=d"(d)); return a | (TUint64)d << 32; }
static void Steps(TInt aCpu, TInt aPerMs)
	{
	Dev.Control(EClockPin, (TAny*)(TLinAddr)aCpu);
	User::After(200000);
	const TUint64 t0 = Tsc(), end = t0 + 4000ull * aPerMs;
	const TUint n0 = User::NTickCount();
	TUint last = n0, jump = 0;
	TUint64 at = t0, t = t0, longest = 0;
	TInt late = 0;
	while ((t = Tsc()) < end)
		{
		const TUint n = User::NTickCount();
		if (n == last)
			continue;
		longest = Max(longest, t - at);
		if (t - at > 3ull * aPerMs) ++late;
		jump = Max(jump, n - last);
		last = n; at = t;
		}
	longest = Max(longest, t - at);
	const TInt ms = (TInt)((t - t0) / aPerMs);
	RDebug::Printf("[clock] computing on processor %d: %d ms, kernel %d ms, the clock stood still for %d us at most, biggest step %d ms, %d times longer than 3 ms", aCpu, ms,
		(TInt)(last - n0), (TInt)(longest * 1000 / aPerMs), jump, late);
	Dev.Control(EClockPin, (TAny*)-1);
	}

static volatile TBool Stop;
static TInt Busy(TAny*) { while (!Stop) for (volatile TInt i = 0; i < 100000; ++i) {} return 0; }

static void Speed(const char* aWhat, TInt aThreads, TInt aSeconds)
	{
	RThread t[4];
	Stop = EFalse;
	for (TInt i = 0; i < aThreads; ++i)
		{ t[i].Create(KNullDesC, Busy, 0x2000, NULL, NULL); t[i].SetPriority(EPriorityLess); t[i].Resume(); }
	User::After(500000);
	TUint64 a[4], m[4];
	for (TInt i = 0; i < 4; ++i) { a[i] = Msr(0xE8, i); m[i] = Msr(0xE7, i); }
	const TUint32 e = (TUint32)Msr(0x611);
	const TClockSample s = Now(EFalse);
	User::After(aSeconds * 1000000);
	const TClockSample u = Now(EFalse);
	const TUint32 f = (TUint32)Msr(0x611);
	TInt mhz[4], awake[4];
	const TInt base = (TInt)((Msr(0xCE) >> 8) & 0xFF) * 100;
	for (TInt i = 0; i < 4; ++i)
		{
		const TUint64 da = Msr(0xE8, i) - a[i], dm = Msr(0xE7, i) - m[i];
		mhz[i] = dm ? (TInt)(da * base / dm) : 0;
		awake[i] = (TInt)(dm * 10000 / (u.iTsc - s.iTsc));		// (MPERF counts at the rate of the TSC, asleep it stands)
		}
	const TUint64 tscUs = (u.iTsc - s.iTsc) / (base ? base : 1);
	const TUint unit = (TUint)(Msr(0x606) >> 8) & 31;
	const TInt mw = (TInt)(((TUint64)(f - e) * 1000000 >> unit) * 1000 / (tscUs ? tscUs : 1));
	const TInt tj = (TInt)(Msr(0x1A2) >> 16) & 0xFF, temp = tj - ((TInt)(Msr(0x1B1) >> 16) & 0x7F);
	RDebug::Printf("[speed] %s: %d %d %d %d MHz while awake, package %d mW, %d C, status %08x, limit reasons %08x", aWhat, mhz[0], mhz[1], mhz[2], mhz[3], mw, temp,
		(TUint32)Msr(0x198), (TUint32)Msr(0x64F));
	RDebug::Printf("[speed] %s: awake %d %d %d %d of 10000", aWhat, awake[0], awake[1], awake[2], awake[3]);
	Stop = ETrue;
	for (TInt i = 0; i < aThreads; ++i) { TRequestStatus q; t[i].Logon(q); User::WaitForRequest(q); t[i].Close(); }
	}

// one register on all processors; how many took it
static TInt SetMsr(TUint32 aMsr, TUint64 aValue)
	{
	TInt n = 0;
	for (TInt i = 0; i < 4; ++i)
		{
		TClockMsr m = { i, aMsr, aValue };
		if (Dev.Control(EClockWrite, &m) == KErrNone) ++n;
		}
	return n;
	}

static void Speeds(const char* aHow)
	{
	RDebug::Printf("[speed] ---- %s: asked %08x, HWP asked %08x", aHow, (TUint32)Msr(0x199), (TUint32)Msr(0x774));
	Speed("asleep", 0, 5);
	Speed("one busy", 1, 8);
	Speed("four busy", 4, 5);
	Speed("four busy, later", 4, 25);		// (the power limits average over up to 28 s)
	User::After(4000000);					// cool down
	}

static void Registers()
	{
	static const struct { TUint32 iMsr; const char* iName; } K[] = {
		{ 0xCE, "platform info" }, { 0x198, "P-state now" }, { 0x199, "P-state asked" }, { 0x1A0, "misc enable" }, { 0x1AD, "turbo ratios" }, { 0x1B0, "energy bias" },
		{ 0x1FC, "power control" }, { 0xE2, "C-state limit" }, { 0x770, "HWP on" }, { 0x771, "HWP range" }, { 0x774, "HWP asked" }, { 0x610, "power limits" }, { 0x64C, "turbo activation" },
		{ 0x8B, "microcode" }, { 0x34, "management interrupts" } };
	for (TInt i = 0; i < (TInt)(sizeof(K) / sizeof(K[0])); ++i)
		{
		TInt r;
		const TUint64 v = Msr(K[i].iMsr, 0, &r), w = Msr(K[i].iMsr, 2);
		if (r != KErrNone) RDebug::Printf("[speed] %03x %s: not there", K[i].iMsr, K[i].iName);
		else RDebug::Printf("[speed] %03x %s: %08x%08x, processor 2: %08x%08x", K[i].iMsr, K[i].iName, (TUint32)(v >> 32), (TUint32)v, (TUint32)(w >> 32), (TUint32)w);
		}
	}

TInt E32Main()
	{
	TInt r = User::LoadLogicalDevice(_L("clocktest.ldd"));
	if (r == KErrNone || r == KErrAlreadyExists) r = Dev.Open();
	RDebug::Printf("[clock] started at %d ms, driver %d", User::NTickCount(), r);
	if (r != KErrNone) { User::WaitForAnyRequest(); return r; }
	TClockSample a = Now(EFalse);
	const TClockSample first = a;
	for (TInt i = 0; i < 8; ++i)
		{
		User::After(500000);
		const TClockSample b = Now(EFalse);
		Compare("half a second asleep", a, b, EFalse);
		a = b;
		}
	Compare("the first seconds", first, a, EFalse);
	const TUint pm = (a.iPm - first.iPm) & a.iPmMask;
	const TInt perMs = pm ? (TInt)((a.iTsc - first.iTsc) * 3580 / pm) : 1608000;
	for (TInt i = 0; i < 4; ++i) Steps(i, perMs);
	const TClockSample begin = Now(ETrue);
	a = begin;
	for (TInt i = 0; i < 20; ++i) User::After(1000000);
	TClockSample b = Now(ETrue); Compare("asleep", a, b, ETrue); a = b;
	const TUint t0 = User::NTickCount();
	while (User::NTickCount() - t0 < 20000) {}
	b = Now(ETrue); Compare("busy", a, b, ETrue); a = b;
	for (TInt i = 0; i < 9000; ++i) User::AfterHighRes(1000);
	b = Now(ETrue); Compare("short waits", a, b, ETrue);
	Compare("all", begin, b, ETrue);
	Registers();
	Speeds("as the firmware left it");
	const TUint64 was = Msr(0x199);
	const TUint top = (TUint)Msr(0x1AD) & 0xFF;		// the highest ratio of one core
	const TBool chosen = (Msr(0x770) & 1) != 0;		// the kernel has it on already (xk_speed.cpp)
	if (chosen)
		Speed("asleep, longer", 0, 30);
	if (top && !chosen)
		{
		RDebug::Printf("[speed] ratio %d asked on %d processors", top, SetMsr(0x199, top << 8));
		Speeds("the highest ratio asked");
		SetMsr(0x199, was);
		}
	TUint32 ca, cb, cc, cd;
	__asm__ __volatile__("cpuid" : "=a"(ca), "=b"(cb), "=c"(cc), "=d"(cd) : "a"(6), "c"(0));
	RDebug::Printf("[speed] CPUID 6: %08x %08x %08x", ca, cb, cc);
	if ((ca & (1u << 7)) && !chosen)						// HWP: the processor chooses by itself (on until the next restart)
		{
		RDebug::Printf("[speed] HWP on, %d processors, range %08x", SetMsr(0x770, 1), (TUint32)Msr(0x771));
		const TUint32 range = (TUint32)Msr(0x771);
		const TUint32 want = (range >> 24) | (range & 0xFF) << 8;		// lowest .. highest, no wish
		SetMsr(0x774, want | 0x80000000u);								// energy preference 80h: balanced
		Speeds("HWP, balanced");
		SetMsr(0x774, want);											// 0: speed
		Speeds("HWP, for speed");
		}
	RDebug::Printf("[clock] once more, %d ms after the start", User::NTickCount());
	for (TInt i = 0; i < 2; ++i) Steps(i, perMs);
	RDebug::Printf("[clock] DONE");
	User::After(1500000);
	if (CLOCK_RESTART) Dev.Control(EClockRestart);
	User::WaitForAnyRequest();
	return 0;
	}
