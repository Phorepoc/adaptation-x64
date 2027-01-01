// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// pretend.h -- the pretended chip for phe_iwm_ekern.cpp (WLAN=pretend, XK_WLAN_PRETEND). All of it in the thread "Wlan"
#ifndef PRETEND_H
#define PRETEND_H

static const TUint32 KPretendId = 0x095a8086;			// a 7265
TLinAddr PretendRegs();						// the chip comes to life; its registers are memory
TBool PretendWork(TUint64 aNow);				// the chip and the air do what is due at this time (us); true = it has raised its interrupt
extern "C" void chip_memory(void* aVa, uint64_t aPa, size_t aSize);
extern "C" const void* chip_file(size_t* aSize);

#endif
