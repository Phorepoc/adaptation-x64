// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// xk_usbhost.cpp -- the PC board's side of phe_usb_port.h for the FreeBSD USB host (pheusb's phe_usb_hc.c attaches the
// xHCI driver, its phe_usb_ekern.cpp runs the stack in a kernel DFC thread). It finds the xHCI controllers on
// the PCI bus (class 0C0330, through the scan in xk_pci.h), turns on memory decode and bus mastering, sizes and maps
// BAR0 uncached, and lists them for the stack as "xhci" controllers; the stack then takes them from the BIOS, resets
// and starts them. A controller's interrupt comes as a message (MSI) and starts a pass of the stack; the INTx line stays disabled at
// the device (command bit 10). Without a message the stack polls at 1 ms.
// Built only with USB_HOST=1 (recipes/kernel.sh); called from the kernel's extension start (X64StartUsbHost).
#include <kernel/kern_priv.h>
#include <assp.h>
#include <e32keys.h>
#include "xk_pci.h"
#include "xk_interrupt.h"

extern "C" {
#include "phe_usb_port.h"
}

void DebugOutputChar(TUint aChar);			// xk_entry.cpp (a C++ function)

// The aNth (from 0) function whose class code, subclass and programming interface (config dword 8, bits 31..8:
// 0x0C0330 = USB xHCI) are aClass24, in the same bus walk as XkPciFindOn. aSeen counts the matches so far.
static TBool XkPciFindNthOn(TInt aBus, TUint32 aClass24, TInt aNth, TInt& aSeen, SPciLoc& aLoc, TInt aMaxBus, TInt aDepth)
	{
	for (TInt dev = 0; dev < 32; ++dev)
		{
		const TUint32 id0 = XkPciRead(aBus, dev, 0, 0);
		if ((id0 & 0xFFFF) == 0xFFFF)
			continue;
		const TInt fns = (XkPciRead(aBus, dev, 0, 0x0C) & 0x800000) ? 8 : 1;
		for (TInt fn = 0; fn < fns; ++fn)
			{
			const TUint32 id = fn ? XkPciRead(aBus, dev, fn, 0) : id0;
			if ((id & 0xFFFF) == 0xFFFF)
				continue;
			if ((XkPciRead(aBus, dev, fn, 8) >> 8) == aClass24 && aSeen++ == aNth)
				{
				aLoc.iBus = aBus; aLoc.iDev = dev; aLoc.iFn = fn;
				return ETrue;
				}
			if (aDepth > 0 && XkPciIsBridge(aBus, dev, fn))
				{
				const TInt sec = (TInt)((XkPciRead(aBus, dev, fn, 0x18) >> 8) & 0xFF);
				if (sec > aBus && sec <= aMaxBus && XkPciFindNthOn(sec, aClass24, aNth, aSeen, aLoc, aMaxBus, aDepth - 1))
					return ETrue;
				}
			}
		}
	return EFalse;
	}

static TBool XkPciFindNth(TUint32 aClass24, TInt aNth, SPciLoc& aLoc, TInt aMaxBus = 255)
	{ TInt seen = 0; return XkPciFindNthOn(0, aClass24, aNth, seen, aLoc, aMaxBus, 8); }

static const TInt KMaxXhci = 4;
static const TUint32 KClassXhci = 0x0C0330;		// serial bus, USB, programming interface 0x30 = xHCI

struct SXhci
	{
	TLinAddr iBase;
	TUint iSize;
	SPciLoc iLoc;
	};
static SXhci gXhci[KMaxXhci];
static TInt gXhciCount;

extern "C" int phe_usb_board_init(void)
	{
	for (TInt n = 0; n < KMaxXhci; ++n)
		{
		SPciLoc loc;
		if (!XkPciFindNth(KClassXhci, n, loc))
			break;
		const TInt b = loc.iBus, d = loc.iDev, f = loc.iFn;
		const TUint32 id = XkPciRead(b, d, f, 0);
		const TUint32 cmd = XkPciRead(b, d, f, 0x04);
		XkPciWrite16(b, d, f, 0x04, (TUint16)(cmd & ~0x7u));		// decode off while BAR0 is sized
		const TUint32 bar = XkPciRead(b, d, f, 0x10);
		XkPciWrite(b, d, f, 0x10, 0xFFFFFFFFu);
		const TUint32 sz = XkPciRead(b, d, f, 0x10);
		XkPciWrite(b, d, f, 0x10, bar);
		const TBool is64 = ((bar >> 1) & 3) == 2;
		const TUint32 hi = is64 ? XkPciRead(b, d, f, 0x14) : 0;
		const TPhysAddr base = (TPhysAddr)((TUint64)hi << 32 | (bar & ~0xFu));
		const TUint size = (~(sz & ~0xFu)) + 1;
		if ((hi != 0 && sizeof(TPhysAddr) == 4) || base == 0 || size < 0x1000 || (bar & 1))
			{
			Kern::Printf("[usbh] xHCI %04x:%04x at %02x:%02x.%d: BAR0 %08x:%08x unusable (unassigned, I/O, or above 4 GB on 32 bit)",
							id & 0xFFFF, id >> 16, b, d, f, hi, bar);
			continue;
			}
		XkPciWrite16(b, d, f, 0x04, (TUint16)(cmd | 0x6u | 0x400u));	// memory decode + bus master, INTx off
		XkPciBusOffOnCrash(b, d, f);
		DPlatChunkHw* ch = NULL;
		TInt r = DPlatChunkHw::New(ch, base, size, EMapAttrSupRw | EMapAttrFullyBlocking);
		if (r != KErrNone)
			{
			Kern::Printf("[usbh] xHCI at %02x:%02x.%d: mapping BAR0 failed (%d)", b, d, f, r);
			continue;
			}
		SXhci& x = gXhci[gXhciCount++];
		x.iBase = ch->LinearAddress();
		x.iSize = size;
		x.iLoc = loc;
		Kern::Printf("[usbh] xHCI %04x:%04x at %02x:%02x.%d, BAR0 %lx (%x bytes) mapped uncached at %lx",
						id & 0xFFFF, id >> 16, b, d, f, (TUint64)base, size, (TUint64)x.iBase);
		}
	if (!gXhciCount)
		{
		Kern::Printf("[usbh] no xHCI controller on the PCI bus");
		return KErrNotFound;
		}
	return KErrNone;
	}

extern "C" void phe_usb_isr(void);					// pheusb: ekern/phe_usb_ekern.cpp
static void MsiIsr(TAny*)
	{
	phe_usb_isr();
	}

extern "C" int phe_usb_board_hc(const char* aKind, int aN, struct phe_usb_hc_cfg* aCfg)
	{
	if (aKind[0] != 'x' || aN < 0 || aN >= gXhciCount)
		return -1;
	aCfg->base = gXhci[aN].iBase;
	aCfg->size = gXhci[aN].iSize;
	static TUint32 bound, messages;			// the stack asks several times
	if (!(bound & 1u << aN))
		{
		bound |= 1u << aN;
		const SPciLoc& l = gXhci[aN].iLoc;
		const TInt r = X64MsiBind(l.iBus, l.iDev, l.iFn, &MsiIsr, NULL);
		if (r == KErrNone)
			messages |= 1u << aN;
		Kern::Printf("[usbh] xHCI at %02x:%02x.%d: %s (%d)", l.iBus, l.iDev, l.iFn, r == KErrNone ? "interrupts as messages" : "polled", r);
		}
	aCfg->irq = (messages & 1u << aN) ? PHE_USB_IRQ_MESSAGE : PHE_USB_IRQ_NONE;
	return 0;
	}

// the stack's debug output (phe_usb_printf) goes to the kernel's debug serial
extern "C" void ekseam_puts(const char* aStr)
	{
	// one string at a time: the USB thread and the extension start run on different CPUs
	static volatile TInt lock;
	const TInt irq = NKern::DisableAllInterrupts();
	while (__sync_lock_test_and_set(&lock, 1))
		{}
	for (; *aStr; ++aStr)
		{
		if (*aStr == '\n')
			DebugOutputChar('\r');
		DebugOutputChar((TUint8)*aStr);
		}
	__sync_lock_release(&lock);
	NKern::RestoreInterrupts(irq);
	}


TInt UsbCommInstall()						// pheusb ekern/phe_usb_ekern.cpp installs the serial ports as a Comm PDD through this: none on the PC
	{
	return KErrNone;
	}

TInt InitExtension_usbhost();				// pheusb: ekern/phe_usb_ekern.cpp
TInt UsbhostLddInstall();				// pheusb: ldd/usbhost_ldd.cpp (the USBHUBDRIVER and USBDI logical devices)

// USB keyboards and pointers (pheusb ekern/phe_usb_hid_ekern.cpp): the board's keymap as on the i8042 (xk_keyboard.cpp):
// F9 = a short press of the phone's power key, F10 = its Menu key
typedef TInt (*TPheUsbKeyRemap)(TInt aStdKey);
void PheUsbHidStart(TInt aWidth, TInt aHeight, TPheUsbKeyRemap aRemap);
void X64PowerButtonInput();				// xk_power.cpp
static TInt BoardKey(TInt aStd)
	{
	X64PowerButtonInput();
	return aStd == EStdKeyF9 ? EStdKeyDevice2 : aStd == EStdKeyF10 ? EStdKeyApplication0 : aStd;
	}
#ifndef XK_SCREEN_W
#define XK_SCREEN_W 360
#define XK_SCREEN_H 640
#endif

void X64StartUsbHost()
	{
	PheUsbHidStart(XK_SCREEN_W, XK_SCREEN_H, &BoardKey);
	NKern::ThreadEnterCS();
	TInt r = InitExtension_usbhost();
#ifndef XK_USB_NO_LDD
	if (r == KErrNone)
		r = UsbhostLddInstall();
#endif
	NKern::ThreadLeaveCS();
	Kern::Printf("[usbh] InitExtension_usbhost -> %d", r);
	}
