// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0
//
// diskvol_test.cpp -- which disks may Phorepoc use as drive C:? (os/kernel/x86/board/xk_diskvol.h) Host test, tests/diskvol/run.sh.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>
typedef uint8_t TUint8; typedef uint32_t TUint32; typedef uint64_t TUint64; typedef int TInt; typedef int TBool;
enum { EFalse = 0, ETrue = 1 };
#include "../../os/kernel/x86/board/xk_diskvol.h"

typedef std::vector<TUint8> Sector;
static std::map<TUint64, Sector> Disk;		// everything else is zero
static TUint64 Size, Bad;
static bool OutOfRange;

static Sector& At(TUint64 aLba) { Sector& s = Disk[aLba]; if (s.empty()) s.assign(512, 0); return s; }
static void Put(TUint64 aLba, int aOff, const void* aData, size_t aLen) { memcpy(&At(aLba)[aOff], aData, aLen); }
static void Put32(TUint64 aLba, int aOff, TUint32 v) { Put(aLba, aOff, &v, 4); }
static void Put64(TUint64 aLba, int aOff, TUint64 v) { Put(aLba, aOff, &v, 8); }

static TInt Read(TInt, TUint64 aLba, TInt aCount, TUint8* aBuf)
	{
	if (aLba + aCount > Size || aCount < 1 || aCount > KXkVolBufSectors)
		{ OutOfRange = true; return -1; }
	for (TInt i = 0; i < aCount; ++i)
		{
		if (Bad && aLba + i == Bad)
			return -7;
		auto it = Disk.find(aLba + i);
		if (it == Disk.end()) memset(aBuf + 512 * i, 0, 512); else memcpy(aBuf + 512 * i, &it->second[0], 512);
		}
	return 0;
	}

static void New(TUint64 aSectors) { Disk.clear(); Size = aSectors; Bad = 0; }
static void Sig(TUint64 aLba) { Put(aLba, 510, "\x55\xaa", 2); }
static void Fat(TUint64 aLba, const char* aOem = "MSDOS5.0", bool a16 = false)
	{ Put(aLba, 0, "\xeb\x58\x90", 3); Put(aLba, 3, aOem, 8); Put(aLba, 11, "\0\2", 2); Put(aLba, a16 ? 54 : 82, a16 ? "FAT16   " : "FAT32   ", 8); Sig(aLba); }
static void Mbr(int i, TUint8 aType, TUint32 aFirst, TUint32 aCount, TUint8 aBoot = 0)
	{ Put(0, 446 + 16 * i, &aBoot, 1); Put(0, 446 + 16 * i + 4, &aType, 1); Put32(0, 446 + 16 * i + 8, aFirst); Put32(0, 446 + 16 * i + 12, aCount); Sig(0); }
static void Gpt()
	{ Mbr(0, 0xEE, 1, 0xFFFFFFFF); Put(1, 0, "EFI PART", 8); Put64(1, 72, 2); Put32(1, 80, 128); Put32(1, 84, 128); }
static void Part(int i, TUint64 aFirst, TUint64 aLast, const char* aName)
	{
	const TUint64 l = 2 + i / 4; const int o = i % 4 * 128;
	Put(l, o, "\xa2\xa0\xd0\xeb\xe5\xb9\x33\x44\x87\xc0\x68\xb6\xb7\x26\x99\xc7", 16); Put64(l, o + 32, aFirst); Put64(l, o + 40, aLast);
	for (int k = 0; aName[k]; ++k) Put(l, o + 56 + 2 * k, aName + k, 1);
	}

static int Fails, Tests;
// aOk: 0 = left alone, 1 = used, 2 = used and empty (may be formatted)
static void Check(const char* aWhat, TInt aOk, TUint64 aFirst = 0, TUint64 aCount = 0, int aType = -1)
	{
	static TUint8 buf[KXkVolBufSectors * 512];
	SXkVolume v; OutOfRange = false;
	const TBool ok = XkFindVolume(Read, 0, Size, buf, v);
	const bool good = (ok ? 1 + (v.iEmpty != 0) : 0) == aOk && !OutOfRange && (!ok || (v.iFirst == aFirst && v.iCount == aCount && (aType < 0 || v.iType == aType)));
	++Tests; Fails += !good;
	printf("%s %-58s %s: %s\n", good ? "ok  " : "FAIL", aWhat, ok ? (v.iEmpty ? "used, empty" : "used") : "left alone", v.iWhy);
	}

int main()
	{
	const TUint64 G = 2097152;		// sectors in 1 GB
	New(G); Check("empty disk, 1 GB", 2, 0, G, 0x06);
	New(8 * G); Check("empty disk, 8 GB", 2, 0, 8 * G, 0x0B);
	New(G); Fat(0); Check("one FAT32 volume without a table", 1, 0, G);
	New(G); Fat(0, "PHOREPOC", true); Check("one FAT16 volume without a table", 1, 0, G);
	New(G); Mbr(0, 0x0C, 2048, G - 2048, 0x80); Fat(2048, "MTOO4044"); Check("Phorepoc's own disk (one FAT32 partition)", 1, 2048, G - 2048, 0x0C);
	New(G); Mbr(2, 0x0B, 63, G - 63); Fat(63); Check("one FAT32 partition in the third entry", 1, 63, G - 63);
	New(G); Mbr(0, 0x0C, 2048, G - 2048); Check("one FAT32 partition, still empty", 2, 2048, G - 2048);

	New(1000 * G); Mbr(0, 0x07, 2048, 204800, 0x80); Mbr(1, 0x07, 206848, 500 * G); Check("Windows on a classic table", 0);
	New(1000 * G); Mbr(0, 0x07, 2048, 500 * G, 0x80); Check("one NTFS partition, active", 0);
	New(1000 * G); Mbr(0, 0x0C, 2048, 4 * G); Fat(2048); Mbr(1, 0x07, 5 * G, 500 * G, 0x80); Check("FAT32 recovery partition beside Windows", 0);
	New(G); Mbr(0, 0x0C, 2048, G - 2048); Put(2048, 0, "\xeb\x52\x90NTFS    \0\2", 13); Sig(2048); Check("NTFS in a partition marked FAT32", 0);
	New(G); Put(0, 0, "\xeb\x52\x90NTFS    \0\2", 13); Sig(0); Check("NTFS without a table", 0);
	New(G); Fat(0, "-FVE-FS-"); Check("BitLocker without a table", 0);
	New(G); Put(0, 0, "\xeb\x76\x90" "EXFAT   ", 11); Sig(0); Check("exFAT without a table", 0);
	New(G); Mbr(0, 0x83, 2048, G - 2048, 0x80); Check("one Linux partition", 0);
	New(G); Mbr(0, 0x05, 2048, G - 2048); Check("one extended partition", 0);
	New(G); Put(2, 56, "\x53\xef", 2); Check("ext4 without a table (first sector zero)", 0);
	New(G); Put(1, 0, "LABELONE", 8); Check("LVM on the whole disk", 0);
	New(G); Put(8, 0, "\xfc\x4e\x2b\xa9", 4); Check("Linux RAID 1.2", 0);
	New(G); Put(128, 64, "_BHRfS_M", 8); Check("btrfs without a table", 0);
	New(G); Put(G - 1, 0, "EFI PART", 8); Check("lost first table, second GPT at the end", 0);
	New(G); Put(G - 128, 0, "\xfc\x4e\x2b\xa9", 4); Check("Linux RAID 0.90 (at the end)", 0);
	New(G); Put(0, 0, "LUKS\xba\xbe", 6); Check("LUKS on the whole disk", 0);
	New(G); Sig(0); Check("a table without partitions", 0);
	New(G); Mbr(0, 0x0C, 2048, 2 * G); Fat(2048); Check("a partition larger than the disk", 0);
	New(G); Mbr(0, 0x0C, 0, G); Check("a partition that starts at the table", 0);
	New(G); Mbr(0, 0x0C, 2048, G - 2048); Put(3000, 9, "x", 1); Check("FAT32 partition with unknown content", 0);
	New(1000); Check("too small", 0);

	New(500 * G); Gpt(); Part(0, 2048, 206847, "EFI system partition"); Fat(2048); Part(1, 239616, 400 * G, "Basic data partition"); Check("Windows with a GPT", 0);
	// the disk of a GPD Win 2 with Linux: EFI, ext4, a raw 64 MB partition, FAT32, the rest free
	New(1000215216); Gpt(); Part(0, 2048, 2203647, ""); Fat(2048); Part(1, 2203648, 136421375, ""); Part(2, 136421376, 136552447, "phorepoc-log"); Part(3, 136552448, 138649599, ""); Fat(136552448);
	Check("GPD Win 2 with Linux", 0);
	Part(4, 138649600, 1000215182, "phorepoc-c"); Check("the same with an empty partition phorepoc-c", 2, 138649600, 1000215182ull - 138649600 + 1, 0x0B);
	Fat(138649600); Check("the same, formatted", 1, 138649600, 1000215182ull - 138649600 + 1);
	New(G); Gpt(); Part(5, 4096, G - 100, "phorepoc-c"); Put(4096 + 8, 0, "x", 1); Check("phorepoc-c with somebody's data", 0);
	New(G); Gpt(); Part(5, 4096, G - 100, "phorepoc-c2"); Check("a longer name", 0);
	New(G); Gpt(); Part(127, 4096, G + 100, "phorepoc-c"); Check("phorepoc-c beyond the disk", 0);
	New(G); Mbr(0, 0xEE, 1, 0xFFFFFFFF); Check("protective table, GPT unreadable", 0);
	New(G); Gpt(); Put32(1, 80, 0xFFFFFFFF); Check("GPT with a mad count", 0);
	New(G); Gpt(); Mbr(0, 0x0C, 2048, G - 2048); Fat(2048); Check("hybrid table with one FAT32 partition", 0);

	New(G); Bad = 1; Check("the start cannot be read", 0);
	New(G); Bad = 1500; Check("empty, but one sector cannot be read", 0);
	New(G); Mbr(0, 0x0C, 2048, G - 2048); Bad = 2048; Check("the partition's start cannot be read", 0);
	printf("%d of %d right\n", Tests - Fails, Tests);
	return Fails != 0;
	}
