// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// phe_iwm_ekern.cpp -- the kernel side of the Intel WiFi driver (phe_iwm.h): it finds the chip on the PCI bus, maps its registers, takes its interrupt as
// a message and runs the driver in one DFC thread, "Wlan". The firmware is a file of the ROM, \resource\wlan\<the name Intel gives it>; without it, or
// without a chip, nothing runs.
// Above it is the system's own WLAN stack: "wlan", the 2010 logical device (the UMAC, built into the kernel like the other built-in drivers), over
// "wlan.phys" (a64wlanpdd.cpp). XK_IWM_SCAN=1 (a test build) has neither: it scans all channels and counts what it hears, without the names of the networks.
// XK_WLAN_PRETEND (another one) has no chip: a pretended one, with a base station, stands in for it (tests/iwm/ekern).
#include <kernel/kern_priv.h>
#include <kernel/kernel.h>
#include <kernel/kpower.h>
#include <platform.h>
#include <e32rom.h>
#include "xk_pci.h"
#include "xk_interrupt.h"
#include "phe_iwm.h"
#include "a64wlan_api.h"
#ifdef XK_WLAN_PRETEND
#include "../../../../tests/iwm/ekern/pretend.h"
#endif

#ifndef XK_IWM_SCAN
#define XK_IWM_SCAN 0
#endif

TBool X64OnCrash(void (*aFn)());					// xe_nkern.cpp
#if !XK_IWM_SCAN
DLogicalDevice* CreateLogicalDevice_wlanldd();	// the wlanldd's entry point, renamed by recipes/kernel.sh
extern "C" void A64WlanPddInstall();				// a64wlanpdd.cpp
#endif

static TDynamicDfcQue* gQ;
static TDfc* gServiceDfc;
static TDfc* gStartDfc;
static NTimer* gTick;					// the driver's next time-out
static SPciLoc gLoc;
static TLinAddr gRegs;
static TUint gRegsSize;
static TUint32 gId;
static TBool gRunning;
static volatile TBool gIrq;

// --- the thread's sleep: until the chip's interrupt or a time
static NFastSemaphore gWait;
static volatile TInt gWaiting;
static TDfc* gWakeIdfc;
static NTimer* gWaitTimer;

static void WakeIdfc(TAny*)
	{
	if (__e32_atomic_swp_ord32(&gWaiting, 0))
		NKern::FSSignal(&gWait);
	}

static void WaitTimerFn(TAny*)
	{
	gWakeIdfc->Add();
	}

static void Isr(TAny*)
	{
	gIrq = ETrue;
	gWakeIdfc->Add();
	if (gRunning)
		gServiceDfc->Add();
	}

extern "C" void phe_iwm_wait_us(unsigned int aUs)
	{
#ifdef XK_WLAN_PRETEND
	if (PretendWork(phe_iwm_time_us()))
		return;
	aUs = Min(aUs, 1000u);
#endif
	if (gIrq)
		{
		gIrq = EFalse;
		return;
		}
	gWait.iOwningThread = NKern::CurrentThread();
	__e32_atomic_store_ord32(&gWaiting, 1);
	gWaitTimer->OneShot(Max(1, NKern::TimerTicks((aUs + 999) / 1000)));
	if (!gIrq || !__e32_atomic_swp_ord32(&gWaiting, 0))	// it came in between, and nobody has signalled: no wait
		NKern::FSWait(&gWait);
	gWaitTimer->Cancel();
	gIrq = EFalse;
	}

static void TickFn(TAny*)
	{
	gServiceDfc->Add();
	}

static void ServiceDfcFn(TAny*)
	{
	gIrq = EFalse;
#ifdef XK_WLAN_PRETEND
	PretendWork(phe_iwm_time_us());
	const TUint us = Min(phe_iwm_service(), 2000u);			// nothing else wakes it
#else
	const TUint us = phe_iwm_service();
#endif
	gTick->Cancel();
	gTick->OneShot(Max(1, NKern::TimerTicks((us + 999) / 1000)));
	}

// --- what the driver needs
static NFastMutex gTxLock;
extern "C" void phe_iwm_lock(void) { NKern::FMWait(&gTxLock); }
extern "C" void phe_iwm_unlock(void) { NKern::FMSignal(&gTxLock); }
extern "C" void a64wlan_kick_tx(void)
	{
	if (gRunning)
		gServiceDfc->Enque();
	}

extern "C" void phe_iwm_puts(const char* aText)
	{
	static char line[200];
	static TInt n;
	for (; *aText; ++aText)
		{
		if (*aText != '\n' && n < (TInt)sizeof(line) - 1)
			line[n++] = *aText;
		if (*aText == '\n' || n == (TInt)sizeof(line) - 1)
			{
			line[n] = 0;
			n = 0;
			Kern::Printf("[wlan] %s", line);
			}
		}
	}

// --- and what a64wlanpdd.cpp and a64wlansec.cpp need
extern "C" TDfcQue* A64WlanDfcQ() { return gQ; }
// (weak: the USB host's kernel side has them too)
extern "C" __attribute__((weak)) void ekseam_puts(const char* aText) { Kern::Printf("%s", aText); }
extern "C" __attribute__((weak)) void ekseam_puthex(TUint32 aVal) { Kern::Printf("%08x", aVal); }
extern "C" int phe_iwm_vsnprintf(char*, size_t, const char*, __builtin_va_list);
extern "C" void shim_log(const char* aFmt, ...)
	{
	char line[400];
	__builtin_va_list a;
	__builtin_va_start(a, aFmt);
	phe_iwm_vsnprintf(line, sizeof(line), aFmt, a);
	__builtin_va_end(a);
	// a line of Kern::Printf() holds 256 characters, one more is a panic
	static const TInt KPart = 200;
	TInt n = 0;
	while (line[n])
		++n;
	for (TInt i = 0; i == 0 || i < n; i += KPart)
		{
		const char c = i + KPart < n ? line[i + KPart] : 0;
		if (c)
			line[i + KPart] = 0;
		Kern::Printf("%s%s", i ? "... " : "", line + i);
		if (c)
			line[i + KPart] = c;
		}
	}

extern "C" uint64_t phe_iwm_time_us(void)
	{
	static TUint32 perUs;
	if (!perUs)
		perUs = Max(1u, NKern::TimestampFrequency() / 1000000u);
	return NKern::Timestamp() / perUs;
	}

extern "C" void phe_iwm_delay_us(unsigned int aUs)
	{
	for (; aUs > 1000; aUs -= 1000)
		Kern::NanoWait(1000000);
	Kern::NanoWait(aUs * 1000);
	}

extern "C" uint32_t phe_iwm_pci_read(int aReg)
	{
#ifdef XK_WLAN_PRETEND
	return aReg == 4 ? 0x00100006 : aReg == 0x34 ? 0x40 : aReg == 0x40 ? 0x10 : 0;
#endif
	return XkPciRead(gLoc.iBus, gLoc.iDev, gLoc.iFn, aReg);
	}

extern "C" void phe_iwm_pci_write(int aReg, uint32_t aVal)
	{
#ifdef XK_WLAN_PRETEND
	return;
#endif
	if (aReg == 4)
		XkPciWrite16(gLoc.iBus, gLoc.iDev, gLoc.iFn, 4, (TUint16)(aVal | 0x400));	// the command half only (the other clears flags); INTx stays off
	else
		XkPciWrite(gLoc.iBus, gLoc.iDev, gLoc.iFn, aReg, aVal);
	}

extern "C" void* phe_iwm_heap_alloc(size_t aSize)
	{
	NKern::ThreadEnterCS();
	TAny* p = Kern::AllocZ(aSize);
	NKern::ThreadLeaveCS();
	return p;
	}

extern "C" void phe_iwm_heap_free(void* aPtr)
	{
	NKern::ThreadEnterCS();
	Kern::Free(aPtr);
	NKern::ThreadLeaveCS();
	}

extern "C" int phe_iwm_dma_region(size_t aSize, void** aVa, uint64_t* aPa)
	{
	TPhysAddr phys;
	DPlatChunkHw* ch = NULL;
	NKern::ThreadEnterCS();
	TInt r = Epoc::AllocPhysicalRam((TInt)aSize, phys, 12);
	if (r == KErrNone)
		{
		// a PC's devices see the processors' caches. The chip reaches 36 address bits, which is 64 GB
		r = (TUint64)phys + aSize > 0x1000000000ull ? KErrNotSupported : DPlatChunkHw::New(ch, phys, (TInt)aSize, EMapAttrSupRw | EMapAttrCachedMax);
		if (r != KErrNone)
			Epoc::FreePhysicalRam(phys, (TInt)aSize);
		}
	NKern::ThreadLeaveCS();
	if (r != KErrNone)
		{
		Kern::Printf("[wlan] no memory for the chip: %d", r);
		return r;
		}
	*aVa = (TAny*)ch->LinearAddress();
	*aPa = phys;
	memclr(*aVa, aSize);
#ifdef XK_WLAN_PRETEND
	chip_memory(*aVa, *aPa, aSize);
#endif
	return 0;
	}

// --- the firmware out of the ROM's directory
static TBool NameIs(const TRomEntry* aEntry, const char* aName)
	{
	TInt n = 0;
	while (aName[n])
		++n;
	if (aEntry->iNameLength != n)
		return EFalse;
	const TUint16* u = (const TUint16*)aEntry->iName;
	for (TInt i = 0; i < n; ++i)
		{
		TUint c = u[i], a = (TUint8)aName[i];
		if (c >= 'A' && c <= 'Z')
			c += 32;
		if (a >= 'A' && a <= 'Z')
			a += 32;
		if (c != a)
			return EFalse;
		}
	return ETrue;
	}

static const TRomEntry* FindIn(const TRomDir* aDir, const char* aName)
	{
	const TUint8* p = (const TUint8*)&aDir->iEntry;
	const TUint8* const end = p + aDir->iSize;
	while (p < end)
		{
		const TRomEntry* e = (const TRomEntry*)p;
		if (NameIs(e, aName))
			return e;
		p += (KRomEntrySize + e->iNameLength * 2 + sizeof(TLinAddr) - 1) & ~(sizeof(TLinAddr) - 1);	// entries start at a multiple of an address's size
		}
	return NULL;
	}

extern "C" const void* phe_iwm_firmware(const char* aName, size_t* aSize)
	{
#ifdef XK_WLAN_PRETEND
	return chip_file(aSize);
#endif
	const char* const path[] = { "resource", "wlan", aName };
	const TRomRootDirectoryList* roots = (const TRomRootDirectoryList*)Epoc::RomHeader().iRomRootDirectoryList;
	if (!roots || roots->iNumRootDirs < 1)
		return NULL;
	const TRomDir* dir = (const TRomDir*)roots->iRootDir[0].iAddressLin;
	for (TInt i = 0; ; ++i)
		{
		const TRomEntry* e = FindIn(dir, path[i]);
		if (!e)
			{
			Kern::Printf("[wlan] the ROM has no \\resource\\wlan\\%s", aName);
			return NULL;
			}
		if (i == 2)
			{
			*aSize = e->iSize;
			return (const TAny*)e->iAddressLin;
			}
		dir = (const TRomDir*)e->iAddressLin;
		}
	}

// --- what the radio hears: counted by channel, no names
struct SHeard { TUint8 iAddr[6]; TUint8 iChannel; TInt8 iDbm; };
static const TInt KMaxHeard = 64;
static SHeard gHeard[KMaxHeard];
static TInt gHeardCount, gBeacons, gProbeResponses, gOther, gTooMany;

extern "C" void phe_iwm_rx(const uint8_t* aFrame, int aLen, int aDbm, int aChannel, unsigned int)
	{
	if (aLen < 24)
		return;
	if (aFrame[0] == 0x80)
		++gBeacons;
	else if (aFrame[0] == 0x50)
		++gProbeResponses;
	else
		{
		++gOther;
		return;
		}
	for (TInt i = 0; i < gHeardCount; ++i)
		if (memcompare(gHeard[i].iAddr, 6, aFrame + 16, 6) == 0)
			{
			if (aDbm > gHeard[i].iDbm)
				{
				gHeard[i].iDbm = (TInt8)aDbm;
				gHeard[i].iChannel = (TUint8)aChannel;
				}
			return;
			}
	if (gHeardCount == KMaxHeard)
		{
		++gTooMany;
		return;
		}
	SHeard& h = gHeard[gHeardCount++];
	memcpy(h.iAddr, aFrame + 16, 6);
	h.iDbm = (TInt8)aDbm;
	h.iChannel = (TUint8)aChannel;
	}

extern "C" void phe_iwm_scan_done(void)
	{
#if XK_IWM_SCAN
	Kern::Printf("[wlan] scan done: %d beacons, %d probe responses, %d other frames; %d base stations%s", gBeacons, gProbeResponses, gOther, gHeardCount,
		gTooMany ? " (and more)" : "");
	for (TInt c = 1; c < 200; ++c)
		{
		TInt n = 0, best = -128;
		for (TInt i = 0; i < gHeardCount; ++i)
			if (gHeard[i].iChannel == c)
				{
				++n;
				best = Max(best, (TInt)gHeard[i].iDbm);
				}
		if (n)
			Kern::Printf("[wlan]   channel %d: %d, the strongest %d dBm", c, n, best);
		}
	gHeardCount = gBeacons = gProbeResponses = gOther = gTooMany = 0;
#endif
	}

// --- the end, when the kernel has crashed
static void CrashStop()
	{
	phe_iwm_crash();			// and then its bus goes off, which is the part that lasts
	}

// --- the start
static volatile TBool gStarted;					// StartDfcFn has been through: the chip answers or never will

// For whoever needs the station's address before the stack runs, from any thread
extern "C" TBool A64WlanEnsureProbed(TInt aTimeoutMs)
	{
	for (TInt waited = 0; gQ && !gStarted && waited < aTimeoutMs; waited += 20)
		NKern::Sleep(NKern::TimerTicks(20));
	return a64wlan_is_probed() != 0;
	}

// The WLAN engine gets the station's address from the power HAL (EPhHalPowerWlanMac); everything else goes on to the HAL that was there
extern DPowerHal* X64PowerHal;					// xk_acpiec.cpp
class DWlanPowerHal : public DPowerHal
	{
public:
	DWlanPowerHal() : iNext(X64PowerHal) { Register(); X64PowerHal = this; }
	TInt PowerHalFunction(TInt aFunction, TAny* a1, TAny* a2);
private:
	DPowerHal* iNext;
	};
TInt DWlanPowerHal::PowerHalFunction(TInt aFunction, TAny* a1, TAny* a2)
	{
	if (aFunction != 0x574C)					// core phhal.h EPhHalPowerWlanMac: a1 = a TDes8 for 6 bytes
		return iNext ? iNext->PowerHalFunction(aFunction, a1, a2) : KErrNotSupported;
	if (!A64WlanEnsureProbed(20000))
		return KErrNotReady;
	TUint8 mac[6];
	a64wlan_mac_addr(mac);
	Kern::InfoCopy(*(TDes8*)a1, TPtrC8(mac, 6));
	return KErrNone;
	}

static void StartDfcFn(TAny*)
	{
	TInt r = phe_iwm_attach(gId, (volatile TAny*)gRegs, gRegsSize);
	if (r == 0)
		r = phe_iwm_probe();
	struct phe_iwm_status s;
	phe_iwm_status(&s);
	Kern::Printf("[wlan] %s (%d): hardware %x, firmware %s, %s, address %02x:%02x:%02x:%02x:%02x:%02x, 5 GHz %d, n %d, ac %d, antennas tx %x rx %x",
		r == 0 ? "the chip answers" : "the chip did not start", r, s.hw_rev, s.fw, s.ok ? "alive" : "not alive", s.mac[0], s.mac[1], s.mac[2], s.mac[3],
		s.mac[4], s.mac[5], s.band5, s.ht, s.vht, s.tx_ant, s.rx_ant);
	Kern::Printf("[wlan] %d interrupts, memory %d of %d KB", s.interrupts, s.mem_used >> 10, s.mem_size >> 10);
#if XK_IWM_SCAN
	if (r == 0)
		{
		r = phe_iwm_up();
		Kern::Printf("[wlan] up: %d", r);
		}
#endif
	if (r == 0)
		{
		gRunning = ETrue;
		ServiceDfcFn(NULL);
		}
	gStarted = ETrue;
	}

static TInt Start()
	{
#ifdef XK_WLAN_PRETEND
	gId = KPretendId;
	gRegs = PretendRegs();
	gRegsSize = 0x2000;
	TInt r;
#else
	// a network controller of another kind than Ethernet (class 0280) made by Intel; phe_iwm_attach() knows which
	if (!XkPciFind(0, 0x0280, gLoc))
		return KErrNotFound;
	gId = XkPciRead(gLoc.iBus, gLoc.iDev, gLoc.iFn, 0);
	if ((gId & 0xFFFF) != 0x8086)
		return KErrNotFound;
	const TInt b = gLoc.iBus, d = gLoc.iDev, f = gLoc.iFn;
	const TUint32 cmd = XkPciRead(b, d, f, 0x04);
	XkPciWrite16(b, d, f, 0x04, (TUint16)(cmd & ~0x7u));			// decode off while BAR0 is sized
	const TUint32 bar = XkPciRead(b, d, f, 0x10);
	XkPciWrite(b, d, f, 0x10, 0xFFFFFFFFu);
	const TUint32 sz = XkPciRead(b, d, f, 0x10);
	XkPciWrite(b, d, f, 0x10, bar);
	const TUint32 hi = ((bar >> 1) & 3) == 2 ? XkPciRead(b, d, f, 0x14) : 0;
	const TPhysAddr base = (TPhysAddr)((TUint64)hi << 32 | (bar & ~0xFu));
	gRegsSize = (~(sz & ~0xFu)) + 1;
	if (base == 0 || (bar & 1) || gRegsSize < 0x1000 || gRegsSize > 0x100000)
		{
		XkPciWrite16(b, d, f, 0x04, (TUint16)cmd);
		return KErrNotSupported;
		}
	XkPciWrite16(b, d, f, 0x04, (TUint16)(cmd | 0x406u));			// memory decode, bus master, INTx off
	DPlatChunkHw* ch = NULL;
	TInt r = DPlatChunkHw::New(ch, base, gRegsSize, EMapAttrSupRw | EMapAttrFullyBlocking);
	if (r != KErrNone)
		return r;
	gRegs = ch->LinearAddress();
#endif
	_LIT(KName, "Wlan");
	r = Kern::DynamicDfcQCreate(gQ, 24, KName);
	if (r != KErrNone)
		return r;
	gWakeIdfc = new TDfc(&WakeIdfc, NULL);
	gServiceDfc = new TDfc(&ServiceDfcFn, NULL, gQ, 1);
	gStartDfc = new TDfc(&StartDfcFn, NULL, gQ, 1);
	gWaitTimer = new NTimer(&WaitTimerFn, NULL);
	gTick = new NTimer(&TickFn, NULL);
	if (!gWakeIdfc || !gServiceDfc || !gStartDfc || !gWaitTimer || !gTick)
		return KErrNoMemory;
#ifndef XK_WLAN_PRETEND
	const TInt msi = X64MsiBind(b, d, f, &Isr, NULL);
	Kern::Printf("[wlan] %04x:%04x at %02x:%02x.%d, registers at %lx (%x bytes), %s (%d)", gId & 0xFFFF, gId >> 16, b, d, f, (TUint64)base, gRegsSize,
		msi == KErrNone ? "interrupts as messages" : "polled", msi);
	X64OnCrash(&CrashStop);
	XkPciBusOffOnCrash(b, d, f);
#endif
#if !XK_IWM_SCAN
	// Built in: the engine loads them by name, finds them there, and frees them when it is idle. The reference of their own keeps them
	DLogicalDevice* ld = CreateLogicalDevice_wlanldd();
	r = ld ? Kern::InstallLogicalDevice(ld) : KErrNoMemory;
	Kern::Printf("[wlan] the system's WLAN driver installed: %d", r);
	if (r == KErrNone)
		ld->Open();
	A64WlanPddInstall();
	if (!new DWlanPowerHal)
		return KErrNoMemory;
#endif
	gStartDfc->Enque();
	return KErrNone;
	}

// Called from a thread of the running system or from the kernel's extension start
void X64StartWlan()
	{
	NKern::ThreadEnterCS();
	const TInt r = Start();
	NKern::ThreadLeaveCS();
	if (r != KErrNone)
		Kern::Printf("[wlan] no Intel WiFi chip started (%d)", r);
	}
