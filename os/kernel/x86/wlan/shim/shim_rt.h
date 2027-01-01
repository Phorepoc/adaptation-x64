/* Copyright The Phorepoc Authors
 * SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later */

/* shim_rt.h -- the two functions that a64wlanpdd.cpp and a64wlansec.cpp take from the chip core's runtime (the phone's file of this name has more) */
#ifndef SHIM_RT_H
#define SHIM_RT_H
#include "phe_iwm.h"
#ifdef __cplusplus
extern "C" {
#endif
#define shim_snprintf phe_iwm_snprintf
int phe_iwm_snprintf(char *buf, size_t n, const char *fmt, ...);
void shim_log(const char *fmt, ...);		/* a line of the kernel's log */
#ifdef __cplusplus
}
#endif
#endif
