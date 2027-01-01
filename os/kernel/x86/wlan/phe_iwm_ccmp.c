/* Copyright The Phorepoc Authors
 * SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later */

/* phe_iwm_ccmp.c -- CCMP after IEEE 802.11 section 12.5.3 (RFC 3610 with an 8-byte MIC and a 2-byte length) over OpenBSD's AES. */
#include "phe_iwm_bsd.h"
#include "phe_iwm_ccmp.h"

struct ccm {
	uint8_t mac[16];		/* the CBC-MAC so far */
	uint8_t ctr[16];		/* the counter block */
	uint8_t s[16];
};

static void
xor_encrypt(AES_CTX *k, uint8_t *mac, const uint8_t *data, unsigned int n)
{
	unsigned int i;

	for (i = 0; i < n; i++)
		mac[i] ^= data[i];
	AES_Encrypt(k, mac, mac);
}

static void
next_counter(AES_CTX *k, struct ccm *c)
{
	if (++c->ctr[15] == 0)
		c->ctr[14]++;
	AES_Encrypt(k, c->ctr, c->s);
}

/* The first MAC block, the additional data out of the header (what a repeated transmission may change is left out), the counter block 0 */
static void
start(AES_CTX *k, struct ccm *c, const uint8_t *f, unsigned int hdr, unsigned int data)
{
	const uint8_t *iv = f + hdr;
	const int qos = (f[0] & 0x8c) == 0x88;
	uint8_t aad[32], b0[16];
	unsigned int n;

	memset(aad, 0, sizeof(aad));
	aad[2] = f[0] & 0x8f;				/* without the subtype's low bits */
	aad[3] = (f[1] & 0xc7) | 0x40;			/* without retry, power management, more data */
	if (qos)
		aad[3] &= 0x7f;				/* nor the order bit */
	memcpy(aad + 4, f + 4, 18);			/* three addresses */
	aad[22] = f[22] & 0x0f;				/* the fragment number only */
	n = 24;
	if ((f[1] & 3) == 3) {
		memcpy(aad + n, f + 24, 6);
		n += 6;
	}
	if (qos) {
		aad[n] = f[hdr - 2] & 0x0f;
		n += 2;
	}
	aad[1] = n - 2;					/* its length, high byte first */

	b0[0] = 0x59;					/* additional data, 8-byte MIC, 2-byte length */
	b0[1] = qos ? f[hdr - 2] & 0x0f : 0;
	memcpy(b0 + 2, f + 10, 6);
	b0[8] = iv[7];
	b0[9] = iv[6];
	b0[10] = iv[5];
	b0[11] = iv[4];
	b0[12] = iv[1];
	b0[13] = iv[0];
	b0[14] = data >> 8;
	b0[15] = data;
	AES_Encrypt(k, b0, c->mac);
	xor_encrypt(k, c->mac, aad, 16);
	xor_encrypt(k, c->mac, aad + 16, 16);

	memcpy(c->ctr, b0, 16);
	c->ctr[0] = 0x01;
	c->ctr[14] = c->ctr[15] = 0;
}

void
phe_ccmp_key(AES_CTX *k, const uint8_t key[16])
{
	AES_Setkey(k, key, 16);
}

int
phe_ccmp_open(AES_CTX *k, uint8_t *f, unsigned int hdr, unsigned int len)
{
	struct ccm c;
	uint8_t *p = f + hdr + PHE_CCMP_HDR, s0[16];
	unsigned int data, n, i;
	uint8_t bad = 0;

	if (len < hdr + PHE_CCMP_HDR + PHE_CCMP_MIC)
		return -1;
	data = len - hdr - PHE_CCMP_HDR - PHE_CCMP_MIC;
	start(k, &c, f, hdr, data);
	AES_Encrypt(k, c.ctr, s0);
	for (; data > 0; data -= n, p += n) {
		n = data < 16 ? data : 16;
		next_counter(k, &c);
		for (i = 0; i < n; i++)
			p[i] ^= c.s[i];
		xor_encrypt(k, c.mac, p, n);
	}
	for (i = 0; i < PHE_CCMP_MIC; i++) {
		p[i] ^= s0[i];
		bad |= p[i] ^ c.mac[i];
	}
	return bad ? -1 : 0;
}

void
phe_ccmp_seal(AES_CTX *k, uint8_t *f, unsigned int hdr, unsigned int len)
{
	struct ccm c;
	uint8_t *p = f + hdr + PHE_CCMP_HDR, s0[16];
	unsigned int data = len - hdr - PHE_CCMP_HDR, n, i;

	start(k, &c, f, hdr, data);
	AES_Encrypt(k, c.ctr, s0);
	for (; data > 0; data -= n, p += n) {
		n = data < 16 ? data : 16;
		xor_encrypt(k, c.mac, p, n);
		next_counter(k, &c);
		for (i = 0; i < n; i++)
			p[i] ^= c.s[i];
	}
	for (i = 0; i < PHE_CCMP_MIC; i++)
		p[i] = c.mac[i] ^ s0[i];
}

int
phe_ccmp_has_mic(AES_CTX *k, const uint8_t *f, unsigned int hdr, unsigned int len)
{
	struct ccm c;
	const uint8_t *p = f + hdr + PHE_CCMP_HDR;
	uint8_t s0[16], plain = 0, sealed = 0;
	unsigned int data, n, i;

	if (len < hdr + PHE_CCMP_HDR + PHE_CCMP_MIC)
		return 0;
	data = len - hdr - PHE_CCMP_HDR - PHE_CCMP_MIC;
	start(k, &c, f, hdr, data);
	AES_Encrypt(k, c.ctr, s0);
	for (; data > 0; data -= n, p += n) {
		n = data < 16 ? data : 16;
		xor_encrypt(k, c.mac, p, n);
	}
	for (i = 0; i < PHE_CCMP_MIC; i++) {
		plain |= p[i] ^ c.mac[i];
		sealed |= p[i] ^ c.mac[i] ^ s0[i];
	}
	return !plain || !sealed;
}
