// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// xk_acpiec.h -- the ACPI embedded controller (EC) transport, written from the ACPI specification (6.5, section 12
// "ACPI Embedded Controller Interface Specification"): the status/command port EC_SC and the data port EC_DATA,
// RD_EC 0x80 / WR_EC 0x81 / QR_EC 0x84, the status bits OBF (0) and IBF (1), SCI_EVT (5).
//
// Header-only and I/O-agnostic (port reads/writes are callbacks), so the host test drives it against a mock EC.
// Where the ports come from: the ECDT table when the firmware has one (EC_CONTROL / EC_DATA generic addresses), else
// the conventional 0x66 / 0x62 when the DSDT names a PNP0C09 device. What the EC's RAM holds (battery capacity, rate,
// AC state ...) is board-specific: the DSDT's EC OperationRegion fields say which offset is which, read once from the
// board's own acpidump and kept as a table (AcpiEc::TBatteryMap) -- no AML interpreter in the kernel.
#ifndef XK_ACPIEC_H
#define XK_ACPIEC_H

namespace AcpiEc
	{
	struct TIo
		{
		TUint8 (*iIn)(void* aCtx, TUint16 aPort);
		void (*iOut)(void* aCtx, TUint16 aPort, TUint8 aVal);
		void* iCtx;
		TUint16 iCmd;			// EC_SC
		TUint16 iData;			// EC_DATA
		};

	const TUint8 KObf = 0x01, KIbf = 0x02, KSciEvt = 0x20;
	const TUint8 KRead = 0x80, KWrite = 0x81, KQuery = 0x84;
	const TInt KSpin = 100000;		// polls per handshake step (the EC answers in microseconds; bounded, never a hang)

	inline TBool WaitIbfClear(const TIo& aIo)
		{
		for (TInt i = 0; i < KSpin; ++i)
			if (!(aIo.iIn(aIo.iCtx, aIo.iCmd) & KIbf))
				return ETrue;
		return EFalse;
		}
	inline TBool WaitObfSet(const TIo& aIo)
		{
		for (TInt i = 0; i < KSpin; ++i)
			if (aIo.iIn(aIo.iCtx, aIo.iCmd) & KObf)
				return ETrue;
		return EFalse;
		}

	// one byte of EC RAM; KErrTimedOut when the EC does not answer
	inline TInt Read(const TIo& aIo, TUint8 aAddr, TUint8& aVal)
		{
		if (!WaitIbfClear(aIo)) return KErrTimedOut;
		aIo.iOut(aIo.iCtx, aIo.iCmd, KRead);
		if (!WaitIbfClear(aIo)) return KErrTimedOut;
		aIo.iOut(aIo.iCtx, aIo.iData, aAddr);
		if (!WaitObfSet(aIo)) return KErrTimedOut;
		aVal = aIo.iIn(aIo.iCtx, aIo.iData);
		return KErrNone;
		}

	inline TInt Write(const TIo& aIo, TUint8 aAddr, TUint8 aVal)
		{
		if (!WaitIbfClear(aIo)) return KErrTimedOut;
		aIo.iOut(aIo.iCtx, aIo.iCmd, KWrite);
		if (!WaitIbfClear(aIo)) return KErrTimedOut;
		aIo.iOut(aIo.iCtx, aIo.iData, aAddr);
		if (!WaitIbfClear(aIo)) return KErrTimedOut;
		aIo.iOut(aIo.iCtx, aIo.iData, aVal);
		return WaitIbfClear(aIo) ? KErrNone : KErrTimedOut;
		}

	// a 16-bit little-endian EC field (two consecutive bytes, low first)
	inline TInt Read16(const TIo& aIo, TUint8 aAddr, TUint16& aVal)
		{
		TUint8 lo, hi;
		TInt r = Read(aIo, aAddr, lo);
		if (r == KErrNone) r = Read(aIo, (TUint8)(aAddr + 1), hi);
		if (r == KErrNone) aVal = (TUint16)(lo | (hi << 8));
		return r;
		}

	// the pending event's query number (0 = none), when SCI_EVT is set
	inline TInt Query(const TIo& aIo, TUint8& aEvent)
		{
		aEvent = 0;
		if (!(aIo.iIn(aIo.iCtx, aIo.iCmd) & KSciEvt)) return KErrNone;
		if (!WaitIbfClear(aIo)) return KErrTimedOut;
		aIo.iOut(aIo.iCtx, aIo.iCmd, KQuery);
		if (!WaitObfSet(aIo)) return KErrTimedOut;
		aEvent = aIo.iIn(aIo.iCtx, aIo.iData);
		return KErrNone;
		}

	// the ports from an ECDT table (aTable = its first byte, signature "ECDT"): EC_CONTROL at 36 and EC_DATA at 48 are
	// generic address structures (space id 1 = system I/O, the address at +4)
	inline TBool PortsFromEcdt(const TUint8* aTable, TUint32 aLen, TUint16& aCmd, TUint16& aData)
		{
		if (aLen < 60 || aTable[0] != 'E' || aTable[1] != 'C' || aTable[2] != 'D' || aTable[3] != 'T')
			return EFalse;
		if (aTable[36] != 1 || aTable[48] != 1)
			return EFalse;
		aCmd = (TUint16)(aTable[40] | (aTable[41] << 8));
		aData = (TUint16)(aTable[52] | (aTable[53] << 8));
		return aCmd != 0 && aData != 0;
		}

	// does the DSDT name a PNP0C09 device: _HID EisaId("PNP0C09") = 0x090CD041 as a DWordConst (0x0C) or by string
	inline TBool DsdtHasEc(const TUint8* aDsdt, TUint32 aLen)
		{
		for (TUint32 i = 0; i + 8 <= aLen; ++i)
			{
			if (aDsdt[i] == 0x0C && aDsdt[i+1] == 0x41 && aDsdt[i+2] == 0xD0 && aDsdt[i+3] == 0x0C && aDsdt[i+4] == 0x09)
				return ETrue;
			if (aDsdt[i] == 'P' && aDsdt[i+1] == 'N' && aDsdt[i+2] == 'P' && aDsdt[i+3] == '0' && aDsdt[i+4] == 'C'
				&& aDsdt[i+5] == '0' && aDsdt[i+6] == '9')
				return ETrue;
			}
		return EFalse;
		}

#ifndef XK_ACPIEC_HOST
	// xboot (identity-mapped, before paging moves): the EC's data port from the RSDT's tables -- ECDT first, else the
	// conventional 0x62 when the DSDT names PNP0C09. 0 = no EC, or an ECDT whose command port is not data + 4 (the one
	// layout the hand-over word carries: data port << 16 in KX64SuperSmiCmd, xk_board.h).
	inline TUint16 DataPortFromRsdt(const TUint32* aRsdt)
		{
		if (!aRsdt || aRsdt[0] != 0x54445352u)						// "RSDT"
			return 0;
		TUint16 ecPort = 0;
		for (TUint i = 0; i < (aRsdt[1] - 36) / 4; ++i)
			{
			const TUint8* t = (const TUint8*)(TLinAddr)aRsdt[9 + i];
			TUint16 c, d;
			if (*(const TUint32*)t == 0x54444345u && PortsFromEcdt(t, *(const TUint32*)(t + 4), c, d))	// "ECDT"
				return c == d + 4 ? d : 0;
			if (*(const TUint32*)t == 0x50434146u)					// "FACP" -> its DSDT
				{
				const TUint8* dsdt = (const TUint8*)(TLinAddr)*(const TUint32*)(t + 40);
				if (dsdt && *(const TUint32*)dsdt == 0x54445344u && DsdtHasEc(dsdt, *(const TUint32*)(dsdt + 4)))
					ecPort = 0x62;
				}
			}
		return ecPort;
		}
#endif

	// a board's battery fields in EC RAM (offsets from its DSDT's EC OperationRegion; 0xFF = absent)
	struct TBatteryMap
		{
		TUint8 iAcByte, iAcMask;		// AC adapter present
		TUint8 iRemaining;			// 16-bit remaining capacity (mAh or mWh, the same unit as iFull)
		TUint8 iFull;				// 16-bit last full charge capacity
		TUint8 iState, iChargingMask;		// battery state byte, its "charging" bit
		};

	struct TBattery { TBool iAc; TBool iCharging; TInt iPercent; };

	inline TInt ReadBattery(const TIo& aIo, const TBatteryMap& aMap, TBattery& aOut)
		{
		TUint8 ac = 0, st = 0;
		TUint16 rem = 0, full = 0;
		TInt r = Read(aIo, aMap.iAcByte, ac);
		if (r == KErrNone) r = Read16(aIo, aMap.iRemaining, rem);
		if (r == KErrNone) r = Read16(aIo, aMap.iFull, full);
		if (r == KErrNone && aMap.iState != 0xFF) r = Read(aIo, aMap.iState, st);
		if (r != KErrNone)
			return r;
		aOut.iAc = (ac & aMap.iAcMask) != 0;
		aOut.iCharging = aMap.iState != 0xFF && (st & aMap.iChargingMask) != 0;
		aOut.iPercent = full ? (TInt)((TUint32)rem * 100 / full) : -1;
		if (aOut.iPercent > 100) aOut.iPercent = 100;
		return KErrNone;
		}
	}

#endif
