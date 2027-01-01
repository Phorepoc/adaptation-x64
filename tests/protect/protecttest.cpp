// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0
// protecttest.cpp -- protecttest.exe: is the kernel's memory safe from programs (os/kernel/x86/board/xk_protect.cpp), and what does it cost?
// Each check prints "[ptest] PASS" or "[ptest] FAIL"; then the times of kernel calls, of messages between two threads and of memory.
// Needs protecttest.ldd. Started instead of the normal start-up program of a small ROM.
// Provenance: derived: new code (Phorepoc).
#include <e32std.h>
#include <e32svr.h>
#include <e32debug.h>
#include <hal.h>
#include "protecttest.h"

#ifndef PROTECT_DIE
#define PROTECT_DIE 0						// after the checks: 1 = a kernel stack overflows, 2 = a non-maskable interrupt, 18 = a machine check
#endif
#ifndef PROTECT_CHECKS
#define PROTECT_CHECKS 1					// 0 = the times only, no access that must fail
#endif
static TInt Passes, Fails;
static RProtectTest Dev;

static void Check(TBool aOk, const char* aText, TInt aValue)
	{
	RDebug::Printf("[ptest] %s %s (%d)", aOk ? "PASS" : "FAIL", aText, aValue);
	aOk ? ++Passes : ++Fails;
	}

// ---- programs against the kernel
static const TUint8 KInTheRom[64] = { 0x5A, 0x5A, 0x5A, 0x5A, 0x5A, 0x5A, 0x5A, 0x5A, 0x5A, 0x5A, 0x5A, 0x5A };
static TUint8 Code[16] __attribute__((aligned(16))) = { 0xC3, 0xC3, 0xC3, 0xC3 };			// "ret"

static TInt ReadThread(TAny* aAddr) { return *(volatile TUint8*)aAddr; }

static TInt RunThread(TAny* aAddr)
	{
	TUint8 stack[16];
	if (!aAddr)
		{
		*(volatile TUint8*)stack = 0xC3;
		aAddr = stack;
		}
	((void (*)())aAddr)();
	return KErrNone;
	}

// True if a thread of this program that reads aAddr (or runs what stands there) is ended for it
static TBool ReadFaults(TLinAddr aAddr, TThreadFunction aThread = ReadThread)
	{
	RThread t;
	TInt r = t.Create(KNullDesC, aThread, 0x4000, NULL, (TAny*)aAddr);
	if (r != KErrNone)
		return EFalse;
	TRequestStatus s;
	t.Logon(s);
	const TBool jit = User::JustInTime();
	User::SetJustInTime(EFalse);
	t.Resume();
	User::WaitForRequest(s);
	User::SetJustInTime(jit);
	const TExitType e = t.ExitType();
	t.Close();
	return e == EExitPanic;
	}

static TInt HalThread(TAny* aTo)
	{
	TPtr8 p((TUint8*)aTo, 0, 32);
	return UserHal::MemoryInfo(p);			// the kernel writes its answer there
	}

static void Protection()
	{
	TProtectRegs g;
	for (TInt i = 0; i < 4; ++i)
		if (Dev.Regs(g, i) == KErrNone)
			RDebug::Printf("[ptest] cpu %d: CR0 %08x CR4 %08x EFER %08x CPUID7 %08x %08x", i, (TUint32)g.iCr0, (TUint32)g.iCr4, (TUint32)g.iEfer, (TUint32)g.iCpuid7, (TUint32)(g.iCpuid7 >> 32));
	TInt r = Dev.Control(EProtectWriteKernel);
	Check(r != KErrNone, "the kernel cannot write its own code", r);

	RThread t;
	TRequestStatus s;
	r = t.Create(KNullDesC, HalThread, 0x4000, NULL, (TAny*)KInTheRom);
	if (r == KErrNone)
		{
		t.Logon(s);
		t.Resume();
		User::WaitForRequest(s);
		RDebug::Printf("[ptest] kernel call with its answer into the ROM: exit type %d, reason %d", t.ExitType(), t.ExitReason());
		t.Close();
		}
	Check(((volatile const TUint8*)KInTheRom)[0] == 0x5A && ((volatile const TUint8*)KInTheRom)[8] == 0x5A, "a program cannot have the kernel write into the ROM", KInTheRom[0]);

	r = Dev.Control(EProtectRunUser, Code);
	Check(r != KErrNone, "the kernel does not execute a program's memory", r);
	const TLinAddr rom = UserSvr::RomHeaderAddress();
	Check(ReadFaults(rom + 0x1000), "a program cannot read the kernel's code", 0);
	Check(!ReadFaults(rom), "a program can read the ROM header", 0);
	r = Dev.Control(EProtectReadUser, Code);
	Check(r != KErrNone, "the kernel reads a program's memory with its copy functions only (SMAP)", r);
	r = Dev.Control(EProtectRunData);
	Check(r != KErrNone, "the kernel does not execute its data", r);
	Check(ReadFaults((TLinAddr)Code, RunThread), "a program cannot execute its static data", 0);
	Check(ReadFaults(0, RunThread), "a program cannot execute its stack", 0);
	TUint8* const heap = (TUint8*)User::Alloc(64);
	if (heap)
		heap[0] = 0xC3;
	Check(heap && ReadFaults((TLinAddr)heap, RunThread), "a program cannot execute its heap", 0);
	RChunk c;
	r = c.CreateLocalCode(0x1000, 0x1000);
	if (r == KErrNone)
		{
		c.Base()[0] = 0xC3;
		User::IMB_Range(c.Base(), c.Base() + 1);
		}
	Check(r == KErrNone && !ReadFaults((TLinAddr)c.Base(), RunThread), "a program can execute a chunk made for code", r);
	c.Close();
	}

// ---- times
static TUint64 Hz;
static inline TUint64 Tsc() { TUint32 a, d; __asm__ __volatile__("lfence; rdtsc" : "=a"(a), "=d"(d)); return a | (TUint64)d << 32; }
static void Result(const char* aText, TUint64 aTicks, TInt aCount, const char* aNote)
	{
	RDebug::Printf("[ptime] %s: %d cycles, %d ns%s", aText, (TInt)(aTicks / aCount), (TInt)(aTicks * 1000000000ull / Hz / aCount), aNote);
	}

class CNullSession : public CSession2
	{
	void ServiceL(const RMessage2& aMsg)
		{
		if (aMsg.Function() == 1)			// reads the client's 4 KB
			{
			static TBuf8<4096> b;
			aMsg.Complete(aMsg.Read(0, b));
			}
		else
			aMsg.Complete(KErrNone);
		}
	};
class CNullServer : public CServer2
	{
public:
	CNullServer() : CServer2(EPriorityStandard) {}
	CSession2* NewSessionL(const TVersion&, const RMessage2&) const { return new(ELeave) CNullSession; }
	};
static RSemaphore Ready, Ping, Pong;
// Two threads on one processor: what the kernel itself needs; otherwise every wait sends another processor to sleep and wakes it again
static void Pin() { Dev.Control(EProtectPin, (TAny*)1); }
static TInt ServerThread(TAny*)
	{
	Pin();
	CTrapCleanup* c = CTrapCleanup::New();
	CActiveScheduler* a = new CActiveScheduler;
	CActiveScheduler::Install(a);
	CNullServer* s = new CNullServer;
	TInt r = s->Start(_L("protecttest-server"));
	Ready.Signal();
	if (r == KErrNone)
		CActiveScheduler::Start();
	delete s; delete a; delete c;
	return r;
	}
class RNull : public RSessionBase
	{
public:
	TInt Open() { return CreateSession(_L("protecttest-server"), TVersion(1, 0, 0), 2); }
	TInt Send(TInt aFn, const TIpcArgs& a) { return SendReceive(aFn, a); }
	};
static TInt PingThread(TAny*) { Pin(); for (;;) { Ping.Wait(); Pong.Signal(); } }

// Ends a thread and waits until it is gone: its name and its server's name are free then
static void End(RThread& aThread)
	{
	TRequestStatus s;
	aThread.Logon(s);
	aThread.Kill(0);
	User::WaitForRequest(s);
	aThread.Close();
	}

static void Times(const char* aNote)
	{
	const TInt N = 100000;
	TUint64 best[7] = { ~0ull, ~0ull, ~0ull, ~0ull, ~0ull, ~0ull, ~0ull };
	RThread me, t, p;
	Pin();
	Ready.CreateLocal(0); Ping.CreateLocal(0); Pong.CreateLocal(0);
	t.Create(KNullDesC, ServerThread, 0x4000, 0x1000, 0x100000, NULL);
	t.Resume();
	Ready.Wait();
	p.Create(KNullDesC, PingThread, 0x4000, NULL, NULL);
	p.Resume();
	RNull n;
	TInt r = n.Open();
	if (r != KErrNone)
		{ RDebug::Printf("[ptime] server: %d", r); return; }
	static TBuf8<4096> b;
	b.SetLength(4096);
	RChunk c;
	c.CreateDisconnectedLocal(0, 0, 0x400000);
	for (TInt pass = 0; pass < 9; ++pass)
		{
		TUint64 x = Tsc();
		for (TInt i = 0; i < N; ++i) User::NTickCount();
		TUint64 y = Tsc(); best[0] = Min(best[0], y - x); x = Tsc();
		for (TInt i = 0; i < N; ++i) me.RequestCount();
		y = Tsc(); best[1] = Min(best[1], y - x); x = Tsc();
		for (TInt i = 0; i < N / 10; ++i) n.Send(0, TIpcArgs());
		y = Tsc(); best[2] = Min(best[2], y - x); x = Tsc();
		for (TInt i = 0; i < N / 10; ++i) n.Send(1, TIpcArgs(&b));
		y = Tsc(); best[3] = Min(best[3], y - x); x = Tsc();
		for (TInt i = 0; i < N / 10; ++i) { Ping.Signal(); Pong.Wait(); }
		y = Tsc(); best[4] = Min(best[4], y - x); x = Tsc();
		for (TInt i = 0; i < 1000; ++i) { c.Commit(0, 0x10000); c.Decommit(0, 0x10000); }
		y = Tsc(); best[5] = Min(best[5], y - x); x = Tsc();
		for (TInt i = 0; i < 20; ++i)
			{
			RProcess q;
			if (q.Create(_L("estart.exe"), _L("end")) != KErrNone)
				{ RDebug::Printf("[ptime] no process"); break; }
			TRequestStatus s;
			q.Logon(s); q.Resume(); User::WaitForRequest(s); q.Close();
			}
		y = Tsc(); best[6] = Min(best[6], y - x);
		}
	Result("fast kernel call", best[0], N, aNote);
	Result("slow kernel call", best[1], N, aNote);
	Result("message to a server and back", best[2], N / 10, aNote);
	Result("the same with 4 KB read", best[3], N / 10, aNote);
	Result("two thread switches", best[4], N / 10, aNote);
	Result("64 KB of memory taken and given back", best[5], 1000, aNote);
	Result("a program started and ended", best[6], 20, aNote);
	c.Close(); n.Close();
	End(t); End(p);
	Ready.Close(); Ping.Close(); Pong.Close();
	Dev.Control(EProtectPin, (TAny*)-1);
	}

TInt E32Main()
	{
	if (User::CommandLineLength())			// (a copy of itself, to measure the start of a program)
		return 0;
	RDebug::Printf("[ptest] program started at %d ms, free RAM %d KB", User::NTickCount(), (TInt)(({ TInt f = 0; HAL::Get(HALData::EMemoryRAMFree, f); f; }) >> 10));
	TInt r = User::LoadLogicalDevice(_L("protecttest.ldd"));
	if (r == KErrNone || r == KErrAlreadyExists)
		r = Dev.Open();
	RDebug::Printf("[ptest] driver: %d", r);
	if (r == KErrNone && PROTECT_CHECKS)
		Protection();
	if (PROTECT_DIE)
		{
		User::After(1500000);				// (what was printed so far reaches the log)
		r = PROTECT_DIE == 1 ? Dev.Control(EProtectOverflow) : Dev.Control(EProtectTrap, (TAny*)PROTECT_DIE);
		RDebug::Printf("[ptest] still alive: %d", r);
		}
	const TUint t0 = User::NTickCount(); const TUint64 x = Tsc();
	User::After(500000);
	const TUint64 y = Tsc(); const TUint t1 = User::NTickCount();
	Hz = (y - x) * 1000 / (t1 - t0);
	RDebug::Printf("[ptest] the processor counts %d per us", (TInt)(Hz / 1000000));
	TProtectRegs g;
	if (r == KErrNone && Dev.Regs(g, 0) == KErrNone)
		{
		// the same processor state twice, then with the bits the other way round: the cost of the bits alone
		Times("");
		const TUint64 cr4 = g.iCr4 & ((1u << 21) | (1u << 20) | (1u << 11));
		Dev.Control(EProtectSetCr0Wp, (TAny*)0);
		Dev.Control(EProtectSetCr4, (TAny*)0, (TAny*)cr4);
		Times(" (write protection, SMEP, SMAP and UMIP off)");
		if (g.iCr0 & (1u << 16)) Dev.Control(EProtectSetCr0Wp, (TAny*)1);
		Dev.Control(EProtectSetCr4, (TAny*)cr4, (TAny*)0);
		Times(" (again)");
		}
	else
		Times("");
	RDebug::Printf("[ptest] DONE: %d passed, %d failed, free RAM %d KB", Passes, Fails, (TInt)(({ TInt f = 0; HAL::Get(HALData::EMemoryRAMFree, f); f; }) >> 10));
	User::WaitForAnyRequest();
	return 0;
	}
