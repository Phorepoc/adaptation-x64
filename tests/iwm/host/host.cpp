// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// host.cpp -- the functions of host/kernel/kernel.h
#include <kernel/kernel.h>
#include <stdarg.h>
#include <stdio.h>
#include <wlanwha.h>
#include <wlanpddiface.h>
extern "C" {
#include "shim/shim_rt.h"
}

extern "C" uint64_t now;
DPhysicalDevice* TheHostPdd;
static TDfc* Queue;						// the most urgent first
static NTimer* Timers;

TBool TDfc::Enque()
	{
	if (iOn)
		return EFalse;
	TDfc** p = &Queue;
	while (*p && (*p)->iPriority >= iPriority)
		p = &(*p)->iNext;
	iNext = *p;
	*p = this;
	iOn = ETrue;
	return ETrue;
	}

TBool TDfc::Cancel()
	{
	for (TDfc** p = &Queue; *p; p = &(*p)->iNext)
		if (*p == this)
			{
			*p = iNext;
			iOn = EFalse;
			return ETrue;
			}
	return EFalse;
	}

TInt NTimer::OneShot(TInt aTicks)
	{
	TBool known = EFalse;
	for (NTimer* t = Timers; t; t = t->iNext)
		known |= t == this;
	if (!known)
		{
		iNext = Timers;
		Timers = this;
		}
	iDue = now + 1000ull * aTicks;
	return KErrNone;
	}

TBool NTimer::Cancel() { iDue = 0; return iDfc.Cancel(); }
TUint32 NKern::TickCount() { return now / 1000; }

void HostRunDfcs()
	{
	for (NTimer* t = Timers; t; t = t->iNext)
		if (t->iDue && t->iDue <= now)
			{
			t->iDue = 0;
			t->iDfc.Enque();
			}
	while (TDfc* d = Queue)
		{
		Queue = d->iNext;
		d->iOn = EFalse;
		d->iFn(d->iPtr);
		}
	}

TInt Kern::InstallPhysicalDevice(DPhysicalDevice* aDevice)
	{
	TheHostPdd = aDevice;
	return aDevice->Install();
	}

extern "C" TDfcQue* A64WlanDfcQ() { return 0; }
extern "C" void ekseam_puts(const char* s) { fputs(s, stdout); }
extern "C" void ekseam_puthex(TUint32 v) { printf("%08x\n", v); }

extern "C" void shim_log(const char* aFmt, ...)
	{
	char line[1024];
	va_list a;
	va_start(a, aFmt);
	vsnprintf(line, sizeof(line), aFmt, a);
	va_end(a);
	if (getenv("QUIET") == 0)
		printf("%8.3f %s\n", now / 1e6, line);
	}
