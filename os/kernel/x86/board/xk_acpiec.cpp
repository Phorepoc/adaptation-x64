// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// xk_acpiec.cpp -- the PC board's ACPI embedded controller (GPD Win 2 port): xboot.cpp finds the EC's ports (ECDT, or a
// DSDT PNP0C09 at 0x62/0x66) and hands the data port over in KX64SuperSmiCmd's upper half; this reads the EC through
// xk_acpiec.h's ACPI 12.2 handshake.
//
// What the EC's RAM means is the board's DSDT's business (its EC OperationRegion fields). With no map for this board
// yet (the GPD Win 2's comes from its acpidump), the driver proves the EC answers and logs its first 64 bytes once --
// the raw material for the map -- and the battery/AC state is reported only for a board that has one (XK_EC_MAP).
#include <kernel/kern_priv.h>
#include "xk_board.h"
#include "xk_acpiec.h"

static TUint8 EcIn(void*, TUint16 aPort)
	{ TUint8 v; __asm__ __volatile__("in al, dx" : "=a"(v) : "d"(aPort)); return v; }
static void EcOut(void*, TUint16 aPort, TUint8 aVal)
	{ __asm__ __volatile__("out dx, al" : : "a"(aVal), "d"(aPort)); }

static AcpiEc::TIo TheEc;

TInt X64AcpiEcRead(TUint8 aAddr, TUint8& aVal)
	{
	return TheEc.iData ? AcpiEc::Read(TheEc, aAddr, aVal) : KErrNotSupported;
	}

void X64StartAcpiEc()
	{
	const TUint16 data = (TUint16)((TUint32)Kern::SuperPage().iReserved[KX64SuperSmiCmd] >> 16);
	if (!data)
		{
		Kern::Printf("[ec] no ACPI embedded controller (no ECDT, no PNP0C09 in the DSDT)");
		return;
		}
	TheEc.iIn = EcIn; TheEc.iOut = EcOut; TheEc.iCtx = NULL;
	TheEc.iData = data; TheEc.iCmd = (TUint16)(data + 4);
	TUint8 b[64];
	TInt r = KErrNone;
	for (TInt i = 0; i < 64 && r == KErrNone; ++i)
		r = AcpiEc::Read(TheEc, (TUint8)i, b[i]);
	if (r != KErrNone)
		{
		Kern::Printf("[ec] EC at %x/%x does not answer (%d)", TheEc.iData, TheEc.iCmd, r);
		TheEc.iData = 0;
		return;
		}
	Kern::Printf("[ec] EC at %x/%x answers; RAM 00-3f:", TheEc.iData, TheEc.iCmd);
	for (TInt i = 0; i < 64; i += 16)
		Kern::Printf("[ec]  %02x: %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x", i,
						b[i], b[i+1], b[i+2], b[i+3], b[i+4], b[i+5], b[i+6], b[i+7],
						b[i+8], b[i+9], b[i+10], b[i+11], b[i+12], b[i+13], b[i+14], b[i+15]);
#ifdef XK_EC_MAP
	static const AcpiEc::TBatteryMap KMap = { XK_EC_MAP };
	AcpiEc::TBattery bat;
	if (AcpiEc::ReadBattery(TheEc, KMap, bat) == KErrNone)
		Kern::Printf("[ec] battery %d%%, %s, AC %s", bat.iPercent, bat.iCharging ? "charging" : "not charging",
						bat.iAc ? "on" : "off");
#endif
	}
