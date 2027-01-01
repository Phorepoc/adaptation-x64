// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// step_test.cpp -- the same physical device (a64wlanpdd.cpp) over a chip core that has none of the A64WLAN_CAP_* abilities, as the phone's: then a scan
// has to go from channel to channel by itself, with the stack's probe requests, and the new functions must not be called.
#include <kernel/kernel.h>
#include <stdarg.h>
#include <stdio.h>
#include <wlanpddiface.h>
#include <wlanosa.h>
#include <wlanosaext.h>
#include "a64wlan_api.h"

using namespace WlanHalApi;

extern "C" void A64WlanPddInstall();
extern "C" { uint64_t now = 1000000; }
static int checks, failures;
static void check(int ok, const char* what) { ++checks; if (!ok) { ++failures; printf("FAIL: %s\n", what); } }

// ---------------------------------------------------------------- a chip core of the plain kind
static int Channels[64], NChannels, Notes[8], NNotes, Probes, ProbeChannel[16], Called;
static TUint64 At[64];
static a64wlan_rx_sink_fn Rx;
static a64wlan_tx_sink_fn Tx;
static void *RxCtx, *TxCtx;
static const TUint8 KMac[6] = { 2, 1, 2, 3, 4, 5 };
extern "C" {
void (*a64wlan_status_hook)(void);
unsigned a64wlan_caps(void) { return 0; }
int a64wlan_scan(const unsigned char*, unsigned, const unsigned char*, unsigned) { ++Called; return -95; }
int a64wlan_scan_stop(void) { ++Called; return 0; }
void a64wlan_set_beacon_lost(unsigned) { ++Called; }
void a64wlan_set_event_sink(a64wlan_event_sink_fn, void*) {}
int a64wlan_is_probed(void) { return 1; }
int a64wlan_core_up(void) { return 0; }
int a64wlan_is_up(void) { return 1; }
int a64wlan_set_channel(int c) { if (NChannels < 64) { At[NChannels] = now; Channels[NChannels++] = c; } return 0; }
void a64wlan_scan_notify(int s) { if (NNotes < 8) Notes[NNotes++] = s; }
int a64wlan_join(int c, const unsigned char*, unsigned) { a64wlan_set_channel(c); return 0; }
void a64wlan_assoc(unsigned, unsigned) {}
void a64wlan_leave(void) {}
void a64wlan_set_wakeup(unsigned, unsigned) {}
int a64wlan_set_ps(int on) { return on; }
void a64wlan_conf_tx(const unsigned short*, const unsigned short*, const unsigned char*, const unsigned short*) {}
void a64wlan_set_slot_time(unsigned) {}
void a64wlan_mac_addr(unsigned char o[6]) { memcpy(o, KMac, 6); }
int a64wlan_set_key(unsigned, unsigned, unsigned, const unsigned char*, const unsigned char*, unsigned, int) { return 0; }
int a64wlan_clear_key(unsigned) { return 0; }
void a64wlan_set_rx_sink(a64wlan_rx_sink_fn f, void* c) { Rx = f; RxCtx = c; }
void a64wlan_set_tx_sink(a64wlan_tx_sink_fn f, void* c) { Tx = f; TxCtx = c; }
int a64wlan_tx(const unsigned char* f, unsigned, unsigned, void* cookie, unsigned) { if (f[0] == 0x40) { ++Probes; ++ProbeChannel[Channels[NChannels - 1]]; } Tx(TxCtx, cookie, 1); return 0; }
unsigned a64wlan_tx_done_count(void) { return Probes; }
void a64wlan_tx_report(void) {}
int a64wlan_last_cfo_khz(void) { return 0; }
void a64wlan_cfo_feed(int) {}
int phe_iwm_snprintf(char* b, size_t n, const char* f, ...) { va_list a; va_start(a, f); const int r = vsnprintf(b, n, f, a); va_end(a); return r; }
}

// ---------------------------------------------------------------- the stack
class TStack : public MWhaCb, public MWlanOsa, public MWlanOsaExt
	{
public:
	virtual void CommandResponse(TCommandId aId, TStatus, const UCommandResponseParams&) { iResponses[aId]++; }
	virtual void CommandComplete(TCompleteCommandId, TStatus aStatus, const UCommandCompletionParams&) { ++iDone; iStatus = aStatus; }
	virtual void Indication(TIndicationId, const UIndicationParams&) { check(0, "no indication"); }
	virtual void SendPacketTransfer(TPacketId) {}
	virtual void SendPacketComplete(TStatus, TPacketId, TRate, TUint32, TUint32, TUint8, TUint16) {}
	virtual TAny* RequestForBuffer(TUint16 aLength) { return aLength <= sizeof(iBuf) ? iBuf : 0; }
	virtual void ReceivePacket(TStatus, const void*, TUint16, TRate, TRcpi, TChannelNumber, void*, TUint32) { ++iFrames; }
	virtual void MutexAcquire() {}
	virtual void MutexRelease() {}
	virtual void* Alloc(TOsaMemoryType, TInt aSize, TUint) { return calloc(1, aSize); }
	virtual void Free(void* aPtr) { free(aPtr); }
	virtual MWlanDfc* DfcCreate() { return 0; }
	virtual void DfcDestroy(MWlanDfc*) {}
	virtual MWlanTimer* TimerCreate() { return 0; }
	virtual void TimerDestroy(MWlanTimer*) {}
	int iResponses[20], iDone, iFrames;
	TStatus iStatus;
	TUint8 iBuf[2400];
	};
static TStack up;

static void run(int aMs)
	{
	static TUint64 next;
	static TUint8 f[60];
	f[0] = 0x80;
	memset(f + 4, 255, 6);
	memcpy(f + 16, KMac, 6);
	for (; aMs > 0; --aMs)
		{
		now += 1000;
		HostRunDfcs();
		if (now >= next && NChannels)
			{
			next = now + 102400;
			Rx(RxCtx, f, 60, -50, 0, 2407 + 5 * Channels[NChannels - 1], 0);
			}
		}
	}

int main()
	{
	A64WlanPddInstall();
	DBase* channel = 0;
	TheHostPdd->Create(channel, 1, 0, TVersion(1, 0, 0));
	MWlanPddIface* iface = static_cast<MWlanPddIface*>(channel);
	iface->Attach(up, up);
	Wha* wha = &iface->Extract();
	wha->Attach(up);
	wha->Initialize(0, 0);
	run(2);
	check(up.iResponses[EInitializeResponse] == 1, "Initialize");
	struct { StemplateFrame t; TUint8 more[64]; } m;
	memset(&m, 0, sizeof(m));
	m.t.iFrameType = KProbeRequestTemplate;
	m.t.iLength = 30;
	TUint8* const t = (TUint8*)&m + __builtin_offsetof(StemplateFrame, iTemplateData);	// (declared with one byte)
	t[0] = 0x40;
	t[26] = 1;
	t[27] = 2;
	wha->WriteMib(KMibTemplateFrame, sizeof(m), &m, EFalse);
	SbeaconLostCount lost = { 10 };
	check(wha->WriteMib(KMibBeaconLostCount, sizeof(lost), &lost, EFalse) == KSuccess, "WriteMib");
	SChannels c[11];
	memset(c, 0, sizeof(c));
	for (int i = 0; i < 11; ++i) { c[i].iChannel = i + 1; c[i].iMaxChannelTime = 120; }
	wha->Scan(KRate1Mbits, KBand2dot4GHzMask, 11, c, EFgScan, 2, EFalse, 0, 0);
	run(1000);
	check(up.iResponses[EScanCommandResponse] == 1 && up.iDone == 0, "a scan under way");
	run(1000);
	check(up.iDone == 1 && up.iStatus == KSuccess, "it ends");
	check(NChannels == 11 && Probes == 22 && NNotes == 2 && Notes[0] == 1 && Notes[1] == 0, "eleven channels, two requests on each, a start and an end");
	for (int i = 0; i < NChannels; ++i)
		check(Channels[i] == i + 1 && ProbeChannel[i + 1] == 2 && (i == 0 || (At[i] - At[i - 1] >= 120000 && At[i] - At[i - 1] < 125000)), "120 ms on each");
	check(up.iFrames >= 10, "the beacons go up");
	wha->Scan(KRate1Mbits, KBand2dot4GHzMask, 11, c, EFgScan, 0, EFalse, 0, 0);
	run(300);
	wha->StopScan();
	run(300);
	check(up.iDone == 2 && up.iResponses[EStopScanResponse] == 1 && NChannels == 14, "StopScan ends it where it is");
	check(Called == 0, "the functions this core does not have are not called");
	printf("step_test: %d checks, %d failed\n", checks, failures);
	return failures != 0;
	}
