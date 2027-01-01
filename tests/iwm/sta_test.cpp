// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// sta_test.cpp -- the WiFi driver as a station: the system's physical device (a64wlanpdd.cpp, a64wlansec.cpp) over phe_iwm_sta.c, OpenBSD's driver and
// the pretended chip of chip.c. This program plays both ends: above, the WLAN stack (it calls the WHA functions as the UMAC does and is called back) and
// its supplicant; in the air, a base station with an invented network and an invented password. Whatever goes wrong has to come up as an answer, a
// completion or an indication that the stack knows; until() gives every wait an end and counts one that runs out as a hang.
#include <kernel/kernel.h>
#include <stdio.h>
#include <wlanpddiface.h>
#include <wlanosa.h>
#include <wlanosaext.h>
#include "a64wlan_api.h"
#include "chip.h"

using namespace WlanHalApi;

extern "C" void A64WlanPddInstall();
extern "C" void phe_iwm_rx(const uint8_t*, int, int, int, unsigned int) { check(0, "no frame goes past the stack"); }
extern "C" void phe_iwm_scan_done(void) {}

#include "air.h"

// ---------------------------------------------------------------- the stack above
class TStack : public MWhaCb, public MWlanOsa, public MWlanOsaExt
	{
public:
	virtual void CommandResponse(TCommandId aId, TStatus aStatus, const UCommandResponseParams& aP)
		{
		check(iLocked == 1, "under the stack's lock");
		iResponses[aId]++;
		iResponseStatus = aStatus;
		if (aId == EReadMIBResponse && aStatus == KSuccess)
			memcpy(iMib, aP.iReadMibResponse.iData, aP.iReadMibResponse.iLength);
		}
	virtual void CommandComplete(TCompleteCommandId aId, TStatus aStatus, const UCommandCompletionParams&)
		{
		iCompletes[aId]++;
		iCompleteStatus = aStatus;
		}
	virtual void Indication(TIndicationId aId, const UIndicationParams&) { check(iLocked == 1, "under the stack's lock"); iIndications[aId]++; }
	virtual void SendPacketTransfer(TPacketId) {}
	virtual void SendPacketComplete(TStatus aStatus, TPacketId aId, TRate, TUint32, TUint32, TUint8, TUint16)
		{
		check(aId < 1000 && iOut[aId], "a frame comes back once");
		iOut[aId] = EFalse;
		--iOpen;
		if (aStatus == KSuccess) ++iAcked; else ++iFailed;
		iLastSent = aStatus;
		}
	virtual TAny* RequestForBuffer(TUint16 aLength) { return iNoBuffer ? 0 : aLength <= sizeof(iBuf) ? iBuf : 0; }
	virtual void ReceivePacket(TStatus, const void* aFrame, TUint16 aLength, TRate, TRcpi, TChannelNumber, void*, TUint32 aFlags);
	virtual void MutexAcquire() { check(iLocked++ == 0, "the lock is not taken twice"); }
	virtual void MutexRelease() { --iLocked; }
	virtual void* Alloc(TOsaMemoryType, TInt aSize, TUint) { return calloc(1, aSize); }
	virtual void Free(void* aPtr) { free(aPtr); }
	virtual MWlanDfc* DfcCreate() { return 0; }
	virtual void DfcDestroy(MWlanDfc*) {}
	virtual MWlanTimer* TimerCreate() { return 0; }
	virtual void TimerDestroy(MWlanTimer*) {}

	Wha* iWha;
	int iLocked, iResponses[20], iCompletes[4], iIndications[8];
	TStatus iResponseStatus, iCompleteStatus, iLastSent;
	TUint8 iMib[64];
	TBool iOut[1000];
	int iOpen, iAcked, iFailed;
	TPacketId iNextId;
	TBool iNoBuffer;
	TUint8 iBuf[2400];
	// received
	int iBeacons, iProbeResponses, iAuth, iAssoc, iDeauth, iData, iGroup;
	int iAuthStatus, iAssocStatus, iReason;
	TUint32 iDataFlags;
	TUint8 iLast[2400]; int iLastLen;
	// the supplicant
	TUint8 iPmk[32], iPtk[48], iGtk[16], iSNonce[32];
	int iStep;							// 2, 4 = the message that was sent; -1 = the base station is not the one with the password
	};
static TStack up;

void TStack::ReceivePacket(TStatus, const void* aFrame, TUint16 aLength, TRate, TRcpi, TChannelNumber aChannel, void*, TUint32 aFlags)
	{
	const TUint8* f = static_cast<const TUint8*>(aFrame);
	check(iLocked == 1, "under the stack's lock");
	switch (f[0])
		{
	case 0x80: ++iBeacons; check(aChannel == (TUint)KChannel, "the channel a beacon was heard on"); break;
	case 0x50: ++iProbeResponses; break;
	case 0xb0: ++iAuth; iAuthStatus = f[28]; break;
	case 0x10: case 0x30: ++iAssoc; iAssocStatus = f[26]; break;
	case 0xa0: case 0xc0: ++iDeauth; iReason = f[24]; break;
	case 0x08: case 0x88:
		iLastLen = aLength;
		memcpy(iLast, f, aLength);
		if (f[4] & 1) ++iGroup;
		++iData;
		iDataFlags = aFlags;
		break;
		}
	}

static void step()
	{
	phe_iwm_service();
	HostRunDfcs();
	phe_iwm_wait_us(1000);
	air();
	}

// false = it did not happen in this (pretended) time
template <class F> static TBool until(F aWhat, int aSeconds)
	{
	const TUint64 end = now + 1000000ull * aSeconds;
	while (!aWhat())
		{
		if (now >= end)
			return EFalse;
		step();
		}
	return ETrue;
	}
static void wait_ms(int aMs) { const TUint64 end = now + 1000ull * aMs; while (now < end) step(); }

// A command and its answer. 10 s: a command of the firmware gives up after one, and no function of the chip core gives more than a few
static TStatus answer(TCommandId aId, int aBefore)
	{
	if (!until([&] { return up.iResponses[aId] > aBefore; }, 10))
		{
		printf("HANG: command %d\n", aId);
		check(0, "every command is answered");
		return 99;
		}
	return up.iResponseStatus;
	}
#define COMMAND(id, call) ({ const int b_ = up.iResponses[id]; up.iWha->call; answer(id, b_); })

static TStatus send(const TUint8* f, int len, TQueueId q = ELegacy)
	{
	const TPacketId id = up.iNextId;
	up.iNextId = (up.iNextId + 1) % 1000;
	up.iOut[id] = ETrue;
	++up.iOpen;
	const TStatus s = up.iWha->SendPacket(f, len, q, 0, KRate54Mbits, EFalse, id, 20, 0, 0);
	if (s != KSuccessXfer)
		{
		up.iOut[id] = EFalse;
		--up.iOpen;
		}
	return s;
	}
static void send_plain(const TUint8* f, int len, TQueueId q = ELegacy) { check(send(f, len, q) == KSuccessXfer, "a frame is taken"); }

static int head(TUint8* f, int fc0, int fc1)
	{
	memset(f, 0, 26);
	f[0] = fc0; f[1] = fc1;
	memcpy(f + 4, KBssid, 6);
	memcpy(f + 10, chip_mac, 6);
	memcpy(f + 16, KBssid, 6);
	return fc0 == 0x88 ? 26 : 24;
	}

static TStatus send_data(const char* text, TBool qos = EFalse, int len = 0)
	{
	TUint8 f[2400];
	int h = head(f, qos ? 0x88 : 0x08, 0x41);
	if (qos) f[24] = 5;
	memcpy(f + h, KIp, 8);
	if (!len) len = strlen(text);
	memset(f + h + 8, '.', len);
	memcpy(f + h + 8, text, strlen(text));
	return send(f, h + 8 + len, qos ? EVideo : ELegacy);
	}

static TBool got(const char* text) { return up.iLastLen >= 32 + (int)strlen(text) && memcmp(up.iLast + 32, text, strlen(text)) == 0; }

static TStatus add_group_key(const TUint8* key, int id)
	{
	SAesGroupKey k;
	memset(&k, 0, sizeof(k));
	memcpy(k.iAesKey, key, 16);
	k.iKeyId = id;
	return COMMAND(EAddKeyResponse, AddKey(EAesGroupKey, &k, 7));
	}
static TStatus add_pair_key(const TUint8* key)
	{
	SAesPairwiseKey k;
	memset(&k, 0, sizeof(k));
	memcpy(k.iMacAddr.iMacAddress, KBssid, 6);
	memcpy(k.iAesKey, key, 16);
	return COMMAND(EAddKeyResponse, AddKey(EAesPairWiseKey, &k, 8));
	}

static TStatus scan(const char* ssid, int n, TBool wait = ETrue)
	{
	SChannels c[14];
	SSSID s;
	memset(c, 0, sizeof(c));
	for (int i = 0; i < n; ++i) { c[i].iChannel = i + 1; c[i].iMinChannelTime = 20; c[i].iMaxChannelTime = 110; }
	memset(&s, 0, sizeof(s));
	s.iSSIDLength = strlen(ssid);
	memcpy(s.iSSID, ssid, s.iSSIDLength);
	const int done = up.iCompletes[EScanComplete];
	const TStatus r = COMMAND(EScanCommandResponse, Scan(KRate1Mbits, KBand2dot4GHzMask, n, c, EFgScan, 2, EFalse, 1, &s));
	if (r != KSuccess || !wait)
		return r;
	if (!until([&] { return up.iCompletes[EScanComplete] > done || up.iIndications[EError] > 0; }, 30))
		{
		check(0, "a scan ends");
		return 99;
		}
	return up.iIndications[EError] ? KFailed : up.iCompleteStatus;
	}

static TStatus join()
	{
	TMacAddress m;
	SSSID s;
	memcpy(m.iMacAddress, KBssid, 6);
	memset(&s, 0, sizeof(s));
	s.iSSIDLength = strlen(KSsid);
	memcpy(s.iSSID, KSsid, s.iSSIDLength);
	return COMMAND(EJoinResponse, Join(EBSS, m, s, KBand2dot4GHzMask, KChannel, 100, KRate1Mbits | KRate2Mbits, 0, ELongPreamble, EFalse));
	}

static void send_auth()
	{
	TUint8 f[30];
	const int h = head(f, 0xb0, 0);
	const TUint8 body[6] = { 0, 0, 1, 0, 0, 0 };
	memcpy(f + h, body, 6);
	send_plain(f, h + 6);
	}

static TBool again;						// the association is asked for with a reassociation
static void send_assoc()
	{
	TUint8 f[200];
	int n = head(f, again ? 0x20 : 0x00, 0);
	const TUint8 fixed[4] = { 0x31, 4, 10, 0 };
	memcpy(f + n, fixed, 4); n += 4;
	if (again) { memcpy(f + n, KBssid, 6); n += 6; }
	f[n++] = 0; f[n++] = sizeof(KSsid) - 1;
	memcpy(f + n, KSsid, sizeof(KSsid) - 1); n += sizeof(KSsid) - 1;
	const TUint8 rates[] = { 1, 8, 0x82, 0x84, 0x8b, 0x96, 12, 18, 24, 36, 50, 4, 48, 72, 96, 108 };
	memcpy(f + n, rates, sizeof(rates)); n += sizeof(rates);
	memcpy(f + n, KRsn, 22); n += 22;
	send_plain(f, n);
	}

static void send_leave()
	{
	TUint8 f[26];
	const int h = head(f, 0xc0, 0);
	f[h] = 3; f[h + 1] = 0;
	send(f, 26);
	}

// The last frame, if it is a message of the handshake. 1 = the keys are in
static int supplicant()
	{
	const TUint8* p = up.iLast + 32;
	TUint8 f[300], kd[64], nonce[32];
	if (up.iLastLen < 32 + 99 || memcmp(up.iLast + 24, KEapol, 8) != 0)
		return 0;
	const int info = p[5] << 8 | p[6], len = up.iLastLen - 32, h = head(f, 0x08, 0x01);
	memcpy(nonce, p + 17, 32);
	TUint64 replay = 0;
	for (int i = 0; i < 8; ++i) replay = replay << 8 | p[9 + i];
	memcpy(f + h, KEapol, 8);
	if (info == 0x008a)
		{
		for (int i = 0; i < 32; ++i) up.iSNonce[i] = rand();
		derive(up.iPmk, KBssid, chip_mac, nonce, up.iSNonce, up.iPtk);
		const int n = key_message(f + h + 8, 0x010a, replay, up.iSNonce, KRsn, 22, up.iPtk);
		up.iLastLen = 0;
		up.iStep = 2;
		send_plain(f, h + 8 + n);
		return 0;
		}
	if (info != 0x13ca || !mic_good(p, len, up.iPtk) || t_unwrap(up.iPtk + 16, p + 99, 56, kd) != 0)
		{
		up.iStep = -1;
		return 0;
		}
	check(memcmp(kd, KRsn, 22) == 0 && kd[22] == 0xdd && kd[28] == 1, "the handshake's third message");
	memcpy(up.iGtk, kd + 30, 16);
	up.iLastLen = 0;
	const int n = key_message(f + h + 8, 0x030a, replay, 0, 0, 0, up.iPtk);
	const int open = up.iOpen;
	send_plain(f, h + 8 + n);
	until([&] { return up.iOpen <= open; }, 20);			// the keys only when the fourth message is out
	up.iStep = 4;
	return add_pair_key(up.iPtk + 32) == KSuccess && add_group_key(up.iGtk, 1) == KSuccess;
	}

// 0 = connected; else the step that failed: 1 join, 2 authentication, 3 association, 4 beacon, 5 handshake
static int connect()
	{
	const int err = up.iIndications[EError];
	if (join() != KSuccess)
		return 1;
	up.iLastLen = 0;
	int b = up.iAuth;
	send_auth();
	if (!until([&] { return up.iAuth > b || up.iIndications[EError] > err; }, 1) || up.iAuth == b || up.iAuthStatus)
		return 2;
	b = up.iAssoc;
	send_assoc();
	if (!until([&] { return up.iAssoc > b || up.iIndications[EError] > err; }, 1) || up.iAssoc == b || up.iAssocStatus)
		return 3;
	b = up.iBeacons;
	if (!until([&] { return up.iBeacons > b || up.iIndications[EError] > err; }, 1) || up.iBeacons == b)
		return 4;
	if (COMMAND(ESetBssParametersResponse, SetBssParameters(1, 1)) != KSuccess)
		return 4;
	up.iStep = 0;
	const int d = up.iDeauth;
	TBool in = EFalse;
	until([&] { return (in = supplicant()) || up.iDeauth > d || up.iStep < 0 || up.iIndications[EError] > err; }, 5);
	return in ? 0 : 5;
	}

static TBool echo(const char* text, TBool qos = EFalse, int len = 0)
	{
	const int b = up.iData;
	return send_data(text, qos, len) == KSuccessXfer && until([&] { return up.iData > b; }, 2) && got(text) && up.iDataFlags == KEncryptAes;
	}

static TStatus initialize() { return COMMAND(EInitializeResponse, Initialize(0, 0)); }

// After an error: what the engine does, and then everything has to work again
static void start_over(const char* what)
	{
	printf("--- again after: %s\n", what);
	check(up.iOpen == 0, "no frame is lost in the chip");
	const int mic = chip_do.keep_mic;
	memset(&chip_do, 0, sizeof(chip_do));
	chip_do.keep_mic = mic;
	memset(up.iIndications, 0, sizeof(up.iIndications));
	COMMAND(EReleaseResponse, Release(EFalse));
	check(initialize() == KSuccess, "the chip starts again");
	ap.qh = ap.qt;
	check(connect() == 0 && echo("after the error"), "and connects again");
	check(COMMAND(EResetResponse, Reset()) == KSuccess, "and leaves");
	}

static void chapter(const char* s) { printf("=== %s\n", s); }
static void expect_error(const char* what, int seconds)
	{
	check(until([&] { return up.iIndications[EError] > 0; }, seconds), what);
	check(up.iOpen == 0, "every frame has come back");
	check(!a64wlan_is_up(), "the chip is down");
	check(COMMAND(EResetResponse, Reset()) == KSuccess, "Reset is answered by a chip that is down");
	}

int main(int argc, char** argv)
	{
	const TBool keep_mic = argc > 1 && strcmp(argv[1], "mic") == 0;
	if (chip_firmware(0) != 0)
		return 2;
	chapter(keep_mic ? "firmware that leaves the MIC" : "firmware that takes the MIC off");
	t_selftest();
	chip_power();
	chip_sends = air_hears;
	chip_scanning = air_scan;
	check(phe_iwm_attach(0x095a8086, chip_regs, sizeof(chip_regs)) == 0, "attach");
	check(a64wlan_probe() == 0 && a64wlan_is_probed(), "probe");

	A64WlanPddInstall();
	DBase* channel = 0;
	check(TheHostPdd && TheHostPdd->Create(channel, 1, 0, TVersion(1, 0, 0)) == KErrNone, "the physical device");
	MWlanPddIface* iface = static_cast<MWlanPddIface*>(channel);
	check(iface->Attach(up, up), "attached to the stack");
	up.iWha = &iface->Extract();
	up.iWha->Attach(up);

	t_pmk(KPassword, KSsid, ap.pmk);
	t_pmk(KPassword, KSsid, up.iPmk);
	for (int i = 0; i < 16; ++i) ap.gtk[i] = 0x30 + i;
	ap.on = ap.beacons = ap.answers = ETrue;
	chip_do.keep_mic = keep_mic;

	chapter("start");
	check(initialize() == KSuccess, "Initialize");
	check(COMMAND(EReadMIBResponse, ReadMib(KMibDot11StationId)) == KSuccess && memcmp(up.iMib, chip_mac, 6) == 0, "the station's address");
	SbeaconLostCount lost = { 10 };
	check(up.iWha->WriteMib(KMibBeaconLostCount, sizeof(lost), &lost, EFalse) == KSuccess, "WriteMib");

	chapter("scans");
	check(scan("", 11) == KSuccess && up.iBeacons > 0, "a scan finds the base station");
	check(chip.scan_channels == 11 && chip.scan_directed == 0, "on the channels that were asked for");
	check(scan(KSsid, 3) == KSuccess && chip.scan_channels == 3 && chip.scan_directed == (int)strlen(KSsid), "three channels, by name");
	check(scan(KSsid, 11) == KSuccess && up.iProbeResponses > 0, "an answer to the name");
	for (int i = 0; i < 20; ++i)
		{
		const int done = up.iCompletes[EScanComplete];
		scan("", 11, EFalse);
		wait_ms(i);
		check(COMMAND(EStopScanResponse, StopScan()) == KSuccess, "StopScan");
		check(until([&] { return up.iCompletes[EScanComplete] > done; }, 1) && up.iCompletes[EScanComplete] == done + 1, "a stopped scan ends once");
		}
	check(scan("", 11) == KSuccess, "a scan after stopped ones");

	chapter("connect, talk, leave");
	check(connect() == 0, "connected");
	check(until([&] { return chip.assoc && (chip.aid & 0x3fff) == 1; }, 1), "the firmware knows that");
	check(until([&] { return chip.dtim == 300; }, 1), "and the base station's DTIM period");
	check(chip.key && memcmp(chip.key_value, ap.ptk + 32, 16) == 0, "the chip has the key");
	check(echo("hello"), "a frame there and back, encrypted");
	check(echo("with a priority", ETrue), "one with a priority");
	check(echo("a long one", EFalse, 1500), "one of 1500 bytes");
	for (int i = 0; i < 400; ++i)
		if (!echo("many")) { check(0, "400 frames"); break; }
	check(ap.bad_data == 0 && up.iFailed == 0, "none was damaged, each was acknowledged");

	chapter("frames to a group; the standard's CCMP vector");
		{
		const TUint8 text[] = "\xaa\xaa\3\0\0\0\x08\0to all";
		int b = up.iGroup;
		ap_data(text, 14, ETrue, ETrue);
		check(until([&] { return up.iGroup > b; }, 1) && got("to all") && up.iDataFlags == KEncryptAes, "a frame to all");
		b = up.iGroup;
		--ap.gtk_pn;
		ap_data(text, 14, ETrue, ETrue);
		wait_ms(50);
		check(up.iGroup == b, "a repeated one is dropped");
		ap_data(text, 14, ETrue, ETrue);
		ap.q[(ap.qt - 1) % 64].f[36] ^= 1;
		wait_ms(50);
		check(up.iGroup == b, "a forged one is dropped");
		ap_data(text, 14, EFalse, ETrue);
		wait_ms(50);
		// (an unencrypted one is the stack's to drop: it sees KEncryptNone)
		check(up.iGroup == b && ap.gtk_pn ? 1 : up.iDataFlags == KEncryptNone, "one without encryption is marked so");
		b = up.iGroup;
		TUint8 f[64], tk[16];
		t_hex("c97c1f67ce371185514a8a19f2bdd52f", tk);
		t_hex("0848c32c0fd2e128a57c5030f1844408abaea5b8fcba80330ce70020769703b5f3d0a2fe9a3dbf2342a643e43246e80c3c04d01978"
		    "45ce0b16f97623", f);
		check(add_group_key(tk, 0) == KSuccess, "the vector's key");
		ap_send(f, 60);
		check(until([&] { return up.iGroup > b; }, 1) && up.iLastLen == 44, "the vector arrives");
		t_hex("f8ba1a55d02f85ae967bb62fb6cda8eb7e78a050", f);
		check(memcmp(up.iLast + 24, f, 20) == 0, "and is what the standard says");
		check(add_group_key(up.iGtk, 1) == KSuccess, "the network's key again");
		}
	check(ap.data > 0 && echo("still here"), "the pair's key is not touched by that");
		{
		const int b = up.iData;
		const TUint8 text[] = "\xaa\xaa\3\0\0\0\x08\0old";
		--ap.tx_pn;
		ap_data(text, 11, ETrue);
		wait_ms(50);
		check(up.iData == b, "a repeated frame for us is dropped");
		ap_data(text, 11, ETrue);
		ap.q[(ap.qt - 1) % 64].f[34] ^= 1;
		wait_ms(50);
		check(up.iData == b, "a forged one for us is dropped");
		}

	chapter("a scan while connected");
		{
		const int b = up.iData, done = up.iCompletes[EScanComplete];
		scan("", 11, EFalse);
		check(chip.mac && chip.sta, "the connection stays");
		check(echo("during the scan"), "frames during the scan");
		check(until([&] { return up.iCompletes[EScanComplete] > done; }, 5) && up.iCompleteStatus == KSuccess, "it ends");
		check(up.iData > b && echo("after the scan"), "frames after it");
		}
	send_leave();
	check(until([&] { return up.iOpen == 0; }, 1) && ap.leaves == 1, "the goodbye arrives");
	check(COMMAND(EResetResponse, Reset()) == KSuccess, "Reset");
	check(!chip.mac && !chip.sta && !chip.bound && !chip.key, "the firmware has forgotten the base station");
	check(scan("", 11) == KSuccess, "a scan after leaving");
	for (int i = 0; i < 20; ++i)
		{
		const int r = connect();
		if (r || !echo("round") || COMMAND(EResetResponse, Reset()) != KSuccess) { printf("round %d: %d\n", i, r); check(0, "20 times in and out"); break; }
		}

	chapter("refused");
	ap.auth_status = 1;
	check(connect() == 2 && up.iAuthStatus == 1, "no authentication: the stack sees the reason");
	COMMAND(EResetResponse, Reset());
	ap.auth_status = 0;
	ap.assoc_status = 17;
	check(connect() == 3 && up.iAssocStatus == 17, "no association: the stack sees the reason");
	check(!chip.assoc, "the firmware is not told that there is one");
	COMMAND(EResetResponse, Reset());
	ap.assoc_status = 0;
	ap.answers = EFalse;
	check(connect() == 2 && up.iLastSent == KSuccess, "no answer: the frame was acknowledged, the stack's own time runs out");
	COMMAND(EResetResponse, Reset());
	ap.answers = ETrue;
	ap.on = EFalse;
	check(connect() == 2 && up.iLastSent == KErrorRetryExceeded, "nobody there: the frame was not acknowledged");
	COMMAND(EResetResponse, Reset());
	ap.on = ETrue;

	chapter("the wrong password");
	t_pmk("another password", KSsid, up.iPmk);
		{
		const int d = up.iDeauth;
		check(connect() == 5 && up.iDeauth == d + 1 && up.iReason == 15 && ap.bad_mic == 1, "the base station ends it, the stack sees why");
		check(!chip.key, "no key was set");
		}
	COMMAND(EResetResponse, Reset());
	t_pmk(KPassword, KSsid, up.iPmk);
	check(connect() == 0 && echo("now the right one"), "the right one works");
	COMMAND(EResetResponse, Reset());
	again = ETrue;
	check(connect() == 0 && ap.reassocs == 1 && chip.assoc && echo("back again"), "a reassociation works as well");
	again = EFalse;

	chapter("lost beacons");
	wait_ms(1000);
	check(up.iIndications[EBssLost] == 0, "none while it is there");
	ap.beacons = EFalse;
		{
		const TUint64 t = now;
		check(until([&] { return up.iIndications[EBssLost] > 0; }, 10), "a silent base station is reported");
		printf("after %u ms\n", (unsigned)((now - t) / 1000));
		wait_ms(5000);
		check(up.iIndications[EBssLost] == 1, "once");
		ap.beacons = ETrue;
		check(until([&] { return up.iIndications[EBSSRegained] == 1; }, 2), "and when it is back");
		ap.beacons = EFalse;
		wait_ms(1000);
		chip_misses_beacons(11);
		check(until([&] { return up.iIndications[EBssLost] == 2; }, 1), "the firmware's count is heard");
		ap.beacons = ETrue;
		check(until([&] { return up.iIndications[EBSSRegained] == 2; }, 2) && echo("back"), "back again");
		ap.on = EFalse;
		check(until([&] { return up.iIndications[EBssLost] == 3; }, 10), "a base station that is gone");
		send_data("into the void");
		check(until([&] { return up.iOpen == 0; }, 1) && up.iLastSent == KErrorRetryExceeded, "a frame to it is not acknowledged");
		check(COMMAND(EResetResponse, Reset()) == KSuccess && up.iIndications[EError] == 0, "leaving it is no error");
		ap.on = ETrue;
		}

	chapter("sent away in the middle of sending");
	check(connect() == 0, "connected");
		{
		chip_do.swallow = 1;
		const int d = up.iDeauth;
		for (int i = 0; i < 12; ++i)
			check(send_data("one of twelve") == KSuccessXfer, "twelve frames");
		wait_ms(5);
		ap_deauth(7);
		check(until([&] { return up.iDeauth > d; }, 1) && up.iReason == 7 && up.iOpen == 12, "the stack sees it, twelve frames are on their way");
		const int f = up.iFailed;
		check(COMMAND(EResetResponse, Reset()) == KSuccess, "Reset with frames under way");
		check(up.iOpen == 0 && up.iFailed == f + 12, "all twelve have come back as not sent");
		chip_do.swallow = 0;
		check(connect() == 0 && echo("again"), "connected again");
		}

	chapter("a full queue");
		{
		chip_do.swallow = 1;
		int n = 0;
		TStatus s;
		while ((s = send_data("fill")) == KSuccessXfer && n < 100)
			++n;
		check(s == KQueueFull && n == 16, "the stack is told that the queue is full");
		wait_ms(100);
		check(up.iOpen == 16, "nothing comes back yet");
		int k = 0, r = 0;
		TUint8 f[60];
		head(f, 0x08, 0x01);
		memcpy(f + 24, KIp, 8);
		for (; k < 1000 && (r = a64wlan_tx(f, 60, 0, 0, A64WLAN_SEC_NONE)) == 0; ++k)
			if (k % 8 == 0)
				wait_ms(1);
		printf("the chip core takes %d frames more, then %d\n", k, r);
		check(r == -28 && k > 200 && k < 300, "the chip's own queue fills up too");
		const TUint done = a64wlan_tx_done_count();
		check(COMMAND(EResetResponse, Reset()) == KSuccess && up.iOpen == 0, "Reset empties it");
		check((int)(a64wlan_tx_done_count() - done) == k + 16, "every frame has come back");
		chip_do.swallow = 0;
		ap.bad_data = 0;
		check(connect() == 0 && echo("room again"), "and it goes on");
		}

	chapter("a frame that is never reported");
	chip_do.swallow = 1;
	send_data("lost");
	expect_error("the chip is given up", 20);
	start_over("a lost frame");

	chapter("firmware that stops answering");
	static const char* const KWhere[] = { "idle", "scanning", "before a scan", "before a join", "before the association", "connected, sending",
		"connected, leaving", "connected, a key", "connected, a scan", "a scan being stopped" };
	for (int w = 0; w < 10; ++w)
		{
		printf("--- %s\n", KWhere[w]);
		if (w >= 5 && w <= 8)
			check(connect() == 0, "connected");
		if (w == 4)
			{
			check(join() == KSuccess, "joined");
			send_auth();
			wait_ms(20);
			}
		if (w == 1 || w == 9)
			{
			chip_do.endless_scan = 1;
			scan("", 11, EFalse);
			wait_ms(5);
			}
		chip_do.mute = 1;
		const TUint64 t = now;
		switch (w)
			{
		case 0: case 1: break;
		case 2: scan("", 11); break;
		case 3: check(join() == KFailed, "a join that fails says so"); break;
		case 4: send_assoc(); break;
		case 5: send_data("?"); break;
		case 6: COMMAND(EResetResponse, Reset()); break;
		case 7: check(add_pair_key(up.iPtk + 32) == KFailed, "a key that did not go in says so"); break;
		case 8: scan("", 11); break;
		case 9: COMMAND(EStopScanResponse, StopScan()); break;
			}
		if (w == 0)
			{
			wait_ms(3000);
			check(up.iIndications[EError] == 0, "nobody has asked it anything");
			check(scan("", 11) != KSuccess, "the next one who does gets an error");
			}
		expect_error("the error comes up", 20);
		printf("after %u ms\n", (unsigned)((now - t) / 1000));
		start_over(KWhere[w]);
		}

	chapter("a scan that never ends");
	chip_do.endless_scan = 1;
	check(scan("", 11) == KFailed, "it is given up");
	expect_error("as an error", 1);
	start_over("an endless scan");

	chapter("the firmware reports a fault of its own");
	check(connect() == 0, "connected");
	send_data("x");
	chip_fault();
	expect_error("the error comes up", 2);
	chip_do.mute = 1;
	check(initialize() == KFailed, "a start without an answer fails");
	start_over("a fault");
	chip_do.refuse_sta = 1;
	check(join() == KFailed, "a station the firmware refuses");
	expect_error("is an error", 2);
	start_over("a refused station");

	const TBool crash = argc > 1 && strcmp(argv[argc - 1], "crash") == 0;
	if (crash)
		{
		chapter("the kernel crashes in the middle of it all");
		check(connect() == 0, "connected");
		for (int i = 0; i < 8; ++i)
			send_data("x");
		wait_ms(1);
		ap_data(KIp, 8, EFalse);
		phe_iwm_crash();
		const int before = chip_dma;
		TUint8 f[300];
		for (int i = 0; i < 1000; ++i)
			{
			phe_iwm_wait_us(1000);				// (nobody runs the driver any more)
			air();
			chip_hears(f, ap_beacon(f, EFalse), KChannel, -50);
			}
		check(chip_dma == before && !chip.running, "the chip does not touch memory again");
		printf("sta_test (crash): %d checks, %d failed\n", checks, failures);
		return failures != 0;
		}

	chapter("a report that makes no sense");
	check(connect() == 0, "connected");
	chip_do.swallow = 1;
	send_data("x");
	wait_ms(5);
	chip_nonsense();
	expect_error("the driver gives up, the stack is told", 2);
	check(initialize() == KFailed, "it is not entered again before a restart");
	check(scan("", 11) != KSuccess, "nothing hangs on it");

	printf("sta_test%s: %d checks, %d failed; %d frames sent, %d starts of the firmware\n", keep_mic ? " (mic)" : "", checks, failures, chip.sent, chip.starts);
	return failures != 0;
	}
