// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0
// hv_test.cpp -- host test of the virtual machine driver's plain logic (os/drivers/hv): the extended page tables, the interrupt
// controllers, the decoder for device accesses, the CPUID answers. Run: run.sh.
#include <map>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>
namespace ept {
#include "ept.h"
}
namespace apic {
#include "vapic.h"
}
namespace insn {
#include "x64insn.h"
}
namespace cpuid {
#include "x64cpuid.h"
}
typedef unsigned long long U64;
typedef unsigned int U32;

static int Checks, Fails;
#define CHECK(x) do { ++Checks; if (!(x)) { ++Fails; printf("line %d: %s\n", __LINE__, #x); } } while (0)

// ---- the page tables, walked as the processor does

struct TTables
	{
	std::vector<std::vector<U64> > iMem;
	std::vector<ept::SEptPage> iPages;
	ept::THvEpt iEpt;
	TTables(U64 aBytes) : iMem(ept::THvEpt::PagesFor(aBytes) + 1, std::vector<U64>(512, 0)), iPages(iMem.size())
		{
		for (size_t i = 0; i < iMem.size(); ++i) { iPages[i].iVa = &iMem[i][0]; iPages[i].iPa = 0x7000000 + i * 0x1000; }
		iPages.back().iVa[7] = 0x5A5A;			// one page too many: it must stay as it is
		iEpt.Init(&iPages[0], aBytes);
		}
	U64 Walk(U64 aGpa) const			// the physical address and bit 0..2 = the rights; 0 = nothing
		{
		U64 table = iEpt.Pointer() & ~0xFFFull;
		for (int s = 39; ; s -= 9)
			{
			const size_t n = (size_t)((table - 0x7000000) >> 12);
			if (n >= iMem.size() - 1) { printf("a table outside\n"); abort(); }
			const U64 e = iMem[n][aGpa >> s & 511];
			if (!(e & 7)) return 0;
			if (s == 12 || (e & 0x80)) { const U64 m = (1ull << s) - 1; return ((e & 0xFFFFFFFFFF000ull & ~m) | (aGpa & m & ~7ull)) | (e & 7); }
			table = e & 0xFFFFFFFFFF000ull;
			}
		}
	};

static void Ept()
	{
	srand(3);
	for (int round = 0; round < 300; ++round)
		{
		const U64 bytes = (U64)(1 + rand() % 3000) << 12 << (round % 3 ? 0 : 7), base = (U64)(rand() % 0x40000) << 12 << (round % 5 == 0 ? 6 : 0);
		if (base + bytes > ept::KEptGpaSize) continue;
		TTables t(bytes);
		std::map<U64, U64> want;
		const U64 linear = (U64)(rand() % 0x3FFFF) << 12 << (round & 1 ? 9 : 0);
		U64 at = 0;
		while (at < bytes)
			{
			U64 n = (U64)(1 + rand() % 1500) << 12;
			if (n > bytes - at) n = bytes - at;
			const bool ro = rand() % 4 == 0;
			const U64 pa = round % 4 == 0 ? linear + at : (linear + ((at * 7) & 0xFFFFF000ull)) & ~0xFFFull;
			const int r = t.iEpt.Map(base + at, pa, n, ro);
			if (r) { printf("round %d: map %llx + %llx -> %d\n", round, base + at, n, r); CHECK(!r); return; }
			for (U64 a = 0; a < n; a += 0x1000) want[base + at + a] = (pa + a) | (ro ? 5 : 7);
			if (rand() % 3 == 0) CHECK(t.iEpt.Map(base + at, pa, n, ro) == 0);							// the same again is no error
			if (rand() % 3 == 0) CHECK(t.iEpt.Map(base + at, pa + 0x1000, n, ro) == ept::KEptExists);		// another one is
			at += n + (rand() % 3 == 0 ? (U64)(rand() % 5) << 12 : 0);
			}
		bool ok = true;
		for (std::map<U64, U64>::iterator i = want.begin(); i != want.end(); ++i) ok = ok && t.Walk(i->first) == i->second && t.Walk(i->first + 0xFF8) == (i->second | 0xFF8);
		CHECK(ok);
		for (U64 a = 0; a < bytes; a += 0x1000) if (!want.count(base + a)) ok = ok && !t.Walk(base + a);
		CHECK(ok && !t.Walk(base + bytes) && (base == 0 || !t.Walk(base - 1)));
		CHECK(t.iMem.back()[7] == 0x5A5A && (t.iEpt.Pointer() & 0xFFF) == 0x1E);
		}
	TTables t(0x10000);
	CHECK(t.iEpt.Map(0x1000, 0, 0, false) == ept::KEptArgument && t.iEpt.Map(0x1001, 0, 0x1000, false) == ept::KEptArgument && t.iEpt.Map(0x1000, 8, 0x1000, false) == ept::KEptArgument);
	CHECK(t.iEpt.Map(1ull << 39, 0, 0x1000, false) == ept::KEptArgument && t.iEpt.Map((1ull << 39) - 0x1000, 0, 0x2000, false) == ept::KEptArgument && t.iEpt.Map(0x1000, 1ull << 52, 0x1000, false) == ept::KEptArgument);
	CHECK(t.iEpt.Map(0x5000, 0x9000, 0x1000, false) == 0 && t.iEpt.Map(0x4000, 0x9000, 0x1000, false) == ept::KEptArgument && t.iEpt.Map(0x15000, 0x9000, 0x1000, false) == ept::KEptArgument);
	CHECK(t.iEpt.Map(0x5000, 0x9000, ~0xFFFull, false) == ept::KEptArgument);
	}

// ---- the interrupt controllers

static void Apic()
	{
	using namespace apic;
	static TVApic a;
	a.Init(3);
	CHECK(a.Base(0) == (KApicGpa | KApicBaseOn | KApicBaseBsp) && a.Base(1) == (KApicGpa | KApicBaseOn));
	CHECK(a.Read(0, 0x20, 0) == 0 && a.Read(2, 0x20, 0) == 2u << 24 && a.Pending(0) < 0);
	for (int i = 0; i < 3; ++i) a.Write(i, 0xF0, 0x1FF, 0);
	// an interrupt, priorities, end of interrupt
	CHECK(a.Write(0, 0x310, 1u << 24, 0) == 0 && a.Write(0, 0x300, 0x41, 0) == 2 && a.Pending(1) == 0x41 && a.Pending(0) < 0);
	a.Write(0, 0x300, 0x52, 0); CHECK(a.Pending(1) == 0x52);
	a.Accept(1, 0x52); CHECK(a.Pending(1) < 0 && (a.Read(1, 0xA0, 0) & 0xF0) == 0x50);
	a.Write(0, 0x300, 0x61, 0); CHECK(a.Pending(1) == 0x61); a.Accept(1, 0x61);
	a.Write(1, 0xB0, 0, 0); CHECK(a.Pending(1) < 0); a.Write(1, 0xB0, 0, 0); CHECK(a.Pending(1) == 0x41);
	a.Write(1, 0x80, 0x50, 0); CHECK(a.Pending(1) < 0 && a.Tpr(1) == 0x50); a.Write(1, 0x80, 0, 0); CHECK(a.Pending(1) == 0x41);
	a.Accept(1, 0x41); a.Write(1, 0xB0, 0, 0);
	// shorthands: self, all, the others
	CHECK(a.Write(2, 0x300, 1u << 18 | 0x70, 0) == 4 && a.Write(2, 0x300, 2u << 18 | 0x71, 0) == 7 && a.Write(2, 0x300, 3u << 18 | 0x72, 0) == 3);
	CHECK(a.Pending(0) == 0x72 && a.Pending(1) == 0x72 && a.Pending(2) == 0x71);
	// the timer: once, periodic, by the time stamp counter
	a.Init(2); a.Write(0, 0xF0, 0x1FF, 0);
	a.Write(0, 0x3E0, 0xB, 0); a.Write(0, 0x320, 0x80, 0); a.Write(0, 0x380, 100, 1000);
	CHECK(a.TimerNext(0) == 1000 + (100ull << KTimerShift) && a.Read(0, 0x390, 1000 + (40 << KTimerShift)) == 60);
	a.TimerPoll(0, 1000 + (100 << KTimerShift) - 1); CHECK(a.Pending(0) < 0);
	a.TimerPoll(0, 1000 + (100 << KTimerShift)); CHECK(a.Pending(0) == 0x80 && !a.TimerNext(0) && a.Read(0, 0x390, 1000 + (200 << KTimerShift)) == 0);
	a.Accept(0, 0x80); a.Write(0, 0xB0, 0, 0);
	a.Write(0, 0x320, 1u << 17 | 0x81, 0); a.Write(0, 0x380, 100, 0);
	U64 now = 0; int ticks = 0;
	for (int i = 0; i < 1000; ++i) { now += 50 << KTimerShift; a.TimerPoll(0, now); if (a.Pending(0) == 0x81) { ++ticks; a.Accept(0, 0x81); a.Write(0, 0xB0, 0, 0); } }
	CHECK(ticks == 500 && a.TimerNext(0) > now);
	a.Write(0, 0x380, 0, now); CHECK(!a.TimerNext(0));
	a.Write(0, 0x320, 2u << 17 | 0x82, 0); a.SetTscDeadline(0, 5000); CHECK(a.TimerNext(0) == 5000 && a.TscDeadline(0) == 5000);
	a.TimerPoll(0, 4999); CHECK(a.Pending(0) < 0); a.TimerPoll(0, 5000); CHECK(a.Pending(0) == 0x82 && a.TscDeadline(0) == 0);
	a.Accept(0, 0x82); a.Write(0, 0xB0, 0, 0);
	a.Write(0, 0x320, 2u << 17 | 1u << 16 | 0x82, 0); a.SetTscDeadline(0, 9000); CHECK(!a.TimerNext(0));
	// the start of a second processor
	CHECK(a.State(1).iWait && !a.State(1).iStart && !a.State(0).iWait);
	a.Write(0, 0x310, 1u << 24, 0); a.Write(0, 0x300, 0x4500, 0); CHECK(a.TakeInit(1) || a.State(1).iWait);
	int v = 0; CHECK(!a.TakeStart(1, v));
	a.Write(0, 0x300, 0x4612, 0); CHECK(a.State(1).iStart && a.TakeStart(1, v) && v == 0x12 && !a.State(1).iWait);
	a.Write(0, 0x300, 0x4613, 0); CHECK(!a.TakeStart(1, v));			// the second start message changes nothing
	// x2APIC
	THvU64 x = 0; THvU32 who = 0;
	CHECK(!a.ReadMsr(1, 0x802, 0, x) && !a.SetBase(1, KApicGpa | KApicBaseX2) && a.SetBase(1, KApicGpa | KApicBaseOn | KApicBaseX2) && a.ReadMsr(1, 0x802, 0, x) && x == 1);
	CHECK(a.ReadMsr(1, 0x80D, 0, x) && x == 2 && !a.SetBase(1, KApicGpa | KApicBaseOn));		// back only over "off"
	CHECK(a.WriteMsr(1, 0x80F, 0x1FF, 0, who) && a.WriteMsr(1, 0x830, 0x66, 0, who) && who == 1 && a.Pending(0) == 0x66 && a.WriteMsr(1, 0x83F, 0x67, 0, who) && who == 2 && a.Pending(1) == 0x67);
	CHECK(!a.WriteMsr(1, 0x802, 5, 0, who) && !a.WriteMsr(1, 0x80B, 5, 0, who));
	// the IOAPIC: an edge, a level that stays
	a.Init(2); a.Write(0, 0xF0, 0x1FF, 0); a.Write(1, 0xF0, 0x1FF, 0);
	a.IoWrite(0, 1); CHECK((a.IoRead(0x10) >> 16 & 0xFF) == KIoApicPins - 1);
	a.IoWrite(0, 0x10 + 2 * 4 + 1); a.IoWrite(0x10, 1u << 24); a.IoWrite(0, 0x10 + 2 * 4); a.IoWrite(0x10, 0x31);
	CHECK(a.SetLine(4, true) == 2 && a.Pending(1) == 0x31 && a.SetLine(4, true) == 0); a.Accept(1, 0x31); a.Write(1, 0xB0, 0, 0);
	CHECK(a.Pending(1) < 0 && a.SetLine(4, false) == 0 && a.SetLine(4, true) == 2 && a.Pending(1) == 0x31); a.Accept(1, 0x31); a.Write(1, 0xB0, 0, 0); a.SetLine(4, false);
	a.IoWrite(0, 0x10 + 2 * 9); a.IoWrite(0x10, 1u << 15 | 0x42);
	CHECK(a.SetLine(9, true) == 1 && a.Pending(0) == 0x42); a.Accept(0, 0x42); CHECK(a.IoRead(0x10) >> 14 & 1);
	CHECK(a.Write(0, 0xB0, 0, 0) & 1); CHECK(a.Pending(0) == 0x42);		// still high: once more
	a.Accept(0, 0x42); a.SetLine(9, false); a.Write(0, 0xB0, 0, 0); CHECK(a.Pending(0) < 0);
	a.IoWrite(0x10, 1u << 16 | 1u << 15 | 0x42); CHECK(a.SetLine(9, true) == 0 && a.Pending(0) < 0); a.IoWrite(0x10, 1u << 15 | 0x42); CHECK(a.Pending(0) == 0x42);
	CHECK(a.SetLine(-1, true) == 0 && a.SetLine(KIoApicPins, true) == 0);
	// whatever a guest writes
	srand(9);
	for (int i = 0; i < 2000000; ++i)
		{
		const int c = rand() % 2; const THvU64 t = (THvU64)i * 1000;
		const THvU32 r = (THvU32)rand() ^ (THvU32)rand() << 17;
		switch (rand() % 9)
			{
			case 0: case 1: a.Write(c, (THvU32)rand() % 0x1000, r, t); break;
			case 2: a.Read(c, (THvU32)rand() % 0x1000, t); break;
			case 3: a.IoWrite(rand() & 1 ? 0 : 0x10, r); a.IoRead(0x10); break;
			case 4: a.SetLine(rand() % 24, rand() & 1); break;
			case 5: a.WriteMsr(c, 0x800 + (THvU32)rand() % 0x100, (THvU64)r << (rand() % 33), t, who); a.ReadMsr(c, 0x800 + (THvU32)rand() % 0x100, t, x); break;
			case 6: a.TimerPoll(c, t); break;
			case 7: { const int p = a.Pending(c); if (p >= 0) { if (p < 16) { CHECK(!"a vector below 16"); } a.Accept(c, p); } break; }
			default: if (rand() % 50 == 0) a.SetBase(c, KApicGpa | (r & 0xC00)); else { a.TakeInit(c); a.TakeStart(c, v); if (v < 0 || v > 255) CHECK(!"a start page"); } break;
			}
		}
	CHECK(true);
	}

// ---- the decoder

static U64 Regs[17];
static insn::THvInsn One(const char* aHex, int aMode, int aLength, int aOp)
	{
	insn::THvU8 c[32]; int n = 0;
	memset(c, 0xCC, sizeof(c));
	for (const char* p = aHex; *p; ++p) { if (*p == ' ') continue; c[n++] = (insn::THvU8)strtol(std::string(p, 2).c_str(), NULL, 16); ++p; }
	insn::THvInsn i;
	const bool ok = i.Decode(c, 15, aMode);
	++Checks;
	if (!ok || i.iLength != aLength || i.iOp != aOp) { ++Fails; printf("%s: %d, length %d, op %d\n", aHex, ok, ok ? i.iLength : 0, ok ? (int)i.iOp : 0); }
	{ insn::THvInsn j; CHECK(!j.Decode(c, aLength - 1, aMode)); }			// cut short: refused, not guessed
	return i;
	}

static void Insn()
	{
	using namespace insn;
	for (int i = 0; i < 17; ++i) Regs[i] = 0x1111111111111111ull * (unsigned)i + 0x80;
	U64 r[17];
	THvInsn i = One("89 08", 8, 2, EInsnStore); CHECK(i.iSize == 4 && i.Source(Regs) == (U32)Regs[1]);			// mov [rax], ecx
	i = One("48 89 8c 24 78 56 34 12", 8, 8, EInsnStore); CHECK(i.iSize == 8 && i.Source(Regs) == Regs[1]);		// mov [rsp+disp32], rcx
	i = One("88 27", 8, 2, EInsnStore); CHECK(i.iSize == 1 && i.Source(Regs) == (Regs[0] >> 8 & 0xFF));			// mov [rdi], ah
	i = One("40 88 27", 8, 3, EInsnStore); CHECK(i.iSize == 1 && i.Source(Regs) == (Regs[4] & 0xFF));				// mov [rdi], spl
	i = One("66 41 89 45 10", 8, 5, EInsnStore); CHECK(i.iSize == 2 && i.Source(Regs) == (Regs[0] & 0xFFFF));		// mov [r13+16], ax
	i = One("c7 05 f0 00 00 00 ff 01 00 00", 8, 10, EInsnStore); CHECK(i.iSize == 4 && i.Source(Regs) == 0x1FF);	// mov dword [rip+f0], 1ff
	i = One("48 c7 00 ff ff ff ff", 8, 7, EInsnStore); CHECK(i.iSize == 8 && i.Source(Regs) == ~0ull);
	i = One("c6 00 5a", 8, 3, EInsnStore); CHECK(i.iSize == 1 && i.Source(Regs) == 0x5A);
	i = One("8b 04 25 20 00 e0 fe", 8, 7, EInsnLoad); memcpy(r, Regs, sizeof(r)); r[0] = ~0ull; i.PutLoad(r, 0x12345678); CHECK(r[0] == 0x12345678);
	i = One("44 8b 38", 8, 3, EInsnLoad); i.PutLoad(r, 7); CHECK(r[15] == 7);
	i = One("8a 20", 8, 2, EInsnLoad); r[0] = 0x1122334455667788ull; i.PutLoad(r, 0xAB); CHECK(r[0] == 0x112233445566AB88ull);
	i = One("66 8b 00", 8, 3, EInsnLoad); r[0] = ~0ull; i.PutLoad(r, 0x1234); CHECK(r[0] == 0xFFFFFFFFFFFF1234ull);
	i = One("0f b6 00", 8, 3, EInsnLoad); CHECK(i.iSize == 1); r[0] = ~0ull; i.PutLoad(r, 0xF0); CHECK(r[0] == 0xF0);
	i = One("48 0f be 00", 8, 4, EInsnLoad); CHECK(i.iSize == 1); i.PutLoad(r, 0xF0); CHECK(r[0] == 0xFFFFFFFFFFFFFFF0ull);
	i = One("0f b7 40 02", 8, 4, EInsnLoad); CHECK(i.iSize == 2); i.PutLoad(r, 0xFFFE); CHECK(r[0] == 0xFFFE);
	i = One("48 63 00", 8, 3, EInsnLoad); CHECK(i.iSize == 4); i.PutLoad(r, 0x80000000); CHECK(r[0] == 0xFFFFFFFF80000000ull);
	i = One("a1 20 00 e0 fe", 4, 5, EInsnLoad); CHECK(i.iSize == 4);
	i = One("a3 20 00 e0 fe", 4, 5, EInsnStore); CHECK(i.iSize == 4 && i.Source(Regs) == (U32)Regs[0]);
	i = One("48 a1 20 00 e0 fe 00 00 00 00", 8, 10, EInsnLoad); CHECK(i.iSize == 8);
	i = One("89 07", 2, 2, EInsnStore); CHECK(i.iSize == 2); i = One("66 89 07", 2, 3, EInsnStore); CHECK(i.iSize == 4); i = One("66 67 89 04 24", 2, 5, EInsnStore); CHECK(i.iSize == 4);
	i = One("89 46 08", 2, 3, EInsnStore); i = One("89 06 34 12", 2, 4, EInsnStore);
	i = One("87 08", 8, 2, EInsnExchange); i = One("f6 00 01", 8, 3, EInsnTest); CHECK(i.iConst && i.iSize == 1 && i.iValue == 1);
	i = One("83 20 fe", 8, 3, EInsnAnd); CHECK(i.iToMemory && i.Source(Regs) == 0xFFFFFFFE); i = One("48 81 08 00 00 00 80", 8, 7, EInsnOr); CHECK(i.iToMemory && i.Source(Regs) == 0xFFFFFFFF80000000ull);
	i = One("80 38 05", 8, 3, EInsnCmp); i = One("3b 08", 8, 2, EInsnCmp); CHECK(!i.iToMemory && i.iReg == 1); i = One("39 08", 8, 2, EInsnCmp); CHECK(i.iToMemory);
	THvInsn no; const THvU8 bad[][16] = { { 0x0F, 0x0B }, { 0xF3, 0xA4 }, { 0x89, 0xC8 }, { 0xFF, 0x00 }, { 0x0F, 0xB1, 0x08 } };
	for (const auto& c : bad) CHECK(!no.Decode(c, 15, 8));
#if defined(__x86_64__)
	// arithmetic with memory: results and flags against this machine's processor
	static const struct { THvU8 iOp; TInsnOp iWhat; } ops[] = { { 0x00, EInsnAdd }, { 0x08, EInsnOr }, { 0x20, EInsnAnd }, { 0x28, EInsnSub }, { 0x30, EInsnXor }, { 0x38, EInsnCmp } };
	srand(4);
	for (int n = 0; n < 200000; ++n)
		{
		const int o = rand() % 6, size = rand() % 4, to = rand() & 1;
		THvU8 c[16] = { 0 }; int at = 0;
		if (size == 1) c[at++] = 0x66;
		if (size == 3) c[at++] = 0x48;
		c[at++] = (THvU8)(ops[o].iOp | (size ? 1 : 0) | (to ? 0 : 2)); c[at] = 0x08;
		const auto value = [] { const U64 v = (U64)rand() << 40 ^ (U64)rand() << 20 ^ (U64)rand(); return rand() % 3 ? v : rand() % 2 ? v & 0xFF : ~(v & 0xFF); };
		U64 mem = value(), reg = value(), f = 0x202, wantFlags, want;
		if (!i.Decode(c, 15, 8) || i.iOp != ops[o].iWhat || i.iLength != at + 1) { CHECK(!"decoded"); break; }
		memcpy(r, Regs, sizeof(r)); r[1] = reg;
		const U64 got = i.Calc(mem, r, f);
		const U64 a = to ? mem : reg, b = to ? reg : mem;
		want = a;
#define RUN(w, s) switch (o) { \
		case 0: __asm__("add" s " %" w "2, %" w "0; pushfq; popq %1" : "+r"(want), "=r"(wantFlags) : "r"(b) : "cc"); break; \
		case 1: __asm__("or" s " %" w "2, %" w "0; pushfq; popq %1" : "+r"(want), "=r"(wantFlags) : "r"(b) : "cc"); break; \
		case 2: __asm__("and" s " %" w "2, %" w "0; pushfq; popq %1" : "+r"(want), "=r"(wantFlags) : "r"(b) : "cc"); break; \
		case 3: __asm__("sub" s " %" w "2, %" w "0; pushfq; popq %1" : "+r"(want), "=r"(wantFlags) : "r"(b) : "cc"); break; \
		case 4: __asm__("xor" s " %" w "2, %" w "0; pushfq; popq %1" : "+r"(want), "=r"(wantFlags) : "r"(b) : "cc"); break; \
		default: __asm__("sub" s " %" w "2, %" w "0; pushfq; popq %1" : "+r"(want), "=r"(wantFlags) : "r"(b) : "cc"); break; }
		if (size == 0) { RUN("b", "b") } else if (size == 1) { RUN("w", "w") } else if (size == 2) { RUN("k", "l") } else { RUN("q", "q") }
		const U64 flags = o == 1 || o == 2 || o == 4 ? 0x8C5 : 0x8D5;		// (AF is undefined after a logical operation)
		if (got != THvInsn::Cut(want, 1 << size) || (f & flags) != (wantFlags & flags)) { printf("op %d size %d: %llx, %llx -> %llx flags %llx, want %llx %llx\n", o, 1 << size, a, b, got, f & flags, want, wantFlags & flags); CHECK(!"the same as the processor"); break; }
		}
	CHECK(true);
#endif
	}

// ---- CPUID

static void Cpuid()
	{
	using namespace cpuid;
	THvCpuidInfo n; n.iCpu = 1; n.iCpus = 3; n.iTscHz = 1612800000; n.iInvpcid = false; n.iPhysBits = 39;
	for (U32 leaf = 0; leaf < 0x20; ++leaf) CHECK(HvCpuidLeaf(leaf) == (leaf <= 0x16 ? leaf : 0x16));
	CHECK(HvCpuidLeaf(0x80000008) == 0x80000008 && HvCpuidLeaf(0x80000009) == 0x40000001 && HvCpuidLeaf(0x40000000) == 0x40000000);
	THvCpuid all = { ~0u, ~0u, ~0u, ~0u }, r = all;
	HvCpuid(0, 0, n, r); CHECK(r.iA == 0x16);
	r = all; HvCpuid(1, 0, n, r); CHECK(r.iB >> 24 == 1 && (r.iB >> 16 & 0xFF) == 4 && !(r.iC & (1u << 5 | 1u << 3 | 1u << 26 | 1u << 27 | 1u << 28 | 1u << 12 | 1u << 17)) && (r.iC >> 31) && (r.iD >> 28 & 1));
	r = all; HvCpuid(7, 0, n, r); CHECK(!(r.iB & (1u << 5 | 1u << 16 | 1u << 10 | 1u << 2 | 1u << 14)) && !r.iC && r.iD == 1u << 10);
	r = all; HvCpuid(0xA, 0, n, r); CHECK(!(r.iA | r.iB | r.iC | r.iD)); r = all; HvCpuid(0xD, 0, n, r); CHECK(!(r.iA | r.iB | r.iC | r.iD));
	r = all; HvCpuid(0xB, 0, n, r); CHECK(r.iD == 1 && r.iA == 0 && r.iB == 1 && r.iC == 0x100); r = all; HvCpuid(0xB, 1, n, r); CHECK(r.iA == 2 && r.iB == 3 && r.iC == 0x201); r = all; HvCpuid(0xB, 2, n, r); CHECK(!r.iA && !r.iB && r.iC == 2 && r.iD == 1);
	r = all; HvCpuid(0x15, 0, n, r); CHECK((U64)r.iC * r.iB / r.iA == n.iTscHz);
	r = all; HvCpuid(0x80000008, 0, n, r); CHECK((r.iA & 0xFF) == 39 && !(r.iB | r.iC | r.iD));
	}

int main()
	{
	Ept(); Apic(); Insn(); Cpuid();
	printf("HV TEST %s: %d checks, %d failures\n", Fails ? "FAIL" : "PASS", Checks, Fails);
	return Fails != 0;
	}
