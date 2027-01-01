// Copyright The Phorepoc Authors
// SPDX-License-Identifier: Apache-2.0

// xk_display.cpp -- the Phorepoc amd64 board's display HAL (EHalGroupDisplay). .
// Ours: the 2010 drop has no x86 baseport, so this is the board side of a contract whose user
// side IS in the source, unmodified -- drivers/edisp/epoc/generic/wd_generic.cpp:
//
//   CScreenDriver::New()  `#ifdef __X86__`: HAL::Get(EDisplayMode) == 0 -> NewScreenDriverVgaText()
//                          (epoc/vga/vgatext.cpp: UserSvr::ScreenInfo(), 80x25 cells written at
//                          iScreenAddress+0x18000, i.e. physical 0xB8000 through the 0xA0000
//                          window); any other mode -> CScreenDriverTemplate, a framebuffer driver
//                          that renders the console into EDisplayMemoryAddress itself.
//
// Two modes, then:
//   0  VGA text        the 128K VGA window at physical 0xA0000, mapped user-RW
//   1  linear 32 bpp   the framebuffer GRUB set up for boot.S's multiboot2 request (xboot.cpp
//                      records it in the super page, xk_board.h), mapped user-RW
// The current mode is 1 whenever GRUB gave us a framebuffer (then the VGA is in a graphics mode
// and text-mode writes would be invisible), else 0. Mapping the panel user-RW is what the Syborg
// board does too (svpframebuffer.cpp: DPlatChunkHw::New(.., EMapAttrUserRw|..)).
#include <kernel/kern_priv.h>
#include <kernel/sproperty.h>
#include <e32property.h>
#include <videodriver.h>
#include "xk_board.h"

static const TPhysAddr KVgaWindowPhys = 0xA0000;
static const TInt KVgaWindowSize = 0x20000;

static DPlatChunkHw* TheVgaChunk;
static DPlatChunkHw* TheFbChunk;			// for programs: what the HAL hands out without a shadow screen
static TUint32* TheFbMem;					// the same memory for the kernel

// A second view of display memory, for the kernel alone: the kernel does not use addresses that belong to programs (CR4.SMAP, x64_useraccess.h)
static TInt KernelView(TUint32*& aView, TPhysAddr aPhys, TInt aSize, TUint aCacheAttr)
	{
	DPlatChunkHw* c;
	const TInt r = DPlatChunkHw::New(c, aPhys, aSize, EMapAttrSupRw | aCacheAttr);
	aView = r == KErrNone ? (TUint32*)c->LinearAddress() : NULL;
	return r;
	}
struct SFb { TUint32 iPhys, iPitch, iWidth, iHeight, iBpp, iRgb; };
static SFb TheFb;
static TInt TheMode;
static TInt TheDisplayState = 1;			// on
// The lights, as the A64 display driver's: display state off = the backlight at its floor (dim); EDisplayHalSetBacklightOn 0
// = the screensaver's display off (dark), cleared by any display-on. A PC has no backlight: the flusher shades what it copies
// (LightsChanged, Shade below; without the shadow -- a fast 1:1 framebuffer -- the picture stays lit).
static TBool TheBacklightOff;
static void LightsChanged();

static TLinAddr ScreenAddress();			// the shadow screen, when there is one
static TInt DisplayMemoryHandle(TAny* a1);	// EDisplayHalGetDisplayMemoryHandle (NGA): a chunk over the shadow screen
static TInt ScreenPitch();

// the SCREEN the HAL reports may be a centred sub-rectangle of the framebuffer -- S60's
// layout packs exist for phone resolutions (nHD 360x640), not for 1024x768. make_ekern.sh
// SCREEN=WxH -> XK_SCREEN_W/H; 0 = the whole framebuffer. Same pitch, so only the base moves.
#ifndef XK_SCREEN_W
#define XK_SCREEN_W 0
#define XK_SCREEN_H 0
#endif
// pixel doubling. A phone screen (360x640) is a postage stamp on a modern monitor, and S60's
// layouts are fixed-resolution, so the software keeps its nHD screen and the DISPLAY scales it: each
// screen pixel is an NxN block of the framebuffer -- a panel with bigger pixels, the way a 2x "retina"
// panel runs legacy content. The scaling lives in the shadow-screen flusher, which already
// copies every change to the framebuffer, so it costs nothing where nothing changes. make_ekern.sh
// SCALE=n -> XK_SCALE (and asks GRUB for a framebuffer that big); 0 = the largest integer that fits.
#ifndef XK_SCALE
#define XK_SCALE 0
#endif
// Dynamic resolution (make_ekern.sh DYNRES=1, SCREEN=WxH = the largest screen). The shadow screen is the
// WSERV "physical" screen at its maximum size (the HAL reports it, address and pitch never change); what the
// display shows is its top-left X64ActiveW x X64ActiveH, and a host window resize (or HAL 0x7102) changes THAT
// together with the real DISPI framebuffer mode. WSERV takes the new size at run time through its own screen-mode
// attributes. Without DYNRES the active size is the screen size.
#ifndef XK_DYNRES
#define XK_DYNRES 0
#endif
// Multi-window, stage 1 (make_ekern.sh VSCREENS=n): HAL display devices 1..n are VIRTUAL screens, framebuffers in RAM
// of screen 0's size, each its own WSERV screen ([SCREENn] of wsini, HAL EDisplayNumberOfScreens = 1+n). The flusher shows
// them as tiles to the right of screen 0 (a display controller with several planes). 0 = only the real screen.
#ifndef XK_VSCREENS
#define XK_VSCREENS 0
#endif
enum { EDisplayHalPhoreActive = 0x7101, EDisplayHalPhoreRequest = 0x7102, EDisplayHalPhoreDamage = 0x7103,
	// virtual screens: the screen driver's Update pushes what it drew (a1 = TInt[4] x0,y0,x1,y1), so the
	// flusher scans only screens with pushed damage (plus a 1 Hz safety scan for writers that bypass Update); a compositing
	// publisher turns the screen's framebuffer tile off (a1 = 0) / on (1); and waits for damage instead of polling (a1 =
	// TRequestStatus*, a2 = the generation it has seen; a1 = NULL cancels)
	EDisplayHalPhoreUpdate = 0x7104, EDisplayHalPhoreTile = 0x7105, EDisplayHalPhoreDamageNotify = 0x7106 };
// Screen 0 (DisplayHal) has no damage functions, so its 0x7103 is what the 32-bit PC kernel's is (adaptation-x32 86db6bd): the
// display turns. WSERV draws a rotated screen mode into the shadow screen rotated (the classic draw device's SetOrientation, or
// the NGA composition back end), and tells the display its orientation through it
// (CFbsDrawDevice::TOrientation: 0 normal, 1 rotated 90, 3 rotated 270). The display then turns its own mode (the framebuffer
// becomes the shadow's height x width) and the flusher copies the shadow turned back, so the picture is upright in a window
// of the mode's shape. The shadow, WSERV's address, pitch and size never change; the pointer is mapped back into shadow
// pixels (X64FbToScreen). Not with virtual screens (their tiles sit beside screen 0 unturned) nor DYNRES.
enum { EDisplayHalPhoreRotate = 0x7103, EDisplayHalPhoreSize = 0x7110 };
TInt X64Rot;								// the shadow's orientation as the display undoes it: 0, 1 or 3
static TInt TheRotWanted;
void X64DisplayRequestMode(TInt aW, TInt aH);
TInt X64ScreenW, X64ScreenH;				// what the HAL reports (the i8042 mouse area follows it)
TInt X64ActiveW, X64ActiveH;				// the part of it that is on the display (the whole of it unless XK_DYNRES)
static inline TInt DispW() { return X64Rot ? X64ScreenH : X64ScreenW; }		// screen 0 as the display shows it
static inline TInt DispH() { return X64Rot ? X64ScreenW : X64ScreenH; }
static TInt TheDisplayGen;					// counts the active-size changes (clients poll it)
// The display-change notification: the generation, published as a P&S property (system category, key KPhDisplayGenKey
// of phhal.h) each time the active size changes, so a follower (core's phedispmode) waits on it instead of polling the HAL.
// Defined in thread context on the first EDisplayHalPhoreActive call (the follower asks once at start, then subscribes).
static const TInt KPhDisplayGenKey = (TInt)0xE7017101;
static RPropertyRef TheGenProp;
static TBool TheGenPropDefined;
static void DefineGenProp()
	{
	if (TheGenPropDefined)
		return;
	TheGenPropDefined = ETrue;
	NKern::ThreadEnterCS();						// (the kernel heap: a user thread in a HAL call is not critical)
	if (TheGenProp.Attach(TUid::Uid(KUidSystemCategoryValue), KPhDisplayGenKey) != KErrNone)
		{ NKern::ThreadLeaveCS(); return; }
	_LIT_SECURITY_POLICY_PASS(KPass);
	_LIT_SECURITY_POLICY_FAIL(KFail);				// only the kernel writes it
	const TInt r = TheGenProp.Define(RProperty::EInt, KPass, KFail);
	if (r == KErrNone || r == KErrAlreadyExists)
		TheGenProp.Set(TheDisplayGen);
	NKern::ThreadLeaveCS();
	}
// The shadow screen's words per line: rows padded to 64 bytes, as the real S^3 hardware lays them out (the HAL
// there reports 1472 bytes for 360-px rows); games that write ScreenInfo memory assume that stride (SkyForce: 368 px)
static inline TInt ScreenWpl() { return (X64ScreenW + 15) & ~15; }
TInt X64Scale = 1;							// framebuffer pixels per screen pixel, each way
TInt X64ScreenOx, X64ScreenOy;				// framebuffer pixel of the screen's (0,0)
TInt X64FbW, X64FbH;						// the framebuffer, in its own pixels
static TInt TheScreenOffset;				// bytes from the framebuffer base to the screen's (0,0)

#if XK_VSCREENS
// iDx0..iDy1: what changed since the last EDisplayHalPhoreDamage (screen pixels, x1/y1 exclusive; x0 > x1 = nothing), iGen counts
// the passes that found a change -- the damage a compositor-side publisher reads (multi-window stage 2)
struct SVScreen { DPlatChunkHw* iChunk; /* for programs */ TUint32* iPx; /* the same for the kernel */ TUint32* iMirror; TInt iOx, iOy; TInt iDx0, iDy0, iDx1, iDy1; TUint iGen;
	TInt iUy0, iUy1;					// rows pushed by EDisplayHalPhoreUpdate since the last pass (iUy0 >= iUy1 = none)
	TBool iNoTile, iRepaint;			// the tile is off (a compositor shows the screen) / copy every row once (the tile came back)
	DThread* iWaiter; TRequestStatus* iWaitStatus; TUint iWaitSeen; };	// EDisplayHalPhoreDamageNotify (one waiter per screen)
static SVScreen TheVScreens[XK_VSCREENS + 1];		// [1..XK_VSCREENS]; [0] unused (screen 0 = TheScreen)
static TInt TheVScreenCount;						// how many were allocated
static NFastMutex TheDamageLock;					// the damage rectangles: the flusher (its DFC thread) vs EDisplayHalPhoreDamage (SMP)
#endif

// the variant's EVariantHalCurrentNumberOfScreens (xk_entry.cpp): the real screen and the virtual ones that exist
TInt X64NumberOfScreens()
	{
#if XK_VSCREENS
	return 1 + TheVScreenCount;
#else
	return 1;
#endif
	}

static TInt ModeInfo(TInt aMode, TVideoInfoV01& a)
	{
	// the generic screen driver (scnew.cpp DeviceOrientationsAvailable/SetDeviceOrientation) queries the flipped (90/270 degree)
	// surface with the in-value  mode | EHalFlippedFlag (0x80000000); without this a landscape game's direct screen access
	// device is refused ('Feature is not supported'). Same rule as the ARM board's display HAL.
	const TBool flipped = (TUint32)aMode & 0x80000000u;
	aMode = (TInt)((TUint32)aMode & 0x7fffffffu);
	memclr(&a, sizeof(a));
	a.iIsPixelOrderRGB = ETrue;
	a.iIsPixelOrderLandscape = ETrue;
	a.iDisplayMode = aMode;
	if (aMode == 0)
		{
		a.iSizeInPixels.iWidth = 640;			// 80x25 cells of 8x16
		a.iSizeInPixels.iHeight = 400;
		a.iIsPalettized = ETrue;
		a.iBitsPerPixel = 4;
		a.iVideoAddress = TheVgaChunk ? TheVgaChunk->LinearAddress() + 0x18000 : 0;
		a.iOffsetBetweenLines = 160;
		}
	else if (aMode == 1 && TheFbChunk)
		{
		a.iSizeInPixels.iWidth = X64ScreenW;
		a.iSizeInPixels.iHeight = X64ScreenH;
		a.iIsPalettized = EFalse;
		a.iBitsPerPixel = TheFb.iBpp;
		a.iVideoAddress = ScreenAddress();
		a.iOffsetBetweenLines = ScreenPitch();
		}
	else
		return KErrArgument;
	// the physical size: a 3.5" 640x360 phone panel's density = 210 dpi = 1440/210 = 48/7 twips per pixel
	// (43 x 77 mm). Was 15 (96 dpi, a desktop monitor): Qt converts point sizes with it (S4.4c: Orbit's default
	// 7 pt font came out 9 px instead of ~20)
	a.iSizeInTwips.iWidth = a.iSizeInPixels.iWidth * 48 / 7;
	a.iSizeInTwips.iHeight = a.iSizeInPixels.iHeight * 48 / 7;
	if (flipped)
		{
		TInt pw = a.iSizeInPixels.iWidth, ph = a.iSizeInPixels.iHeight;
		a.iSizeInPixels.iWidth = ph; a.iSizeInPixels.iHeight = pw;
		TInt tw = a.iSizeInTwips.iWidth, th = a.iSizeInTwips.iHeight;
		a.iSizeInTwips.iWidth = th; a.iSizeInTwips.iHeight = tw;
		a.iOffsetBetweenLines = ph * (a.iBitsPerPixel / 8);
		}
	return KErrNone;
	}

static TInt DisplaySize(TInt aNative);
static TInt DisplayHal(TAny*, TInt aFunction, TAny* a1, TAny* a2)
	{
	switch (aFunction)
		{
	case EDisplayHalScreenInfo:
		{
		TPckgBuf<TScreenInfoV01> v;
		TVideoInfoV01 vi;
		ModeInfo(TheMode, vi);
		v().iWindowHandleValid = EFalse;
		v().iWindowHandle = NULL;
		// vgatext.cpp adds 0x18000 to this: in mode 0 it is the base of the 0xA0000 window
		DPlatChunkHw* c = TheMode ? TheFbChunk : TheVgaChunk;
		v().iScreenAddressValid = c != NULL;
		v().iScreenAddress = !c ? NULL : TheMode ? (TAny*)ScreenAddress() : (TAny*)c->LinearAddress();
		v().iScreenSize = vi.iSizeInPixels;
		Kern::InfoCopy(*(TDes8*)a1, v);
		return KErrNone;
		}
	case EDisplayHalMode:
		kumemput32(a1, &TheMode, sizeof(TheMode));
		return KErrNone;
	case EDisplayHalModeCount:
		{
		TInt n = TheFbChunk ? 2 : 1;
		kumemput32(a1, &n, sizeof(n));
		return KErrNone;
		}
	case EDisplayHalSetMode:
		{
		TInt m = (TInt)(TLinAddr)a1;
		if (m != 0 && !(m == 1 && TheFbChunk))
			return KErrArgument;
		TheMode = m;
		return KErrNone;
		}
	case EDisplayHalColors:
		{
		TInt n = TheMode ? (1 << 24) : 16;
		kumemput32(a1, &n, sizeof(n));
		return KErrNone;
		}
	case EDisplayHalState:
		kumemput32(a1, &TheDisplayState, sizeof(TheDisplayState));
		return KErrNone;
	case EDisplayHalSetState:
		TheDisplayState = a1 ? 1 : 0;
		if (TheDisplayState)
			TheBacklightOff = EFalse;								// lights on = out of the screensaver's display off
		LightsChanged();
		return KErrNone;
	case EDisplayHalSetBacklightOn:									// HAL EBacklightState (the screensaver's display off)
		TheBacklightOff = !a1;
		LightsChanged();
		return KErrNone;
	case EDisplayHalPhoreSize:				// a1: 0 = the configured screen, enlarged by the display; 1 = twice its width and height, 1:1
		if (!Kern::CurrentThreadHasCapability(ECapabilityWriteDeviceData, __PLATSEC_DIAGNOSTIC_STRING("Checked by Hal function EDisplayHalPhoreSize")))
			return KErrPermissionDenied;
		return DisplaySize((TInt)(TLinAddr)a1);
	case EDisplayHalGetDisplayMemoryHandle:
		return DisplayMemoryHandle(a1);
	case EDisplayHalBacklightOn:
		{
		TInt v = !TheBacklightOff;
		kumemput32(a1, &v, sizeof(v));
		return KErrNone;
		}
	case EDisplayHalCurrentModeInfo:
	case EDisplayHalSpecifiedModeInfo:
		{
		TInt mode = TheMode;
		if (aFunction == EDisplayHalSpecifiedModeInfo)
			{
			kumemget32(&mode, a1, sizeof(mode));
			a1 = a2;
			}
		TPckgBuf<TVideoInfoV01> v;
		TInt r = ModeInfo(mode, v());
		if (r == KErrNone)
			Kern::InfoCopy(*(TDes8*)a1, v);
		return r;
		}
	case EDisplayHalPhoreActive:
#if !XK_DYNRES
		return KErrNotSupported;			// a fixed-size display (phhal.h): nothing to follow
#else
		{
		DefineGenProp();
		TInt v[3] = { X64ActiveW, X64ActiveH, TheDisplayGen };
		kumemput32(a1, v, sizeof(v));
		return KErrNone;
		}
#endif
	case EDisplayHalPhoreRequest:
		X64DisplayRequestMode((TInt)(TLinAddr)a1, (TInt)(TLinAddr)a2);
		return KErrNone;
	case EDisplayHalPhoreRotate:
		{
		extern void X64DisplayRotate(TInt aOrientation);
		X64DisplayRotate((TInt)(TLinAddr)a1);
		return KErrNone;
		}
	case EDisplayHalWsRegisterSwitchOnScreenHandling:
	case EDisplayHalWsSwitchOnScreen:
		return KErrNone;
	default:
		return KErrNotSupported;
		}
	}

#if XK_VSCREENS
// a virtual screen's HAL (device n): one 32 bpp mode the size of screen 0, at its RAM framebuffer; both mode numbers name it
// (the generic screen driver asks for the current mode and then that mode's info)
static void VModeInfo(TInt aN, TVideoInfoV01& a)
	{
	memclr(&a, sizeof(a));
	a.iIsPixelOrderRGB = ETrue;
	a.iIsPixelOrderLandscape = ETrue;
	a.iDisplayMode = 1;
	a.iSizeInPixels.iWidth = X64ScreenW;
	a.iSizeInPixels.iHeight = X64ScreenH;
	a.iBitsPerPixel = 32;
	a.iVideoAddress = TheVScreens[aN].iChunk->LinearAddress();
	a.iOffsetBetweenLines = X64ScreenW * 4;
	a.iSizeInTwips.iWidth = a.iSizeInPixels.iWidth * 48 / 7;
	a.iSizeInTwips.iHeight = a.iSizeInPixels.iHeight * 48 / 7;
	}

static TInt VScreenHal(TAny* aPtr, TInt aFunction, TAny* a1, TAny* a2)
	{
	const TInt n = (TInt)aPtr;
	switch (aFunction)
		{
	case EDisplayHalScreenInfo:
		{
		TPckgBuf<TScreenInfoV01> v;
		v().iWindowHandleValid = EFalse;
		v().iWindowHandle = NULL;
		v().iScreenAddressValid = ETrue;
		v().iScreenAddress = (TAny*)TheVScreens[n].iChunk->LinearAddress();
		v().iScreenSize.iWidth = X64ScreenW;
		v().iScreenSize.iHeight = X64ScreenH;
		Kern::InfoCopy(*(TDes8*)a1, v);
		return KErrNone;
		}
	case EDisplayHalMode:
		{
		TInt m = 1;
		kumemput32(a1, &m, sizeof(m));
		return KErrNone;
		}
	case EDisplayHalModeCount:
		{
		TInt c = 2;
		kumemput32(a1, &c, sizeof(c));
		return KErrNone;
		}
	case EDisplayHalSetMode:
		return ((TInt)(TLinAddr)a1 == 1) ? KErrNone : KErrArgument;
	case EDisplayHalColors:
		{
		TInt c = 1 << 24;
		kumemput32(a1, &c, sizeof(c));
		return KErrNone;
		}
	case EDisplayHalState:
		kumemput32(a1, &TheDisplayState, sizeof(TheDisplayState));
		return KErrNone;
	case EDisplayHalCurrentModeInfo:
	case EDisplayHalSpecifiedModeInfo:
		{
		if (aFunction == EDisplayHalSpecifiedModeInfo)
			{
			TInt mode;
			kumemget32(&mode, a1, sizeof(mode));
			if (((TUint32)mode & 0x7fffffffu) != 1)
				return KErrArgument;
			a1 = a2;
			}
		TPckgBuf<TVideoInfoV01> v;
		VModeInfo(n, v());
		Kern::InfoCopy(*(TDes8*)a1, v);
		return KErrNone;
		}
	case EDisplayHalPhoreDamage:
		{
		// out: { x0, y0, x1, y1, generation } of what changed since the last call (x0 >= x1 = nothing), then cleared. Read in the
		// flusher's lock so the rectangle is not torn by a flush pass running at the same time (on another CPU)
		TInt d[5];
		NKern::FMWait(&TheDamageLock);
		SVScreen& v = TheVScreens[n];
		d[0] = v.iDx0;  d[1] = v.iDy0;  d[2] = v.iDx1;  d[3] = v.iDy1;  d[4] = (TInt)v.iGen;
		v.iDx0 = 1;  v.iDy0 = 1;  v.iDx1 = 0;  v.iDy1 = 0;
		NKern::FMSignal(&TheDamageLock);
		if (d[0] >= d[2])
			d[0] = d[1] = d[2] = d[3] = 0;
		kumemput32(a1, d, sizeof(d));
		return KErrNone;
		}
	case EDisplayHalPhoreUpdate:
		{
		TInt rc[4];
		kumemget32(rc, a1, sizeof(rc));
		const TInt y0 = Max(0, rc[1]), y1 = Min(X64ScreenH, rc[3]);
		if (y0 >= y1)
			return KErrNone;
		NKern::FMWait(&TheDamageLock);
		SVScreen& v = TheVScreens[n];
		if (v.iUy0 >= v.iUy1)
			{ v.iUy0 = y0;  v.iUy1 = y1; }
		else
			{ v.iUy0 = Min(v.iUy0, y0);  v.iUy1 = Max(v.iUy1, y1); }
		NKern::FMSignal(&TheDamageLock);
		return KErrNone;
		}
	case EDisplayHalPhoreTile:
		{
		NKern::FMWait(&TheDamageLock);
		SVScreen& v = TheVScreens[n];
		const TBool off = !a1;
		if (v.iNoTile && !off)
			v.iRepaint = ETrue;
		v.iNoTile = off;
		NKern::FMSignal(&TheDamageLock);
		return KErrNone;
		}
	case EDisplayHalPhoreDamageNotify:
		{
		// complete at once when the generation moved past a2, else keep the request for the flusher; a new request (or a1 = NULL)
		// ends the old one with KErrCancel
		DThread* me = &Kern::CurrentThread();
		DThread* oldThread = NULL;
		TRequestStatus* oldStatus = NULL;
		TRequestStatus* now = NULL;
		if (a1)
			me->Open();
		NKern::FMWait(&TheDamageLock);
		SVScreen& v = TheVScreens[n];
		oldThread = v.iWaiter;  oldStatus = v.iWaitStatus;
		v.iWaiter = NULL;  v.iWaitStatus = NULL;
		if (a1 && v.iGen != (TUint)a2)
			now = (TRequestStatus*)a1;
		else if (a1)
			{ v.iWaiter = me;  v.iWaitStatus = (TRequestStatus*)a1;  v.iWaitSeen = (TUint)a2; }
		NKern::FMSignal(&TheDamageLock);
		if (oldThread)
			{
			Kern::RequestComplete(oldThread, oldStatus, KErrCancel);
			oldThread->Close(NULL);
			}
		if (now)
			{
			Kern::RequestComplete(me, now, KErrNone);
			me->Close(NULL);
			}
		return KErrNone;
		}
	case EDisplayHalSetState:
	case EDisplayHalWsRegisterSwitchOnScreenHandling:
	case EDisplayHalWsSwitchOnScreen:
		return KErrNone;
	default:
		return KErrNotSupported;
		}
	}
#endif

// ---- measure the framebuffer, and shadow it when it is slow ---------------------------------
//
// Boot-time bandwidth probe, timed with the TSC (calibrated against the PIT with the local-APIC timer,
// xk_irq.cpp) -- NOT the system tick, which VirtualBox-on-Hyper-V ("NEM") stops delivering while a
// vCPU runs a long loop (measured: 0 ticks over ~25 s). A fixed amount of work per test, so bounded.
//   QEMU (TCG):              framebuffer = RAM speed, ~3.6 GB/s write, ~7 GB/s read
//   VirtualBox 7.2 on NEM:   framebuffer ~100x slower than RAM (guest VRAM accesses are emulated)
extern TUint32 X64_TscPerMs;				// xk_irq.cpp
static inline TUint64 Rdtsc()
	{ TUint32 lo, hi; __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi)); return (TUint64)hi<<32 | lo; }

// MB/s for writes, reads and an in-buffer copy (what a console scroll is) over aBytes, aPasses times
static void Bandwidth(const char* aWhat, volatile TUint32* aBuf, TInt aBytes, TInt aPasses, TUint32* aMBs)
	{
	const TInt words = aBytes / 8;					// two halves: copy src/dst
	TUint32 sum = 0;
	for (TInt test=0; test<3; ++test)
		{
		const TUint64 t0 = Rdtsc();
		for (TInt pass=0; pass<aPasses; ++pass)
			{
			if (test == 0)
				for (TInt i=0; i<words*2; ++i) aBuf[i] = i;
			else if (test == 1)
				for (TInt i=0; i<words*2; ++i) sum += aBuf[i];
			else
				for (TInt i=0; i<words; ++i) aBuf[words+i] = aBuf[i];
			}
		const TUint64 cycles = Rdtsc() - t0;
		const TUint64 kb = (TUint64)aPasses * ((test == 2 ? aBytes/2 : aBytes) >> 10);
		const TUint64 us = X64_TscPerMs ? cycles * 1000 / X64_TscPerMs : 0;
		aMBs[test] = us ? (TUint32)(kb * 1000 / us) : 0;			// KB/ms = MB/s
		}
	Kern::Printf("[display] bandwidth %s: write %d MB/s, read %d MB/s, copy %d MB/s", aWhat, aMBs[0], aMBs[1], aMBs[2]);
	(void)sum;
	}


// The shadow: WSERV/scdv draw into cached RAM that the HAL reports as the screen (TheScreen: exactly the
// screen, X64ScreenW x X64ScreenH, pitch W*4), and a flusher -- an LCD controller's DMA, in software --
// copies what changed to the framebuffer every KFlushMs, each screen pixel as an X64Scale-square block at
// (X64ScreenOx, X64ScreenOy). What the framebuffer holds is mirrored in TheMirror (screen-sized), so
// finding a change never READS the framebuffer (a console scroll is a read of the whole screen: the worst
// case there is). Per row, the first..last differing 32-bit word span is copied. The cost is two RAM
// scans of the screen per flush.
static const TInt KFlushMs = 20;
// A still screen is polled less: after KFlushIdleAfter passes that changed nothing (1 s) the pass runs every
// KFlushIdleMs. Any change found goes back to KFlushMs at once, and every input event (X64DisplayKick: key, pointer,
// touch, power button) asks for a pass now -- what a touch or a key draws is never held to the slow interval. Idle, the
// 50 Hz scans of the whole shadow (two RAM passes each) were most of the guest's idle work.
static const TInt KFlushIdleMs = 100, KFlushIdleAfter = 50;
static TInt TheStillPasses;
static DPlatChunkHw* TheScreenChunk;		// user-RW, cached: what the HAL hands out in shadow mode
static TUint32* TheScreen;					// the same pages for the kernel
static TPhysAddr TheScreenPhys;				// the shadow's pages (EDisplayHalGetDisplayMemoryHandle commits a chunk over them)
static TInt TheScreenBytes;
static TInt TheBaseW, TheBaseH;				// the configured screen (EDisplayHalPhoreSize)
static DMutex* TheMemMutex;				// serialises the first EDisplayHalGetDisplayMemoryHandle calls (made with the shadow)
static TUint32* TheMirror;					// supervisor copy of what the framebuffer shows of the screen
static TDfcQue* TheFlushQ;
static TUint32 TheFlushes, TheFlushedRows;

// The VMware SVGA II adapter (VirtualBox VMSVGA, VMware; xk_vmwsvga.cpp): the mode is set through its registers and every change of
// the framebuffer is reported with SVGA_CMD_UPDATE (the host window repaints only what it is told about). TheSvga: that device drives
// the display; otherwise the Bochs DISPI registers (QEMU std-vga, VirtualBox VBoxVGA) take the modes and the host scans the whole framebuffer.
TBool X64SvgaProbe();
TBool X64SvgaSetMode(TInt aW, TInt aH, TInt& aPitch, TUint32& aFbPhys, TUint32 aExpectPhys);
TBool X64SvgaUpdate(TInt aX, TInt aY, TInt aW, TInt aH);
void X64SvgaStats(TUint32& aSent, TUint32& aDropped, TUint32& aFullWaits, TBool& aDrained);
static TBool TheSvga;

// the framebuffer rectangle written since the last SVGA_CMD_UPDATE (framebuffer pixels, x1/y1 exclusive); x0 > x1 = nothing
static TInt TheDirtyX0 = 1, TheDirtyY0 = 1, TheDirtyX1 = 0, TheDirtyY1 = 0;
static void MarkDirty(TInt aX0, TInt aY0, TInt aX1, TInt aY1)
	{
	aX0 = Max(aX0, 0);  aY0 = Max(aY0, 0);
	aX1 = Min(aX1, (TInt)TheFb.iWidth);  aY1 = Min(aY1, (TInt)TheFb.iHeight);
	if (aX0 >= aX1 || aY0 >= aY1)
		return;
	if (TheDirtyX0 > TheDirtyX1)
		{ TheDirtyX0 = aX0;  TheDirtyY0 = aY0;  TheDirtyX1 = aX1;  TheDirtyY1 = aY1;  return; }
	TheDirtyX0 = Min(TheDirtyX0, aX0);  TheDirtyY0 = Min(TheDirtyY0, aY0);
	TheDirtyX1 = Max(TheDirtyX1, aX1);  TheDirtyY1 = Max(TheDirtyY1, aY1);
	}
// one UPDATE for everything marked; if the FIFO has no room the rectangle stays marked and goes out with the next flush's
static void SendDirty()
	{
	if (!TheSvga || TheDirtyX0 > TheDirtyX1)
		return;
	const TInt x = TheDirtyX0, y = TheDirtyY0, w = TheDirtyX1 - TheDirtyX0, h = TheDirtyY1 - TheDirtyY0;
	if (X64SvgaUpdate(x, y, w, h))
		{
		TheDirtyX0 = 1;  TheDirtyY0 = 1;  TheDirtyX1 = 0;  TheDirtyY1 = 0;
		static TUint32 lastMs, sent;
		++sent;
		const TUint32 ms = (TUint32)(((TUint64)NKern::TickCount() * NKern::TickPeriod()) / 1000);
		if (sent == 1 || ms - lastMs >= 5000)						// the first, then every 5 s while the screen changes: bounded
			{
			lastMs = ms;
			TUint32 n, dropped, waits;
			TBool drained;
			X64SvgaStats(n, dropped, waits, drained);
			Kern::Printf("[display] svga: UPDATE #%u %dx%d at (%d,%d); sent %u, dropped %u, fifo-full waits %u, fifo drained by the host %d",
						 sent, w, h, x, y, n, dropped, waits, drained);
			}
		}
	}

static void FlushTimerIsr(TAny*);
static void FlushDfcFn(TAny*);
static NTimer TheFlushTimer(FlushTimerIsr, NULL);
static TDfc TheFlushDfc(FlushDfcFn, NULL, 1);
static void ModeDfcFn(TAny*);								// a host resize, on the same queue
static TDfc TheModeDfc(ModeDfcFn, NULL, 2);
static void RotDfcFn(TAny*);								// the display turns (EDisplayHalPhoreRotate), on the same queue
static TDfc TheRotDfc(RotDfcFn, NULL, 2);
static void SizeDfcFn(TAny*);								// the size of the screen (EDisplayHalPhoreSize), on the same queue
static TDfc TheSizeDfc(SizeDfcFn, NULL, 2);
static const TInt KSizeMax = (XK_DYNRES || XK_VSCREENS) ? 1 : 2;	// the shadow has room for the configured screen times this

static void FlushTimerIsr(TAny*)
	{
	TheFlushDfc.Add();
	}

// ---- a software mouse cursor, composited by the flusher (shadow mode only) --------------------
// Symbian^3 is a touch UI and draws no pointer; with a mouse (VirtualBox by hand) you would click blind.
// A hardware cursor in software: the arrow is drawn into the FRAMEBUFFER only -- the shadow (what WSERV
// drew) and the mirror (what the framebuffer holds of it) never see it -- so the diff logic is unchanged.
// Each flush: if the pointer moved, the old rectangle is restored from the shadow; if it moved or any
// row under it was rewritten, the arrow is drawn again. Shown from the first mouse movement on (a touch
// device's pen never shows it). Positions are FRAMEBUFFER pixels (the arrow is not scaled -- it
// is a host-sized pointer over a magnified screen); -1 hides it again (when the mouse is
// absolute, the host draws its own pointer -- xk_absmouse.cpp).
static const TInt KCurW = 12, KCurH = 19;
static const char* const KCursor[KCurH] = {		// X = outline (black), o = fill (white), . = transparent
	"X...........", "XX..........", "XoX.........", "XooX........", "XoooX.......", "XooooX......",
	"XoooooX.....", "XooooooX....", "XoooooooX...", "XooooooooX..", "XoooooooooX.", "XooooooXXXXX",
	"XoooXooX....", "XooXXooX....", "XoX..XooX...", "XX...XooX...", "X.....XooX..", ".......XoX..",
	"........XX.." };
// the same arrow as VirtualBox's host pointer shape
const char* const* X64CursorBitmap(TInt& aW, TInt& aH)
	{
	aW = KCurW;
	aH = KCurH;
	return KCursor;
	}

static volatile TInt TheCursorX = -1, TheCursorY = -1;	// framebuffer coordinates; -1 = hidden
static TInt TheDrawnX = -1, TheDrawnY = -1;				// where the flusher last drew it

void X64SetCursorPos(TInt aX, TInt aY)					// xk_keyboard.cpp, on every pointer move
	{
	TheCursorY = aY;
	TheCursorX = aX;
	}

// The lights' shade of the picture: 0 = lit, 1 = dim (a quarter), 2 = dark. The HAL says what it wants (LightsChanged);
// the flusher switches at the start of a pass and repaints everything, so it never mixes two shades in one picture.
static volatile TInt TheShadeWanted;
static TInt TheShade;
static volatile TBool TheFrameAfterWake;			// the frame log: report the first frame after the screen comes on
static void LightsChanged()
	{
	const TInt s = TheBacklightOff ? 2 : TheDisplayState ? 0 : 1;
	if (s == TheShadeWanted)
		return;
	Kern::Printf(s == 2 ? "[EKERN][disp] backlight OFF (screensaver)" : s == 1 ? "[EKERN][disp] blank (backlight dim)" :
				 "[EKERN][disp] unblank (backlight on)");
	if (s == 0)
		TheFrameAfterWake = ETrue;
	TheShadeWanted = s;
	}
static inline TUint32 Shade(TUint32 aP)
	{
	return TheShade == 0 ? aP : TheShade == 1 ? (aP & 0xFF000000u) | (aP >> 2 & 0x3F3F3F) : aP & 0xFF000000u;
	}

// the mirror no longer matches the framebuffer: the next flush repaints everything
static void MirrorStale()
	{
	const TInt n = X64ScreenW * X64ScreenH;
	for (TInt i=0; i<n; ++i)
		TheMirror[i] = ~TheScreen[(i / X64ScreenW) * ScreenWpl() + i % X64ScreenW];
#if XK_VSCREENS
	for (TInt v=1; v<=TheVScreenCount; ++v)
		for (TInt i=0; i<n; ++i)
			TheVScreens[v].iMirror[i] = ~TheVScreens[v].iPx[i];
#endif
	}

// what the framebuffer shows at (aX,aY) without the cursor: the screen's pixel, or the black border
static inline TUint32 ScreenPixelAt(TInt aX, TInt aY)
	{
	const TInt x = aX - X64ScreenOx, y = aY - X64ScreenOy;
	if (x < 0 || y < 0)
		return 0;
	TInt sx = x / X64Scale, sy = y / X64Scale;
	if (sx < DispW() && sy < DispH())
		{
		if (X64Rot == 1)
			{ const TInt t = sx;  sx = X64ScreenW - 1 - sy;  sy = t; }
		else if (X64Rot == 3)
			{ const TInt t = sx;  sx = sy;  sy = X64ScreenH - 1 - t; }
		return Shade(TheMirror[sy*X64ScreenW + sx]);			// (the mirror, not the screen: the next pass compares with it)
		}
#if XK_VSCREENS
	for (TInt i=1; i<=TheVScreenCount; ++i)
		{
		const SVScreen& v = TheVScreens[i];
		if (aX < v.iOx || aY < v.iOy)
			continue;
		const TInt vx = (aX - v.iOx) / X64Scale, vy = (aY - v.iOy) / X64Scale;
		if (vx < X64ScreenW && vy < X64ScreenH)
			return v.iMirror[vy*X64ScreenW + vx];
		}
#endif
	return 0;
	}

// the cursor rectangle at framebuffer (aX,aY), clipped: the arrow, or (aDraw false) what is under it
static void CursorRect(volatile TUint32* aFb, TInt aWpl, TInt aX, TInt aY, TBool aDraw)
	{
	MarkDirty(aX, aY, aX + KCurW, aY + KCurH);
	for (TInt r=0; r<KCurH; ++r)
		{
		const TInt y = aY + r;
		if (y < 0 || y >= (TInt)TheFb.iHeight)
			continue;
		for (TInt c=0; c<KCurW; ++c)
			{
			const TInt x = aX + c;
			if (x < 0 || x >= (TInt)TheFb.iWidth)
				continue;
			const char p = aDraw ? KCursor[r][c] : '.';
			aFb[y*aWpl + x] = p == 'X' ? 0xFF000000u : p == 'o' ? 0xFFFFFFFFu : ScreenPixelAt(x, y);
			}
		}
	}

// FRAME LOG (as the A64 display driver's): each flush that changed something is a frame -- its white and black share on
// a sample grid (every 8th row, every 16th pixel of the shadow) and a checksum; a line for a frame that is mostly white
// right after one that was not, the counters with the flush statistics. phone_gate.py / the QEMU checks read the lines.
static TUint32 TheFrames, TheWhiteFlashes, TheLastWhiteLineMs;
static TUint TheFramePrevWhite = 255;

static void FrameRecord()
	{
	const TInt w = X64ActiveW, h = X64ActiveH, wpl = ScreenWpl();
	TUint n = 0, white = 0, black = 0, sum = 0;
	for (TInt y = 4; y < h; y += 8)
		for (TInt x = 8; x < w; x += 16)
			{
			const TUint32 p = TheScreen[y*wpl + x];
			++n;
			if ((p & 0xF0F0F0) == 0xF0F0F0)
				++white;
			else if ((p & 0xE0E0E0) == 0)
				++black;
			sum = (sum << 5 | sum >> 27) ^ p;
			}
	if (!n)
		return;
	++TheFrames;
	const TUint wp = white * 100 / n;
	const TUint32 ms = (TUint32)(((TUint64)NKern::TickCount() * NKern::TickPeriod()) / 1000);
	if (TheFrameAfterWake)
		{
		TheFrameAfterWake = EFalse;
		Kern::Printf("[EKERN][frame] first frame after screen-on #%u t=%u ms white=%u%% black=%u%% sum=%08x",
					 TheFrames, ms, wp, black * 100 / n, sum);
		}
	if (wp >= 85 && TheFramePrevWhite < 40)
		{
		++TheWhiteFlashes;
		if (ms - TheLastWhiteLineMs >= 100)							// (bounded: at most 10 lines a second)
			{
			TheLastWhiteLineMs = ms;
			Kern::Printf("[EKERN][frame] WHITE frame after a non-white one #%u t=%u ms white=%u%% black=%u%% sum=%08x",
						 TheFrames, ms, wp, black * 100 / n, sum);
			}
		}
	TheFramePrevWhite = wp;
	}

// a flush pass now, waited for (xk_vmwsvga.cpp, before a client's screen target takes the display: what WSERV drew into the
// shadow before then reaches the framebuffer first, instead of in the next timed pass, which would take the screen target down)
static NFastSemaphore* TheFlushWaiter;
static void FlushNowFn(TAny*);
static TDfc TheFlushNowDfc(FlushNowFn, NULL, 2);
void X64DisplayFlushNow()
	{
	if (!TheScreen || TheFlushWaiter)			// (no shadow: nothing pending; one waiter at a time)
		return;
	NFastSemaphore sem(0);
	sem.iOwningThread = NKern::CurrentThread();
	TheFlushWaiter = &sem;
	TheFlushNowDfc.Enque();
	NKern::FSWait(&sem);
	TheFlushWaiter = NULL;
	}

static void FlushDfcFn(TAny*)
	{
	const TUint32 rowsBefore = TheFlushedRows;
	volatile TUint32* fb = (volatile TUint32*)TheFbMem;
	const TInt wpl = TheFb.iPitch / 4;							// framebuffer words per line
	const TInt w = X64ScreenW, s = X64Scale;						// w = the shadow's line length
	const TInt aw = X64ActiveW, ah = X64ActiveH;					// the part on the display
	volatile TUint32* origin = fb + X64ScreenOy*wpl + X64ScreenOx;
	TBool underCursor = EFalse;
	if (TheShade != TheShadeWanted)
		{
		TheShade = TheShadeWanted;
		MirrorStale();
		}
	for (TInt y=0; y<ah; ++y)
		{
		const TUint32* src = TheScreen + y*ScreenWpl();
		TUint32* m = TheMirror + y*w;
		TInt first = 0, last = aw - 1;
		while (first <= last && src[first] == m[first])
			++first;
		if (first > last)
			continue;
		while (src[last] == m[last])
			--last;
		if (X64Rot)
			{
			// shadow (x, y) -> display (dx, dy): rotation 1 = (y, W-1-x), rotation 3 = (H-1-y, x)
			const TInt dx = X64Rot == 1 ? y : X64ScreenH - 1 - y;
			for (TInt x=first; x<=last; ++x)
				{
				const TUint32 p = Shade(m[x] = src[x]);
				const TInt dy = X64Rot == 1 ? X64ScreenW - 1 - x : x;
				volatile TUint32* blk = origin + dy*s*wpl + dx*s;
				for (TInt k=0; k<s; ++k)
					for (TInt j=0; j<s; ++j)
						blk[k*wpl + j] = p;
				}
			const TInt dy0 = X64Rot == 1 ? X64ScreenW - 1 - last : first, dy1 = X64Rot == 1 ? X64ScreenW - 1 - first : last;
			MarkDirty(X64ScreenOx + dx*s, X64ScreenOy + dy0*s, X64ScreenOx + (dx + 1)*s, X64ScreenOy + (dy1 + 1)*s);
			++TheFlushedRows;
			underCursor = ETrue;
			continue;
			}
		volatile TUint32* row = origin + y*s*wpl;
		MarkDirty(X64ScreenOx + first*s, X64ScreenOy + y*s, X64ScreenOx + (last + 1)*s, X64ScreenOy + (y + 1)*s);
		if (s == 1)
			for (TInt x=first; x<=last; ++x)
				row[x] = Shade(m[x] = src[x]);
		else
			{
			// Each pixel is read ONCE, into the mirror, and the display gets the mirror: the compositor draws while this pass runs, and a
			// pixel it changed between two reads stood in the mirror but never on the display, where the old one then stayed.
			for (TInt x=first; x<=last; ++x)
				m[x] = src[x];
			for (TInt k=0; k<s; ++k)								// s framebuffer lines per screen line
				{
				volatile TUint32* line = row + k*wpl;
				for (TInt x=first; x<=last; ++x)
					{
					const TUint32 p = Shade(m[x]);
					for (TInt j=0; j<s; ++j)
						line[x*s + j] = p;
					}
				}
			}
		++TheFlushedRows;
		const TInt fy = X64ScreenOy + y*s;							// framebuffer rows fy .. fy+s-1
		if (fy + s > TheDrawnY && fy < TheDrawnY + KCurH)
			underCursor = ETrue;
		}
#if XK_VSCREENS
	// the virtual screens: the same row diff, into their tiles (a tile the framebuffer cannot hold is not shown) and their damage
	// A screen is scanned only over the rows its screen driver pushed (EDisplayHalPhoreUpdate), plus once a second in full for
	// writers that bypass Update; an idle screen costs nothing between those
	static TInt safety;
	const TBool fullScan = ++safety >= 1000 / KFlushMs;
	if (fullScan)
		safety = 0;
	DThread* wake[XK_VSCREENS + 1];
	TRequestStatus* wakeStatus[XK_VSCREENS + 1];
	TInt wakes = 0;
	NKern::FMWait(&TheDamageLock);
	for (TInt i=1; i<=TheVScreenCount; ++i)
		{
		SVScreen& v = TheVScreens[i];
		TInt scan0 = v.iUy0, scan1 = v.iUy1;
		v.iUy0 = 1;  v.iUy1 = 0;
		if (fullScan || v.iRepaint)
			{ scan0 = 0;  scan1 = X64ScreenH; }
		if (scan0 >= scan1)
			continue;
		const TBool tile = !v.iNoTile && v.iOx + w*s <= (TInt)TheFb.iWidth && v.iOy + X64ScreenH*s <= (TInt)TheFb.iHeight;
		const TBool repaint = v.iRepaint && tile;
		v.iRepaint = EFalse;
		volatile TUint32* vorigin = fb + v.iOy*wpl + v.iOx;
		TBool changed = EFalse;
		for (TInt y=scan0; y<scan1; ++y)
			{
			const TUint32* src = v.iPx + y*w;
			TUint32* m = v.iMirror + y*w;
			TInt first = 0, last = w - 1;
			if (!repaint)
				{
				while (first <= last && src[first] == m[first])
					++first;
				if (first > last)
					continue;
				while (src[last] == m[last])
					--last;
				}
			if (v.iDx0 > v.iDx1)
				{ v.iDx0 = first;  v.iDy0 = y;  v.iDx1 = last + 1;  v.iDy1 = y + 1; }
			else
				{ v.iDx0 = Min(v.iDx0, first);  v.iDx1 = Max(v.iDx1, last + 1);  v.iDy1 = y + 1; }
			changed = ETrue;
			for (TInt x=first; x<=last; ++x)
				m[x] = src[x];
			if (!tile)
				continue;								// (no room for the tile: damage only, for a compositor)
			MarkDirty(v.iOx + first*s, v.iOy + y*s, v.iOx + (last + 1)*s, v.iOy + (y + 1)*s);
			for (TInt k=0; k<s; ++k)
				{
				volatile TUint32* line = vorigin + (y*s + k)*wpl;
				for (TInt x=first; x<=last; ++x)
					for (TInt j=0; j<s; ++j)
						line[x*s + j] = m[x];
				}
			const TInt fy = v.iOy + y*s;
			if (fy + s > TheDrawnY && fy < TheDrawnY + KCurH)
				underCursor = ETrue;
			}
		if (changed)
			{
			++v.iGen;
			if (v.iWaiter && v.iGen != v.iWaitSeen)
				{
				wake[wakes] = v.iWaiter;  wakeStatus[wakes++] = v.iWaitStatus;
				v.iWaiter = NULL;  v.iWaitStatus = NULL;
				}
			}
		}
	NKern::FMSignal(&TheDamageLock);
	for (TInt k=0; k<wakes; ++k)
		{
		Kern::RequestComplete(wake[k], wakeStatus[k], KErrNone);
		wake[k]->Close(NULL);
		}
#endif
	const TInt nx = TheShade == 2 ? -1 : TheCursorX, ny = TheCursorY;	// dark: no cursor either
	const TBool moved = nx != TheDrawnX || ny != TheDrawnY;
	if (moved && TheDrawnX >= 0)
		CursorRect(fb, wpl, TheDrawnX, TheDrawnY, EFalse);		// put back what WSERV drew there
	if (nx >= 0 && (moved || underCursor))
		CursorRect(fb, wpl, nx, ny, ETrue);
	TheDrawnX = nx;  TheDrawnY = ny;
	__asm__ __volatile__("sfence" : : : "memory");				// the merged writes leave the processor before the host is told
	SendDirty();													// SVGA: tell the host what this pass wrote (the cursor included)
	if (TheFlushedRows != rowsBefore)
		FrameRecord();
	if (TheFlushedRows != rowsBefore || moved)
		TheStillPasses = 0;
	else if (TheStillPasses < KFlushIdleAfter)
		++TheStillPasses;
	++TheFlushes;
	static TUint32 printedFrames;
	if (TheFlushes % 250 == 0 && TheFrames != printedFrames)		// every 5 s, only while the screen changes
		{
		printedFrames = TheFrames;
		Kern::Printf("[EKERN][mon] disp frames=%u white-flashes=%u", TheFrames, TheWhiteFlashes);
		}
	TheFlushTimer.OneShot(NKern::TimerTicks(TheStillPasses >= KFlushIdleAfter ? KFlushIdleMs : KFlushMs));
	}

// an input event (xk_keyboard.cpp, xk_i2ctouch.cpp, xk_power.cpp; thread context): back to the fast passes, the next one now
void X64DisplayKick()
	{
	if (!TheScreen || TheStillPasses < KFlushIdleAfter)
		return;
	TheStillPasses = 0;
	TheFlushTimer.Cancel();
	TheFlushTimer.OneShot(1);
	}

static void FlushNowFn(TAny*)
	{
	FlushDfcFn(NULL);			// (its timer re-arm finds the timer queued: the timed passes go on as before)
	NKern::FSSignal(TheFlushWaiter);
	}

static TInt StartShadow()
	{
	const TInt size = (((X64ScreenW * KSizeMax + 15) & ~15) * X64ScreenH * KSizeMax * 4 + 0xFFF) & ~0xFFF;
	TPhysAddr phys;
	TInt r = Epoc::AllocPhysicalRam(size, phys);
	if (r == KErrNone)
		r = DPlatChunkHw::New(TheScreenChunk, phys, size, EMapAttrUserRw | EMapAttrCachedMax);
	if (r == KErrNone)
		r = KernelView(TheScreen, phys, size, EMapAttrCachedMax);
	if (r != KErrNone)
		return r;
	TheScreenPhys = phys;
	TheScreenBytes = size;
	_LIT(KMemMutexName, "DisplayMem");
	r = Kern::MutexCreate(TheMemMutex, KMemMutexName, KMutexOrdGeneral0);
	if (r != KErrNone)
		return r;
	TheMirror = (TUint32*)Kern::Alloc(size);
	if (!TheMirror)
		return KErrNoMemory;
	memclr(TheScreen, size);
	memclr(TheMirror, size);
	memclr(TheFbMem, TheFb.iPitch * TheFb.iHeight);	// the mirror's premise: fb == 0
	_LIT(KFlushQName, "DisplayFlush");
	r = Kern::DfcQCreate(TheFlushQ, 26, &KFlushQName);
	if (r != KErrNone)
		return r;
	TheFlushDfc.SetDfcQ(TheFlushQ);
	TheModeDfc.SetDfcQ(TheFlushQ);
	TheRotDfc.SetDfcQ(TheFlushQ);
	TheSizeDfc.SetDfcQ(TheFlushQ);
	TheBaseW = X64ScreenW;  TheBaseH = X64ScreenH;
	TheFlushNowDfc.SetDfcQ(TheFlushQ);
	TheFlushTimer.OneShot(NKern::TimerTicks(KFlushMs));
	return KErrNone;
	}

// EDisplayHalGetDisplayMemoryHandle: the NGA stack (openwfsupport surfacestream.cpp, the GCE screen driver's direct screen
// access, the board's composition back end) wants an RChunk over the screen
// pixels. The shadow is a DPlatChunkHw, which has no DChunk to hand out, so a shared kernel chunk is committed over the SAME
// physical pages with the same (cached) attributes: what is written through it is what the flusher shows, and there is no
// second copy. One chunk for the life of the boot, made by the first call (WSERV's start, one thread); each call opens a
// handle for the caller's process (to a1). As the 32-bit PC kernel's (adaptation-x32 33e46cc); without it libWFC's display
// back end leaves and an x64 NGA image's WSERV dies on the missing screen context.
static DChunk* TheMemChunk;
static TInt DisplayMemoryHandle(TAny* a1)
	{
	if (!TheScreenChunk || !TheMemMutex)
		return KErrNotSupported;					// no shadow (a fast 1:1 framebuffer): no RAM of ours to hand out
	NKern::ThreadEnterCS();
	TInt r = KErrNone;
	Kern::MutexWait(*TheMemMutex);
	if (!TheMemChunk)
		{
		TChunkCreateInfo info;
		info.iType = TChunkCreateInfo::ESharedKernelMultiple;
		info.iMaxSize = TheScreenBytes;
		info.iMapAttr = (TUint)EMapAttrCachedMax;
		info.iOwnsMemory = EFalse;					// the pages stay the shadow's
		info.iDestroyedDfc = NULL;
		DChunk* c = NULL;
		TLinAddr lin;
		TUint32 attr;
		r = Kern::ChunkCreate(info, c, lin, attr);
		if (r == KErrNone)
			{
			r = Kern::ChunkCommitPhysical(c, 0, TheScreenBytes, TheScreenPhys);
			if (r != KErrNone)
				Kern::ChunkClose(c);
			else
				{
				TheMemChunk = c;
				Kern::Printf("[display] memory handle: a chunk over the shadow screen, %d bytes", TheScreenBytes);
				}
			}
		if (r != KErrNone)
			Kern::Printf("[display] memory handle: no chunk over the shadow screen (%d)", r);
		}
	if (r == KErrNone)
		{
		const TInt h = Kern::MakeHandleAndOpen(NULL, TheMemChunk);
		if (h < 0)
			r = h;
		else
			kumemput32(a1, &h, sizeof(h));
		}
	Kern::MutexSignal(*TheMemMutex);
	NKern::ThreadLeaveCS();
	return r;
	}

// the screen memory the HAL reports: the shadow when there is one, else the framebuffer itself
static TLinAddr ScreenAddress()
	{
	return TheScreenChunk ? TheScreenChunk->LinearAddress() : TheFbChunk->LinearAddress() + TheScreenOffset;
	}
static TInt ScreenPitch()
	{
	return TheScreenChunk ? ScreenWpl() * 4 : TheFb.iPitch;
	}

// ---- mode setting, Bochs VBE "DISPI" -------------------------------------------------------------
// GRUB can only pick from the VBE BIOS's mode list (QEMU: asked 720x1280, got 1280x800), and a scaled
// phone screen wants a framebuffer of exactly SCREEN x SCALE. QEMU's std-vga and VirtualBox's VBoxVGA both
// descend from the Bochs VBE adapter, whose DISPI registers (index 0x1CE / data 0x1CF) take ANY size --
// the interface Linux's bochs-drm drives. Same linear framebuffer, same physical address; the host
// window follows the mode. On anything else port 0x1CF reads back no DISPI id and nothing changes.
static inline void Outw(TUint16 aPort, TUint16 aVal)
	{ __asm__ __volatile__("out dx, ax" : : "d"(aPort), "a"(aVal)); }
static inline TUint16 Inw(TUint16 aPort)
	{ TUint16 v; __asm__ __volatile__("in ax, dx" : "=a"(v) : "d"(aPort)); return v; }
enum { EDispiId = 0, EDispiXres = 1, EDispiYres = 2, EDispiBpp = 3, EDispiEnable = 4, EDispiVirtW = 6,
	   EDispiVirtH = 7, EDispiXoff = 8, EDispiYoff = 9 };
static const TUint16 KDispiEnabled = 0x01, KDispiLfb = 0x40;
// the Bochs DISPI INDEX (0x1CE) + DATA (0x1CF) pair: SetMode runs from HAL calls in any thread (smp-audit.md R11)
static TSpinLock TheDispiLock(TSpinLock::EOrderGenericIrqLow0);
static TUint16 Dispi(TInt aIndex)
	{ const TInt irq = __SPIN_LOCK_IRQSAVE(TheDispiLock); Outw(0x1CE, (TUint16)aIndex); const TUint16 v = Inw(0x1CF);
	  __SPIN_UNLOCK_IRQRESTORE(TheDispiLock, irq); return v; }
static void Dispi(TInt aIndex, TInt aVal)
	{ const TInt irq = __SPIN_LOCK_IRQSAVE(TheDispiLock); Outw(0x1CE, (TUint16)aIndex); Outw(0x1CF, (TUint16)aVal);
	  __SPIN_UNLOCK_IRQRESTORE(TheDispiLock, irq); }

static void SetMode(TInt aW, TInt aH)
	{
	if (TheSvga)
		{
		// the SVGA registers own the mode (a DISPI write is ignored once SVGA is enabled): size + depth, the pitch the device reports,
		// and the framebuffer must stay where the chunk is mapped (the first call is before the mapping: any address is taken)
		TInt pitch;
		TUint32 phys;
		if (X64SvgaSetMode(aW, aH, pitch, phys, TheFbChunk ? TheFb.iPhys : 0))
			{
			TheFb.iPhys = phys;
			TheFb.iWidth = aW;
			TheFb.iHeight = aH;
			TheFb.iPitch = pitch;
			MarkDirty(0, 0, aW, aH);								// a new mode shows nothing until the host is told
			return;
			}
		if (TheFbChunk)
			return;													// a later mode the device refused: it kept the old one
		TheSvga = EFalse;											// not even the first mode: stay on the VBE framebuffer + DISPI as before
		}
	const TUint16 id = Dispi(EDispiId);
	if (id < 0xB0C0 || id > 0xB0CF || Dispi(EDispiXres) != TheFb.iWidth || Dispi(EDispiYres) != TheFb.iHeight)
		{
		Kern::Printf("[display] no Bochs DISPI mode setting (id %04x): keeping %dx%d", id, TheFb.iWidth, TheFb.iHeight);
		return;
		}
	Dispi(EDispiEnable, 0);
	Dispi(EDispiXres, aW);
	Dispi(EDispiYres, aH);
	Dispi(EDispiBpp, 32);
	Dispi(EDispiVirtW, aW);
	Dispi(EDispiVirtH, aH);
	Dispi(EDispiXoff, 0);
	Dispi(EDispiYoff, 0);
	Dispi(EDispiEnable, KDispiEnabled | KDispiLfb);
	const TInt w = Dispi(EDispiXres), h = Dispi(EDispiYres);
	Kern::Printf("[display] DISPI %04x: mode %dx%d -> %dx%d", id, TheFb.iWidth, TheFb.iHeight, w, h);
	if (w != aW || h != aH || Dispi(EDispiBpp) != 32)
		{
		Dispi(EDispiEnable, 0);						// refused (too big for the VRAM?): back to GRUB's
		Dispi(EDispiXres, TheFb.iWidth);
		Dispi(EDispiYres, TheFb.iHeight);
		Dispi(EDispiBpp, 32);
		Dispi(EDispiVirtW, TheFb.iWidth);
		Dispi(EDispiVirtH, TheFb.iHeight);
		Dispi(EDispiEnable, KDispiEnabled | KDispiLfb);
		return;
		}
	TheFb.iWidth = w;
	TheFb.iHeight = h;
	TheFb.iPitch = w * 4;
	}

static void PlaceScreen()
	{
#if XK_DYNRES
	X64ScreenOx = X64ScreenOy = 0;									// the active part fills the framebuffer
	TheScreenOffset = 0;
	return;
#endif
	X64ScreenOx = (TheFb.iWidth - DispW() * X64Scale) / 2;
	X64ScreenOy = (TheFb.iHeight - DispH() * X64Scale) / 2;
#if XK_VSCREENS
	// screen 0 and the virtual screens side by side, the row centred
	X64ScreenOx = Max(0, ((TInt)TheFb.iWidth - (1 + XK_VSCREENS) * X64ScreenW * X64Scale) / 2);
	for (TInt i=1; i<=XK_VSCREENS; ++i)
		{
		TheVScreens[i].iOx = X64ScreenOx + i * X64ScreenW * X64Scale;
		TheVScreens[i].iOy = X64ScreenOy;
		}
#endif
	TheScreenOffset = X64ScreenOy * TheFb.iPitch + X64ScreenOx * 4;
	}

// ---- the host resizes the display (VirtualBox "auto-resize guest display") ----------------------
// VMMDev delivers the host window's size (xk_absmouse.cpp: display-change request); the framebuffer
// takes that mode through DISPI, the phone screen keeps its size and gets the largest integer scale
// that fits, centred. It runs on the flusher's own DFC queue, so no flush is ever half-way through a
// mode. Only with the shadow screen (the flusher owns the framebuffer; WSERV's screen address and
// pitch never change), which every scaled screen has.
static const TInt KFbMapMax = 0x1000000;		// 16 MB mapped: 2048x2048 at 32 bpp
static TInt TheReqW, TheReqH;

void X64DisplayRequestMode(TInt aW, TInt aH)
	{
	if (!TheScreenChunk || aW <= 0 || aH <= 0)
		return;
	TheReqW = aW;  TheReqH = aH;
	TheModeDfc.Enque();
	}

static void ModeDfcFn(TAny*)
	{
#if XK_DYNRES
	// the display takes the asked size (up to the shadow screen's), 1:1; the shadow keeps its size
	const TInt w = Min(Max(TheReqW, 320), X64ScreenW), h = Min(Max(TheReqH, 200), X64ScreenH);
#else
	const TInt w = Max(TheReqW, DispW()), h = Max(TheReqH, DispH());	// never smaller than the phone (as the display shows it)
#endif
	if (w * h * 4 > KFbMapMax || (w == (TInt)TheFb.iWidth && h == (TInt)TheFb.iHeight))
		return;
	SetMode(w, h);									// TheFb follows (or keeps the old mode if refused)
	X64FbW = TheFb.iWidth;  X64FbH = TheFb.iHeight;
#if XK_DYNRES
	X64Scale = 1;
	X64ActiveW = Min(X64FbW, X64ScreenW);  X64ActiveH = Min(X64FbH, X64ScreenH);
	++TheDisplayGen;
	if (TheGenPropDefined)
		TheGenProp.Set(TheDisplayGen);				// (the DFC thread: thread context)
#else
	X64Scale = Max(1, Min(X64FbW / DispW(), X64FbH / DispH()));
#endif
	PlaceScreen();
	memclr(TheFbMem, TheFb.iPitch * TheFb.iHeight);
	MirrorStale();
	TheDrawnX = TheDrawnY = -1;						// the cursor's saved background is gone too
	Kern::Printf("[display] host resize: %dx%d asked -> framebuffer %dx%d, screen x%d at (%d,%d)",
					TheReqW, TheReqH, X64FbW, X64FbH, X64Scale, X64ScreenOx, X64ScreenOy);
	}

// the display's orientation changes: the mode turns (the same scale), the screen is placed again and repainted. On the
// flusher's queue, as a host resize
void X64DisplayRotate(TInt aOrientation)
	{
	const TInt r = (aOrientation == 1 || aOrientation == 3) ? aOrientation : 0;
	if (!TheScreenChunk || XK_DYNRES || XK_VSCREENS)
		return;
	TheRotWanted = r;
	TheRotDfc.Enque();
	}

static void RotDfcFn(TAny*)
	{
	if (TheRotWanted == X64Rot)
		return;
	const TInt s = X64Scale;
	X64Rot = TheRotWanted;
	const TInt w = DispW() * s, h = DispH() * s;
	if (w * h * 4 <= KFbMapMax)
		SetMode(w, h);
	X64FbW = TheFb.iWidth;  X64FbH = TheFb.iHeight;
	// A display that keeps its mode, and shows the picture larger as it was drawn than turned back: a panel that stands upright in
	// the hardware (a handheld PC with a tablet's panel). Turned back, the picture would lie small in its middle.
	if (X64Rot && Min(X64FbW / X64ScreenW, X64FbH / X64ScreenH) > Min(X64FbW / X64ScreenH, X64FbH / X64ScreenW))
		{
		X64Rot = 0;
		Kern::Printf("[display] the panel cannot turn: the picture stays as it was drawn");
		}
	X64Scale = Max(1, Min(X64FbW / DispW(), X64FbH / DispH()));
	PlaceScreen();
	memclr(TheFbMem, TheFb.iPitch * TheFb.iHeight);
	MirrorStale();
	TheDrawnX = TheDrawnY = -1;
	MarkDirty(0, 0, TheFb.iWidth, TheFb.iHeight);
	Kern::Printf("[display] rotation %d: framebuffer %dx%d, screen %dx%d shown x%d at (%d,%d)",
					X64Rot, X64FbW, X64FbH, DispW(), DispH(), X64Scale, X64ScreenOx, X64ScreenOy);
	}

// The size of the screen: the configured one, which the display enlarges, or twice its width and height, shown 1:1 where it was
// shown x2. The window server asks for it once at its start, before a screen driver reads the size or opens the shadow's memory
// (afterwards the size stays). A framebuffer that cannot show all of the larger screen refuses it.
static TInt TheSizeWanted;
static volatile TInt TheSizeResult;
static TInt DisplaySize(TInt aNative)
	{
	if (aNative != 0 && aNative != 1)
		return KErrArgument;
	if (!TheScreenChunk || !TheMirror || aNative + 1 > KSizeMax)
		return aNative ? KErrNotSupported : KErrNone;
	if (X64ScreenW == TheBaseW * (aNative + 1))
		return KErrNone;
	if (TheMemChunk)
		return KErrInUse;
	NKern::ThreadEnterCS();
	TheSizeWanted = aNative + 1;
	TheSizeResult = 1;
	TheSizeDfc.Enque();
	while (TheSizeResult == 1)
		NKern::Sleep(1);
	NKern::ThreadLeaveCS();
	return TheSizeResult;
	}

static void SizeDfcFn(TAny*)
	{
	const TInt oldW = X64ScreenW, oldH = X64ScreenH;
	X64ScreenW = TheBaseW * TheSizeWanted;  X64ScreenH = TheBaseH * TheSizeWanted;
	if ((TInt)TheFb.iWidth < DispW() || (TInt)TheFb.iHeight < DispH())
		SetMode(DispW(), DispH());									// (keeps the old mode if refused)
	TInt r = KErrNone;
	if ((TInt)TheFb.iWidth < DispW() || (TInt)TheFb.iHeight < DispH())
		{
		X64ScreenW = oldW;  X64ScreenH = oldH;
		r = KErrNotSupported;
		}
	X64FbW = TheFb.iWidth;  X64FbH = TheFb.iHeight;
	X64Scale = Max(1, Min(X64FbW / DispW(), X64FbH / DispH()));
	X64ActiveW = Min(X64FbW, X64ScreenW);  X64ActiveH = Min(X64FbH, X64ScreenH);
	PlaceScreen();
	memclr(TheScreen, TheScreenBytes);
	memclr(TheFbMem, TheFb.iPitch * TheFb.iHeight);
	MirrorStale();
	TheDrawnX = TheDrawnY = -1;
	Kern::Printf("[display] screen %dx%d x%d at (%d,%d) of %dx%d -> %d", X64ScreenW, X64ScreenH, X64Scale, X64ScreenOx, X64ScreenOy, X64FbW, X64FbH, r);
	TheSizeResult = r;
	}

// a framebuffer pixel -> the shadow pixel under it (the pointer: xk_keyboard.cpp), clamped to the screen
void X64FbToScreen(TInt aFx, TInt aFy, TInt& aX, TInt& aY)
	{
	TInt x = aFx < X64ScreenOx ? 0 : (aFx - X64ScreenOx) / X64Scale;
	TInt y = aFy < X64ScreenOy ? 0 : (aFy - X64ScreenOy) / X64Scale;
	if (X64Rot)
		{
		x = Min(x, DispW() - 1);  y = Min(y, DispH() - 1);
		if (X64Rot == 1)
			{ const TInt t = x;  x = X64ScreenW - 1 - y;  y = t; }
		else
			{ const TInt t = x;  x = y;  y = X64ScreenH - 1 - t; }
		}
	aX = x;  aY = y;
	}

void X64StartDisplay()
	{
	const TInt* w = TheSuperPage().iReserved;
	TheFb.iPhys = w[KX64SuperFbPhys];
	TheFb.iPitch = w[KX64SuperFbPitch];
	TheFb.iWidth = w[KX64SuperFbWidth];
	TheFb.iHeight = w[KX64SuperFbHeight];
	TheFb.iBpp = w[KX64SuperFbFormat] & 0xFF;
	TheFb.iRgb = (w[KX64SuperFbFormat] >> 8) & 1;
	TheSvga = TheFb.iPhys && TheFb.iBpp == 32 && X64SvgaProbe();
	if (TheFb.iPhys && TheFb.iBpp == 32 && XK_SCALE >= 1 && XK_SCREEN_W > 0 &&
		((TInt)TheFb.iWidth != XK_SCREEN_W * XK_SCALE * (1 + XK_VSCREENS) || (TInt)TheFb.iHeight != XK_SCREEN_H * XK_SCALE))
		SetMode(XK_SCREEN_W * XK_SCALE * (1 + XK_VSCREENS), XK_SCREEN_H * XK_SCALE);
#ifdef XK_SETFB_W
	// FBSIZE=WxH (opt-in): a native-resolution screen at scale 1 -- GRUB cannot find 720x1440, DISPI can
	else if (TheFb.iPhys && TheFb.iBpp == 32 && ((TInt)TheFb.iWidth != XK_SETFB_W || (TInt)TheFb.iHeight != XK_SETFB_H))
		SetMode(XK_SETFB_W, XK_SETFB_H);
#endif
	else if (TheSvga)
		SetMode(TheFb.iWidth, TheFb.iHeight);						// the boot loader's size, but through the SVGA registers: they own the display from here on
	X64FbW = X64ScreenW = TheFb.iWidth;
	X64FbH = X64ScreenH = TheFb.iHeight;
	if (XK_SCREEN_W > 0 && XK_SCREEN_W <= (TInt)TheFb.iWidth && XK_SCREEN_H > 0 && XK_SCREEN_H <= (TInt)TheFb.iHeight)
		{
		X64ScreenW = XK_SCREEN_W;
		X64ScreenH = XK_SCREEN_H;
		// the scale -- as asked, or the largest integer that fits (GRUB may not have found the
		// mode boot.S asked for; the screen then just comes out smaller)
		const TInt fit = Min(TheFb.iWidth / (XK_SCREEN_W * (1 + XK_VSCREENS)), TheFb.iHeight / XK_SCREEN_H);
		X64Scale = (XK_SCALE > 0 && XK_SCALE < fit) ? XK_SCALE : fit;
		}
#if XK_DYNRES
	if (XK_SCREEN_W > 0)
		{
		X64ScreenW = XK_SCREEN_W;  X64ScreenH = XK_SCREEN_H;			// the largest screen WSERV will ever see
		X64Scale = 1;
		}
#endif
	X64ActiveW = Min(X64FbW, X64ScreenW);  X64ActiveH = Min(X64FbH, X64ScreenH);
	PlaceScreen();
	NKern::ThreadEnterCS();
	TInt r = DPlatChunkHw::New(TheVgaChunk, KVgaWindowPhys, KVgaWindowSize,
							   EMapAttrUserRw | EMapAttrFullyBlocking);
	if (r != KErrNone)
		TheVgaChunk = NULL;
	Kern::Printf("[display] VGA window %08x+%x -> lin %08x (%d)", KVgaWindowPhys, KVgaWindowSize,
				 TheVgaChunk ? TheVgaChunk->LinearAddress() : 0, r);
	if (TheFb.iPhys && TheFb.iRgb && TheFb.iBpp == 32)
		{
		// map room for the largest mode a host resize may ask for (DISPI refuses modes
		// bigger than the VRAM, so nothing is written past what the adapter really has)
		TInt size = Max(TheFb.iPitch * TheFb.iHeight, KFbMapMax);
		// The SVGA adapter exists in virtual machines only: its memory is the host's RAM, read by the host's processors, so it is
		// mapped like RAM (as vmwgfx of Linux does). Any other framebuffer: write combining. Uncached, VirtualBox copied 14 MB/s
		// and a full picture of 1280x720 took a tenth of a second.
		const TUint cache = TheSvga ? EMapAttrCachedMax : EMapAttrBufferedC;
		r = DPlatChunkHw::New(TheFbChunk, TheFb.iPhys, size, EMapAttrUserRw | cache);
		if (r == KErrNone)
			r = KernelView(TheFbMem, TheFb.iPhys, size, cache);
		if (r != KErrNone)
			TheFbChunk = NULL;
		Kern::Printf("[display] framebuffer %dx%dx%d pitch %d @ %08x -> lin %08x (%d)",
					 TheFb.iWidth, TheFb.iHeight, TheFb.iBpp, TheFb.iPitch, TheFb.iPhys,
					 TheFbChunk ? TheFbChunk->LinearAddress() : 0, r);
		}
	else
		Kern::Printf("[display] no usable GRUB framebuffer (phys %08x bpp %d) -- VGA text",
					 TheFb.iPhys, TheFb.iBpp);
	if (TheFbChunk)
		{
		// measure (a few MB of RAM traffic, 1 MB on the framebuffer), then decide: shadow the framebuffer
		// when writing it is more than 4x slower than writing RAM, or reading it more than 4x slower
		TUint32 ram[3] = {0,0,0}, fb[3];
		TAny* buf = Kern::Alloc(256*1024);
		if (buf)
			Bandwidth("RAM        ", (volatile TUint32*)buf, 256*1024, 16, ram);
		Kern::Free(buf);
		Bandwidth("framebuffer", (volatile TUint32*)TheFbMem, 256*1024, 4, fb);
		memclr(TheFbMem, 256*1024);
		// make_ekern.sh FBSHADOW=0|1 overrides the measurement (A/B testing); default -1 = decide.
		// A scaled screen always has the shadow: the flusher is what scales.
		if (X64Scale > 1 || XK_DYNRES || XK_VSCREENS || TheSvga || XK_FB_SHADOW == 1 || (XK_FB_SHADOW < 0 && (fb[0]*4 < ram[0] || fb[1]*4 < ram[1])))
			{
			r = StartShadow();
			Kern::Printf("[display] shadow screen at %08x (%s), flushed x%d every %d ms -> %d",
							TheScreenChunk ? TheScreenChunk->LinearAddress() : 0,
							X64Scale > 1 ? "scaled" : TheSvga ? "SVGA: the flusher reports the dirty rectangles" : "slow framebuffer", X64Scale, KFlushMs, r);
			if (r != KErrNone)
				{
				TheScreenChunk = NULL;
				X64Scale = 1;								// no flusher: draw 1:1 into the framebuffer
				PlaceScreen();
				}
			}
		else
			Kern::Printf("[display] framebuffer is fast: drawn directly");
		}
	NKern::ThreadLeaveCS();
	TheMode = TheFbChunk ? 1 : 0;
	r = Kern::AddHalEntry(EHalGroupDisplay, DisplayHal, NULL);
#if XK_VSCREENS
	if (TheScreen)							// (the flusher draws the tiles: without the shadow there are no virtual screens)
		{
		NKern::ThreadEnterCS();
		const TInt vsize = (X64ScreenW * X64ScreenH * 4 + 0xFFF) & ~0xFFF;
		for (TInt i=1; i<=XK_VSCREENS; ++i)
			{
			TPhysAddr phys;
			SVScreen& v = TheVScreens[i];
			TInt e = Epoc::AllocPhysicalRam(vsize, phys);
			if (e == KErrNone)
				e = DPlatChunkHw::New(v.iChunk, phys, vsize, EMapAttrUserRw | EMapAttrCachedMax);
			if (e == KErrNone)
				e = KernelView(v.iPx, phys, vsize, EMapAttrCachedMax);
			if (e == KErrNone)
				{
				v.iMirror = (TUint32*)Kern::Alloc(vsize);
				e = v.iMirror ? KErrNone : KErrNoMemory;
				}
			if (e == KErrNone)
				{
				memclr(v.iPx, vsize);
				memclr(v.iMirror, vsize);
				v.iDx0 = 1;  v.iDy0 = 1;  v.iDx1 = 0;  v.iDy1 = 0;
				TheVScreenCount = i;
				e = Kern::AddHalEntry(EHalGroupDisplay, VScreenHal, (TAny*)i, i);
				}
			Kern::Printf("[display] virtual screen %d: %dx%d at %08x, tile at (%d,%d) -> %d", i, X64ScreenW, X64ScreenH,
							v.iChunk ? (TUint32)v.iChunk->LinearAddress() : 0, v.iOx, v.iOy, e);
			if (e != KErrNone)
				break;
			}
		NKern::ThreadLeaveCS();
		}
#endif
	Kern::Printf("[display] mode %d, screen %dx%d x%d at (%d,%d) of %dx%d, AddHalEntry(EHalGroupDisplay) -> %d",
					TheMode, X64ScreenW, X64ScreenH, X64Scale, X64ScreenOx, X64ScreenOy, X64FbW, X64FbH, r);
	}
