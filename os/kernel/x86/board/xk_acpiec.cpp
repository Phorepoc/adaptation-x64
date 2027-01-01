// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// xk_acpiec.cpp -- the PC board's ACPI embedded controller and the battery behind it. xboot.cpp finds the EC's ports (ECDT, or a
// DSDT PNP0C09 at 0x62/0x66) and, in the DSDT, the bytes of the EC's RAM that hold the battery (xk_acpiec.h FindBattery).
// A computer that has them gets a power HAL: every 5 seconds the battery is read, and EPhHalPowerBattery hands out the last reading.
// On every other computer the power HAL stays as it was, without a battery.
#include <kernel/kern_priv.h>
#include <kernel/kpower.h>
#include <u32hal.h>
#include "xk_board.h"
#include "xk_acpiec.h"

static const TInt KHalPowerBattery = 0x5048;	// core phhal.h EPhHalPowerBattery: { percent, charging, mV, external power }
DPowerHal* X64PowerHal;					// the power HAL below, for a later one that answers more (phe_iwm_ekern.cpp); NULL = none
static const TInt KReadEveryMs = 5000;

static TUint8 EcIn(void*, TUint16 aPort)
	{ TUint8 v; __asm__ __volatile__("in al, dx" : "=a"(v) : "d"(aPort)); return v; }
static void EcOut(void*, TUint16 aPort, TUint8 aVal)
	{ __asm__ __volatile__("out dx, al" : : "a"(aVal), "d"(aPort)); }

class DX64Battery : public DPowerHal
	{
public:
	DX64Battery() : iTimer(Tick, this), iDfc(Run, this, 0), iHave(EFalse), iFailed(0) {}
	TInt Start(TUint16 aData, const AcpiEc::TBatteryFields& aFields);
	TInt PowerHalFunction(TInt aFunction, TAny* a1, TAny* a2);
private:
	static void Tick(TAny* aPtr) { ((DX64Battery*)aPtr)->iDfc.Add(); }
	static void Run(TAny* aPtr) { ((DX64Battery*)aPtr)->Read(); }
	void Read();
	AcpiEc::TIo iIo;
	AcpiEc::TBatteryFields iFields;
	TDfcQue* iQ;
	NTimer iTimer;
	TDfc iDfc;
	NFastMutex iLock;
	AcpiEc::TBattery iLast;				// under iLock
	TBool iHave;						// under iLock
	TInt iFailed;
	};

TInt DX64Battery::Start(TUint16 aData, const AcpiEc::TBatteryFields& aFields)
	{
	iIo.iIn = EcIn; iIo.iOut = EcOut; iIo.iCtx = NULL;
	iIo.iData = aData; iIo.iCmd = (TUint16)(aData + 4);
	iFields = aFields;
	// a thread of its own: the EC may take milliseconds for a byte
	_LIT(KName, "Battery");
	TInt r = Kern::DfcQCreate(iQ, 24, &KName);
	if (r != KErrNone)
		return r;
	iDfc.SetDfcQ(iQ);
	Register();
	X64PowerHal = this;
	iDfc.Enque();
	return KErrNone;
	}

void DX64Battery::Read()
	{
	AcpiEc::TBattery b;
	const TInt r = AcpiEc::ReadBattery(iIo, iFields, b);
	if (r == KErrNone)
		{
		NKern::FMWait(&iLock);
		const TBool news = !iHave || b.iMains != iLast.iMains || b.iCharging != iLast.iCharging || b.iPresent != iLast.iPresent;
		iLast = b;
		iHave = ETrue;
		NKern::FMSignal(&iLock);
		iFailed = 0;
		if (news)
			Kern::Printf("[battery] %s %d %%, %d mV, %s, mains power %s", b.iPresent ? "present" : "absent", b.iPercent, b.iMilliVolts,
							b.iCharging ? "charging" : "not charging", b.iMains ? "on" : "off");
		}
	else if (++iFailed == 3)
		Kern::Printf("[battery] the embedded controller at %x/%x gives no reading (%d)", iIo.iData, iIo.iCmd, r);
	iTimer.OneShot(NKern::TimerTicks(KReadEveryMs));
	}

TInt DX64Battery::PowerHalFunction(TInt aFunction, TAny* a1, TAny* /*a2*/)
	{
	if (aFunction != KHalPowerBattery)
		return KErrNotSupported;			// as without a power HAL
	NKern::FMWait(&iLock);
	const AcpiEc::TBattery b = iLast;
	const TBool have = iHave;
	NKern::FMSignal(&iLock);
	if (!have || !b.iPresent)
		return KErrNotReady;
	const TInt out[4] = { b.iPercent, b.iCharging, b.iMilliVolts, b.iMains };
	Kern::InfoCopy(*(TDes8*)a1, TPtrC8((const TUint8*)out, sizeof(out)));
	return KErrNone;
	}

void X64StartAcpiEc()
	{
	const TUint16 data = (TUint16)((TUint32)Kern::SuperPage().iReserved[KX64SuperSmiCmd] >> 16);
	if (!data)
		{
		Kern::Printf("[ec] no ACPI embedded controller (no ECDT, no PNP0C09 in the DSDT)");
		return;
		}
	const SX64EcBattery& e = *(const SX64EcBattery*)((const TUint8*)&Kern::SuperPage() + KX64EcBatteryOffset);
	if (e.iMagic != KX64EcBatteryMagic)
		{
		Kern::Printf("[ec] EC at %x/%x, no battery fields known in the DSDT", data, data + 4);
		return;
		}
	AcpiEc::TBatteryFields f;
	f.iPower = e.iPower; f.iState = e.iState; f.iVolts = e.iVolts; f.iPercent = e.iPercent;
	DX64Battery* b = new DX64Battery;
	const TInt r = b ? b->Start(data, f) : KErrNoMemory;
	Kern::Printf("[ec] EC at %x/%x, battery in bytes %02x %02x %02x %02x (%d)", data, data + 4, f.iPower, f.iState, f.iVolts, f.iPercent, r);
	}
