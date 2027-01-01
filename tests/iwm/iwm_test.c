/* Copyright The Phorepoc Authors
 * SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later */

/* iwm_test.c -- the WiFi driver (os/kernel/x86/wlan with OpenBSD's iwm) against a pretended chip of the 7000 family, as a program of the build machine.
 * The chip: registers in plain memory; whenever the driver waits, chip() looks at what the driver asked for and does it: it takes the pieces of the
 * firmware by DMA and compares them with the file, says "alive", answers the commands out of the command ring, and for a scan delivers two beacons.
 * Every address the driver gives the chip must lie in the DMA region. Time is counted, not waited for.
 * iwm_test [iwlwifi-7265D-29.ucode]: without a file with a small one made here. Nothing of a real chip is proved by this. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "phe_iwm.h"
#define __packed __attribute__((__packed__))
#define nitems(a) (sizeof(a) / sizeof((a)[0]))
/* what if_iwmreg.h takes from elsewhere */
typedef uint64_t bus_addr_t;
struct ieee80211_frame { uint8_t b[24]; };
#define ETHER_ADDR_LEN		6
#define IEEE80211_NWID_LEN	32
#define le32_to_cpup(p)		(*(const uint32_t *)(p))
#include "sys/dev/pci/if_iwmreg.h"

static uint32_t regs[0x2000 / 4];
#define R(o) regs[(o) / 4]
static const uint64_t KPa = 0x123456000ull;		/* above 4 GB: the high bits must arrive too */
static uint8_t *region;
static size_t region_size;
static uint64_t now = 5000000;
static int checks, failures;
static const uint8_t mac[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x55 };

static void
check(int ok, const char *what)
{
	checks++;
	if (!ok) {
		failures++;
		printf("FAIL: %s\n", what);
	}
}

static void *
at(uint64_t pa, size_t n)
{
	if (pa < KPa || pa + n > KPa + region_size) {
		printf("FAIL: the chip was given %llx + %zu, outside the region\n", (unsigned long long)pa, n);
		exit(1);
	}
	return region + (pa - KPa);
}

/* --- the firmware file */
static uint8_t *fw;
static size_t fw_size;
static int made;

static void
tlv(uint32_t type, const void *data, uint32_t len)
{
	struct { uint32_t type, len; } h = { type, len };

	memcpy(fw + fw_size, &h, 8);
	memcpy(fw + fw_size + 8, data, len);
	fw_size += 8 + (len + 3) / 4 * 4;
}

static void
make_firmware(void)
{
	static uint32_t sec[100000];
	const uint32_t phy = 0x00330000 | 0x3, channels = 40;
	struct iwm_tlv_ucode_header *h;
	int i, k;

	made = 1;
	fw = calloc(1, 4 << 20);
	h = (void *)fw;
	h->magic = IWM_TLV_UCODE_MAGIC;
	h->ver = 29u << 24;
	fw_size = sizeof(*h);
	tlv(IWM_UCODE_TLV_PHY_SKU, &phy, 4);
	tlv(IWM_UCODE_TLV_N_SCAN_CHANNELS, &channels, 4);
	for (k = 0; k < 2; k++)
		for (i = 0; i < 2; i++) {
			int j;
			sec[0] = i ? 0x800000 : 0;			/* where the piece goes in the chip's memory */
			for (j = 1; j < (int)nitems(sec); j++)
				sec[j] = rand();
			tlv(k ? IWM_UCODE_TLV_SEC_RT : IWM_UCODE_TLV_SEC_INIT, sec, i ? 20000 : 180004);
		}
}

/* --- the chip */
static int scan_wait, scan_group, loading, running, started, rb, ict, cmd_seen, scans_asked, init_image, chunks, bad_chunks;
static size_t loaded;

static void
interrupt(uint32_t cause)
{
	if (R(IWM_CSR_DRAM_INT_TBL_REG) & IWM_CSR_DRAM_INT_TBL_ENABLE) {
		uint32_t *t = at((uint64_t)(R(IWM_CSR_DRAM_INT_TBL_REG) & 0xffffff) << 12, 4096);
		t[ict++ % 1024] |= (cause & 0xff) | (cause >> 16 & 0xff00);
		R(IWM_CSR_INT) = 0;
	} else
		R(IWM_CSR_INT) = cause;
}

static void
deliver(int code, int group, int idx, int qid, const void *data, int len)
{
	uint32_t *ring = at((uint64_t)R(IWM_FH_RSCSR_CHNL0_RBDCB_BASE_REG) << 8, 1024);
	struct iwm_rb_status *st = at((uint64_t)R(IWM_FH_RSCSR_CHNL0_STTS_WPTR_REG) << 4, sizeof(*st));
	struct iwm_rx_packet *p = at((uint64_t)ring[rb] << 8, 4096);

	memset(p, 0xff, 4096);
	p->len_n_flags = 4 + len;
	p->hdr.code = code;
	p->hdr.flags = group;
	p->hdr.idx = idx;
	p->hdr.qid = qid;
	memcpy(p->data, data, len);
	rb = (rb + 1) % 256;
	st->closed_rb_num = rb;
}

static void
beacon(int channel, int dbm, uint8_t who)
{
	struct iwm_rx_phy_info phy;
	uint8_t b[4 + 60 + 4] = { 60, 0, 0, 0, 0x80 };
	const uint32_t good = IWM_RX_MPDU_RES_STATUS_CRC_OK | IWM_RX_MPDU_RES_STATUS_OVERRUN_OK;

	memset(&phy, 0, sizeof(phy));
	phy.cfg_phy_cnt = 8;
	phy.channel = channel;
	phy.non_cfg_phy[IWM_RX_INFO_ENERGY_ANT_ABC_IDX] = -dbm;
	deliver(IWM_REPLY_RX_PHY_CMD, 0, 0, 0x80, &phy, sizeof(phy));
	memset(b + 4 + 4, 0xff, 6);
	b[4 + 16] = who;
	memcpy(b + 4 + 60, &good, 4);
	deliver(IWM_REPLY_RX_MPDU_CMD, 0, 0, 0x80, b, sizeof(b));
}

static void
command(const struct iwm_cmd_header *h, const uint8_t *data, int len)
{
	union { uint8_t b[3000]; uint32_t status; struct iwm_nvm_access_resp nvm; } r;
	int n = 4, i;

	memset(&r, 0, sizeof(r));
	cmd_seen++;
	if (h->flags == 0 && h->code == IWM_NVM_ACCESS_CMD) {
		const struct iwm_nvm_access_cmd *c = (const void *)data;
		uint16_t *w = (uint16_t *)r.nvm.data;
		r.nvm.type = c->type;
		r.nvm.offset = c->offset;
		n = sizeof(r.nvm);
		if (c->type == IWM_NVM_SECTION_TYPE_HW) {
			for (i = 0; i < 6; i++)
				((uint8_t *)(w + IWM_HW_ADDR))[i ^ 1] = mac[i];
			r.nvm.length = 200;
		} else if (c->type == IWM_NVM_SECTION_TYPE_SW) {
			w[IWM_SKU] = IWM_NVM_SKU_CAP_BAND_24GHZ | IWM_NVM_SKU_CAP_BAND_52GHZ | IWM_NVM_SKU_CAP_11N_ENABLE | IWM_NVM_SKU_CAP_11AC_ENABLE;
			for (i = 0; i < 39; i++)
				w[(IWM_NVM_CHANNELS) + i] = IWM_NVM_CHANNEL_VALID | IWM_NVM_CHANNEL_ACTIVE;
			r.nvm.length = 400;
		} else
			r.nvm.status = 1;
		n += r.nvm.length;
	} else if (h->flags == 0 && h->code == IWM_ADD_STA)
		r.status = IWM_ADD_STA_SUCCESS;
	else if (h->flags == 0 && h->code == IWM_MCC_UPDATE_CMD)
		n = sizeof(struct iwm_mcc_update_resp_v3);
	deliver(h->code, h->flags, h->idx, h->qid, &r, n);
	if (init_image && h->flags == 0 && h->code == IWM_PHY_CONFIGURATION_CMD) {
		struct { struct iwm_calib_res_notif_phy_db h; uint8_t d[40]; } __packed c = { { IWM_PHY_DB_CFG, 40 } };
		deliver(IWM_CALIB_RES_NOTIF_PHY_DB, 0, 0, 0x80, &c, sizeof(c));
		deliver(IWM_INIT_COMPLETE_NOTIF, 0, 0, 0x80, &c, 0);
	}
	if ((h->flags == 0 && h->code == IWM_SCAN_OFFLOAD_REQUEST_CMD) || (h->flags == IWM_LONG_GROUP && h->code == IWM_SCAN_REQ_UMAC)) {
		scans_asked++;
		scan_group = h->flags;
		scan_wait = 50;
	}
}

/* A scan takes its time: its end comes long after the answer to its command */
static void
scan(void)
{
	static const uint8_t z[200];

	if (scan_wait > 0 && --scan_wait == 0) {
		beacon(6, -40, 1);
		beacon(36, -77, 2);
		beacon(6, -60, 1);
		if (scan_group)
			deliver(IWM_SCAN_COMPLETE_UMAC, 0, 0, 0x80, z, sizeof(struct iwm_umac_scan_complete));
		else
			deliver(IWM_SCAN_ITERATION_COMPLETE, 0, 0, 0x80, z, sizeof(struct iwm_lmac_scan_complete_notif));
		interrupt(IWM_CSR_INT_BIT_FH_RX);
	}
}

static void
chip(void)
{
	static uint32_t last_wrptr;
	const int ch = IWM_FH_SRVC_CHNL;
	uint32_t v;

	if (running)
		scan();
	v = R(IWM_FH_TCSR_CHNL_TX_CONFIG_REG(ch));
	if (!running && (v & IWM_FH_TCSR_TX_CONFIG_REG_VAL_DMA_CHNL_ENABLE)) {	/* a piece of the firmware */
		const uint32_t c1 = R(IWM_FH_TFDIB_CTRL1_REG(ch)), len = c1 & 0xfffff;
		const uint64_t pa = (uint64_t)(c1 >> 28) << 32 | R(IWM_FH_TFDIB_CTRL0_REG(ch));
		const uint8_t *p = at(pa, len);
		if (!loading) {
			loaded = 0;
			chunks = 0;
			loading = 1;
		}
		if (memmem(fw, fw_size, p, len) == NULL)
			bad_chunks++;
		loaded += len;
		chunks++;
		R(IWM_FH_TCSR_CHNL_TX_CONFIG_REG(ch)) = 0;
		R(IWM_CSR_FH_INT_STATUS) = IWM_CSR_FH_INT_TX_MASK;
		interrupt(IWM_CSR_INT_BIT_FH_TX);
		return;
	}
	if (loading && R(IWM_CSR_RESET) == 0) {					/* the processor of the chip is let go */
		struct iwm_alive_resp_v3 a;
		loading = 0;
		running = 1;
		started++;
		init_image = started == 1 || started == 2;
		rb = 0;
		ict = 0;
		last_wrptr = R(IWM_HBUS_TARG_WRPTR) = 0;
		memset(&a, 0, sizeof(a));
		a.status = IWM_ALIVE_STATUS_OK;
		a.scd_base_ptr = 0xa02c00;
		memset(at((uint64_t)R(IWM_FH_RSCSR_CHNL0_STTS_WPTR_REG) << 4, 16), 0, 16);
		deliver(IWM_ALIVE, 0, 0, 0x80, &a, sizeof(a));
		printf("chip: %zu bytes of firmware in %d pieces, alive\n", loaded, chunks);
		interrupt(IWM_CSR_INT_BIT_ALIVE | IWM_CSR_INT_BIT_FH_RX);
		return;
	}
	if (running && R(IWM_HBUS_TARG_WRPTR) != last_wrptr) {
		const int qid = R(IWM_HBUS_TARG_WRPTR) >> 8, to = R(IWM_HBUS_TARG_WRPTR) & 0xff;
		int i = last_wrptr & 0xff;
		const struct iwm_tfd *ring = at((uint64_t)R(IWM_FH_MEM_CBBC_QUEUE(qid)) << 8, 256 * sizeof(*ring));
		for (; i != to; i = (i + 1) % 256) {
			const struct iwm_tfd_tb *tb = &ring[i].tbs[0];
			const int len = tb->hi_n_len >> 4;
			const struct iwm_cmd_header *h = at((uint64_t)(tb->hi_n_len & 0xf) << 32 | tb->lo, len);
			const int wide = h->flags != 0 ? 8 : 4;
			check(h->idx == i && h->qid == qid, "a command carries its place in the ring");
			command(h, (const uint8_t *)h + wide, len - wide);
		}
		last_wrptr = R(IWM_HBUS_TARG_WRPTR);
		interrupt(IWM_CSR_INT_BIT_FH_RX);
	}
}

/* --- the board */
void phe_iwm_puts(const char *s) { fputs(s, stdout); }
uint64_t phe_iwm_time_us(void) { return now; }
void
phe_iwm_delay_us(unsigned int us)
{
	now += us;
	if (R(IWM_CSR_RESET) & IWM_CSR_RESET_REG_FLAG_STOP_MASTER) {
		R(IWM_CSR_RESET) |= IWM_CSR_RESET_REG_FLAG_MASTER_DISABLED;
		running = 0;
		scan_wait = 0;
		R(IWM_CSR_DRAM_INT_TBL_REG) = 0;
	}
}
void phe_iwm_wait_us(unsigned int us) { now += us / 4 + 1; R(IWM_CSR_INT) = 0; chip(); }
uint32_t phe_iwm_pci_read(int reg) { return reg == 4 ? 0x00100006 : reg == 0x34 ? 0x40 : reg == 0x40 ? 0x10 : 0; }
void phe_iwm_pci_write(int reg, uint32_t v) {}
static int blocks;
void *phe_iwm_heap_alloc(size_t n) { blocks++; return calloc(1, n); }
void phe_iwm_heap_free(void *p) { blocks--; free(p); }

int
phe_iwm_dma_region(size_t n, void **va, uint64_t *pa)
{
	region = aligned_alloc(4096, n);
	memset(region, 0, n);
	region_size = n;
	*va = region;
	*pa = KPa;
	return 0;
}

const void *
phe_iwm_firmware(const char *name, size_t *size)
{
	check(strcmp(name, "iwlwifi-7265D-29.ucode") == 0, "the file name for a 7265 of type 0x210");
	*size = fw_size;
	return fw;
}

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

int
main(int argc, char **argv)
{
	struct phe_iwm_status s;
	int r, i, before;

	if (argc > 1) {
		FILE *f = fopen(argv[1], "rb");
		if (f == NULL)
			return 2;
		fw = malloc(4 << 20);
		fw_size = fread(fw, 1, 4 << 20, f);
		fclose(f);
	} else
		make_firmware();
	R(IWM_CSR_HW_REV) = 0x210;
	R(IWM_CSR_GP_CNTRL) = IWM_CSR_GP_CNTRL_REG_FLAG_MAC_CLOCK_READY | IWM_CSR_GP_CNTRL_REG_FLAG_HW_RF_KILL_SW;
	R(IWM_FH_MEM_RSSR_RX_STATUS_REG) = IWM_FH_RSSR_CHNL0_RX_STATUS_CHNL_IDLE;
	R(IWM_FH_TSSR_TX_STATUS_REG) = 0xffffffff;
	check(phe_iwm_attach(0x12348086, regs, sizeof(regs)) != 0, "an unknown device is refused");
	r = phe_iwm_attach(0x095a8086, regs, sizeof(regs));
	check(r == 0, "attach");
	before = blocks;
	r = phe_iwm_probe();
	check(r == 0, "probe");
	phe_iwm_status(&s);
	check(memcmp(s.mac, mac, 6) == 0, "the address out of the chip's settings");
	check(s.band5 && s.ht && s.vht, "the bands out of the chip's settings");
	check(!running, "the chip is stopped after the probe");
	check(bad_chunks == 0, "the firmware arrives as it is in the file");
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
	printf("%d commands, %d frames, memory %u of %u KB, %d blocks of the heap more than after the start\n", cmd_seen, frames, s.mem_used >> 10,
	    s.mem_size >> 10, blocks - before);
	phe_iwm_down();
	check(!running || R(IWM_CSR_RESET) != 0, "down");
	printf("iwm_test: %d checks, %d failed%s\n", checks, failures, made ? "" : " (real firmware file)");
	return failures != 0;
}
