/* Copyright The Phorepoc Authors
 * SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later */

/* chipk.h -- what chip.c and crypt.c take from the C library, when they run in the kernel (WLAN=pretend) */
#ifndef CHIPK_H
#define CHIPK_H

typedef __SIZE_TYPE__ size_t;
typedef __UINT8_TYPE__ uint8_t;
typedef __UINT16_TYPE__ uint16_t;
typedef __UINT32_TYPE__ uint32_t;
typedef __UINT64_TYPE__ uint64_t;
typedef __INT8_TYPE__ int8_t;
typedef __INT16_TYPE__ int16_t;
typedef __INT32_TYPE__ int32_t;
typedef __INT64_TYPE__ int64_t;
#ifndef NULL
#define NULL 0
#endif

void *memcpy(void *, const void *, size_t);
void *memmove(void *, const void *, size_t);
void *memset(void *, int, size_t);
int memcmp(const void *, const void *, size_t);
size_t strlen(const char *);

void shim_log(const char *fmt, ...);			/* phe_iwm_ekern.cpp */
void *phe_iwm_heap_alloc(size_t);
void chip_stop(void) __attribute__((noreturn));		/* pretend.cpp: the kernel stops here, the log says why */
int chip_rand(void);
void *chip_memmem(const void *, size_t, const void *, size_t);
#define printf		shim_log
#define exit(n)		chip_stop()
#define calloc(n, s)	phe_iwm_heap_alloc((n) * (s))
#define rand		chip_rand
#define memmem		chip_memmem

#endif
