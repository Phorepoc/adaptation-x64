/* Copyright The Phorepoc Authors
 * SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later */

/* chip.h -- the pretended WiFi chip of the 7000 family (chip.c) and the small cryptography of the tests (crypt.c) */
#ifndef CHIP_H
#define CHIP_H
#include "phe_iwm.h"
#ifdef __cplusplus
extern "C" {
#endif

/* --- the count of checks */
extern int checks, failures;
void check(int ok, const char *what);

/* --- time: counted, not waited for. Whenever it moves on, the chip works */
extern uint64_t now;					/* microseconds */
extern int chip_interrupt;				/* the chip has raised an interrupt that nobody has looked at yet */

/* --- the chip */
extern uint32_t chip_regs[0x2000 / 4];
extern const uint8_t chip_mac[6];
int chip_firmware(const char *file);			/* NULL = a small one made here; 0 = there is one to use */
void chip_power(void);					/* the registers as they are before the driver comes */
void chip_work(void);					/* the chip looks at what it has been told and does it */
void chip_memory(void *va, uint64_t pa, size_t n);	/* in the kernel: the region it may reach */
const void *chip_file(size_t *size);			/* in the kernel: the firmware made by chip_firmware() */

/* what it is told to do */
struct chip_orders {
	int mute;					/* the firmware answers nothing any more: no command, no frame, no news */
	int swallow;					/* frames to send are taken, but never reported */
	int keep_mic;					/* it leaves the MIC behind a frame it has decrypted */
	int refuse_sta;					/* it refuses the station (ADD_STA) */
	int endless_scan;				/* a scan never ends */
};
extern struct chip_orders chip_do;

/* what the driver has told it */
struct chip_state {
	int starts, commands, scans, running;
	int bad_pieces;					/* of firmware */
	int channel;					/* of the station's context */
	int mac, bound, sta;				/* the contexts exist */
	int assoc, aid, dtim;				/* bi * dtim period */
	int sends_rts;
	uint8_t bssid[6];
	int key;
	uint8_t key_value[16];
	int keys_set, keys_deleted;
	int sent, power_cmds;
	int scan_channels, scan_directed;
	uint8_t scan_list[64];
};
extern struct chip_state chip;

/* A frame has left the antenna (with its MIC, when the chip encrypted it). 1 = its receiver has acknowledged it */
extern int (*chip_sends)(const uint8_t *frame, int len, int encrypted);
/* While a scan is under way, on every look: frames that are heard meanwhile are given to chip_hears() */
extern void (*chip_scanning)(void);
/* A frame arrives: the chip decrypts it when it has the key for it */
void chip_hears(const uint8_t *frame, int len, int channel, int dbm);
void chip_misses_beacons(int in_a_row);
void chip_fault(void);					/* the firmware stops with an error */
void chip_nonsense(void);				/* a report about a frame that makes no sense */
/* --- the board: how often the driver was told to run */
extern int chip_kicked;
extern int chip_heap_blocks;
extern int chip_dma;					/* times the chip has reached into memory */

/* --- cryptography written for the tests, apart from the driver's own */
void t_sha1(const uint8_t *p, int n, uint8_t out[20]);
void t_hmac(const uint8_t *key, int klen, const uint8_t *p, int n, uint8_t out[20]);
void t_pmk(const char *password, const char *ssid, uint8_t pmk[32]);			/* PBKDF2, 4096 rounds */
void t_prf(const uint8_t *key, int klen, const char *label, const uint8_t *data, int dlen, uint8_t *out, int n);
void t_aes(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]);
void t_unaes(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]);
void t_wrap(const uint8_t kek[16], const uint8_t *in, int n, uint8_t *out);		/* RFC 3394; out has n + 8 bytes */
int t_unwrap(const uint8_t kek[16], const uint8_t *in, int n, uint8_t *out);		/* 0 = genuine */
/* plain: header and data. out: header, CCMP header, encrypted data, MIC. Returns its length */
int t_ccmp_seal(const uint8_t key[16], uint64_t pn, int id, const uint8_t *plain, int hdr, int len, uint8_t *out);
/* the other way; -1 = not genuine */
int t_ccmp_open(const uint8_t key[16], const uint8_t *frame, int hdr, int len, uint8_t *plain, uint64_t *pn);
void t_hex(const char *hex, uint8_t *out);
void t_selftest(void);					/* against published vectors */

#ifdef __cplusplus
}
#endif
#endif
