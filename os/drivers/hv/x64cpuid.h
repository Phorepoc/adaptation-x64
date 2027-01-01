// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0
// x64cpuid.h -- what a PC guest is told about its processor: the real one's CPUID answers, without what a guest cannot use here
// (XSAVE and with it AVX, MONITOR, performance counters, virtualization, power management) and with its own topology, clock
// and hypervisor leaves. Pure logic, compiled by the host test (tests/hv) too.
// Provenance: basis: Intel SDM volume 2, CPUID; volume 3, 20.7.3 (the TSC's rate from leaf 15h); the hypervisor range 40000000h and its
//   timing leaf 40000010h as commonly documented. derived: new code (Phorepoc). not-read: KVM (GPL).
#ifndef __PHE_HV_X64CPUID_H__
#define __PHE_HV_X64CPUID_H__

typedef unsigned int THvU32;
typedef unsigned long long THvU64;

struct THvCpuid { THvU32 iA, iB, iC, iD; };

struct THvCpuidInfo
	{
	int iCpu, iCpus;
	THvU64 iTscHz;
	bool iInvpcid;				// the host lets a guest use it
	int iPhysBits;
	};

const THvU32 KHvCpuidLast = 0x16, KHvCpuidLastExt = 0x80000008;

// aHost: the processor's answer to (aLeaf, aSub). aLeaf has been through HvCpuidLeaf
inline void HvCpuid(THvU32 aLeaf, THvU32 aSub, const THvCpuidInfo& aI, THvCpuid& aR)
	{
	const THvCpuid zero = { 0, 0, 0, 0 };
	int shift = 0;
	while ((1 << shift) < aI.iCpus) ++shift;
	switch (aLeaf)
		{
		case 0: if (aR.iA > KHvCpuidLast) aR.iA = KHvCpuidLast; break;
		case 1:
			aR.iB = (aR.iB & 0xFFFF) | (THvU32)(1 << shift) << 16 | (THvU32)aI.iCpu << 24;
			// kept: SSE3, PCLMULQDQ, SSSE3, CMPXCHG16B, SSE4.1, SSE4.2, MOVBE, POPCNT, AES, RDRAND. Added: x2APIC, TSC deadline, "a hypervisor"
			aR.iC = (aR.iC & (1u << 0 | 1u << 1 | 1u << 9 | 1u << 13 | 1u << 19 | 1u << 20 | 1u << 22 | 1u << 23 | 1u << 25 | 1u << 30)) | 1u << 21 | 1u << 24 | 1u << 31;
			if (aI.iInvpcid) aR.iC |= 1u << 17;
			aR.iD &= ~(1u << 21 | 1u << 22 | 1u << 29 | 1u << 31);				// DS, ACPI, TM, PBE
			aR.iD = aI.iCpus > 1 ? aR.iD | 1u << 28 : aR.iD & ~(1u << 28);
			break;
		case 2: break;
		case 4:									// caches: shared as the guest's processors are
			if (!(aR.iA & 31)) break;
			aR.iA = (aR.iA & 0x3FFF) | (THvU32)((1 << shift) - 1) << 26 | ((aR.iA >> 5 & 7) >= 3 ? (THvU32)((1 << shift) - 1) << 14 : 0);
			break;
		case 6: aR = zero; aR.iA = 4; break;		// the APIC timer never stops
		case 7:
			if (aSub) { aR = zero; break; }
			aR.iA = 0;
			// kept: FSGSBASE, BMI1, SMEP, BMI2, ERMS, INVPCID, RDSEED, ADX, SMAP, CLFLUSHOPT, CLWB, SHA
			aR.iB &= 1u << 0 | 1u << 3 | 1u << 7 | 1u << 8 | 1u << 9 | (aI.iInvpcid ? 1u << 10 : 0) | 1u << 18 | 1u << 19 | 1u << 20 | 1u << 23 | 1u << 24 | 1u << 29;
			aR.iC = 0;
			aR.iD &= 1u << 10;					// MD_CLEAR: VERW empties the buffers, in a guest too
			break;
		case 0xB:
			aR.iC = aSub & 0xFF; aR.iD = (THvU32)aI.iCpu;
			if (aSub == 0) { aR.iA = 0; aR.iB = 1; aR.iC |= 1 << 8; }
			else if (aSub == 1) { aR.iA = (THvU32)shift; aR.iB = (THvU32)aI.iCpus; aR.iC |= 2 << 8; }
			else aR.iA = aR.iB = 0;
			break;
		case 0x15:								// TSC = ECX * EBX / EAX; the APIC timer runs at ECX
			aR.iA = 1; aR.iB = 1u << 6; aR.iC = (THvU32)(aI.iTscHz >> 6); aR.iD = 0;
			break;
		case 0x16: aR.iA = aR.iB = (THvU32)(aI.iTscHz / 1000000); aR.iC = 100; aR.iD = 0; break;
		case 0x40000000: aR.iA = 0x40000010; aR.iB = 0x48656850; aR.iC = 0x65685076; aR.iD = 0x00007648; break;		// "PhehvPhehv"
		case 0x40000010: aR = zero; aR.iA = (THvU32)(aI.iTscHz / 1000); aR.iB = (THvU32)((aI.iTscHz >> 6) / 1000); break;
		case 0x80000000: if (aR.iA > KHvCpuidLastExt) aR.iA = KHvCpuidLastExt; break;
		case 0x80000001: aR.iC &= 1u << 0 | 1u << 5 | 1u << 8; aR.iD &= 1u << 11 | 1u << 20 | 1u << 26 | 1u << 27 | 1u << 29; aR.iA = aR.iB = 0; break;
		case 0x80000002: case 0x80000003: case 0x80000004: case 0x80000006: break;
		case 0x80000007: aR.iA = aR.iB = aR.iC = 0; aR.iD &= 1u << 8; break;
		case 0x80000008: aR.iA = (aR.iA & 0xFF00) | (THvU32)aI.iPhysBits; aR.iB = aR.iC = aR.iD = 0; break;
		default: aR = zero;
		}
	}

// the leaf the processor is asked for: one beyond the last means the last basic one
inline THvU32 HvCpuidLeaf(THvU32 aLeaf)
	{
	if (aLeaf <= KHvCpuidLast || (aLeaf >= 0x80000000 && aLeaf <= KHvCpuidLastExt) || (aLeaf >= 0x40000000 && aLeaf < 0x40000100)) return aLeaf;
	return aLeaf >= 0x80000000 || aLeaf >= 0x40000000 ? 0x40000001 : KHvCpuidLast;
	}
#endif
