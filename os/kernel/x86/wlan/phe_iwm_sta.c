/* Copyright The Phorepoc Authors
 * SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later */

/* phe_iwm_sta.c -- a64wlan_api.h over the OpenBSD iwm driver: the chip as a station under the system's own WLAN stack. Part of phe_iwm.c (it needs the
 * driver's functions and its softc).
 *
 * The stack (the 2010 UMAC, over a64wlanpdd.cpp) decides and writes the frames: authentication, association, the handshake, when to leave. The driver's
 * state machine is used for what the firmware has to know: a64wlan_join = its AUTH (channel, station), a64wlan_assoc = its RUN, a64wlan_leave = its INIT.
 * What OpenBSD's 802.11 layer would take out of the base station's frames for the driver (rates, DTIM, slot time, protection, WMM) is read here.
 * Keys: the chip does CCMP for the pairwise key. Frames to a group stay encrypted (the driver does not give the chip that key) and are opened here.
 *
 * A chip that does not answer or reports a fault is stopped and A64WLAN_EV_DEAD says so. It is not started again on its own: the stack does that. Every
 * wait ends: a command after 1 s, a scan after scan_limit(), a frame after 15 s, a silent base station after BEACON_MS.
 * One thread runs all of this, except a64wlan_tx, a64wlan_set_beacon_lost and the readers, which any thread may call. */
#include "a64wlan_api.h"
#include "phe_iwm_ccmp.h"

enum {
	TX_SLOTS = 32,
	FRAME_MAX = 2400,
	BEACON_MS = 3000,		/* a base station is lost after this at the earliest */
	STATUS_S = 30
};

struct sta_tx {
	struct sta_tx *next;
	void *cookie;
	unsigned int len, sec;
	uint8_t frame[FRAME_MAX];
};

struct sta_group {
	int cam;			/* the number a64wlan_set_key was given; -1 = no key */
	AES_CTX ctx;
};

static struct {
	int up, generation;
	struct sta_tx *slots, *free, *head, *tail;	/* under phe_iwm_lock() */
	int sending;					/* inside iwm_tx */
	uint64_t oerrors;
	unsigned int tx_done, rx_frames, rx_forged, rx_no_key, no_slot;

	int aborting;
	struct timeout scan_to, tick_to;

	struct sta_group group[4];
	int pairwise;					/* its number, -1 = none */
	AES_CTX pairwise_ctx;
	int mic;					/* -1 = not seen yet, else the bytes of MIC the firmware leaves */

	uint64_t last_heard;
	unsigned int beacons, beacons_needed;		/* heard since the last change of the firmware's filter */
	unsigned int ticks;
	int lost, hw_lost;
	uint8_t bounce[FRAME_MAX + PHE_CCMP_MIC];
} sta = { .pairwise = -1, .mic = -1 };

static a64wlan_rx_sink_fn rx_sink;
static a64wlan_tx_sink_fn tx_sink;
static a64wlan_event_sink_fn event_sink;
static void *rx_ctx, *tx_ctx, *event_ctx;
void (*a64wlan_status_hook)(void);

void a64wlan_set_rx_sink(a64wlan_rx_sink_fn f, void *ctx) { rx_ctx = ctx; rx_sink = f; }
void a64wlan_set_tx_sink(a64wlan_tx_sink_fn f, void *ctx) { tx_ctx = ctx; tx_sink = f; }
void a64wlan_set_event_sink(a64wlan_event_sink_fn f, void *ctx) { event_ctx = ctx; event_sink = f; }

static void
event(unsigned int e)
{
	if (event_sink != NULL)
		event_sink(event_ctx, e);
}

static struct ieee80211com *ic(void) { return &gSc->sc_ic; }

/* --- a fault of the driver's own (phe_iwm_panic) leaves through here: every call from the thread below this line starts with GUARD */
static void *guard[5];
static int guarded;
#define GUARD(result) do { if (__builtin_setjmp(guard)) { guarded = 0; return result; } guarded = 1; } while (0)
#define UNGUARD() ((void)(guarded = 0))

/* --- frames to send */
static void
completed(void *cookie, int acked)
{
	sta.tx_done++;
	if (tx_sink != NULL)
		tx_sink(tx_ctx, cookie, acked);
}

/* m_freem() of a frame that iwm_tx() was given: the chip is through with it, or it was given up */
void
phe_iwm_tx_freed(void *cookie)
{
	const struct ifnet *ifp = &gSc->sc_ic.ic_if;
	const int failed = ifp->if_oerrors != sta.oerrors;	/* iwm_rx_tx_cmd_single() has just counted it */

	sta.oerrors = ifp->if_oerrors;
	completed(cookie, !failed && !sta.sending && sta.up && sta.generation == gSc->sc_generation);
}

static struct sta_tx *
next_to_send(void)
{
	struct sta_tx *t;

	phe_iwm_lock();
	t = sta.head;
	if (t != NULL && (sta.head = t->next) == NULL)
		sta.tail = NULL;
	phe_iwm_unlock();
	return t;
}

static void
give_back(struct sta_tx *t)
{
	phe_iwm_lock();
	t->next = sta.free;
	sta.free = t;
	phe_iwm_unlock();
}

static void
drop_queue(void)
{
	struct sta_tx *t;
	void *cookie;

	while ((t = next_to_send()) != NULL) {
		cookie = t->cookie;
		give_back(t);
		completed(cookie, 0);
	}
}

int
a64wlan_tx(const unsigned char *frame, unsigned int len, unsigned int mgmt, void *cookie, unsigned int sec)
{
	struct sta_tx *t;

	if (!sta.up)
		return -ENODEV;
	if (len < sizeof(struct ieee80211_frame) || len > FRAME_MAX)
		return -EINVAL;
	phe_iwm_lock();
	t = sta.free;
	if (t != NULL)
		sta.free = t->next;
	else
		sta.no_slot++;
	phe_iwm_unlock();
	if (t == NULL)
		return -ENOSPC;
	memcpy(t->frame, frame, len);
	t->len = len;
	t->sec = sec;
	t->cookie = cookie;
	t->next = NULL;
	phe_iwm_lock();
	if (sta.tail != NULL)
		sta.tail->next = t;
	else
		sta.head = t;
	sta.tail = t;
	phe_iwm_unlock();
	a64wlan_kick_tx();
	return 0;
}

static void
send(struct sta_tx *t)
{
	struct iwm_softc *sc = gSc;
	struct ieee80211_node *ni = ic()->ic_bss;
	struct ieee80211_frame *wh = (void *)t->frame;
	const unsigned int hdr = ieee80211_get_hdrlen(wh);
	void *cookie = t->cookie;
	struct mbuf *m = NULL;
	int ac = EDCA_AC_BE;

	if (ieee80211_has_qos(wh))
		ac = ieee80211_up_to_ac(ic(), ieee80211_get_qos(wh) & IEEE80211_QOS_TID);
	if (t->sec == A64WLAN_SEC_AES && sta.pairwise >= 0 && t->len >= hdr + PHE_CCMP_HDR && !IEEE80211_IS_MULTICAST(wh->i_addr1)) {
		/* The caller has written the CCMP header. The driver writes it too, from its own counter: that one continues from the caller's number */
		const uint8_t *iv = t->frame + hdr;
		const uint64_t pn = iv[0] | (uint64_t)iv[1] << 8 | (uint64_t)iv[4] << 16 | (uint64_t)iv[5] << 24 | (uint64_t)iv[6] << 32 |
		    (uint64_t)iv[7] << 40;
		ni->ni_pairwise_key.k_tsc = pn - 1;
		memmove(t->frame + hdr, iv + PHE_CCMP_HDR, t->len - hdr - PHE_CCMP_HDR);
		t->len -= PHE_CCMP_HDR;
		wh->i_fc[1] |= IEEE80211_FC1_PROTECTED;
		m = MCLGETL(NULL, M_DONTWAIT, t->len);
	} else if (t->sec == A64WLAN_SEC_NONE && !(wh->i_fc[1] & IEEE80211_FC1_PROTECTED))
		m = MCLGETL(NULL, M_DONTWAIT, t->len);
	if (m != NULL) {
		memcpy(mtod(m, void *), t->frame, t->len);
		m->m_len = m->m_pkthdr.len = t->len;
		m->m_pkthdr.ph_cookie = cookie;
		m->m_flags |= M_PHE_TX;
	}
	give_back(t);
	if (m == NULL) {
		completed(cookie, 0);				/* no key, a cipher the chip is not used for, or no memory */
		return;
	}
	/* The firmware stays on the channel for a station that is not associated only as long as it was told to */
	if (ic()->ic_state == IEEE80211_S_AUTH && !(sc->sc_flags & IWM_FLAG_TE_ACTIVE))
		iwm_protect_session(sc, (void *)ni, ni->ni_intval * 2, ni->ni_intval / 2);
	sta.sending = 1;
	ieee80211_ref_node(ni);
	if (iwm_tx(sc, m, ni, ac) != 0)				/* it has freed m */
		ieee80211_release_node(ic(), ni);
	else
		ic()->ic_if.if_timer = 1;			/* iwm_watchdog() from the next tick on */
	sta.sending = 0;
}

static void
send_queue(void)
{
	struct sta_tx *t;

	if (sta.up && ic()->ic_state < IEEE80211_S_AUTH) {
		drop_queue();
		return;
	}
	while (sta.up && gSc->qfullmsk == 0 && !(gSc->sc_flags & IWM_FLAG_TXFLUSH) && (t = next_to_send()) != NULL)
		send(t);
}

void a64wlan_tx_flush(void) { a64wlan_kick_tx(); }
unsigned int a64wlan_tx_done_count(void) { return sta.tx_done; }

void
a64wlan_tx_report(void)
{
	printf("iwm0: %u frames came back from sending, %u without a place; received %u, %u forged, %u without a key\n", sta.tx_done, sta.no_slot,
	    sta.rx_frames, sta.rx_forged, sta.rx_no_key);
}

/* --- the end of the chip's work, wanted or not */
static void
forget_network(void)
{
	struct ieee80211_node *ni = ic()->ic_bss;
	int i;

	ni->ni_flags = 0;
	ni->ni_associd = 0;
	ni->ni_dtimperiod = ni->ni_dtimcount = 0;
	memset(&ni->ni_pairwise_key, 0, sizeof(ni->ni_pairwise_key));
	memset(&sta.pairwise_ctx, 0, sizeof(sta.pairwise_ctx));
	sta.pairwise = -1;
	for (i = 0; i < 4; i++) {
		memset(&sta.group[i], 0, sizeof(sta.group[i]));
		sta.group[i].cam = -1;
	}
	sta.lost = sta.hw_lost = 0;
	sta.beacons = 0;
}

static void
dead(void)
{
	sta.up = 0;
	ic()->ic_if.if_flags &= ~IFF_UP;				/* iwm_init_task() shall not start it again */
	timeout_del(&sta.scan_to);
	timeout_del(&sta.tick_to);
	drop_queue();
	forget_network();
	printf("iwm0: the chip is stopped after a fault\n");
	event(A64WLAN_EV_DEAD);
}

/* The state machine has arrived (new_state() of phe_iwm_80211.c). INIT with another generation: iwm_stop() was here */
void
phe_iwm_sta_state(int to)
{
	if (to == IEEE80211_S_INIT && sta.up && sta.generation != gSc->sc_generation)
		dead();
}

static void
chip_failed(const char *what)
{
	if (!sta.up)
		return;
	printf("iwm0: %s\n", what);
	if (ic()->ic_if.if_flags & IFF_RUNNING)
		iwm_stop(&ic()->ic_if);					/* -> dead() */
	if (sta.up)
		dead();
}

/* phe_iwm_panic() after phe_iwm_silence(): the driver is not entered again, the thread goes on. Returns only when no call of this file is on the stack */
void
phe_iwm_sta_panic(void)
{
	struct mbuf *m;
	int q, i;

	if (sta.up) {
		sta.up = 0;
		for (q = 0; q < nitems(gSc->txq); q++)			/* the driver does not free them any more */
			for (i = 0; i < nitems(gSc->txq[q].data); i++)
				if ((m = gSc->txq[q].data[i].m) != NULL && (m->m_flags & M_PHE_TX)) {
					m->m_flags &= ~M_PHE_TX;
					completed(m->m_pkthdr.ph_cookie, 0);
				}
		drop_queue();
		event(A64WLAN_EV_DEAD);
	}
	if (guarded)
		__builtin_longjmp(guard, 1);
}

/* To a state of the driver's state machine and back with the result. Its task, which talks to the firmware, runs inside phe_iwm_work() */
static int
go(enum ieee80211_state to)
{
	ieee80211_new_state(ic(), to, -1);
	phe_iwm_work();
	return sta.up && ic()->ic_state == to ? 0 : -EIO;
}

/* --- scans */
static void
scan_late(void *arg)
{
	printf("iwm0: a scan does not end\n");
	task_add(systq, &gSc->init_task);				/* iwm_stop() -> dead() */
}

/* ieee80211_end_scan() */
void
phe_iwm_sta_scan_done(void)
{
	timeout_del(&sta.scan_to);
	if (sta.aborting)
		wakeup(&sta.aborting);
	else if (sta.up)
		event(A64WLAN_EV_SCAN_DONE);
}

static int
end_scan(void)
{
	struct iwm_softc *sc = gSc;
	int err;

	if (!(sc->sc_flags & (IWM_FLAG_SCANNING | IWM_FLAG_BGSCAN)))
		return 0;
	/* As iwm_scan_abort(), but the flags stay until the firmware says that the scan is over: its message must not be taken for the end of the next */
	sta.aborting = 1;
	err = isset(sc->sc_enabled_capa, IWM_UCODE_TLV_CAPA_UMAC_SCAN) ? iwm_umac_scan_abort(sc) : iwm_lmac_scan_abort(sc);
	if (sta.up && (err == 0 || err == EBUSY) && (sc->sc_flags & (IWM_FLAG_SCANNING | IWM_FLAG_BGSCAN)))
		tsleep_nsec(&sta.aborting, 0, "iwmabort", MSEC_TO_NSEC(500));
	sta.aborting = 0;
	timeout_del(&sta.scan_to);
	if (!sta.up)
		return -EIO;
	if (err != 0 && err != EBUSY) {
		chip_failed("no answer to the end of a scan");
		return -EIO;
	}
	sc->sc_flags &= ~(IWM_FLAG_SCANNING | IWM_FLAG_BGSCAN);
	return 0;
}

static int
start_scan(const unsigned char *channels, unsigned int n, const unsigned char *ssid, unsigned int ssid_len)
{
	struct ieee80211com *c = ic();
	u_int16_t flags[IEEE80211_CHAN_MAX + 1];
	unsigned int i, k, wanted = 0;
	int err = 0;

	if (!sta.up)
		return -ENODEV;
	if (gSc->sc_flags & (IWM_FLAG_SCANNING | IWM_FLAG_BGSCAN))
		return -EBUSY;
	if (c->ic_state == IEEE80211_S_AUTH)
		return -EBUSY;						/* the firmware is held on the base station's channel */
	/* The driver scans every channel that has flags: the others have none while it writes its command */
	for (i = 0; i <= IEEE80211_CHAN_MAX; i++) {
		flags[i] = c->ic_channels[i].ic_flags;
		for (k = 0; k < n && channels[k] != i; k++)
			;
		if (k == n)
			c->ic_channels[i].ic_flags = 0;
		else if (flags[i] != 0)
			wanted++;
	}
	c->ic_des_esslen = min(ssid_len, IEEE80211_NWID_LEN);
	memset(c->ic_des_essid, 0, sizeof(c->ic_des_essid));
	memcpy(c->ic_des_essid, ssid, c->ic_des_esslen);
	if (wanted == 0)
		err = -EINVAL;
	else if (c->ic_state == IEEE80211_S_RUN)
		err = -iwm_bgscan(c);
	else
		err = go(IEEE80211_S_SCAN);
	for (i = 0; i <= IEEE80211_CHAN_MAX; i++)
		c->ic_channels[i].ic_flags = flags[i];
	if (err == 0 && !(gSc->sc_flags & (IWM_FLAG_SCANNING | IWM_FLAG_BGSCAN)))
		err = -EIO;
	if (err == 0)
		timeout_add_msec(&sta.scan_to, 4000 + 400 * wanted);	/* 110 ms a channel, 120 ms back at the base station after each */
	return err;
}

/* --- the base station */
static void
set_channel(struct ieee80211_node *ni, unsigned int channel)
{
	/* until the association tells what the base station takes */
	static const struct ieee80211_rateset bg = { 12, { 0x82, 0x84, 0x8b, 12, 18, 0x96, 24, 36, 48, 72, 96, 108 } };
	static const struct ieee80211_rateset a = { 8, { 0x8c, 18, 0x98, 36, 0xb0, 72, 96, 108 } };

	ni->ni_chan = &ic()->ic_channels[channel];
	ni->ni_rates = IEEE80211_IS_CHAN_5GHZ(ni->ni_chan) ? a : bg;
	ieee80211_setmode(ic(), IEEE80211_IS_CHAN_5GHZ(ni->ni_chan) ? IEEE80211_MODE_11A : IEEE80211_MODE_11G);
}

static int
leave(void)
{
	int err = 0;

	drop_queue();
	if (sta.up && ic()->ic_state > IEEE80211_S_SCAN) {
		err = end_scan();
		if (err == 0)
			err = go(IEEE80211_S_INIT);
	}
	if (gSc != NULL)
		forget_network();
	return err;
}

static int
join(unsigned int channel, const unsigned char *bssid, unsigned int interval)
{
	struct ieee80211com *c = ic();
	struct ieee80211_node *ni = c->ic_bss;
	int err;

	if (!sta.up)
		return -ENODEV;
	if (channel == 0 || channel > IEEE80211_CHAN_MAX || c->ic_channels[channel].ic_flags == 0)
		return -EINVAL;
	if ((err = leave()) != 0 || (err = end_scan()) != 0)
		return err;
	IEEE80211_ADDR_COPY(ni->ni_macaddr, bssid);
	IEEE80211_ADDR_COPY(ni->ni_bssid, bssid);
	ni->ni_intval = interval != 0 ? interval : 100;
	memset(ni->ni_tstamp, 0, sizeof(ni->ni_tstamp));
	ni->ni_rstamp = 0;
	ni->ni_capinfo = IEEE80211_CAPINFO_ESS;
	ni->ni_erp = 0;
	ni->ni_txrate = 0;
	set_channel(ni, channel);
	c->ic_flags &= ~(IEEE80211_F_SHSLOT | IEEE80211_F_SHPREAMBLE | IEEE80211_F_USEPROT);
	if (IEEE80211_IS_CHAN_5GHZ(ni->ni_chan))
		c->ic_flags |= IEEE80211_F_SHSLOT;
	sta.last_heard = phe_iwm_time_us();
	return go(IEEE80211_S_AUTH);
}

static const uint8_t *
element(const uint8_t *p, const uint8_t *end, uint8_t id)
{
	for (; end - p >= 2 && end - p >= 2 + p[1]; p += 2 + p[1])
		if (p[0] == id)
			return p;
	return NULL;
}

static void
add_rates(struct ieee80211_rateset *rs, const uint8_t *e)
{
	static const uint8_t known[] = { 2, 4, 11, 22, 12, 18, 24, 36, 48, 72, 96, 108 };
	unsigned int i, k, j;

	for (i = 0; e != NULL && i < e[1]; i++) {
		const uint8_t r = e[2 + i];
		for (k = 0; k < nitems(known) && known[k] != (r & IEEE80211_RATE_VAL); k++)
			;
		if (k == nitems(known) || rs->rs_nrates == IEEE80211_RATE_MAXSIZE)
			continue;
		for (j = 0; j < rs->rs_nrates && (rs->rs_rates[j] & IEEE80211_RATE_VAL) < (r & IEEE80211_RATE_VAL); j++)
			;
		if (j < rs->rs_nrates && (rs->rs_rates[j] & IEEE80211_RATE_VAL) == (r & IEEE80211_RATE_VAL))
			continue;
		memmove(rs->rs_rates + j + 1, rs->rs_rates + j, rs->rs_nrates - j);	/* slowest first: the rate control counts on it */
		rs->rs_rates[j] = r;
		rs->rs_nrates++;
	}
}

/* (Re)association response, accepted: the rates both can do, and whether the base station knows WMM */
static void
read_assoc(struct ieee80211_node *ni, const uint8_t *f, int len)
{
	static const uint8_t wmm[] = { 0x00, 0x50, 0xf2, 0x02 };
	const uint8_t *p = f + 30, *end = f + len;
	struct ieee80211_rateset rs = { 0 };

	if (len < 30 || (f[26] | f[27] << 8) != 0)
		return;
	add_rates(&rs, element(p, end, IEEE80211_ELEMID_RATES));
	add_rates(&rs, element(p, end, IEEE80211_ELEMID_XRATES));
	if (rs.rs_nrates > 0)
		ni->ni_rates = rs;
	for (; (p = element(p, end, IEEE80211_ELEMID_VENDOR)) != NULL; p += 2 + p[1])
		if (p[1] >= 4 && memcmp(p + 2, wmm, 4) == 0)
			ni->ni_flags |= IEEE80211_NODE_QOS;
}

static void
read_beacon(struct ieee80211_node *ni, const uint8_t *f, int len, uint32_t when)
{
	struct ieee80211com *c = ic();
	const uint8_t *end = f + len, *e;
	const int in_use = c->ic_state == IEEE80211_S_RUN;
	u_int32_t flags = c->ic_flags & ~(IEEE80211_F_SHSLOT | IEEE80211_F_SHPREAMBLE | IEEE80211_F_USEPROT);

	if (len < 36)
		return;
	memcpy(ni->ni_tstamp, f + 24, 8);
	ni->ni_rstamp = when;
	if ((f[32] | f[33] << 8) != 0)
		ni->ni_intval = f[32] | f[33] << 8;
	ni->ni_capinfo = f[34] | f[35] << 8;
	if ((e = element(f + 36, end, IEEE80211_ELEMID_ERP)) != NULL && e[1] >= 1)
		ni->ni_erp = e[2];
	if (IEEE80211_IS_CHAN_5GHZ(ni->ni_chan) || (ni->ni_capinfo & IEEE80211_CAPINFO_SHORT_SLOTTIME))
		flags |= IEEE80211_F_SHSLOT;
	if (ni->ni_capinfo & IEEE80211_CAPINFO_SHORT_PREAMBLE)
		flags |= IEEE80211_F_SHPREAMBLE;
	if (ni->ni_erp & IEEE80211_ERP_USE_PROTECTION)
		flags |= IEEE80211_F_USEPROT;
	if (flags != c->ic_flags) {
		c->ic_flags = flags;
		if (in_use)
			c->ic_updateprot(c);				/* the whole context is sent again: slot time and preamble too */
	}
	if (f[0] == IEEE80211_FC0_SUBTYPE_BEACON && (e = element(f + 36, end, IEEE80211_ELEMID_TIM)) != NULL && e[1] >= 2 && e[3] != 0) {
		const int first = ni->ni_dtimperiod == 0;
		ni->ni_dtimcount = e[2];
		ni->ni_dtimperiod = e[3];
		if (first && in_use) {
			sta.beacons = 0;
			c->ic_updatedtim(c);
		}
	}
}

/* ieee80211_send_mgmt(PROBE_REQ): what iwm_rx_bmiss() does when more than ic_bmissthres beacons in a row are missing */
void
phe_iwm_sta_beacons_missed(void)
{
	sta.hw_lost = 1;
}

static void
watch_beacons(void)
{
	const struct ieee80211_node *ni = ic()->ic_bss;
	const uint64_t limit = MAX((uint64_t)BEACON_MS * 1000, (uint64_t)ni->ni_intval * 1024 * (ic()->ic_bmissthres + 1));
	const uint64_t quiet = phe_iwm_time_us() - sta.last_heard;

	if (ic()->ic_state != IEEE80211_S_RUN || sta.lost)
		return;
	/* A count of our own only where beacons have been seen to arrive in this state */
	if ((sta.hw_lost && quiet > (uint64_t)ni->ni_intval * 1024 * 2) || (sta.beacons >= 3 && quiet > limit)) {
		sta.lost = 1;
		printf("iwm0: no beacon of the base station for %u ms\n", (unsigned int)(quiet / 1000));
		event(A64WLAN_EV_BSS_LOST);
	}
}

static void
tick(void *arg)
{
	struct ifnet *ifp = &ic()->ic_if;

	if (!sta.up)
		return;
	timeout_add_sec(&sta.tick_to, 1);
	if (ifp->if_timer != 0 && --ifp->if_timer == 0)
		ifp->if_watchdog(ifp);
	watch_beacons();
	if (++sta.ticks % STATUS_S == 0 && ic()->ic_state == IEEE80211_S_RUN && a64wlan_status_hook != NULL)
		a64wlan_status_hook();
}

/* --- keys */
static int
set_key(unsigned int cam, unsigned int algo, unsigned int id, const unsigned char *key, unsigned int len, int group)
{
	struct ieee80211_node *ni = ic()->ic_bss;
	struct ieee80211_key *k = &ni->ni_pairwise_key;
	int err;

	if (!sta.up)
		return -ENODEV;
	if (algo != A64WLAN_KEY_CCMP || len != 16 || id > 3)
		return -ENOTSUP;					/* WEP and TKIP: not with this chip's driver */
	if (ic()->ic_state != IEEE80211_S_RUN)
		return -EINVAL;
	if (group) {
		phe_ccmp_key(&sta.group[id].ctx, key);
		sta.group[id].cam = cam;
		return 0;
	}
	memset(k, 0, sizeof(*k));
	k->k_id = id;
	k->k_cipher = IEEE80211_CIPHER_CCMP;
	k->k_len = len;
	memcpy(k->k_key, key, len);
	phe_ccmp_key(&sta.pairwise_ctx, key);
	err = iwm_set_key(ic(), ni, k);
	/* The key goes out without waiting for an answer. A command that does wait shows that the firmware has taken it in */
	if (err == 0)
		err = iwm_power_mac_update_mode(gSc, (void *)ni);
	if (err != 0) {
		chip_failed("no answer to a key");
		return -EIO;
	}
	ni->ni_flags |= IEEE80211_NODE_TXRXPROT;
	sta.pairwise = cam;
	return 0;
}

static void
clear_key(unsigned int cam)
{
	struct ieee80211_node *ni = ic()->ic_bss;
	int i;

	for (i = 0; i < 4; i++)
		if (sta.group[i].cam == (int)cam) {
			memset(&sta.group[i], 0, sizeof(sta.group[i]));
			sta.group[i].cam = -1;
		}
	if (sta.pairwise == (int)cam) {
		ni->ni_flags &= ~IEEE80211_NODE_TXRXPROT;
		if (sta.up)
			iwm_delete_key(ic(), ni, &ni->ni_pairwise_key);
		memset(&ni->ni_pairwise_key, 0, sizeof(ni->ni_pairwise_key));
		memset(&sta.pairwise_ctx, 0, sizeof(sta.pairwise_ctx));
		sta.pairwise = -1;
	}
}

/* --- received */
static unsigned int
rate_index(uint32_t r)
{
	static const uint8_t ofdm[16] = { [0xd] = 4, [0xf] = 5, [0x5] = 6, [0x7] = 7, [0x9] = 8, [0xb] = 9, [0x1] = 10, [0x3] = 11 };

	switch (r & IWM_RATE_LEGACY_RATE_MSK) {
	case 10: return 0;
	case 20: return 1;
	case 55: return 2;
	case 110: return 3;
	}
	return ofdm[r & 15];
}

/* A frame from the air (ieee80211_inputm()). 1 = taken; 0 = nobody above uses the chip as a station */
int
phe_iwm_sta_input(struct mbuf *m, const struct ieee80211_rxinfo *rxi)
{
	struct ieee80211_node *ni = ic()->ic_bss;
	struct ieee80211_frame *wh = mtod(m, struct ieee80211_frame *);
	uint8_t *f = (uint8_t *)wh;
	const unsigned int hdr = ieee80211_get_hdrlen(wh), ch = rxi->rxi_chan;
	const int type = wh->i_fc[0] & IEEE80211_FC0_TYPE_MASK, subtype = wh->i_fc[0] & IEEE80211_FC0_SUBTYPE_MASK;
	unsigned int len = m->m_len, flags = 0;

	if (!sta.up || rx_sink == NULL)
		return 0;
	if (len < hdr || len > FRAME_MAX)
		return 1;
	sta.rx_frames++;
	if (ic()->ic_state >= IEEE80211_S_AUTH && IEEE80211_ADDR_EQ(wh->i_addr2, ni->ni_bssid)) {
		sta.last_heard = phe_iwm_time_us();
		sta.hw_lost = 0;
		if (sta.lost) {
			sta.lost = 0;
			event(A64WLAN_EV_BSS_BACK);
		}
		if (type == IEEE80211_FC0_TYPE_MGT && (subtype == IEEE80211_FC0_SUBTYPE_BEACON || subtype == IEEE80211_FC0_SUBTYPE_PROBE_RESP)) {
			if (subtype == IEEE80211_FC0_SUBTYPE_BEACON)
				sta.beacons++;
			read_beacon(ni, f, len, rxi->rxi_tstamp);
		}
		if (type == IEEE80211_FC0_TYPE_MGT && (subtype == IEEE80211_FC0_SUBTYPE_ASSOC_RESP || subtype == IEEE80211_FC0_SUBTYPE_REASSOC_RESP))
			read_assoc(ni, f, len);
	}
	if (type == IEEE80211_FC0_TYPE_DATA && (wh->i_fc[1] & IEEE80211_FC1_PROTECTED)) {
		if (rxi->rxi_flags & IEEE80211_RXI_HWDEC) {
			if (sta.mic < 0 && len >= hdr + PHE_CCMP_HDR + PHE_CCMP_MIC)
				sta.mic = phe_ccmp_has_mic(&sta.pairwise_ctx, f, hdr, len) ? PHE_CCMP_MIC : 0;
			if (sta.mic == 0) {				/* the contract: the trailer is there. The next frame lies behind this one */
				memcpy(sta.bounce, f, len);
				memset(sta.bounce + len, 0, PHE_CCMP_MIC);
				f = sta.bounce;
				len += PHE_CCMP_MIC;
			}
		} else {
			const unsigned int id = len >= hdr + PHE_CCMP_HDR ? f[hdr + 3] >> 6 : 0;
			AES_CTX *k = IEEE80211_IS_MULTICAST(wh->i_addr1) ? sta.group[id].cam >= 0 ? &sta.group[id].ctx : NULL :
			    sta.pairwise >= 0 ? &sta.pairwise_ctx : NULL;
			if (k == NULL) {
				sta.rx_no_key++;
				return 1;
			}
			if (phe_ccmp_open(k, f, hdr, len) != 0) {
				sta.rx_forged++;
				return 1;
			}
		}
		flags = A64WLAN_RX_DECRYPTED | A64WLAN_RX_SECTYPE_SET(A64WLAN_KEYALGO_AES);
	}
	rx_sink(rx_ctx, f, len, rxi->rxi_rssi - 100, rate_index(le32toh(gSc->sc_last_phy_info.rate_n_flags)),
	    ch == 14 ? 2484 : ch < 14 ? 2407 + 5 * ch : 5000 + 5 * ch, flags);
	return 1;
}

/* --- a64wlan_api.h: each of these is a way into the driver */
unsigned int a64wlan_caps(void) { return A64WLAN_CAP_SCAN | A64WLAN_CAP_BEACON; }
int a64wlan_is_probed(void) { return gProbed; }
int a64wlan_is_up(void) { return sta.up; }
unsigned int a64wlan_rx_frames(void) { return sta.rx_frames; }
int a64wlan_last_cfo_khz(void) { return 0; }
void a64wlan_cfo_feed(int khz) {}
int a64wlan_channel(void) { return gSc != NULL && ic()->ic_state >= IEEE80211_S_AUTH ? ieee80211_chan2ieee(ic(), ic()->ic_bss->ni_chan) : 0; }
int a64wlan_set_channel(int channel) { return -ENOTSUP; }		/* A64WLAN_CAP_SCAN */
void a64wlan_scan_notify(int start) {}
void a64wlan_set_wakeup(unsigned int mode, unsigned int listen) {}
void a64wlan_set_slot_time(unsigned int us) {}				/* read_beacon() */
/* The chip stays awake: power saving is not used yet. The answer is the mode that was asked for, because the stack repeats a request that fails without end */
int a64wlan_set_ps(int on) { return on; }
void a64wlan_set_beacon_lost(unsigned int n) { if (gSc != NULL && n > 0 && n < 255) ic()->ic_bmissthres = n; }

void
a64wlan_mac_addr(unsigned char out[6])
{
	if (gSc != NULL)
		memcpy(out, gSc->sc_nvm.hw_addr, 6);
}

int
a64wlan_probe(void)
{
	int err;

	if (gDead)
		return -EIO;
	GUARD(-EIO);
	err = phe_iwm_probe();
	UNGUARD();
	return -err;
}

static int
core_up(void)
{
	struct sta_tx *t;
	int i, err;

	if (gSc == NULL || gDead || !gProbed)
		return -ENODEV;
	if (sta.up)
		return 0;
	if (sta.slots == NULL) {
		if ((sta.slots = phe_iwm_heap_alloc(TX_SLOTS * sizeof(*sta.slots))) == NULL)
			return -ENOMEM;
		for (i = 0; i < TX_SLOTS; i++)
			give_back(&sta.slots[i]);
		timeout_set(&sta.scan_to, scan_late, NULL);
		timeout_set(&sta.tick_to, tick, NULL);
	}
	err = phe_iwm_up();						/* ends with a scan of everything */
	if (err != 0)
		return -err;
	while ((t = next_to_send()) != NULL)
		give_back(t);
	sta.generation = gSc->sc_generation;
	sta.oerrors = ic()->ic_if.if_oerrors;
	sta.up = 1;
	forget_network();
	ic()->ic_bss->ni_refcnt = 1;
	timeout_add_sec(&sta.tick_to, 1);
	return end_scan();
}

#define ENTRY(type, call) do { type r_; GUARD(-EIO); r_ = (call); UNGUARD(); a64wlan_kick_tx(); return r_; } while (0)
#define ENTRY_VOID(call) do { GUARD(); (call); UNGUARD(); a64wlan_kick_tx(); } while (0)

int a64wlan_core_up(void) { ENTRY(int, core_up()); }
int a64wlan_join(int ch, const unsigned char *bssid, unsigned int bi) { ENTRY(int, join(ch, bssid, bi)); }
void a64wlan_leave(void) { if (gSc == NULL || gDead) return; ENTRY_VOID(leave()); }
int a64wlan_scan(const unsigned char *ch, unsigned int n, const unsigned char *ssid, unsigned int len) { ENTRY(int, start_scan(ch, n, ssid, len)); }
int a64wlan_scan_stop(void) { if (!sta.up) return 0; ENTRY(int, end_scan()); }

/* aDtim may be a guess of the caller's: the first beacon tells (read_beacon()) */
static void
assoc(unsigned int aid)
{
	if (!sta.up || ic()->ic_state != IEEE80211_S_AUTH)
		return;
	ic()->ic_bss->ni_associd = aid | 0xc000;
	sta.beacons = 0;
	sta.last_heard = phe_iwm_time_us();
	go(IEEE80211_S_RUN);
}
void a64wlan_assoc(unsigned int aid, unsigned int dtim) { ENTRY_VOID(assoc(aid)); }

/* WHA's order: best effort, background, video, voice; the windows as 2^n - 1, the time in microseconds */
static void
conf_tx(const unsigned short *cwmin, const unsigned short *cwmax, const unsigned char *aifs, const unsigned short *txop)
{
	static const int ac[4] = { EDCA_AC_BE, EDCA_AC_BK, EDCA_AC_VI, EDCA_AC_VO };
	int i, n;

	if (gSc == NULL || gDead)
		return;
	for (i = 0; i < 4; i++) {
		struct ieee80211_edca_ac_params *p = &ic()->ic_edca_ac[ac[i]];
		for (n = 0; n < 15 && (1 << n) - 1 < cwmin[i]; n++)
			;
		p->ac_ecwmin = n;
		for (n = 0; n < 15 && (1 << n) - 1 < cwmax[i]; n++)
			;
		p->ac_ecwmax = n;
		p->ac_aifsn = aifs[i];
		p->ac_txoplimit = txop[i] / 32;
	}
	ic()->ic_updateedca(ic());
}
void
a64wlan_conf_tx(const unsigned short cwmin[4], const unsigned short cwmax[4], const unsigned char aifs[4], const unsigned short txop[4])
{
	ENTRY_VOID(conf_tx(cwmin, cwmax, aifs, txop));
}

int
a64wlan_set_key(unsigned int cam, unsigned int algo, unsigned int id, const unsigned char *mac, const unsigned char *key, unsigned int len, int group)
{
	ENTRY(int, set_key(cam, algo, id, key, len, group));
}
static int clear_one(unsigned int cam) { clear_key(cam); return 0; }
int a64wlan_clear_key(unsigned int cam) { if (gSc == NULL || gDead) return 0; ENTRY(int, clear_one(cam)); }
static void clear_all(void) { unsigned int i; for (i = 0; i < 32; i++) clear_key(i); }
void a64wlan_clear_keys(void) { if (gSc == NULL || gDead) return; ENTRY_VOID(clear_all()); }

/* phe_iwm.h: one pass */
unsigned int
phe_iwm_service(void)
{
	unsigned int us;

	if (gSc == NULL || gDead)
		return 1000000;
	GUARD(1000000);
	phe_iwm_work();
	send_queue();
	us = phe_iwm_work();
	UNGUARD();
	return us;
}
void a64wlan_irq_poll(void) { phe_iwm_service(); }
