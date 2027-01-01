// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0
// protecttest.h -- between protecttest.exe and its driver (not in an image)
#ifndef PROTECTTEST_H
#define PROTECTTEST_H
#include <e32cmn.h>
#include <e32ver.h>

_LIT(KProtectTestName, "protecttest");

struct TProtectRegs
	{
	TUint64 iCr0, iCr4, iEfer, iCpuid7;			// iCpuid7: EBX | ECX << 32
	};

enum TProtectControl
	{
	EProtectRegs,								// a1 = TProtectRegs*, a2 = processor
	EProtectWriteKernel,						// writes a byte of the kernel's code with the value it has; KErrNone = it could
	EProtectRunUser,							// a1 = an address in the program: the kernel jumps there; KErrNone = it ran
	EProtectRunData,							// the kernel jumps into memory of its own heap; KErrNone = it ran
	EProtectReadUser,							// a1 = an address in the program: the kernel reads it directly, not through its copy functions
	EProtectSetCr0Wp,							// a1 = 0 or 1, every processor
	EProtectSetCr4,								// a1 = the bits to set, a2 = the bits to clear, every processor
	EProtectPin,								// this thread runs on processor a1 from now on (-1 = on any)
	EProtectOverflow,							// uses up the kernel stack of this thread; does not come back
	EProtectTrap								// a1 = 2 (non-maskable interrupt) or 18 (machine check), as an INT instruction; does not come back
	};

#ifndef __KERNEL_MODE__
#include <e32std.h>
class RProtectTest : public RBusLogicalChannel
	{
public:
	TInt Open()										{ return DoCreate(KProtectTestName, TVersion(1, 0, 0), KNullUnit, NULL, NULL); }
	TInt Regs(TProtectRegs& aRegs, TInt aCpu)		{ return DoControl(EProtectRegs, &aRegs, (TAny*)(TLinAddr)aCpu); }
	TInt Control(TProtectControl aWhat, TAny* a1 = 0, TAny* a2 = 0)	{ return DoControl(aWhat, a1, a2); }
	};
#endif
#endif
