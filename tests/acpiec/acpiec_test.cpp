// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// acpiec_test.cpp -- xk_acpiec.h on the host: a model of an embedded controller behind two ports, and small AML tables.
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
typedef uint8_t TUint8; typedef uint16_t TUint16; typedef uint32_t TUint32; typedef int TInt; typedef bool TBool; typedef uintptr_t TLinAddr;
#define ETrue true
#define EFalse false
enum { KErrNone = 0, KErrCorrupt = -20, KErrTimedOut = -33 };
#define XK_ACPIEC_HOST
#include "../../os/kernel/x86/board/xk_acpiec.h"

static int bad;
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); ++bad; } } while (0)

struct Ec { TUint8 ram[256]; int cmd, step; TUint8 out; bool full, dead; };
static TUint8 In(void* c, TUint16 p)
	{
	Ec& e = *(Ec*)c;
	if (p == 0x66)
		return e.dead ? 0x02 : e.full ? 0x01 : 0x00;
	e.full = false;
	return e.out;
	}
static void Out(void* c, TUint16 p, TUint8 v)
	{
	Ec& e = *(Ec*)c;
	if (p == 0x66)
		e.cmd = v;
	else if (e.cmd == 0x80)
		{ e.out = e.ram[v]; e.full = true; e.cmd = 0; }
	}

static std::string Len(size_t n)			// a PkgLength that counts itself, of n bytes behind it
	{
	std::string s;
	if (n + 1 < 0x40)
		return std::string(1, (char)(n + 1));
	const size_t t = n + 2;
	s += (char)(0x40 | (t & 15));
	s += (char)(t >> 4);
	return s;
	}
static std::string Bits(size_t n)			// a field's width
	{
	std::string s;
	if (n < 0x40)
		return std::string(1, (char)n);
	s += (char)(0x40 | (n & 15));
	s += (char)(n >> 4);
	return s;
	}
static std::string Region(const std::string& name, int space) { return "\x5B\x80" + name + (char)space + std::string("\x00\x0A\xFF", 3); }
static std::string Field(const std::string& name, const std::string& list)
	{
	const std::string b = name + "\x11" + list;
	return "\x5B\x81" + Len(b.size()) + b;
	}
static std::string Skip(size_t bits) { return std::string(1, '\0') + Bits(bits); }
static bool Find(const std::string& s, AcpiEc::TBatteryFields& f)
	{
	std::vector<TUint8> v(s.begin(), s.end());		// (exactly as long as the table: the sanitizer sees a read behind it)
	return AcpiEc::FindBattery(v.data(), (TUint32)v.size(), f);
	}

int main(int argc, char** argv)
	{
	AcpiEc::TBatteryFields f;
	if (argc > 1)
		{
		FILE* h = fopen(argv[1], "rb");
		std::string s; char b[4096]; size_t n;
		while (h && (n = fread(b, 1, sizeof b, h)) > 0) s.append(b, n);
		const bool ok = Find(s, f);
		printf("%s: %zu bytes, %s", argv[1], s.size(), ok ? "battery at" : "no battery fields\n");
		if (ok) printf(" power %02x state %02x volts %02x percent %02x\n", f.iPower, f.iState, f.iVolts, f.iPercent);
		return ok ? 0 : 1;
		}
	const std::string list = Skip(0x80 * 8) + "ECWR" + Bits(8) + Skip(24) + "B1DC" + Bits(16) + "B1FV" + Bits(16) + Skip(32) + "B1ST" + Bits(8) + Skip(48) + "BPCN" + Bits(8);
	const std::string pad(40, 'x');
	const std::string good = pad + Region("ECF2", 3) + Field("ECF2", list) + pad;
	CHECK(Find(good, f) && f.iPower == 0x80 && f.iVolts == 0x86 && f.iState == 0x8C && f.iPercent == 0x93);
	CHECK(Find(pad + Region("\\\x2E_SB_ECF2", 3) + Field("^ECF2", list) + pad, f) && f.iPercent == 0x93);
	CHECK(!Find(pad + Region("ECF2", 1) + Field("ECF2", list) + pad, f));				// the same names in I/O space
	CHECK(!Find(pad + Region("ECF2", 3) + Field("OTHR", list) + pad, f));				// another region's fields
	CHECK(!Find(pad + Region("ECF2", 3) + Field("ECF2", Skip(3) + list) + pad, f));	// not on byte boundaries
	std::string no = good; no[no.find("BPCN")] = 'X';
	CHECK(!Find(no, f));																// one missing
	for (size_t n = 0; n <= good.size(); ++n)
		(void)Find(good.substr(0, n), f);												// cut anywhere: no read behind the end
	uint32_t rnd = 1;
	for (int i = 0; i < 200000; ++i)
		{
		std::string s = good;
		for (int k = 0; k < 6; ++k) { rnd = rnd * 1103515245u + 12345u; s[(rnd >> 8) % s.size()] = (char)(rnd >> 24); }
		(void)Find(s, f);
		}

	CHECK(Find(good, f));
	Ec e; memset(&e, 0, sizeof e);
	AcpiEc::TIo io = { In, Out, &e, 0x66, 0x62 };
	AcpiEc::TBattery b;
	e.ram[0x80] = 3; e.ram[0x86] = 0xB0; e.ram[0x87] = 0x1D; e.ram[0x93] = 100;
	CHECK(AcpiEc::ReadBattery(io, f, b) == KErrNone && b.iMains && b.iPresent && !b.iCharging && b.iPercent == 100 && b.iMilliVolts == 7600);
	e.ram[0x80] = 2; e.ram[0x8C] = 1; e.ram[0x93] = 41;
	CHECK(AcpiEc::ReadBattery(io, f, b) == KErrNone && !b.iMains && !b.iCharging && b.iPercent == 41);
	e.ram[0x8C] = 2;
	CHECK(AcpiEc::ReadBattery(io, f, b) == KErrNone && b.iCharging);
	e.ram[0x93] = 200;
	CHECK(AcpiEc::ReadBattery(io, f, b) == KErrCorrupt);
	e.dead = true;
	CHECK(AcpiEc::ReadBattery(io, f, b) == KErrTimedOut);
	printf("acpiec: %s\n", bad ? "FAIL" : "PASS");
	return bad != 0;
	}
