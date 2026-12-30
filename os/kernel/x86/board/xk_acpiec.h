// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// xk_acpiec.h -- the ACPI embedded controller (EC) transport, written from the ACPI specification (6.5, section 12
// "ACPI Embedded Controller Interface Specification"): the status/command port EC_SC and the data port EC_DATA,
// RD_EC 0x80 / WR_EC 0x81 / QR_EC 0x84, the status bits OBF (0) and IBF (1), SCI_EVT (5).
//
// Header-only and I/O-agnostic (port reads/writes are callbacks), so the host test drives it against a mock EC.
// Where the ports come from: the ECDT table when the firmware has one (EC_CONTROL / EC_DATA generic addresses), else
// the conventional 0x66 / 0x62 when the DSDT names a PNP0C09 device. Where the battery is in the EC's RAM: FindBattery below.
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
	// aDsdt: the DSDT, if there is one.
	inline TUint16 DataPortFromRsdt(const TUint32* aRsdt, const TUint8** aDsdt)
		{
		if (!aRsdt || aRsdt[0] != 0x54445352u)						// "RSDT"
			return 0;
		TUint16 ecPort = 0, ecdtPort = 0;
		TBool ecdt = EFalse;
		for (TUint i = 0; i < (aRsdt[1] - 36) / 4; ++i)
			{
			const TUint8* t = (const TUint8*)(TLinAddr)aRsdt[9 + i];
			TUint16 c, d;
			if (*(const TUint32*)t == 0x54444345u && PortsFromEcdt(t, *(const TUint32*)(t + 4), c, d))	// "ECDT"
				{ ecdt = ETrue; ecdtPort = c == d + 4 ? d : 0; }
			if (*(const TUint32*)t == 0x50434146u)					// "FACP" -> its DSDT
				{
				const TUint8* dsdt = (const TUint8*)(TLinAddr)*(const TUint32*)(t + 40);
				if (dsdt && *(const TUint32*)dsdt == 0x54445344u)
					{
					*aDsdt = dsdt;
					if (DsdtHasEc(dsdt, *(const TUint32*)(dsdt + 4)))
						ecPort = 0x62;
					}
				}
			}
		return ecdt ? ecdtPort : ecPort;
		}
#endif

	// ---- the battery. Which bytes of the EC's RAM hold it is said by the DSDT alone: an OperationRegion in the space
	// EmbeddedControl and the named fields in it (ACPI 6.5, 20.2.5.2 and 20.2.4; 20.2.2 for the names). No AML is run here: the
	// methods (_BST, _PSR) are the maker's, so only a set of field names whose meaning is known is accepted.
	struct TBatteryFields
		{
		TUint8 iPower;				// bit 0: mains power, bit 1: the battery is there
		TUint8 iState;				// _BST's state: bit 0 discharging, bit 1 charging
		TUint8 iVolts;				// 16 bits, mV
		TUint8 iPercent;
		};

	struct TBattery { TBool iMains; TBool iPresent; TBool iCharging; TInt iPercent; TInt iMilliVolts; };

	// PkgLength at aAt (moved behind it); -1 when it leaves the table
	inline TInt PkgLength(const TUint8* aAml, TUint32 aEnd, TUint32& aAt)
		{
		if (aAt >= aEnd)
			return -1;
		const TUint8 lead = aAml[aAt++];
		const TUint32 more = lead >> 6;
		if (!more)
			return lead & 0x3F;
		if (aAt + more > aEnd)
			return -1;
		TUint32 len = lead & 0x0F;
		for (TUint32 i = 0; i < more; ++i)
			len |= (TUint32)aAml[aAt++] << (4 + 8 * i);
		return (TInt)len;
		}

	inline TUint32 Seg(const TUint8* aP)
		{ return (TUint32)aP[0] | (TUint32)aP[1] << 8 | (TUint32)aP[2] << 16 | (TUint32)aP[3] << 24; }

	// the last segment of the NameString at aAt (moved behind it); 0 = none
	inline TUint32 LastSeg(const TUint8* aAml, TUint32 aEnd, TUint32& aAt)
		{
		while (aAt < aEnd && (aAml[aAt] == '\\' || aAml[aAt] == '^'))
			++aAt;
		if (aAt >= aEnd)
			return 0;
		TUint32 n = 1;
		if (aAml[aAt] == 0x2E)
			{ n = 2; ++aAt; }
		else if (aAml[aAt] == 0x2F && aAt + 1 < aEnd)
			{ n = aAml[aAt + 1]; aAt += 2; }
		if (!n || aAt + 4 * n > aEnd)
			return 0;
		aAt += 4 * n;
		return Seg(aAml + aAt - 4);
		}

	inline TBool FindBattery(const TUint8* aAml, TUint32 aLen, TBatteryFields& aOut)
		{
		const TInt KRegions = 4;
		TUint32 region[KRegions];
		TInt regions = 0;
		for (TUint32 i = 0; i + 8 < aLen && regions < KRegions; ++i)
			{
			if (aAml[i] != 0x5B || aAml[i + 1] != 0x80)
				continue;
			TUint32 at = i + 2;
			const TUint32 name = LastSeg(aAml, aLen, at);
			if (name && at < aLen && aAml[at] == 0x03)
				region[regions++] = name;
			}
		static const struct { char iName[5]; TUint8 iBits; } KWanted[4] = { {"ECWR", 8}, {"B1ST", 8}, {"B1FV", 16}, {"BPCN", 8} };
		TInt found[4] = { -1, -1, -1, -1 };
		for (TUint32 i = 0; i + 8 < aLen; ++i)
			{
			if (aAml[i] != 0x5B || aAml[i + 1] != 0x81)
				continue;
			TUint32 at = i + 2;
			const TInt len = PkgLength(aAml, aLen, at);
			if (len < 0 || (TUint32)len > aLen - (i + 2))
				continue;
			const TUint32 end = i + 2 + (TUint32)len;
			const TUint32 name = LastSeg(aAml, end, at);
			TInt r = 0;
			while (r < regions && region[r] != name)
				++r;
			if (!name || r == regions)
				continue;
			++at;									// FieldFlags
			TUint32 bit = 0;
			while (at < end)
				{
				const TUint8 c = aAml[at];
				if (c == 0x01)						// AccessField
					{ at += 3; continue; }
				if (c == 0x03)						// ExtendedAccessField
					{ at += 4; continue; }
				if (c == 0x02)						// ConnectField: none in an EC's region
					break;
				TUint32 seg = 0;
				if (c == 0x00)						// ReservedField
					++at;
				else if (at + 4 < end)
					{ seg = Seg(aAml + at); at += 4; }
				else
					break;
				const TInt bits = PkgLength(aAml, end, at);
				if (bits < 0)
					break;
				for (TInt w = 0; seg && w < 4; ++w)
					if (seg == Seg((const TUint8*)KWanted[w].iName) && bits == KWanted[w].iBits && !(bit & 7) && bit / 8 < 0xFF)
						found[w] = (TInt)(bit / 8);
				bit += (TUint32)bits;
				}
			}
		for (TInt w = 0; w < 4; ++w)
			if (found[w] < 0)
				return EFalse;
		aOut.iPower = (TUint8)found[0];
		aOut.iState = (TUint8)found[1];
		aOut.iVolts = (TUint8)found[2];
		aOut.iPercent = (TUint8)found[3];
		return ETrue;
		}

	// KErrCorrupt: these bytes are not a battery's after all
	inline TInt ReadBattery(const TIo& aIo, const TBatteryFields& aF, TBattery& aOut)
		{
		TUint8 power = 0, state = 0, percent = 0;
		TUint16 mv = 0;
		TInt r = Read(aIo, aF.iPower, power);
		if (r == KErrNone) r = Read(aIo, aF.iState, state);
		if (r == KErrNone) r = Read16(aIo, aF.iVolts, mv);
		if (r == KErrNone) r = Read(aIo, aF.iPercent, percent);
		if (r != KErrNone)
			return r;
		aOut.iMains = (power & 1) != 0;
		aOut.iPresent = (power & 2) != 0;
		aOut.iCharging = (state & 2) != 0;
		aOut.iPercent = percent;
		aOut.iMilliVolts = mv;
		return aOut.iPresent && (percent > 100 || mv < 2500 || mv > 25000) ? KErrCorrupt : KErrNone;
		}
	}

#endif
