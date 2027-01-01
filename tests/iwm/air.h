// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// air.h -- the air of the WiFi tests: a base station with an invented network and an invented password (WPA2, AES). Included by sta_test.cpp, a program
// of the build machine, and by ekern/pretend.cpp, which is the same in the kernel.
#ifndef AIR_H
#define AIR_H
#include "chip.h"

static const char KSsid[] = "Invented Net";
static const char KPassword[] = "not a real password";
static const TUint8 KBssid[6] = { 0x50, 0x30, 0xf1, 0x84, 0x44, 0x08 };		// the sender in the standard's CCMP vector
static const int KChannel = 6;
static const TUint8 KRsn[22] = { 48, 20, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 4, 1, 0, 0, 0x0f, 0xac, 2, 0, 0 };
static const TUint8 KEapol[8] = { 0xaa, 0xaa, 3, 0, 0, 0, 0x88, 0x8e };
static const TUint8 KIp[8] = { 0xaa, 0xaa, 3, 0, 0, 0, 8, 0 };

static void put16(TUint8* p, int v) { p[0] = v >> 8; p[1] = v; }

// ---------------------------------------------------------------- an EAPOL-Key message (IEEE 802.11, 12.7.2); p = its first byte
static int key_message(TUint8* p, int info, TUint64 replay, const TUint8* nonce, const TUint8* data, int n, const TUint8* kck)
	{
	memset(p, 0, 99 + n);
	p[0] = 2; p[1] = 3;
	put16(p + 2, 95 + n);
	p[4] = 2;
	put16(p + 5, info);
	put16(p + 7, info & 0x80 ? 16 : 0);
	for (int i = 0; i < 8; ++i) p[9 + i] = replay >> (8 * (7 - i));
	if (nonce) memcpy(p + 17, nonce, 32);
	put16(p + 97, n);
	if (n) memcpy(p + 99, data, n);
	if (kck)
		{
		TUint8 h[20];
		t_hmac(kck, 16, p, 99 + n, h);
		memcpy(p + 81, h, 16);
		}
	return 99 + n;
	}

static TBool mic_good(const TUint8* p, int len, const TUint8* kck)
	{
	static TUint8 b[512], h[20];
	memcpy(b, p, len);
	memset(b + 81, 0, 16);
	t_hmac(kck, 16, b, len, h);
	return memcmp(h, p + 81, 16) == 0;
	}

static void derive(const TUint8* pmk, const TUint8* a, const TUint8* s, const TUint8* an, const TUint8* sn, TUint8 ptk[48])
	{
	TUint8 d[76];
	const TBool first = memcmp(a, s, 6) < 0, nfirst = memcmp(an, sn, 32) < 0;
	memcpy(d, first ? a : s, 6);
	memcpy(d + 6, first ? s : a, 6);
	memcpy(d + 12, nfirst ? an : sn, 32);
	memcpy(d + 44, nfirst ? sn : an, 32);
	t_prf(pmk, 32, "Pairwise key expansion", d, 76, ptk, 48);
	}

// ---------------------------------------------------------------- the base station
static struct TAir
	{
	TBool on, beacons, answers;
	TBool sulks;							// no answer any more once it has refused a password
	int auth_status, assoc_status;
	TUint8 pmk[32], gtk[16], anonce[32], ptk[48];
	TBool have_ptk, open;					// open = the handshake is done: data passes
	TUint64 tx_pn, rx_pn, gtk_pn, replay;
	int auths, assocs, reassocs, leaves, bad_mic, data, bad_data, probes;
	TUint64 next_beacon;
	int seq;
	struct { TUint8 f[2400]; int len; TUint64 at; } q[64];
	int qh, qt;
	} ap;

static void ap_send(const TUint8* f, int len)
	{
	check(ap.qt - ap.qh < 64, "room for an answer");
	memcpy(ap.q[ap.qt % 64].f, f, len);
	ap.q[ap.qt % 64].len = len;
	ap.q[ap.qt++ % 64].at = now + 1000;
	}

static int ap_head(TUint8* f, int fc0, int fc1, const TUint8* to)
	{
	memset(f, 0, 24);
	f[0] = fc0; f[1] = fc1;
	memcpy(f + 4, to, 6);
	memcpy(f + 10, KBssid, 6);
	memcpy(f + 16, KBssid, 6);
	f[22] = ap.seq << 4; f[23] = ap.seq >> 4;
	++ap.seq;
	return 24;
	}

static const TUint8 KAll[6] = { 255, 255, 255, 255, 255, 255 };
static int ap_beacon(TUint8* f, TBool probe)
	{
	int n = ap_head(f, probe ? 0x50 : 0x80, 0, probe ? chip_mac : KAll);
	for (int i = 0; i < 8; ++i) f[n++] = now >> (8 * i);
	f[n++] = 100; f[n++] = 0;
	f[n++] = 0x31; f[n++] = 0x04;				// ESS, privacy, short preamble, short slots
	f[n++] = 0; f[n++] = sizeof(KSsid) - 1; memcpy(f + n, KSsid, sizeof(KSsid) - 1); n += sizeof(KSsid) - 1;
	const TUint8 rest[] = { 1, 8, 0x82, 0x84, 0x8b, 0x96, 12, 18, 24, 36, 3, 1, KChannel, 5, 4, (TUint8)(ap.seq % 3), 3, 0, 0, 42, 1, 0, 50, 4, 48, 72, 96, 108 };
	memcpy(f + n, rest, sizeof(rest)); n += sizeof(rest);
	memcpy(f + n, KRsn, sizeof(KRsn)); n += sizeof(KRsn);
	return n;
	}

static void ap_data(const TUint8* payload, int n, TBool protect, TBool group = EFalse)
	{
	static TUint8 f[2400], out[2400];
	const int h = ap_head(f, 0x08, 0x02, group ? KAll : chip_mac);
	memcpy(f + h, payload, n);
	if (!protect)
		ap_send(f, h + n);
	else
		{
		const int l = group ? t_ccmp_seal(ap.gtk, ++ap.gtk_pn, 1, f, h, h + n, out) : t_ccmp_seal(ap.ptk + 32, ++ap.tx_pn, 0, f, h, h + n, out);
		ap_send(out, l);
		}
	}

static void ap_message1()
	{
	TUint8 b[200];
	memcpy(b, KEapol, 8);
	for (int i = 0; i < 32; ++i) ap.anonce[i] = rand();
	const int n = key_message(b + 8, 0x008a, ++ap.replay, ap.anonce, 0, 0, 0);
	ap.have_ptk = EFalse;
	ap_data(b, 8 + n, EFalse);
	}

static void ap_deauth(int reason)
	{
	TUint8 f[26];
	const int h = ap_head(f, 0xc0, 0, chip_mac);
	f[h] = reason; f[h + 1] = 0;
	ap_send(f, 26);
	}

static void ap_eapol(const TUint8* p, int len)
	{
	const int info = p[5] << 8 | p[6];
	static TUint8 b[300], kd[48], w[64];
	if (!ap.have_ptk)
		{
		derive(ap.pmk, KBssid, chip_mac, ap.anonce, p + 17, ap.ptk);
		if (!mic_good(p, len, ap.ptk))
			{
			++ap.bad_mic;
			ap_deauth(15);					// "4-way handshake timeout"
			return;
			}
		ap.have_ptk = ETrue;
		ap.tx_pn = ap.rx_pn = 0;
		check(info == 0x010a && (p[97] << 8 | p[98]) == 22 && memcmp(p + 99, KRsn, 22) == 0, "the handshake's second message");
		memcpy(kd, KRsn, 22);
		const TUint8 kde[8] = { 0xdd, 22, 0, 0x0f, 0xac, 1, 1, 0 };
		memcpy(kd + 22, kde, 8);
		memcpy(kd + 30, ap.gtk, 16);
		kd[46] = 0xdd; kd[47] = 0;
		t_wrap(ap.ptk + 16, kd, 48, w);
		memcpy(b, KEapol, 8);
		const int n = key_message(b + 8, 0x13ca, ++ap.replay, ap.anonce, w, 56, ap.ptk);
		ap_data(b, 8 + n, EFalse);
		return;
		}
	check(info == 0x030a && mic_good(p, len, ap.ptk), "the handshake's fourth message");
	ap.open = ETrue;
	}

// What is behind the base station: it gets the decrypted frame (header aHdr, length aLen) and answers with ap_data(). 0 = every frame comes back
static void (*ap_network)(const TUint8* aFrame, int aHdr, int aLen);

// the chip has sent a frame; 1 = acknowledged
static int air_hears(const uint8_t* f, int len, int encrypted)
	{
	static TUint8 plain[2400];
	if (f[0] == 0x40)
		++ap.probes;
	if (!ap.on || memcmp(f + 4, KBssid, 6) != 0)
		return 0;
	check(memcmp(f + 10, chip_mac, 6) == 0, "a frame has our address");
	TUint8 b[200];
	const int type = f[0] & 0xfc;
	if (type == 0xb0)
		{
		++ap.auths;
		check(len == 30 && f[24] == 0 && f[26] == 1, "an authentication request");
		if (!ap.answers || (ap.sulks && ap.bad_mic))
			return 1;
		const int h = ap_head(b, 0xb0, 0, chip_mac);
		const TUint8 body[6] = { 0, 0, 2, 0, (TUint8)ap.auth_status, 0 };
		memcpy(b + h, body, 6);
		ap_send(b, h + 6);
		}
	else if (type == 0x00 || type == 0x20)			// the stack comes with a reassociation when it was here before
		{
		++(type ? ap.reassocs : ap.assocs);
		if (type)
			check(len > 34 && memcmp(f + 28, KBssid, 6) == 0 && f[34] == 0, "a reassociation names the base station it was with");
		ap.open = ap.have_ptk = EFalse;
		if (!ap.answers)
			return 1;
		const int h = ap_head(b, type + 0x10, 0, chip_mac);
		const TUint8 body[] = { 0x31, 4, (TUint8)ap.assoc_status, 0, 1, 0xc0, 1, 8, 0x82, 0x84, 0x8b, 0x96, 12, 18, 24, 36, 50, 4, 48, 72, 96, 108,
			0xdd, 24, 0, 0x50, 0xf2, 2, 1, 1, 0, 0, 3, 0xa4, 0, 0, 0x27, 0xa4, 0, 0, 0x42, 0x43, 0x5e, 0, 0x62, 0x32, 0x2f, 0 };
		memcpy(b + h, body, sizeof(body));
		ap_send(b, h + sizeof(body));
		if (!ap.assoc_status)
			ap_message1();
		}
	else if (type == 0xa0 || type == 0xc0)
		{
		++ap.leaves;
		ap.open = EFalse;
		}
	else if ((f[0] & 0x0c) == 0x08)
		{
		const int h = f[0] & 0x80 ? 26 : 24;
		if (encrypted)
			{
			uint64_t pn;
			const int n = ap.have_ptk ? t_ccmp_open(ap.ptk + 32, f, h, len, plain, &pn) : -1;
			if (n < 0 || pn <= ap.rx_pn)
				{
				++ap.bad_data;
				return 1;
				}
			ap.rx_pn = pn;
			++ap.data;
			if (ap.open && ap.answers && ap_network)
				ap_network(plain, h, n);
			else if (ap.open && ap.answers)				// an echo
				ap_data(plain + h, n - h, ETrue);
			}
		else if (memcmp(f + h, KEapol, 8) == 0)
			{
			if (ap.answers)
				ap_eapol(f + h + 8, len - h - 8);
			}
		else
			++ap.bad_data;
		}
	return 1;
	}

// time has moved on
static void air()
	{
	TUint8 f[300];
	if (ap.on && ap.beacons && now >= ap.next_beacon)
		{
		ap.next_beacon = now + 102400;
		if (chip.running && chip.mac && chip.channel == KChannel)
			chip_hears(f, ap_beacon(f, EFalse), KChannel, -50);
		}
	while (ap.qh < ap.qt && ap.q[ap.qh % 64].at <= now)
		{
		chip_hears(ap.q[ap.qh % 64].f, ap.q[ap.qh % 64].len, KChannel, -50);
		++ap.qh;
		}
	}

static int ScanSeen;
static TUint64 ScanNext;
static void air_scan()
	{
	TUint8 f[300];
	TBool on = EFalse;
	if (ScanSeen != chip.scans)
		{
		ScanSeen = chip.scans;
		ScanNext = now + 2000;
		}
	for (int i = 0; i < chip.scan_channels && i < 64; ++i)
		on |= chip.scan_list[i] == KChannel;
	if (ap.on && on && now >= ScanNext)
		{
		ScanNext = now + 3000;
		chip_hears(f, ap_beacon(f, chip.scan_directed > 0), KChannel, -50);
		}
	}

#endif
