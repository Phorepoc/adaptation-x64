// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0
// ept.h -- the extended page tables of one virtual machine (guest physical -> physical), for one contiguous range of guest memory
// anywhere in the first 512 GB: 2 MB pages where the physical memory allows it, else 4 KB pages. What is not mapped ends the
// run, which is how device accesses are seen. Pure logic: the pages for the tables are given by the caller, no kernel calls,
// so the host test (tests/hv) compiles this very file.
// An entry is only ever made, never changed, so the processors need no invalidation while a machine lives.
// Provenance: basis: Intel SDM volume 3, 29.3 (the EPT mechanism; entry formats, memory types). derived: new code (Phorepoc).
//   not-read: KVM (GPL).
#ifndef __PHE_HV_EPT_H__
#define __PHE_HV_EPT_H__

typedef unsigned long long THvU64;
typedef unsigned int THvU32;

const int KEptOk = 0, KEptArgument = -6, KEptExists = -11;		// the EKA2 error codes
const THvU64 KEptGpaSize = 1ull << 39;							// one page directory pointer table
const THvU64 KEptRead = 1, KEptWrite = 2, KEptExec = 4, KEptWb = 6ull << 3, KEptLarge = 1ull << 7;
const THvU64 KEptAddress = 0xFFFFFFFFFF000ull;

// one page for a table: zeroed, its address here and its physical one
struct SEptPage { THvU64* iVa; THvU64 iPa; };

class THvEpt
	{
public:
	// pages needed for aBytes of memory: the two top tables, a directory per GB and a table per 2 MB (+ 1 each: an unaligned start)
	static int PagesFor(THvU64 aBytes) { return 2 + Dirs(aBytes) + Tables(aBytes); }

	void Init(const SEptPage* aPages, THvU64 aBytes)
		{
		iPages = aPages; iBytes = aBytes; iBase = 0; iUsed = false;
		iPages[0].iVa[0] = iPages[1].iPa | KEptRead | KEptWrite | KEptExec;
		}

	// EPTP: 4 levels, write-back walks, no accessed and dirty bits
	THvU64 Pointer() const { return iPages[0].iPa | (3 << 3) | 6; }

	// whole pages; the first call fixes where the range begins
	int Map(THvU64 aGpa, THvU64 aPa, THvU64 aSize, bool aReadOnly)
		{
		if (((aGpa | aPa | aSize) & 0xFFF) || !aSize || aGpa >= KEptGpaSize || aSize > KEptGpaSize - aGpa || (aPa & ~KEptAddress)) return KEptArgument;
		if (!iUsed) { iUsed = true; iBase = aGpa; }
		if (aGpa < iBase || aGpa - iBase > iBytes || aSize > iBytes - (aGpa - iBase)) return KEptArgument;
		const THvU64 attr = KEptRead | KEptExec | KEptWb | (aReadOnly ? 0 : KEptWrite);
		while (aSize)
			{
			const int dir = (int)((aGpa >> 30) - (iBase >> 30)), table = (int)((aGpa >> 21) - (iBase >> 21));
			const SEptPage& d = iPages[2 + dir];
			iPages[1].iVa[aGpa >> 30 & 511] = d.iPa | KEptRead | KEptWrite | KEptExec;
			THvU64& de = d.iVa[aGpa >> 21 & 511];
			THvU64 step = 0x200000;
			if (!((aGpa | aPa) & (step - 1)) && aSize >= step && !(de && !(de & KEptLarge)))
				{
				const THvU64 v = aPa | attr | KEptLarge;
				if (de && de != v) return KEptExists;
				de = v;
				}
			else
				{
				if (de & KEptLarge) return KEptExists;
				step = 0x1000;
				const SEptPage& t = iPages[2 + Dirs(iBytes) + table];
				de = t.iPa | KEptRead | KEptWrite | KEptExec;
				THvU64& e = t.iVa[aGpa >> 12 & 511];
				const THvU64 v = aPa | attr;
				if (e && e != v) return KEptExists;
				e = v;
				}
			aGpa += step; aPa += step; aSize -= step;
			}
		return KEptOk;
		}
private:
	static int Dirs(THvU64 aBytes) { return (int)((aBytes + 0x3FFFFFFF) >> 30) + 1; }
	static int Tables(THvU64 aBytes) { return (int)((aBytes + 0x1FFFFF) >> 21) + 1; }
	const SEptPage* iPages;
	THvU64 iBytes, iBase;
	bool iUsed;
	};
#endif
