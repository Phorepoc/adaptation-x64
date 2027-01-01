// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0
// xk_speed.cpp -- the processor chooses its clock rate by itself, between its lowest and its highest, by what there is to do. Without this it
// keeps the rate that the firmware asked for, which on a laptop is the guaranteed one: 1500 of 2400 MHz on a Core m3-7Y30.
// The heat and power limits of the processor and of the firmware hold as before; the processor keeps them without the kernel.
// Only with hardware-controlled performance states (Intel, from 2015 on). A virtual machine is told that there are none: nothing happens there.
// Provenance: basis: Intel SDM vol. 3, chapter "Power and Thermal Management", hardware-controlled performance states (CPUID leaf 6, IA32_PM_ENABLE,
// IA32_HWP_CAPABILITIES, IA32_HWP_REQUEST); the same settings as FreeBSD's sys/x86/cpufreq/hwpstate_intel.c (BSD-2-Clause; read, not copied).
// derived: new code (Phorepoc).
#include <kernel/kern_priv.h>

#ifndef XK_SPEED
#define XK_SPEED 1				// 0 = the rate stays as the firmware left it, to compare
#endif

const TUint32 KMsrPmEnable = 0x770, KMsrHwpCapabilities = 0x771, KMsrHwpRequest = 0x774;
const TUint32 KHwp = 1u << 7, KHwpPreference = 1u << 10;		// CPUID leaf 6, EAX
const TUint32 KBalanced = 0x80;									// between 0 (speed) and FFh (saving)

static inline TUint64 RdMsr(TUint32 aMsr)
	{ TUint32 lo, hi; __asm__ __volatile__("rdmsr" : "=a"(lo), "=d"(hi) : "c"(aMsr)); return lo | (TUint64)hi << 32; }
static inline void WrMsr(TUint32 aMsr, TUint64 v)
	{ __asm__ __volatile__("wrmsr" : : "c"(aMsr), "a"((TUint32)v), "d"((TUint32)(v >> 32))); }

// Each processor calls it for itself (X64_ApEntry, X64StartPower). Highest << 8 | lowest step, in units of 100 MHz on a Core; 0 = not there
TUint32 X64ProcessorSpeed()
	{
#if XK_SPEED
	TUint32 a = 0, b, c = 0, d;
	__asm__ __volatile__("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
	if (a < 6)
		return 0;
	a = 6; c = 0;
	__asm__ __volatile__("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
	if (!(a & KHwp))
		return 0;
	WrMsr(KMsrPmEnable, 1);								// for the whole package, until the next reset; the others can be read only from now on
	const TUint64 can = RdMsr(KMsrHwpCapabilities);
	const TUint32 lowest = (TUint32)(can >> 24) & 0xFF, highest = (TUint32)can & 0xFF;
	TUint64 ask = RdMsr(KMsrHwpRequest) & ~(TUint64)0x3FFFFFF;		// no wished step, the processor's own time window
	ask |= lowest | highest << 8;
	if (a & KHwpPreference)
		ask = (ask & ~(TUint64)0xFF000000u) | (TUint64)KBalanced << 24;
	WrMsr(KMsrHwpRequest, ask);
	return highest << 8 | lowest;
#else
	return 0;
#endif
	}
