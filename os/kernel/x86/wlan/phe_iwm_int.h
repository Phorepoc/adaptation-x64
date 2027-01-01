/* Copyright The Phorepoc Authors
 * SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later */

/* phe_iwm_int.h -- between the parts of the iwm port: phe_iwm_bsd.c (the kernel functions), phe_iwm.c (the driver and its glue), phe_iwm_80211.c */
#ifndef PHE_IWM_INT_H
#define PHE_IWM_INT_H

/* phe_iwm.c */
const char *phe_iwm_firmware_name(const char *);	/* OpenBSD's name of a firmware file -> the name Intel distributes it under */
int phe_iwm_intr_wanted(void);				/* the chip may have something to say */
int phe_iwm_waits_for_task(const volatile void *);	/* the driver sleeps there until one of its own tasks has run */
void phe_iwm_silence(void);				/* no interrupt and no DMA from now on */

/* phe_iwm_sta.c, a part of phe_iwm.c: the chip as a station */
struct mbuf;
struct ieee80211_rxinfo;
void phe_iwm_tx_freed(void *);				/* a frame of a64wlan_tx() is out of the driver */
void phe_iwm_sta_state(int);				/* the state machine has arrived there */
void phe_iwm_sta_scan_done(void);
void phe_iwm_sta_beacons_missed(void);
void phe_iwm_sta_panic(void);				/* out of the driver for good; returns when nobody waits for that */
int phe_iwm_sta_input(struct mbuf *, const struct ieee80211_rxinfo *);	/* 1 = the frame was taken */

/* phe_iwm_bsd.c */
unsigned int phe_iwm_work(void);
extern unsigned int phe_iwm_intr_count, phe_iwm_no_buffer;
void phe_iwm_mem(unsigned int *, unsigned int *);

/* phe_iwm_80211.c */
extern int phe_iwm_scans;

#endif
