/* Copyright The Phorepoc Authors
 * SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later */

/* phe_iwm_ccmp.h -- CCMP (IEEE 802.11, "CTR with CBC-MAC protocol") by the processor, for what the chip leaves encrypted: the frames to a group. */
#ifndef PHE_IWM_CCMP_H
#define PHE_IWM_CCMP_H

#include "phe_iwm.h"
#include <crypto/aes.h>

#define PHE_CCMP_HDR 8
#define PHE_CCMP_MIC 8

void phe_ccmp_key(AES_CTX *, const uint8_t key[16]);
/* A frame as it came from the air, without its check sequence: hdr bytes of 802.11 header, 8 of CCMP header, the data, 8 of MIC. Decrypts the data where it
 * is; the CCMP header stays and the MIC becomes the decrypted one. 0 = it is genuine, -1 = it is not (then the data is worthless). */
int phe_ccmp_open(AES_CTX *, uint8_t *frame, unsigned int hdr, unsigned int len);
/* The other direction: the data is in place, room for the MIC follows it (len without the MIC), the CCMP header is filled in. */
void phe_ccmp_seal(AES_CTX *, uint8_t *frame, unsigned int hdr, unsigned int len);
/* A frame whose data the chip has decrypted: are its last 8 bytes the MIC, encrypted or not? (Firmware versions differ.) */
int phe_ccmp_has_mic(AES_CTX *, const uint8_t *frame, unsigned int hdr, unsigned int len);

#endif
