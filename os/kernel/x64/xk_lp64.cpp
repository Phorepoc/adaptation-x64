// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later
// xk_lp64.cpp -- the x86-64 LP64 kernel's glue for the shared kernel-lp64 hooks.
#include <kernel/kern_priv.h>

// kernel-lp64's DThread::Exit prints a failing thread's exit and calls the architecture's "who called" dump. x86 has
// X64_CrashWho for the crash path; on an exit there is nothing more to add yet.
extern "C" void Lp64DumpUserCaller()
	{
	}

// The ROM secondary for SECONDARY=minisec (xk_minisec.cpp is x32 ring-3 code): a ring-3 spin in the user text
// section, so the boot can reach "secondary started" without a user program (the null thread + tick milestone).
extern "C" __attribute__((naked, section(".utext"))) void X64MinisecEntry()
	{
	__asm__("1: pause\n" "jmp 1b\n");
	}

// The kernel-to-tick subset leaves the device drivers out (xk_display/keyboard/media/e1000/sound/sg/svga/power):
// their start-up calls are no-ops until each file is built for -m64.
static void Skipped(const char* aWhat) { Kern::Printf("[lp64] %s: not built for -m64 yet", aWhat); }
#ifndef XK_LP64_DISPLAY					// DISPLAY: x86's xk_display.cpp + xk_vmwsvga.cpp
TInt X64NumberOfScreens()			{ return 0; }
#endif
#ifndef XK_LP64_MEDIA					// MEDIA=1 (make_ekern_m64.sh): x86's xk_media.cpp + the real ELOCD/medint
void X64StartMediaExtensions()		{ Skipped("media"); }
#endif
#ifndef XK_LP64_DISPLAY
void X64StartDisplay()				{ Skipped("display"); }
#endif
void X64StartComm() __attribute__((weak));	// MEDIA=1: ekern/xk_comm.cpp, ECOMM + the COM1 PDD 
#ifdef XK_LP64_KEYBOARD					// KEYBOARD_M64: x86's xk_keyboard.cpp + xk_timesync.cpp
void X64StartKeyboardI8042();
void X64StartKeyboard()				{ if (&X64StartComm) X64StartComm(); X64StartKeyboardI8042(); }
#else
void X64StartKeyboard()				{ if (&X64StartComm) X64StartComm(); Skipped("keyboard"); }
#endif
#ifndef XK_LP64_NET					// NET: x86's xk_e1000.cpp + the real Ethernet LDD
void X64StartNetwork()				{ Skipped("network"); }
#endif
#ifndef XK_LP64_SOUND					// SOUND_M64 (make_ekern_m64.sh): x86's xk_sound.cpp + xk_ac97/xk_hda + the real soundsc LDD
void X64StartSound()				{ Skipped("sound"); }
#endif
#ifndef XK_LP64_DISPLAY
void X64StartVmwSvga()				{ Skipped("svga"); }
#endif
#ifndef XK_LP64_SGRESOURCE				// the sg + surface manager extensions: xk_sgresource.cpp
void X64StartGraphicsResource()		{ Skipped("sgresource"); }
#endif
#ifndef XK_LP64_POWER					// POWER_M64: x86's xk_power.cpp
void X64StartPower()				{ Skipped("power"); }
#endif

// kernel-lp64's ROM builder (p64rom.inc): the factory of a built-in device (a kind-3 ROM entry), by the ids the
// 32-bit x86 ROM uses (the pdk's make_phorepoc_rom.sh --builtin-device): 1 = enet.ldd, 2 = ethernet.pdd (xk_e1000.cpp),
// 3 = esoundsc.ldd, 4 = soundsc.pdd (xk_sound.cpp), 5 = ecamerasc.ldd, 6 = camerasc.pdd (xk_camerasc.cpp), 7 = sgdevice.ldd
// (xk_sgresource.cpp), 8 = pipelib.ldd (xk_pipe.cpp), 9 = surfacemanagerdriver.ldd (xk_sgresource.cpp).
// The ROM builder runs in the bootstrap, identity-mapped, before the kernel's own addresses are: this function is
// linked into the bootstrap (.boot.hook, ekern.lds) and only returns the factories' kernel addresses (-mcmodel=large
// immediates; no jump table: GCC turns even an if chain of 5 ids into one, and it would sit in the kernel's .rodata).
extern "C" DLogicalDevice* X64CreateLdd_enet() __attribute__((weak));
extern "C" DPhysicalDevice* X64CreatePdd_e1000() __attribute__((weak));
extern "C" DLogicalDevice* X64CreateLdd_soundsc() __attribute__((weak));
extern "C" DPhysicalDevice* X64CreatePdd_sound() __attribute__((weak));
extern "C" DLogicalDevice* X64CreateLdd_camerasc() __attribute__((weak));
extern "C" DPhysicalDevice* X64CreatePdd_camerasc() __attribute__((weak));
extern "C" DLogicalDevice* X64CreateLdd_sgdevice() __attribute__((weak));
extern "C" DLogicalDevice* X64CreateLdd_pipe() __attribute__((weak));
DLogicalDevice* CreateLogicalDevice_surfmgr() __attribute__((weak));
extern "C" __attribute__((section(".boot.hook"), noinline, optimize("no-jump-tables"))) TLinAddr Lp64BuiltinDevice(TUint32 aId)
	{
	if (aId == 1) return (TLinAddr)&X64CreateLdd_enet;
	if (aId == 2) return (TLinAddr)&X64CreatePdd_e1000;
	if (aId == 3) return (TLinAddr)&X64CreateLdd_soundsc;
	if (aId == 4) return (TLinAddr)&X64CreatePdd_sound;
	if (aId == 5) return (TLinAddr)&X64CreateLdd_camerasc;
	if (aId == 6) return (TLinAddr)&X64CreatePdd_camerasc;
	if (aId == 7) return (TLinAddr)&X64CreateLdd_sgdevice;
	if (aId == 8) return (TLinAddr)&X64CreateLdd_pipe;
	if (aId == 9) return (TLinAddr)&CreateLogicalDevice_surfmgr;
	return 0;
	}
