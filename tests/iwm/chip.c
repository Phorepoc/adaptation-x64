/* Copyright The Phorepoc Authors
 * SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later */

/* chip.c -- a pretended chip of the 7000 family for the WiFi driver (os/kernel/x86/wlan with OpenBSD's iwm), and the board under it, in a program of the
 * build machine. The registers are plain memory; whenever the driver waits, work() looks at what the driver has asked for and does it: it takes the
 * pieces of the firmware by DMA and compares them with the file, says "alive", answers the commands out of the command ring, sends the frames of the
 * other rings through chip_sends() and reports on them. Every address the driver gives the chip must lie in the DMA region. */
#ifdef CHIP_IN_KERNEL
#include "ekern/chipk.h"
#else
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#endif
#include "chip.h"
#define __packed __attribute__((__packed__))
#define nitems(a) (sizeof(a) / sizeof((a)[0]))
/* what if_iwmreg.h takes from elsewhere */
typedef uint64_t bus_addr_t;
struct ieee80211_frame { uint8_t b[24]; };
#define ETHER_ADDR_LEN		6
#define IEEE80211_NWID_LEN	32
#define le32_to_cpup(p)		(*(const uint32_t *)(p))
#include "sys/dev/pci/if_iwmreg.h"
#define IWM_STATION_ID 0				/* if_iwmvar.h */

uint32_t chip_regs[0x2000 / 4];
#define R(o) chip_regs[(o) / 4]
static uint64_t KPa = 0x123456000ull;			/* above 4 GB: the high bits must arrive too. In the kernel the region's real place */
static uint8_t *region;
static size_t region_size;
uint64_t now = 5000000;
int chip_interrupt;
int checks, failures;
const uint8_t chip_mac[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x55 };
struct chip_orders chip_do;
struct chip_state chip;
int (*chip_sends)(const uint8_t *, int, int);
void (*chip_scanning)(void);
int chip_heap_blocks, chip_kicked;

void
check(int ok, const char *what)
{
	checks++;
	if (!ok) {
		failures++;
		printf("FAIL: %s\n", what);
	}
}

int chip_dma;						/* times the chip has reached into memory */
static void *
at(uint64_t pa, size_t n)
{
	chip_dma++;
	if (pa < KPa || pa + n > KPa + region_size) {
		printf("FAIL: the chip was given %llx + %zu, outside the region\n", (unsigned long long)pa, n);
		exit(1);
	}
	return region + (pa - KPa);
}

/* --- the firmware file */
static uint8_t *fw;
static size_t fw_size;

static void
tlv(uint32_t type, const void *data, uint32_t len)
{
	struct { uint32_t type, len; } h = { type, len };

	memcpy(fw + fw_size, &h, 8);
	memcpy(fw + fw_size + 8, data, len);
	fw_size += 8 + (len + 3) / 4 * 4;
}

int
chip_firmware(const char *file)
{
	static uint32_t sec[100000];
	const uint32_t phy = 0x00330000 | 0x3, channels = 40;
	struct iwm_tlv_ucode_header *h;
	int i, k;

#ifdef CHIP_IN_KERNEL
	fw = calloc(1, 1 << 20);
#else
	FILE *f;

	fw = calloc(1, 4 << 20);
	if (file != NULL) {
		if ((f = fopen(file, "rb")) == NULL)
			return -1;
		fw_size = fread(fw, 1, 4 << 20, f);
		fclose(f);
		return 0;
	}
#endif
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
	return 0;
}

void
chip_power(void)
{
	R(IWM_CSR_HW_REV) = 0x210;
	R(IWM_CSR_GP_CNTRL) = IWM_CSR_GP_CNTRL_REG_FLAG_MAC_CLOCK_READY | IWM_CSR_GP_CNTRL_REG_FLAG_HW_RF_KILL_SW;
	R(IWM_FH_MEM_RSSR_RX_STATUS_REG) = IWM_FH_RSSR_CHNL0_RX_STATUS_CHNL_IDLE;
	R(IWM_FH_TSSR_TX_STATUS_REG) = 0xffffffff;
}

/* --- towards the driver */
static int rb, ict;

static void
interrupt(uint32_t cause)
{
	chip_interrupt = 1;
	if (R(IWM_CSR_DRAM_INT_TBL_REG) & IWM_CSR_DRAM_INT_TBL_ENABLE) {
		uint32_t *t = at((uint64_t)(R(IWM_CSR_DRAM_INT_TBL_REG) & 0xffffff) << 12, 4096);
		t[ict++ % 1024] |= (cause & 0xff) | (cause >> 16 & 0xff00);
		R(IWM_CSR_INT) = 0;
	} else
		R(IWM_CSR_INT) |= cause;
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
	interrupt(IWM_CSR_INT_BIT_FH_RX);
}

static int header(const uint8_t *f) { return (f[0] & 0x8c) == 0x88 ? 26 : 24; }

void
chip_hears(const uint8_t *frame, int len, int channel, int dbm)
{
	struct iwm_rx_phy_info phy;
	static uint8_t b[4 + 2400 + 8], plain[2400];
	uint32_t status = IWM_RX_MPDU_RES_STATUS_CRC_OK | IWM_RX_MPDU_RES_STATUS_OVERRUN_OK;
	const int hdr = header(frame);
	uint64_t pn;

	if (!chip.running || chip_do.mute)
		return;
	memcpy(b + 4, frame, len);
	if ((frame[0] & 0x0c) == 0x08 && (frame[1] & 0x40) && !(frame[4] & 1) && chip.key) {
		const int n = t_ccmp_open(chip.key_value, frame, hdr, len, plain, &pn);
		status |= IWM_RX_MPDU_RES_STATUS_SEC_CCM_ENC | IWM_RX_MPDU_RES_STATUS_DEC_DONE;
		if (n >= 0) {
			status |= IWM_RX_MPDU_RES_STATUS_MIC_OK;
			memcpy(b + 4 + hdr + 8, plain + hdr, n - hdr);	/* the CCMP header stays */
			if (!chip_do.keep_mic)
				len -= 8;
		}
	} else if ((frame[0] & 0x0c) == 0x08 && (frame[1] & 0x40))
		status |= IWM_RX_MPDU_RES_STATUS_SEC_CCM_ENC;
	memset(&phy, 0, sizeof(phy));
	phy.cfg_phy_cnt = 8;
	phy.channel = channel;
	phy.rate_n_flags = 0xb;						/* 36 Mbit/s */
	phy.system_timestamp = now;
	phy.non_cfg_phy[IWM_RX_INFO_ENERGY_ANT_ABC_IDX] = -dbm;
	deliver(IWM_REPLY_RX_PHY_CMD, 0, 0, 0x80, &phy, sizeof(phy));
	b[0] = len;
	b[1] = len >> 8;
	memcpy(b + 4 + len, &status, 4);
	deliver(IWM_REPLY_RX_MPDU_CMD, 0, 0, 0x80, b, 4 + len + 4);
}

void
chip_misses_beacons(int n)
{
	struct iwm_missed_beacons_notif m = { 0, n, n, n, 0 };

	if (chip.running && !chip_do.mute)
		deliver(IWM_MISSED_BEACONS_NOTIFICATION, 0, 0, 0x80, &m, sizeof(m));
}

/* --- the frames to send */
static uint32_t wrptr[32], rdptr[32];
static struct { int qid, idx; } held[256];			/* taken, no report given */
static int nheld;

static void
report(int qid, int idx, int status, int frames)
{
	struct { struct iwm_tx_resp r; uint32_t ssn; } __packed t;

	memset(&t, 0, sizeof(t));
	t.r.frame_count = frames;
	t.r.status.status = status;
	t.ssn = (idx + 1) % 256;
	deliver(IWM_TX_CMD, 0, idx, qid, &t, sizeof(t));
}

static void
transmit(int qid, int idx, const uint8_t *cmd, int cmdlen, const uint8_t *body, int bodylen)
{
	const struct iwm_tx_cmd *tx = (const void *)(cmd + 4);
	const uint8_t *h = cmd + 4 + sizeof(*tx);
	const int hdr = header(h);
	static uint8_t f[2600], g[2600];
	int len, acked, enc = (tx->sec_ctl & 7) == IWM_TX_CMD_SEC_CCM;

	check(chip.sta && chip.mac && chip.bound, "a frame only when the firmware knows the station");
	check(cmdlen == (int)(4 + sizeof(*tx)) + (hdr + 3) / 4 * 4, "the header fills its piece");
	check(tx->len == hdr + bodylen, "the length the chip is told");
	check(!!(h[1] & 0x40) == enc, "encrypted when its header says so, and only then");
	memcpy(f, h, hdr);
	memcpy(f + hdr, body, bodylen);
	len = hdr + bodylen;
	if (enc) {
		uint64_t pn = body[0] | body[1] << 8 | (uint64_t)body[4] << 16 | (uint64_t)body[5] << 24 | (uint64_t)body[6] << 32 | (uint64_t)body[7] << 40;
		check(memcmp(tx->key, chip.key_value, 16) == 0, "the key in the order to send is the station's");
		memcpy(g, h, hdr);
		memcpy(g + hdr, body + 8, bodylen - 8);
		len = t_ccmp_seal(tx->key, pn, body[3] >> 6, g, hdr, hdr + bodylen - 8, f);
	}
	chip.sent++;
	acked = chip_sends != NULL ? chip_sends(f, len, enc) : 0;
	if (chip_do.swallow) {
		held[nheld].qid = qid;
		held[nheld++ % nitems(held)].idx = idx;
	} else
		report(qid, idx, acked ? IWM_TX_STATUS_SUCCESS : IWM_TX_STATUS_FAIL_SHORT_LIMIT, 1);
}

/* --- the commands */
static int scan_wait, scan_group, loading, init_image, chunks;
static int of_init, of_rt;					/* pieces of this load that the file has in the one image or in the other */
static size_t loaded;

/* Counts a piece; 0 = it is not in the file */
static int
piece(const uint8_t *p, size_t len)
{
	size_t at = sizeof(struct iwm_tlv_ucode_header);
	int found = 0;

	while (at + 8 <= fw_size) {
		const uint32_t type = *(uint32_t *)(fw + at), n = *(uint32_t *)(fw + at + 4);
		const int init = type == IWM_UCODE_TLV_SEC_INIT || type == IWM_UCODE_TLV_SECURE_SEC_INIT;
		const int rt = type == IWM_UCODE_TLV_SEC_RT || type == IWM_UCODE_TLV_SECURE_SEC_RT;
		if (at + 8 + n > fw_size)
			break;
		if ((init || rt) && n >= len && memmem(fw + at + 8, n, p, len) != NULL) {
			found = 1;
			of_init += init;
			of_rt += rt;
		}
		at += 8 + (n + 3) / 4 * 4;
	}
	return found;
}

static void
command(const struct iwm_cmd_header *h, const uint8_t *data, int len)
{
	static union { uint8_t b[3000]; uint32_t status; struct iwm_nvm_access_resp nvm; struct iwm_time_event_resp te; } r;
	const int code = h->flags == 0 ? h->code : h->flags << 8 | h->code;
	int n = 4, i;

	memset(&r, 0, sizeof(r));
	chip.commands++;
	switch (code) {
	case IWM_NVM_ACCESS_CMD: {
		const struct iwm_nvm_access_cmd *c = (const void *)data;
		uint16_t *w = (uint16_t *)r.nvm.data;
		r.nvm.type = c->type;
		r.nvm.offset = c->offset;
		n = sizeof(r.nvm);
		if (c->type == IWM_NVM_SECTION_TYPE_HW) {
			for (i = 0; i < 6; i++)
				((uint8_t *)(w + IWM_HW_ADDR))[i ^ 1] = chip_mac[i];
			r.nvm.length = 200;
		} else if (c->type == IWM_NVM_SECTION_TYPE_SW) {
			w[IWM_SKU] = IWM_NVM_SKU_CAP_BAND_24GHZ | IWM_NVM_SKU_CAP_BAND_52GHZ | IWM_NVM_SKU_CAP_11N_ENABLE | IWM_NVM_SKU_CAP_11AC_ENABLE;
			for (i = 0; i < 39; i++)
				w[(IWM_NVM_CHANNELS) + i] = IWM_NVM_CHANNEL_VALID | IWM_NVM_CHANNEL_ACTIVE;
			r.nvm.length = 400;
		} else
			r.nvm.status = 1;
		n += r.nvm.length;
		break;
	}
	case IWM_ADD_STA: {
		const struct iwm_add_sta_cmd *c = (const void *)data;
		r.status = chip_do.refuse_sta ? IWM_ADD_STA_STATIONS_OVERLOAD : IWM_ADD_STA_SUCCESS;
		if (c->sta_id == IWM_STATION_ID && !chip_do.refuse_sta) {
			check(c->add_modify == 0 ? !chip.sta && chip.bound : chip.sta, "a station is added once, then changed");
			chip.sta = 1;
		}
		break;
	}
	case IWM_REMOVE_STA:
		check(chip.sta, "only a station that is there is removed");
		chip.sta = chip.key = 0;
		break;
	case IWM_ADD_STA_KEY: {
		const struct iwm_add_sta_key_common *c = (const void *)data;
		check(chip.sta, "a key for a station that is there");
		if (c->key_flags & IWM_STA_KEY_NOT_VALID) {
			chip.key = 0;
			chip.keys_deleted++;
		} else {
			check(!(c->key_flags & IWM_STA_KEY_MULTICAST), "only the key for two goes to the chip");
			chip.key = 1;
			chip.keys_set++;
			memcpy(chip.key_value, c->key, 16);
		}
		break;
	}
	case IWM_MAC_CONTEXT_CMD: {
		const struct iwm_mac_ctx_cmd *c = (const void *)data;
		if (c->action == IWM_FW_CTXT_ACTION_REMOVE) {
			check(chip.mac && !chip.bound, "a context is removed last");
			chip.mac = chip.assoc = 0;
			break;
		}
		check(c->action == IWM_FW_CTXT_ACTION_ADD ? !chip.mac : chip.mac, "a context is added once, then changed");
		chip.mac = 1;
		memcpy(chip.bssid, c->bssid_addr, 6);
		check(memcmp(c->node_addr, chip_mac, 6) == 0, "the context has the station's own address");
		chip.assoc = c->sta.is_assoc;
		chip.aid = c->sta.assoc_id;
		chip.dtim = c->sta.dtim_interval;
		break;
	}
	case IWM_BINDING_CONTEXT_CMD:
		chip.bound = ((const struct iwm_binding_cmd *)data)->action != IWM_FW_CTXT_ACTION_REMOVE;
		break;
	case IWM_PHY_CONTEXT_CMD: {
		const struct iwm_phy_context_cmd *c = (const void *)data;
		if (c->id_and_color == 0)				/* the first of them is the station's */
			chip.channel = c->ci.channel;
		break;
	}
	case IWM_TIME_EVENT_CMD:
		n = sizeof(r.te);
		r.te.unique_id = 7;
		break;
	case IWM_TXPATH_FLUSH:
		deliver(h->code, h->flags, h->idx, h->qid, &r, n);
		for (i = 0; i < nheld; i++)
			report(held[i].qid, held[i].idx, IWM_TX_STATUS_FAIL_FIFO_FLUSHED, 1);
		nheld = 0;
		return;
	case IWM_MAC_PM_POWER_TABLE:
		chip.power_cmds++;
		break;
	case IWM_MCC_UPDATE_CMD:
		n = sizeof(struct iwm_mcc_update_resp_v3);
		break;
	case IWM_SCAN_OFFLOAD_ABORT_CMD:
	case IWM_LONG_GROUP << 8 | IWM_SCAN_ABORT_UMAC:
		r.status = code == IWM_SCAN_OFFLOAD_ABORT_CMD ? scan_wait ? IWM_CAN_ABORT_STATUS : 2 : 0;
		if (scan_wait)
			scan_wait = 1;					/* its end is told a moment later */
		break;
	}
	deliver(h->code, h->flags, h->idx, h->qid, &r, n);
	if (init_image && code == IWM_PHY_CONFIGURATION_CMD) {
		struct { struct iwm_calib_res_notif_phy_db h; uint8_t d[40]; } __packed c = { { IWM_PHY_DB_CFG, 40 } };
		deliver(IWM_CALIB_RES_NOTIF_PHY_DB, 0, 0, 0x80, &c, sizeof(c));
		deliver(IWM_INIT_COMPLETE_NOTIF, 0, 0, 0x80, &c, 0);
	}
	if (code == IWM_SCAN_OFFLOAD_REQUEST_CMD || code == (IWM_LONG_GROUP << 8 | IWM_SCAN_REQ_UMAC)) {
		chip.scans++;
		scan_group = h->flags;
		scan_wait = chip_do.endless_scan ? -1 : 50;
		if (code == IWM_SCAN_OFFLOAD_REQUEST_CMD) {
			const struct iwm_scan_req_lmac *q = (const void *)data;
			const struct iwm_scan_channel_cfg_lmac *c = (const void *)q->data;
			chip.scan_channels = q->n_channels;
			chip.scan_directed = q->direct_scan[0].len;
			for (i = 0; i < q->n_channels && i < (int)nitems(chip.scan_list); i++)
				chip.scan_list[i] = c[i].channel_num;
		}
	}
}

/* A scan takes its time: its end comes long after the answer to its command */
static void
scan(void)
{
	static const uint8_t z[200];

	if (scan_wait == 0)
		return;
	if (chip_scanning != NULL)
		chip_scanning();
	if (scan_wait > 0 && --scan_wait == 0) {
		if (scan_group)
			deliver(IWM_SCAN_COMPLETE_UMAC, 0, 0, 0x80, z, sizeof(struct iwm_umac_scan_complete));
		else
			deliver(IWM_SCAN_ITERATION_COMPLETE, 0, 0, 0x80, z, sizeof(struct iwm_lmac_scan_complete_notif));
	}
}

void
chip_fault(void)
{
	chip_do.mute = 1;
	interrupt(IWM_CSR_INT_BIT_SW_ERR);
}

void
chip_nonsense(void)
{
	check(nheld > 0, "a frame to report on");
	report(held[0].qid, held[0].idx, IWM_TX_STATUS_SUCCESS, 0);
}

/* The driver writes a register (phe_iwm_bsd.h, PHE_IWM_REG_HOOK) */
void
phe_iwm_test_write(unsigned long o, uint32_t v)
{
	if (o == IWM_HBUS_TARG_WRPTR)
		wrptr[v >> 8 & 31] = v & 0xff;
	if (o == IWM_CSR_INT || o == IWM_CSR_FH_INT_STATUS)
		R(o) &= ~v;						/* a one clears */
	else
		R(o) = v;
	if (o == IWM_CSR_RESET && (v & IWM_CSR_RESET_REG_FLAG_STOP_MASTER)) {
		R(o) |= IWM_CSR_RESET_REG_FLAG_MASTER_DISABLED;
		chip.running = 0;
		scan_wait = 0;
		R(IWM_CSR_DRAM_INT_TBL_REG) = 0;
	}
}

static void
rings(void)
{
	static uint8_t cmd[4096];
	int q, k, n;

	for (q = 0; q < (int)nitems(wrptr); q++)
		for (; rdptr[q] != wrptr[q]; rdptr[q] = (rdptr[q] + 1) % 256) {
			const struct iwm_tfd *d = (const struct iwm_tfd *)at((uint64_t)R(IWM_FH_MEM_CBBC_QUEUE(q)) << 8, 256 * sizeof(*d)) + rdptr[q];
			const uint8_t *p[20] = { 0 };
			int l[20] = { 0 };
			const struct iwm_cmd_header *h;
			for (k = 0; k < (d->num_tbs & 0x1f) && k < 20; k++) {
				l[k] = d->tbs[k].hi_n_len >> 4;
				p[k] = at((uint64_t)(d->tbs[k].hi_n_len & 0xf) << 32 | d->tbs[k].lo, l[k]);
			}
			h = (const void *)p[0];
			check(h->idx == (int)rdptr[q] && h->qid == q, "a command carries its place in the ring");
			if (chip_do.mute)
				continue;
			if (h->flags == 0 && h->code == IWM_TX_CMD) {
				check((d->num_tbs & 0x1f) == 3, "a frame has three pieces");
				memcpy(cmd, p[0], l[0]);
				memcpy(cmd + l[0], p[1], l[1]);
				transmit(q, rdptr[q], cmd, l[0] + l[1], p[2], l[2]);
			} else {
				n = h->flags != 0 ? 8 : 4;
				command(h, p[0] + n, l[0] - n);
			}
		}
}

void
chip_work(void)
{
	const int ch = IWM_FH_SRVC_CHNL;
	uint32_t v;

	if (chip.running && !chip_do.mute)
		scan();
	v = R(IWM_FH_TCSR_CHNL_TX_CONFIG_REG(ch));
	if (!chip.running && (v & IWM_FH_TCSR_TX_CONFIG_REG_VAL_DMA_CHNL_ENABLE)) {	/* a piece of the firmware */
		const uint32_t c1 = R(IWM_FH_TFDIB_CTRL1_REG(ch)), len = c1 & 0xfffff;
		const uint64_t pa = (uint64_t)(c1 >> 28) << 32 | R(IWM_FH_TFDIB_CTRL0_REG(ch));
		const uint8_t *p = at(pa, len);
		if (!loading) {
			loaded = 0;
			chunks = of_init = of_rt = 0;
			loading = 1;
		}
		if (!piece(p, len))
			chip.bad_pieces++;
		loaded += len;
		chunks++;
		R(IWM_FH_TCSR_CHNL_TX_CONFIG_REG(ch)) = 0;
		R(IWM_CSR_FH_INT_STATUS) = IWM_CSR_FH_INT_TX_MASK;
		interrupt(IWM_CSR_INT_BIT_FH_TX);
		return;
	}
	if (loading && R(IWM_CSR_RESET) == 0 && !chip_do.mute) {			/* the processor of the chip is let go */
		struct iwm_alive_resp_v3 a;
		loading = 0;
		chip.starts++;
		init_image = of_init > of_rt;
		rb = 0;
		ict = 0;
		nheld = 0;
		scan_wait = 0;
		memset(wrptr, 0, sizeof(wrptr));
		memset(rdptr, 0, sizeof(rdptr));
		chip.mac = chip.bound = chip.sta = chip.key = chip.assoc = 0;
		chip.running = 1;
		memset(&a, 0, sizeof(a));
		a.status = IWM_ALIVE_STATUS_OK;
		a.scd_base_ptr = 0xa02c00;
		memset(at((uint64_t)R(IWM_FH_RSCSR_CHNL0_STTS_WPTR_REG) << 4, 16), 0, 16);
		deliver(IWM_ALIVE, 0, 0, 0x80, &a, sizeof(a));
		printf("chip: %zu bytes of firmware in %d pieces, alive\n", loaded, chunks);
		interrupt(IWM_CSR_INT_BIT_ALIVE | IWM_CSR_INT_BIT_FH_RX);
		return;
	}
	if (chip.running)
		rings();
}

#ifdef CHIP_IN_KERNEL
void
chip_memory(void *va, uint64_t pa, size_t n)
{
	region = va;
	KPa = pa;
	region_size = n;
}

const void *
chip_file(size_t *size)
{
	*size = fw_size;
	return fw;
}
#else
/* --- the board */
static int broken;						/* the driver has said that it is */
void phe_iwm_puts(const char *s) { fputs(s, stdout); if (strstr(s, "stopped for good") != NULL) broken = 1; }
uint64_t phe_iwm_time_us(void) { return now; }
void phe_iwm_delay_us(unsigned int us) { now += us; }
void
phe_iwm_wait_us(unsigned int us)
{
	if (broken && ++broken > 10) {				/* phe_iwm_panic() waits for ever when it cannot leave */
		printf("FAIL: the thread does not come out of a broken driver\n");
		exit(1);
	}
	now += us / 4 + 1;
	chip_work();
}
uint32_t phe_iwm_pci_read(int reg) { return reg == 4 ? 0x00100006 : reg == 0x34 ? 0x40 : reg == 0x40 ? 0x10 : 0; }
void phe_iwm_pci_write(int reg, uint32_t v) {}
void *phe_iwm_heap_alloc(size_t n) { chip_heap_blocks++; return calloc(1, n); }
void phe_iwm_heap_free(void *p) { if (p != NULL) chip_heap_blocks--; free(p); }
void phe_iwm_lock(void) {}
void phe_iwm_unlock(void) {}
void a64wlan_kick_tx(void) { chip_kicked++; }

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
#endif
