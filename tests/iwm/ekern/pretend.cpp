// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// pretend.cpp -- a pretended WiFi chip and a pretended base station inside the kernel (WLAN=pretend, a test build that needs no chip and no firmware file):
// chip.c, crypt.c and air.h of the tests under the driver as it is, so that the whole system above it -- the WLAN stack, its engine, the supplicant, DHCP --
// can be tried in a virtual machine. Behind the base station is a small network: one computer, 10.77.0.1, which gives out the address 10.77.0.2, answers
// ARP and echo requests, and sends every UDP datagram for its port 7 back. Everything runs in the thread "Wlan" (phe_iwm_ekern.cpp).
#include <kernel/kern_priv.h>
#include <kernel/kernel.h>
#include "../../../os/kernel/x86/wlan/phe_iwm.h"
#include "pretend.h"

extern "C" void shim_log(const char* aFmt, ...);
extern "C" int memcmp(const void*, const void*, size_t);
extern "C" size_t strlen(const char*);
extern "C" int chip_rand(void)
	{
	static TUint32 x = 2463534242u;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	return x & 0x7fffffff;
	}
#define rand chip_rand
#include "../air.h"

extern "C" void chip_stop(void)
	{
	FOREVER Kern::Fault("PretendedChip", 0);
	}

extern "C" void* chip_memmem(const void* aIn, size_t aInLen, const void* aWhat, size_t aLen)
	{
	const TUint8* p = (const TUint8*)aIn;
	for (; aInLen >= aLen; ++p, --aInLen)
		if (*p == *(const TUint8*)aWhat && memcompare(p, aLen, (const TUint8*)aWhat, aLen) == 0)
			return (void*)p;
	return NULL;
	}

// --- the network
static const TUint8 KNetMac[6] = { 0x02, 0x77, 0, 0, 0, 1 };
static const TUint8 KNetIp[4] = { 10, 77, 0, 1 }, KOurIp[4] = { 10, 77, 0, 2 };
static TInt NetArps, NetDhcps, NetPings, NetUdps, NetOther;

static TUint32 sum(const TUint8* p, int n, TUint32 s = 0)
	{
	for (int i = 0; i < n; ++i)
		s += i & 1 ? p[i] : p[i] << 8;
	return s;
	}
static TUint16 folded(TUint32 s)
	{
	while (s >> 16)
		s = (s & 0xffff) + (s >> 16);
	return (TUint16)~s;
	}

// p: LLC (8 bytes), then the IP packet of n bytes, its header without checksum
static void net_send_ip(TUint8* p, int n)
	{
	static const TUint8 ip[8] = { 0xaa, 0xaa, 3, 0, 0, 0, 8, 0 };
	memcpy(p, ip, 8);
	put16(p + 8 + 2, n);
	put16(p + 8 + 10, 0);
	put16(p + 8 + 10, folded(sum(p + 8, 20)));
	ap_data(p, 8 + n, ETrue);
	}

static void net_dhcp(const TUint8* aIp, int aLen)
	{
	static TUint8 b[8 + 20 + 8 + 300];
	const TUint8* q = aIp + 28;				// the BOOTP message
	TUint8 type = 0;
	for (const TUint8* o = q + 240; o + 2 < aIp + aLen && *o != 255; o += *o ? 2 + o[1] : 1)
		if (*o == 53)
			type = o[2];
	if (type != 1 && type != 3)				// DISCOVER, REQUEST
		return;
	++NetDhcps;
	memset(b, 0, sizeof(b));
	TUint8* const ip = b + 8;
	TUint8* const r = ip + 28;
	ip[0] = 0x45; ip[8] = 64; ip[9] = 17;
	memcpy(ip + 12, KNetIp, 4);
	memset(ip + 16, 255, 4);
	put16(ip + 20, 67); put16(ip + 22, 68); put16(ip + 24, 308);
	memcpy(r, q, 240);					// operation and fields of the question, then ours
	r[0] = 2;
	memcpy(r + 16, KOurIp, 4);
	memcpy(r + 20, KNetIp, 4);
	memset(r + 44, 0, 192);
	const TUint8 opt[] = { 53, 1, (TUint8)(type == 1 ? 2 : 5), 54, 4, 10, 77, 0, 1, 51, 4, 0, 1, 0x51, 0x80, 1, 4, 255, 255, 255, 0, 3, 4, 10, 77, 0, 1, 6, 4, 10, 77, 0, 1, 255 };
	memcpy(r + 240, opt, sizeof(opt));
	net_send_ip(b, 20 + 8 + 300);
	shim_log("[pretend] DHCP %s\n", type == 1 ? "offer" : "acknowledged, 10.77.0.2");
	}

static void net_hears(const TUint8* aFrame, int aHdr, int aLen)
	{
	static TUint8 b[2400];
	const TUint8* p = aFrame + aHdr;
	const int n = aLen - aHdr;
	if (n < 8 + 20 || n > 2300)
		return;
	memcpy(b, p, n);
	TUint8* const q = b + 8;
	if (p[6] == 8 && p[7] == 6 && q[7] == 1 && memcmp(q + 24, KOurIp, 4) != 0)		// ARP, who has: we are everybody else
		{
		++NetArps;
		TUint8 asked[4];
		memcpy(asked, q + 24, 4);
		memcpy(q + 18, q + 8, 10);			// to the one who asked
		memcpy(q + 8, KNetMac, 6);
		memcpy(q + 14, asked, 4);
		q[7] = 2;
		ap_data(b, 8 + 28, ETrue);
		return;
		}
	if (p[6] != 8 || p[7] != 0 || q[0] != 0x45)
		{
		++NetOther;
		return;
		}
	const int len = q[2] << 8 | q[3];
	if (len > n - 8 || len < 28)
		return;
	const int dport = q[22] << 8 | q[23];
	if (q[9] == 17 && dport == 67)
		{
		net_dhcp(p + 8, len);
		return;
		}
	if (memcmp(q + 16, KNetIp, 4) != 0)
		{
		++NetOther;
		return;
		}
	memcpy(q + 16, p + 8 + 12, 4);				// back to the sender
	memcpy(q + 12, KNetIp, 4);
	if (q[9] == 1 && q[20] == 8)
		{
		++NetPings;
		q[20] = 0;
		put16(q + 22, 0);
		put16(q + 22, folded(sum(q + 20, len - 20)));
		net_send_ip(b, len);
		}
	else if (q[9] == 17 && dport == 7)
		{
		++NetUdps;
		memcpy(q + 20, p + 8 + 22, 2);
		memcpy(q + 22, p + 8 + 20, 2);
		net_send_ip(b, len);			// the ports have changed places: the checksum stays right
		}
	else
		++NetOther;
	}

// --- the side of phe_iwm_ekern.cpp
TLinAddr PretendRegs()
	{
	chip_firmware(NULL);
	chip_power();
	chip_sends = air_hears;
	chip_scanning = air_scan;
	ap_network = net_hears;
	t_pmk(KPassword, KSsid, ap.pmk);
	for (int i = 0; i < 16; ++i)
		ap.gtk[i] = 0x30 + i;
	ap.on = ap.beacons = ap.answers = ETrue;
#ifdef XK_WLAN_AP_SULKS
	// With a wrong password the engine has to end with status 30 (-30178, "Check security key"), not with 3 (-30180, "network not found")
	ap.sulks = ETrue;
#endif
	shim_log("[pretend] a pretended chip and base station, network \"%s\", channel %d\n", KSsid, KChannel);
	return (TLinAddr)chip_regs;
	}

TBool PretendWork(TUint64 aNow)
	{
	static TInt logs, told[6];
	now = aNow;
	air();
	chip_work();
	const TInt state[6] = { ap.auths, ap.assocs + ap.reassocs, ap.open, ap.leaves, ap.bad_mic, failures };
	if (memcmp(state, told, sizeof(told)) != 0 && logs < 200)
		{
		++logs;
		memcpy(told, state, sizeof(told));
		shim_log("[pretend] base station: %d authentications, %d + %d associations, data %s, %d left, %d wrong passwords; %d frames of data, %d bad; ARP %d DHCP %d echo %d UDP %d other %d; checks %d, failed %d\n",
			ap.auths, ap.assocs, ap.reassocs, ap.open ? "open" : "closed", ap.leaves, ap.bad_mic, ap.data, ap.bad_data, NetArps, NetDhcps, NetPings, NetUdps, NetOther, checks, failures);
		}
	const TBool irq = chip_interrupt != 0;
	chip_interrupt = 0;
	return irq;
	}
