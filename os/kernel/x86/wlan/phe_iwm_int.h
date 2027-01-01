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

/* phe_iwm_bsd.c */
extern unsigned int phe_iwm_intr_count, phe_iwm_no_buffer;
void phe_iwm_mem(unsigned int *, unsigned int *);

/* phe_iwm_80211.c */
extern int phe_iwm_scans;

#endif
