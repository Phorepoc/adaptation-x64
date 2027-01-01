/* Copyright The Phorepoc Authors
 * SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later */

/* crypt.c -- what a base station and a supplicant compute (SHA-1, PBKDF2, the key hierarchy, AES, key wrap, CCMP), written for the tests after the
 * standards and apart from the driver's code, and checked with the vectors those standards print. Slow, for tests only. */
#ifdef CHIP_IN_KERNEL
#include "ekern/chipk.h"
#else
#include <stdio.h>
#include <string.h>
#endif
#include "chip.h"

static uint32_t rol(uint32_t v, int n) { return v << n | v >> (32 - n); }

/* --- SHA-1 (FIPS 180-4) */
static void
sha1_block(uint32_t h[5], const uint8_t *p)
{
	uint32_t w[80], a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f, k, t;
	int i;

	for (i = 0; i < 16; i++)
		w[i] = (uint32_t)p[4 * i] << 24 | p[4 * i + 1] << 16 | p[4 * i + 2] << 8 | p[4 * i + 3];
	for (; i < 80; i++)
		w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
	for (i = 0; i < 80; i++) {
		if (i < 20)
			f = (b & c) | (~b & d), k = 0x5a827999;
		else if (i < 40)
			f = b ^ c ^ d, k = 0x6ed9eba1;
		else if (i < 60)
			f = (b & c) | (b & d) | (c & d), k = 0x8f1bbcdc;
		else
			f = b ^ c ^ d, k = 0xca62c1d6;
		t = rol(a, 5) + f + e + k + w[i];
		e = d, d = c, c = rol(b, 30), b = a, a = t;
	}
	h[0] += a, h[1] += b, h[2] += c, h[3] += d, h[4] += e;
}

void
t_sha1(const uint8_t *p, int n, uint8_t out[20])
{
	uint32_t h[5] = { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0 };
	uint8_t last[128] = { 0 };
	const uint64_t bits = (uint64_t)n * 8;
	int i, m;

	for (; n >= 64; n -= 64, p += 64)
		sha1_block(h, p);
	memcpy(last, p, n);
	last[n] = 0x80;
	m = n < 56 ? 64 : 128;
	for (i = 0; i < 8; i++)
		last[m - 1 - i] = bits >> (8 * i);
	sha1_block(h, last);
	if (m == 128)
		sha1_block(h, last + 64);
	for (i = 0; i < 20; i++)
		out[i] = h[i / 4] >> (24 - 8 * (i % 4));
}

void
t_hmac(const uint8_t *key, int klen, const uint8_t *p, int n, uint8_t out[20])
{
	uint8_t in[64 + 2048], o[64 + 20];
	int i;

	memset(in, 0, 64);
	memcpy(in, key, klen);
	memcpy(o, in, 64);
	for (i = 0; i < 64; i++)
		in[i] ^= 0x36, o[i] ^= 0x5c;
	memcpy(in + 64, p, n);
	t_sha1(in, 64 + n, o + 64);
	t_sha1(o, sizeof(o), out);
}

void
t_pmk(const char *password, const char *ssid, uint8_t pmk[32])
{
	uint8_t u[20], t[20], s[64];
	int b, i, k;

	for (b = 0; b < 2; b++) {
		k = strlen(ssid);
		memcpy(s, ssid, k);
		s[k] = s[k + 1] = s[k + 2] = 0;
		s[k + 3] = b + 1;
		t_hmac((const uint8_t *)password, strlen(password), s, k + 4, u);
		memcpy(t, u, 20);
		for (i = 1; i < 4096; i++) {
			t_hmac((const uint8_t *)password, strlen(password), u, 20, u);
			for (k = 0; k < 20; k++)
				t[k] ^= u[k];
		}
		memcpy(pmk + 20 * b, t, b ? 12 : 20);
	}
}

void
t_prf(const uint8_t *key, int klen, const char *label, const uint8_t *data, int dlen, uint8_t *out, int n)
{
	uint8_t in[256], h[20];
	const int l = strlen(label);
	int i;

	memcpy(in, label, l + 1);				/* with the zero byte */
	memcpy(in + l + 1, data, dlen);
	for (i = 0; n > 0; i++, out += 20, n -= 20) {
		in[l + 1 + dlen] = i;
		t_hmac(key, klen, in, l + 2 + dlen, h);
		memcpy(out, h, n < 20 ? n : 20);
	}
}

/* --- AES-128 (FIPS 197), with the S-box computed */
static uint8_t sbox[256], unbox[256];

static uint8_t mul(uint8_t a, uint8_t b) { uint8_t r = 0; for (; b; b >>= 1, a = a << 1 ^ (a & 0x80 ? 0x1b : 0)) if (b & 1) r ^= a; return r; }

static void
boxes(void)
{
	int i, k;

	if (sbox[0])
		return;
	for (i = 0; i < 256; i++) {
		uint8_t v = 1, s;
		for (k = 0; k < 254; k++)			/* i^254 = 1/i */
			v = mul(v, i);
		s = v ^ (uint8_t)(v << 1 | v >> 7) ^ (uint8_t)(v << 2 | v >> 6) ^ (uint8_t)(v << 3 | v >> 5) ^ (uint8_t)(v << 4 | v >> 4) ^ 0x63;
		sbox[i] = s;
		unbox[s] = i;
	}
}

static void
expand(const uint8_t key[16], uint8_t w[176])
{
	uint8_t rc = 1, t[4], a;
	int i, k;

	boxes();
	memcpy(w, key, 16);
	for (i = 16; i < 176; i += 4) {
		memcpy(t, w + i - 4, 4);
		if (i % 16 == 0) {
			a = t[0], t[0] = sbox[t[1]] ^ rc, t[1] = sbox[t[2]], t[2] = sbox[t[3]], t[3] = sbox[a];
			rc = mul(rc, 2);
		}
		for (k = 0; k < 4; k++)
			w[i + k] = w[i + k - 16] ^ t[k];
	}
}

void
t_aes(const uint8_t key[16], const uint8_t in[16], uint8_t out[16])
{
	uint8_t w[176], s[16], t[16];
	int r, i, c;

	expand(key, w);
	for (i = 0; i < 16; i++)
		s[i] = in[i] ^ w[i];
	for (r = 1; r <= 10; r++) {
		for (i = 0; i < 16; i++)
			t[i] = sbox[s[(i + 4 * (i % 4)) % 16]];
		for (c = 0; c < 16; c += 4)
			for (i = 0; i < 4; i++)
				s[c + i] = (r == 10 ? t[c + i] : mul(t[c + i], 2) ^ mul(t[c + (i + 1) % 4], 3) ^ t[c + (i + 2) % 4] ^ t[c + (i + 3) % 4]) ^
				    w[16 * r + c + i];
	}
	memcpy(out, s, 16);
}

void
t_unaes(const uint8_t key[16], const uint8_t in[16], uint8_t out[16])
{
	uint8_t w[176], s[16], t[16];
	int r, i, c;

	expand(key, w);
	for (i = 0; i < 16; i++)
		s[i] = in[i] ^ w[160 + i];
	for (r = 9; r >= 0; r--) {
		for (i = 0; i < 16; i++)
			t[(i + 4 * (i % 4)) % 16] = unbox[s[i]];
		for (i = 0; i < 16; i++)
			t[i] ^= w[16 * r + i];
		for (c = 0; c < 16; c += 4)
			for (i = 0; i < 4; i++)
				s[c + i] = r == 0 ? t[c + i] : mul(t[c + i], 14) ^ mul(t[c + (i + 1) % 4], 11) ^ mul(t[c + (i + 2) % 4], 13) ^
				    mul(t[c + (i + 3) % 4], 9);
	}
	memcpy(out, s, 16);
}

/* --- key wrap (RFC 3394) */
void
t_wrap(const uint8_t kek[16], const uint8_t *in, int n, uint8_t *out)
{
	uint8_t b[16];
	int i, j, t = 1;

	memset(b, 0xa6, 8);
	memcpy(out + 8, in, n);
	for (j = 0; j < 6; j++)
		for (i = 1; i <= n / 8; i++, t++) {
			memcpy(b + 8, out + 8 * i, 8);
			t_aes(kek, b, b);
			b[7] ^= t;
			memcpy(out + 8 * i, b + 8, 8);
		}
	memcpy(out, b, 8);
}

int
t_unwrap(const uint8_t kek[16], const uint8_t *in, int n, uint8_t *out)
{
	uint8_t b[16];
	int i, j, t, bad = 0;

	n -= 8;
	memcpy(b, in, 8);
	memcpy(out, in + 8, n);
	for (t = 6 * (n / 8), j = 0; j < 6; j++)
		for (i = n / 8; i >= 1; i--, t--) {
			b[7] ^= t;
			memcpy(b + 8, out + 8 * (i - 1), 8);
			t_unaes(kek, b, b);
			memcpy(out + 8 * (i - 1), b + 8, 8);
		}
	for (i = 0; i < 8; i++)
		bad |= b[i] ^ 0xa6;
	return bad ? -1 : 0;
}

/* --- CCMP (IEEE 802.11, 12.5.3; RFC 3610) */
static void
ccm(const uint8_t key[16], const uint8_t *f, int hdr, uint64_t pn, const uint8_t *in, int n, uint8_t *out, int sealing, uint8_t mic[8])
{
	const int qos = (f[0] & 0x80) != 0;
	uint8_t a[32] = { 0 }, x[16], ctr[16], s[16], nonce[13];
	int i, k, al;

	nonce[0] = qos ? f[24] & 15 : 0;
	memcpy(nonce + 1, f + 10, 6);
	for (i = 0; i < 6; i++)
		nonce[7 + i] = pn >> (8 * (5 - i));
	al = qos ? 24 : 22;
	a[1] = al;
	a[2] = f[0] & 0x8f;
	a[3] = ((f[1] & 0xc7) | 0x40) & (qos ? 0x7f : 0xff);
	memcpy(a + 4, f + 4, 18);
	a[22] = f[22] & 15;
	if (qos)
		a[24] = f[24] & 15;
	x[0] = 0x59;
	memcpy(x + 1, nonce, 13);
	x[14] = n >> 8;
	x[15] = n;
	t_aes(key, x, x);
	for (k = 0; k < 32; k += 16) {
		for (i = 0; i < 16; i++)
			x[i] ^= a[k + i];
		t_aes(key, x, x);
	}
	ctr[0] = 1;
	memcpy(ctr + 1, nonce, 13);
	for (k = 0; k < n; k += 16) {
		ctr[14] = (k / 16 + 1) >> 8;
		ctr[15] = k / 16 + 1;
		t_aes(key, ctr, s);
		for (i = 0; i < 16 && k + i < n; i++) {
			const uint8_t c = in[k + i], r = c ^ s[i];
			x[i] ^= sealing ? c : r;
			out[k + i] = r;
		}
		t_aes(key, x, x);
	}
	ctr[14] = ctr[15] = 0;
	t_aes(key, ctr, s);
	for (i = 0; i < 8; i++)
		mic[i] = x[i] ^ s[i];
}

int
t_ccmp_seal(const uint8_t key[16], uint64_t pn, int id, const uint8_t *plain, int hdr, int len, uint8_t *out)
{
	const int n = len - hdr;
	uint8_t *iv = out + hdr;

	memcpy(out, plain, hdr);
	out[1] |= 0x40;
	iv[0] = pn;
	iv[1] = pn >> 8;
	iv[2] = 0;
	iv[3] = 0x20 | id << 6;
	iv[4] = pn >> 16;
	iv[5] = pn >> 24;
	iv[6] = pn >> 32;
	iv[7] = pn >> 40;
	ccm(key, out, hdr, pn, plain + hdr, n, iv + 8, 1, iv + 8 + n);
	return len + 16;
}

int
t_ccmp_open(const uint8_t key[16], const uint8_t *f, int hdr, int len, uint8_t *plain, uint64_t *pn)
{
	const uint8_t *iv = f + hdr;
	const int n = len - hdr - 16;
	uint8_t mic[8];

	if (n < 0)
		return -1;
	*pn = iv[0] | iv[1] << 8 | (uint64_t)iv[4] << 16 | (uint64_t)iv[5] << 24 | (uint64_t)iv[6] << 32 | (uint64_t)iv[7] << 40;
	memcpy(plain, f, hdr);
	ccm(key, f, hdr, *pn, iv + 8, n, plain + hdr, 0, mic);
	return memcmp(mic, iv + 8 + n, 8) == 0 ? hdr + n : -1;
}

#ifndef CHIP_IN_KERNEL
void
t_hex(const char *h, uint8_t *o)
{
	unsigned int v;

	for (; *h; h += 2) {
		while (*h == ' ')
			h++;
		sscanf(h, "%2x", &v);
		*o++ = v;
	}
}

static void
same(const uint8_t *got, const char *hex, const char *what)
{
	uint8_t want[256];

	t_hex(hex, want);
	check(memcmp(got, want, strlen(hex) / 2) == 0, what);
}

/* The CCMP vector of IEEE 802.11 (annex "RSNA reference implementations and test vectors", CCMP test vector) */
const char t_ccmp_key[] = "c97c1f67ce371185514a8a19f2bdd52f";
const char t_ccmp_plain[] = "0848c32c0fd2e128a57c5030f1844408abaea5b8fcba8033f8ba1a55d02f85ae967bb62fb6cda8eb7e78a050";
const char t_ccmp_sealed[] = "0848c32c0fd2e128a57c5030f1844408abaea5b8fcba80330ce70020769703b5f3d0a2fe9a3dbf2342a643e43246e80c3c04d01978"
    "45ce0b16f97623";

void
t_selftest(void)
{
	uint8_t k[32], in[64], out[128];
	uint64_t pn;
	int n;

	t_sha1((const uint8_t *)"abc", 3, out);
	same(out, "a9993e364706816aba3e25717850c26c9cd0d89d", "SHA-1 (FIPS 180)");
	memset(k, 0x0b, 20);
	t_hmac(k, 20, (const uint8_t *)"Hi There", 8, out);
	same(out, "b617318655057264e28bc0b6fb378c8ef146be00", "HMAC-SHA1 (RFC 2202, 1)");
	t_prf(k, 20, "prefix", (const uint8_t *)"Hi There", 8, out, 64);
	same(out, "bcd4c650b30b9684951829e0d75f9d54b862175ed9f00606e17d8da35402ffee75df78c3d31e0f889f012120c0862beb67753e7439ae242edb8373698356cf5a",
	    "the key derivation (IEEE 802.11, PRF vector 1)");
	t_pmk("password", "IEEE", out);
	same(out, "f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e", "the key of a password (IEEE 802.11)");
	t_hex("000102030405060708090a0b0c0d0e0f", k);
	t_hex("00112233445566778899aabbccddeeff", in);
	t_aes(k, in, out);
	same(out, "69c4e0d86a7b0430d8cdb78070b4c55a", "AES (FIPS 197)");
	t_unaes(k, out, out);
	check(memcmp(out, in, 16) == 0, "AES backwards");
	t_wrap(k, in, 16, out);
	same(out, "1fa68b0a8112b447aef34bd8fb5a7b829d3e862371d2cfe5", "the key wrap (RFC 3394, 4.1)");
	check(t_unwrap(k, out, 24, out + 64) == 0 && memcmp(out + 64, in, 16) == 0, "the key wrap backwards");
	t_hex(t_ccmp_key, k);
	t_hex(t_ccmp_plain, in);
	n = t_ccmp_seal(k, 0xb5039776e70cull, 0, in, 24, 44, out);
	check(n == 60, "CCMP's length");
	same(out, t_ccmp_sealed, "CCMP (IEEE 802.11)");
	check(t_ccmp_open(k, out, 24, 60, out + 64, &pn) == 44 && pn == 0xb5039776e70cull && memcmp(out + 64, in, 44) == 0, "CCMP backwards");
}
#endif
