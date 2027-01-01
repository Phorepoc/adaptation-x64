/* Copyright The Phorepoc Authors
 * SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later */

/* phe_iwm.h -- the Intel 7260/7265/3160/3165/3168/8260/8265 WiFi chips (the OpenBSD iwm driver, os/third_party/openbsd-iwm), seen from the kernel.
 * Two sides: what the driver offers (the functions the WLAN thread calls), and what it needs (the functions the board gives it, phe_iwm_ekern.cpp). */
#ifndef PHE_IWM_H
#define PHE_IWM_H

/* the kernel's sources have no <stdint.h> */
typedef __SIZE_TYPE__ size_t;
typedef __UINT8_TYPE__ uint8_t;
typedef __UINT16_TYPE__ uint16_t;
typedef __UINT32_TYPE__ uint32_t;
typedef __UINT64_TYPE__ uint64_t;

#ifdef __cplusplus
extern "C" {
#endif

/* --- the driver. Only ONE thread calls these; the ones that may sleep say so. 0 = done, else an errno of BSD's. */

/* Takes the chip whose registers the board has mapped: aId = its PCI device and vendor number (configuration register 0). */
int phe_iwm_attach(uint32_t aId, volatile void *aRegs, size_t aSize);
/* Loads the firmware, waits for its "alive", reads the chip's own settings (MAC address, bands). The chip is stopped again after. May sleep. */
int phe_iwm_probe(void);
/* Starts the chip for work: calibration, the working firmware, and a first scan of all channels. May sleep. */
int phe_iwm_up(void);
/* Scans again. May sleep. */
int phe_iwm_scan(void);
/* Stops the chip. May sleep. */
void phe_iwm_down(void);
/* One pass: the chip's interrupt causes, the time-outs that are due, the driver's waiting work. Returns the microseconds until the next time-out. */
unsigned int phe_iwm_service(void);

struct phe_iwm_status {
	char fw[32];			/* the firmware's version */
	uint32_t hw_rev;
	uint8_t mac[6];
	int ok, major, minor;		/* the last "alive" message: status good; the firmware's own numbers, 0 if the message has none */
	uint64_t alive_us;		/* from the start of the load to the message */
	int band5, ht, vht, tx_ant, rx_ant;
	int scanning, scans, running;
	unsigned int interrupts, rx_frames, no_buffer, mem_used, mem_size;
};
void phe_iwm_status(struct phe_iwm_status *);

/* --- the board */

void phe_iwm_puts(const char *);			/* to the kernel's log */
uint64_t phe_iwm_time_us(void);
void phe_iwm_delay_us(unsigned int);			/* busy */
void phe_iwm_wait_us(unsigned int);			/* sleeps until the chip's interrupt, or this long */
uint32_t phe_iwm_pci_read(int reg);
void phe_iwm_pci_write(int reg, uint32_t val);
void *phe_iwm_heap_alloc(size_t);			/* zeroed */
void phe_iwm_heap_free(void *);
/* one physically contiguous region the chip can reach, cached; it stays */
int phe_iwm_dma_region(size_t size, void **va, uint64_t *pa);
/* the firmware file called name ("iwlwifi-7265D-29.ucode"): it stays where it is; 0 = there is none */
const void *phe_iwm_firmware(const char *name, size_t *size);
/* a frame from the air, without its check sequence: 802.11 header first. The memory is the driver's: copy it. */
void phe_iwm_rx(const uint8_t *frame, int len, int dbm, int channel, unsigned int rxi_flags);
void phe_iwm_scan_done(void);

#ifdef __cplusplus
}
#endif
#endif
