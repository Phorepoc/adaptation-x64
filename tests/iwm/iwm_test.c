/* Copyright The Phorepoc Authors
 * SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later */

/* iwm_test.c -- the WiFi driver by itself against the pretended chip (chip.c): attach, the firmware, the settings, scans. The station under the
 * system's WLAN stack is tested by sta_test.cpp. */
#include <stdio.h>
#include <string.h>
#include "chip.h"

static int frames, on6, on36, best = -200, done;

void
phe_iwm_rx(const uint8_t *f, int len, int dbm, int channel, unsigned int flags)
{
	frames++;
	check(len == 60 && f[0] == 0x80, "a beacon as it was sent");
	on6 += channel == 6;
	on36 += channel == 36;
	if (dbm > best)
		best = dbm;
}
void phe_iwm_scan_done(void) { done++; }

static void
beacon(int channel, int dbm)
{
	static const uint8_t addr[6] = { 2, 0, 0, 0, 0, 1 };
	uint8_t f[60] = { 0x80 };

	memset(f + 4, 0xff, 6);
	memcpy(f + 10, addr, 6);
	memcpy(f + 16, addr, 6);
	f[32] = 100;
	f[34] = 1;
	chip_hears(f, sizeof(f), channel, dbm);
}

static int scanned;
static void
air(void)
{
	if (scanned == chip.scans)
		return;
	scanned = chip.scans;
	beacon(6, -40);
	beacon(6, -70);
	beacon(36, -60);
}

int
main(int argc, char **argv)
{
	struct phe_iwm_status s;
	int r, i, before;

	if (chip_firmware(argc > 1 ? argv[1] : NULL) != 0)
		return 2;
	chip_power();
	chip_scanning = air;
	check(phe_iwm_attach(0x12348086, chip_regs, sizeof(chip_regs)) != 0, "an unknown device is refused");
	r = phe_iwm_attach(0x095a8086, chip_regs, sizeof(chip_regs));
	check(r == 0, "attach");
	before = chip_heap_blocks;
	r = phe_iwm_probe();
	check(r == 0, "probe");
	phe_iwm_status(&s);
	check(memcmp(s.mac, chip_mac, 6) == 0, "the address out of the chip's settings");
	check(s.band5 && s.ht && s.vht, "the bands out of the chip's settings");
	check(!chip.running, "the chip is stopped after the probe");
	check(chip.bad_pieces == 0, "the firmware arrives as it is in the file");
	r = phe_iwm_up();
	check(r == 0, "up");
	for (i = 0; i < 200 && done < 1; i++) {
		phe_iwm_service();
		phe_iwm_wait_us(1000);
	}
	check(done == 1 && frames == 3 && on6 == 2 && on36 == 1, "the first scan's beacons");
	check(best == -40, "their strength");
	for (r = 0; r < 300; r++) {				/* the receive ring goes round */
		if (phe_iwm_scan() != 0)
			break;
		for (i = 0; i < 200 && done < r + 2; i++) {
			phe_iwm_service();
			phe_iwm_wait_us(1000);
		}
	}
	check(r == 300 && done == 301 && frames == 903, "300 more scans");
	phe_iwm_status(&s);
	check(s.no_buffer == 0, "no buffer was missing");
	printf("%d commands, %d frames, memory %u of %u KB, %d blocks of the heap more than after the start\n", chip.commands, frames, s.mem_used >> 10,
	    s.mem_size >> 10, chip_heap_blocks - before);
	phe_iwm_down();
	check(!chip.running, "down");
	printf("iwm_test: %d checks, %d failed%s\n", checks, failures, argc > 1 ? " (real firmware file)" : "");
	return failures != 0;
}
