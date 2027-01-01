// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0
// clocktest.h -- between clocktest.exe and its driver (not in an image)
#ifndef CLOCKTEST_H
#define CLOCKTEST_H
#include <e32cmn.h>
#include <e32ver.h>

_LIT(KClockTestName, "clocktest");

struct TClockSample								// taken at one moment, interrupts off
	{
	TUint64 iTsc;
	TUint32 iPm;								// ACPI PM timer, 3579545 Hz (0 = none)
	TUint32 iPmMask;
	TUint32 iTick;								// NKern::TickCount
	TUint32 iRtc;								// seconds of the day
	};
struct TClockMsr
	{
	TInt iCpu;
	TUint32 iMsr;
	TUint64 iValue;
	};

enum TClockControl
	{
	EClockSample,								// a1 = TClockSample*, a2 = 1: waits for the real-time clock's next second first
	EClockRead,									// a1 = TClockMsr*; KErrBadDescriptor = the processor does not have it
	EClockWrite,
	EClockRestart,								// the computer restarts
	EClockPin									// a1 = the only processor of the calling thread, -1 = any
	};

#ifndef __KERNEL_MODE__
#include <e32std.h>
class RClockTest : public RBusLogicalChannel
	{
public:
	TInt Open()										{ return DoCreate(KClockTestName, TVersion(1, 0, 0), KNullUnit, NULL, NULL); }
	TInt Control(TClockControl aWhat, TAny* a1 = 0, TAny* a2 = 0)	{ return DoControl(aWhat, a1, a2); }
	};
#endif
#endif
