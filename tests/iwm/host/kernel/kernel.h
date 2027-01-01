// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// kernel/kernel.h -- what a64wlanpdd.cpp and a64wlansec.cpp take from the kernel, in a program of the build machine: one thread, one queue of DFCs and
// a clock that is the pretended chip's (chip.h). host.cpp has the functions.
#ifndef HOST_KERNEL_H
#define HOST_KERNEL_H
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef int TInt;
typedef unsigned int TUint;
typedef int8_t TInt8;
typedef uint8_t TUint8;
typedef int16_t TInt16;
typedef uint16_t TUint16;
typedef int32_t TInt32;
typedef uint32_t TUint32;
typedef int64_t TInt64;
typedef uint64_t TUint64;
typedef int TBool;
typedef void TAny;
typedef uintptr_t TLinAddr;
enum { EFalse = 0, ETrue = 1 };
#define IMPORT_C
#define EXPORT_C
const TInt KErrNone = 0, KErrNoMemory = -4, KErrNotSupported = -5, KErrArgument = -6;

inline void memclr(TAny* aTo, TUint aLen) { memset(aTo, 0, aLen); }
inline TInt memcompare(const TUint8* aL, TInt aLl, const TUint8* aR, TInt aRl) { const TInt r = memcmp(aL, aR, aLl < aRl ? aLl : aRl); return r ? r : aLl - aRl; }
inline TInt Min(TInt a, TInt b) { return a < b ? a : b; }

class DBase
	{
public:
	virtual ~DBase() {}
	void* operator new(size_t aSize) { return calloc(1, aSize); }
	void operator delete(void* aPtr) { free(aPtr); }
	};

class TDfcQue;
typedef void (*TDfcFn)(TAny*);
class TDfc
	{
public:
	TDfc(TDfcFn aFn, TAny* aPtr, TDfcQue*, TInt aPriority) : iFn(aFn), iPtr(aPtr), iPriority(aPriority), iOn(EFalse), iNext(0) {}
	TBool Enque();
	TBool Cancel();
	TDfcFn iFn;
	TAny* iPtr;
	TInt iPriority;
	TBool iOn;
	TDfc* iNext;
	};

class NTimer
	{
public:
	NTimer(TDfcFn aFn, TAny* aPtr, TDfcQue* aQ, TInt aPriority) : iDfc(aFn, aPtr, aQ, aPriority), iDue(0), iNext(0) {}
	TInt OneShot(TInt aTicks);
	TBool Cancel();
	TDfc iDfc;
	TUint64 iDue;					// 0 = off
	NTimer* iNext;
	};

class NKern
	{
public:
	static TUint32 TickCount();
	static TInt TickPeriod() { return 1000; }
	static TInt TimerTicks(TInt aMs) { return aMs; }
	};

struct TVersion { TVersion() {} TVersion(TInt a, TInt b, TInt c) : iMajor(a), iMinor(b), iBuild(c) {} TInt iMajor, iMinor, iBuild; };
class TDesC { public: const char* iName; };
class TDesC8 {};
class TDes8 { public: TInt MaxLength() const { return 0; } void FillZ(TInt) {} };
#define _LIT(name, s) static const TDesC name = { s }

class DPhysicalDevice : public DBase
	{
public:
	virtual TInt Install() = 0;
	virtual void GetCaps(TDes8& aDes) const = 0;
	virtual TInt Create(DBase*& aChannel, TInt aUnit, const TDesC8* aInfo, const TVersion& aVer) = 0;
	virtual TInt Validate(TInt aUnit, const TDesC8* aInfo, const TVersion& aVer) = 0;
	TInt SetName(const TDesC* aName) { iName = aName->iName; return KErrNone; }
	TInt Open() { return KErrNone; }
	TUint iUnitsMask;
	TVersion iVersion;
	const char* iName;
	};

class Kern
	{
public:
	static TBool QueryVersionSupported(const TVersion&, const TVersion&) { return ETrue; }
	static TInt InstallPhysicalDevice(DPhysicalDevice* aDevice);
	};

// for the tests
extern DPhysicalDevice* TheHostPdd;
void HostRunDfcs();						// the WLAN thread, until it has nothing to do
#endif
