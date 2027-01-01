// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0
// x64insn.h -- the instruction behind an access to a device: VT-x and AMD-V say where a guest touched an address that is no memory, not
// what it wanted to do there. This reads the instruction's bytes and says: load or store, how wide, which register or constant,
// and for read-modify-write forms which operation. The address itself is not calculated (the processor has given it).
// Known: MOV (all general forms), MOVZX, MOVSX, MOVSXD, XCHG, TEST, CMP, AND, OR, XOR, ADD, SUB with a memory operand. Everything
// else is refused. Pure logic, compiled by the host test (tests/hv) too.
// Provenance: basis: Intel SDM volume 2, chapter 2 (instruction format) and appendix A (opcode maps). derived: new code (Phorepoc);
//   read for its scope, nothing copied: FreeBSD's vmm_instruction_emul.c (BSD-2-Clause). not-read: KVM (GPL).
#ifndef __PHE_HV_X64INSN_H__
#define __PHE_HV_X64INSN_H__

typedef unsigned long long THvU64;
typedef unsigned int THvU32;
typedef unsigned char THvU8;

enum TInsnOp
	{
	EInsnLoad,					// register := memory (iSign, iDest: how it is widened)
	EInsnStore,					// memory := source
	EInsnExchange,
	EInsnAdd, EInsnOr, EInsnAnd, EInsnSub, EInsnXor,		// destination := destination op source, flags
	EInsnCmp, EInsnTest			// only flags
	};

struct THvInsn
	{
	TInsnOp iOp;
	int iLength;
	int iSize;					// bytes of the memory operand
	int iDest;					// EInsnLoad: bytes of the register written (4: the upper half becomes zero)
	bool iSign;					// EInsnLoad: sign extended
	bool iToMemory;				// arithmetic: the memory operand is the destination
	bool iConst;				// the source is iValue, not a register
	bool iHigh;					// the register is AH, CH, DH or BH
	int iReg;
	THvU64 iValue;

	// aMode: 2, 4, 8 = the code segment's size in bytes. False: not one of the known instructions
	bool Decode(const THvU8* aCode, int aLen, int aMode);

	THvU64 Source(const THvU64* aRegs) const { return Cut(iConst ? iValue : iHigh ? aRegs[iReg] >> 8 : aRegs[iReg], iSize); }
	void PutLoad(THvU64* aRegs, THvU64 aValue) const
		{
		THvU64 v = Cut(aValue, iSize);
		if (iSign) { const int s = 64 - 8 * iSize; v = (THvU64)((long long)(v << s) >> s); }
		if (iHigh) aRegs[iReg] = (aRegs[iReg] & ~0xFF00ull) | (v & 0xFF) << 8;
		else Put(aRegs[iReg], v, iDest);
		}
	// arithmetic: aMem = what the memory holds. Returns the result, the new flags in aFlags
	THvU64 Calc(THvU64 aMem, const THvU64* aRegs, THvU64& aFlags) const
		{
		const THvU64 src = Source(aRegs), a = iToMemory ? Cut(aMem, iSize) : src, b = iToMemory ? src : Cut(aMem, iSize);
		const THvU64 top = 1ull << (8 * iSize - 1);
		THvU64 r = 0;
		bool cf = false, of = false, af = false;
		switch (iOp)
			{
			case EInsnAdd: r = Cut(a + b, iSize); cf = r < a; of = (~(a ^ b) & (a ^ r) & top) != 0; af = ((a ^ b ^ r) & 16) != 0; break;
			case EInsnSub: case EInsnCmp: r = Cut(a - b, iSize); cf = a < b; of = ((a ^ b) & (a ^ r) & top) != 0; af = ((a ^ b ^ r) & 16) != 0; break;
			case EInsnAnd: case EInsnTest: r = a & b; break;
			case EInsnOr: r = a | b; break;
			case EInsnXor: r = a ^ b; break;
			default: break;
			}
		int ones = 0;
		for (int i = 0; i < 8; ++i) ones += r >> i & 1;
		aFlags = (aFlags & ~0x8D5ull) | (cf ? 1 : 0) | (ones & 1 ? 0 : 4) | (af ? 0x10 : 0) | (r ? 0 : 0x40) | (r & top ? 0x80 : 0) | (of ? 0x800 : 0);
		return r;
		}
	void PutResult(THvU64* aRegs, THvU64 aValue) const			// arithmetic with a register as the destination, exchange
		{
		if (iHigh) aRegs[iReg] = (aRegs[iReg] & ~0xFF00ull) | (aValue & 0xFF) << 8;
		else Put(aRegs[iReg], aValue, iSize);
		}
	static THvU64 Cut(THvU64 aV, int aSize) { return aSize >= 8 ? aV : aV & ((1ull << (8 * aSize)) - 1); }
	static void Put(THvU64& aReg, THvU64 aV, int aSize)
		{
		if (aSize >= 4) aReg = Cut(aV, aSize);
		else { const THvU64 m = (1ull << (8 * aSize)) - 1; aReg = (aReg & ~m) | (aV & m); }
		}
	};

inline bool THvInsn::Decode(const THvU8* aCode, int aLen, int aMode)
	{
	int p = 0, rex = 0;
	bool op16 = false, ad = false;
	if (aLen > 15) aLen = 15;
	for (; p < aLen; ++p)
		{
		const int b = aCode[p];
		if (b == 0x66) { op16 = true; rex = 0; }
		else if (b == 0x67) { ad = true; rex = 0; }
		else if (b == 0xF0 || b == 0x2E || b == 0x36 || b == 0x3E || b == 0x26 || b == 0x64 || b == 0x65) rex = 0;	// LOCK, the segments
		else if (b == 0xF2 || b == 0xF3) return false;
		else if (aMode == 8 && (b & 0xF0) == 0x40) rex = b;
		else break;
		}
	if (p + 1 >= aLen) return false;
	const bool w = (rex & 8) != 0;
	const int full = w ? 8 : (aMode == 2) != op16 ? 2 : 4;		// (16-bit code: the prefix means 32 bits)
	const int addr = aMode == 8 ? (ad ? 4 : 8) : (aMode == 2) != ad ? 2 : 4;
	int op = aCode[p++], ext = -1;
	if (op == 0x0F) op = 0x0F00 | aCode[p++];
	iConst = iSign = iHigh = false; iToMemory = true; iReg = 0; iValue = 0;
	iSize = op & 1 ? full : 1;
	iDest = iSize;
	int constant = 0;							// bytes of it
	bool modrm = true;
	switch (op)
		{
		case 0x88: case 0x89: iOp = EInsnStore; break;
		case 0x8A: case 0x8B: iOp = EInsnLoad; break;
		case 0xA0: case 0xA1: iOp = EInsnLoad; modrm = false; break;
		case 0xA2: case 0xA3: iOp = EInsnStore; modrm = false; break;
		case 0xC6: case 0xC7: iOp = EInsnStore; ext = 0; constant = iSize > 4 ? 4 : iSize; break;
		case 0x0FB6: case 0x0FB7: case 0x0FBE: case 0x0FBF: iOp = EInsnLoad; iSize = op & 1 ? 2 : 1; iDest = full; iSign = (op & 8) != 0; break;
		case 0x63: if (aMode != 8) return false; iOp = EInsnLoad; iSize = full < 4 ? full : 4; iDest = full; iSign = true; break;
		case 0x86: case 0x87: iOp = EInsnExchange; break;
		case 0x84: case 0x85: iOp = EInsnTest; break;
		case 0xF6: case 0xF7: iOp = EInsnTest; ext = 0; constant = iSize > 4 ? 4 : iSize; break;
		case 0x80: case 0x81: iOp = EInsnCmp; ext = 1; constant = iSize > 4 ? 4 : iSize; break;
		case 0x83: iOp = EInsnCmp; ext = 1; constant = 1; break;
		default:
			if (op > 0x3B || (op & 7) > 3) return false;
			iToMemory = !(op & 2);
			switch (op >> 3)
				{
				case 0: iOp = EInsnAdd; break;
				case 1: iOp = EInsnOr; break;
				case 4: iOp = EInsnAnd; break;
				case 5: iOp = EInsnSub; break;
				case 6: iOp = EInsnXor; break;
				case 7: iOp = EInsnCmp; break;
				default: return false;			// ADC, SBB
				}
		}
	if (!modrm) { p += addr; iLength = p; return p <= aLen; }
	if (p >= aLen) return false;
	const int m = aCode[p++], mod = m >> 6, rm = m & 7, reg = m >> 3 & 7;
	if (mod == 3) return false;
	if (addr == 2) p += mod == 1 ? 1 : mod == 2 || rm == 6 ? 2 : 0;
	else
		{
		int base = rm;
		if (rm == 4) { if (p >= aLen) return false; base = aCode[p++] & 7; }
		p += mod == 1 ? 1 : mod == 2 || base == 5 ? 4 : 0;
		}
	if (ext >= 0)
		{
		iConst = true;
		if (ext == 0) { if (reg > (iOp == EInsnTest ? 1 : 0)) return false; }
		else
			switch (reg)
				{
				case 0: iOp = EInsnAdd; break;
				case 1: iOp = EInsnOr; break;
				case 4: iOp = EInsnAnd; break;
				case 5: iOp = EInsnSub; break;
				case 6: iOp = EInsnXor; break;
				case 7: iOp = EInsnCmp; break;
				default: return false;
				}
		if (p + constant > aLen) return false;
		for (int i = 0; i < constant; ++i) iValue |= (THvU64)aCode[p++] << (8 * i);
		const int s = 64 - 8 * constant;
		iValue = (THvU64)((long long)(iValue << s) >> s);		// (sign extended; Source cuts it)
		}
	else
		{
		iReg = reg | (rex & 4 ? 8 : 0);
		const bool byte = iOp == EInsnLoad ? iDest == 1 : iSize == 1;
		if (byte && !rex && reg >= 4) { iHigh = true; iReg = reg - 4; }
		}
	iLength = p;
	return p <= aLen;
	}
#endif
