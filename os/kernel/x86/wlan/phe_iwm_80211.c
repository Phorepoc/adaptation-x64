/* Copyright The Phorepoc Authors
 * SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later */

/* phe_iwm_80211.c -- the little that the iwm driver needs of a WiFi stack above it. The system's own WLAN stack does the work of a station (finding a
 * network, authentication, keys), so OpenBSD's state machine, node table and software encryption are not here: every frame from the air goes to
 * phe_iwm_rx(), and there is one node, the network the station belongs to. */
#include "phe_iwm_bsd.h"
#include "phe_iwm_int.h"
#include <net/if_media.h>
#include <net80211/ieee80211_var.h>
#include <net80211/ieee80211_priv.h>

int phe_iwm_scans;

const char *const ieee80211_state_name[IEEE80211_S_MAX] = { "INIT", "SCAN", "AUTH", "ASSOC", "RUN" };

/* --- state */
static int
new_state(struct ieee80211com *ic, enum ieee80211_state to, int arg)
{
	ic->ic_state = to;
	wakeup(&ic->ic_state);
	phe_iwm_sta_state(to);
	return 0;
}

void
ieee80211_begin_scan(struct ifnet *ifp)
{
	struct ieee80211com *ic = (void *)ifp;

	ieee80211_new_state(ic, IEEE80211_S_SCAN, -1);
}

void
ieee80211_end_scan(struct ifnet *ifp)
{
	phe_iwm_scans++;
	phe_iwm_sta_scan_done();
	phe_iwm_scan_done();
}

void ieee80211_reset_scan(struct ifnet *ifp) {}

void
ieee80211_set_link_state(struct ieee80211com *ic, int state)
{
	ic->ic_if.if_link_state = state;
}

void ieee80211_rtm_80211info_task(void *arg) {}

void
ieee80211_proto_attach(struct ifnet *ifp)
{
	struct ieee80211com *ic = (void *)ifp;
	int ac;

	ic->ic_rtsthreshold = IEEE80211_RTS_MAX;
	ic->ic_fixed_rate = -1;
	ic->ic_fixed_mcs = -1;
	ic->ic_newstate = new_state;
	ic->ic_send_mgmt = ieee80211_send_mgmt;
	mq_init(&ic->ic_mgtq, 64, 0);
	for (ac = 0; ac < EDCA_NUM_AC; ac++)
		ic->ic_edca_ac[ac] = ieee80211_edca_table[IEEE80211_MODE_11G][ac];
}
void ieee80211_proto_detach(struct ifnet *ifp) {}
void ieee80211_crypto_attach(struct ifnet *ifp) {}
void ieee80211_crypto_detach(struct ifnet *ifp) {}

/* --- the node */
static struct ieee80211_node *
node_alloc(struct ieee80211com *ic)
{
	return malloc(sizeof(struct ieee80211_node), M_DEVBUF, M_ZERO);
}

void
ieee80211_node_attach(struct ifnet *ifp)
{
	((struct ieee80211com *)ifp)->ic_node_alloc = node_alloc;
}

void ieee80211_node_detach(struct ifnet *ifp) {}

void
ieee80211_node_lateattach(struct ifnet *ifp)
{
	struct ieee80211com *ic = (void *)ifp;
	struct ieee80211_node *ni;
	int tid;

	/* Called twice: from the driver's attach, when it has not yet named its own (larger) node, and again when the chip's settings are read */
	free(ic->ic_bss, M_DEVBUF, 0);
	ni = ic->ic_node_alloc(ic);
	if (ni == NULL)
		panic("no memory for the node");
	ni->ni_ic = ic;
	ni->ni_refcnt = 1;
	ni->ni_chan = IEEE80211_CHAN_ANYC;
	for (tid = 0; tid < IEEE80211_NUM_TID; tid++)
		ni->ni_tx_ba[tid].ba_ni = ni->ni_rx_ba[tid].ba_ni = ni;
	ic->ic_bss = ni;
}

void ieee80211_free_allnodes(struct ieee80211com *ic, int free_bss) {}
void ieee80211_node_cleanup(struct ieee80211com *ic, struct ieee80211_node *ni) {}
void ieee80211_node_tx_ba_clear(struct ieee80211_node *ni, int tid) {}
void ieee80211_ba_del(struct ieee80211_node *ni) {}
struct ieee80211_node *ieee80211_find_node(struct ieee80211com *ic, const u_int8_t *addr) { return NULL; }
void ieee80211_deselect_ess(struct ieee80211com *ic) {}
void ieee80211_reset_erp(struct ieee80211com *ic) {}

struct ieee80211_node *
ieee80211_find_rxnode(struct ieee80211com *ic, const struct ieee80211_frame *wh)
{
	return ieee80211_ref_node(ic->ic_bss);
}

void
ieee80211_release_node(struct ieee80211com *ic, struct ieee80211_node *ni)
{
	void (*cb)(struct ieee80211com *, struct ieee80211_node *) = ni->ni_unref_cb;

	if (ieee80211_node_decref(ni) == 1 && cb != NULL) {	/* the one left is ic_bss's own */
		ni->ni_unref_cb = NULL;
		cb(ic, ni);
	}
}

/* The last frame that had to go out before the state may change is out */
void ieee80211_node_tx_stopped(struct ieee80211com *ic, struct ieee80211_node *ni) {}

/* --- received */
u_int
ieee80211_get_hdrlen(const struct ieee80211_frame *wh)
{
	u_int n = sizeof(*wh);

	switch (wh->i_fc[0] & IEEE80211_FC0_TYPE_MASK) {
	case IEEE80211_FC0_TYPE_DATA:
		if (ieee80211_has_addr4(wh))
			n += IEEE80211_ADDR_LEN;
		if (ieee80211_has_qos(wh))
			n += sizeof(u_int16_t);
		break;
	case IEEE80211_FC0_TYPE_CTL:
		n = (wh->i_fc[0] & IEEE80211_FC0_SUBTYPE_MASK) >= IEEE80211_FC0_SUBTYPE_CTS &&
		    (wh->i_fc[0] & IEEE80211_FC0_SUBTYPE_MASK) <= IEEE80211_FC0_SUBTYPE_ACK ? 10 : 16;
		break;
	}
	return n;
}

void
ieee80211_inputm(struct ifnet *ifp, struct mbuf *m, struct ieee80211_node *ni, struct ieee80211_rxinfo *rxi, struct mbuf_list *ml)
{
	ifp->if_ipackets++;
	if (!phe_iwm_sta_input(m, rxi))
		phe_iwm_rx(mtod(m, const uint8_t *), m->m_len, rxi->rxi_rssi - 100, rxi->rxi_chan, rxi->rxi_flags);	/* IWM_MIN_DBM = -100 */
	m_freem(m);
}

int
if_input(struct ifnet *ifp, struct mbuf_list *ml)
{
	return ml_purge(ml);					/* empty: the frames went to phe_iwm_rx() */
}

/* --- sent: the frames of the system's own stack go to iwm_tx() directly (phe_iwm_sta.c) */
int
ieee80211_send_mgmt(struct ieee80211com *ic, struct ieee80211_node *ni, int type, int arg1, int arg2)
{
	if (type == IEEE80211_FC0_SUBTYPE_PROBE_REQ)
		phe_iwm_sta_beacons_missed();			/* iwm_rx_bmiss(), the only one that asks */
	return ENOTSUP;
}

int
ieee80211_output(struct ifnet *ifp, struct mbuf *m, struct sockaddr *dst, struct rtentry *rt)
{
	m_freem(m);
	return ENOTSUP;
}

struct mbuf *
ieee80211_encap(struct ifnet *ifp, struct mbuf *m, struct ieee80211_node **ni)
{
	m_freem(m);
	return NULL;
}

struct ieee80211_key *
ieee80211_get_txkey(struct ieee80211com *ic, const struct ieee80211_frame *wh, struct ieee80211_node *ni)
{
	return &ni->ni_pairwise_key;
}

struct mbuf *
ieee80211_encrypt(struct ieee80211com *ic, struct mbuf *m, struct ieee80211_key *k)
{
	m_freem(m);						/* iwm_tx() asks for it with a key that is not CCMP: there is none */
	return NULL;
}

int ieee80211_set_key(struct ieee80211com *ic, struct ieee80211_node *ni, struct ieee80211_key *k) { return ENOTSUP; }
void ieee80211_delete_key(struct ieee80211com *ic, struct ieee80211_node *ni, struct ieee80211_key *k) {}

/* --- block acknowledgement: the answers of the driver to requests nobody makes yet */
void ieee80211_addba_req_accept(struct ieee80211com *ic, struct ieee80211_node *ni, uint8_t tid) {}
void ieee80211_addba_req_refuse(struct ieee80211com *ic, struct ieee80211_node *ni, uint8_t tid) {}
void ieee80211_addba_resp_accept(struct ieee80211com *ic, struct ieee80211_node *ni, uint8_t tid) {}
void ieee80211_addba_resp_refuse(struct ieee80211com *ic, struct ieee80211_node *ni, uint8_t tid, uint16_t status) {}
void ieee80211_delba_request(struct ieee80211com *ic, struct ieee80211_node *ni, u_int16_t reason, u_int8_t dir, u_int8_t tid) {}
void ieee80211_output_ba_move_window(struct ieee80211com *ic, struct ieee80211_node *ni, uint8_t tid, uint16_t ssn) {}
void ieee80211_tx_compressed_bar(struct ieee80211com *ic, struct ieee80211_node *ni, int tid, uint16_t ssn) {}

/* --- the interface */
int
if_setlladdr(struct ifnet *ifp, const uint8_t *addr)
{
	memcpy(((struct arpcom *)ifp)->ac_enaddr, addr, ETHER_ADDR_LEN);
	return 0;
}

int ieee80211_ioctl(struct ifnet *ifp, u_long cmd, caddr_t data) { return ENOTTY; }

static struct ifmedia_entry auto_media = { .ifm_media = IFM_IEEE80211 | IFM_AUTO };
void
ifmedia_init(struct ifmedia *ifm, uint64_t mask, ifm_change_cb_t change, ifm_stat_cb_t status)
{
	ifm->ifm_cur = &auto_media;
	ifm->ifm_media = auto_media.ifm_media;
}
void ifmedia_add(struct ifmedia *ifm, uint64_t word, int data, void *aux) {}
void ifmedia_set(struct ifmedia *ifm, uint64_t target) {}
void ifmedia_delete_instance(struct ifmedia *ifm, uint64_t inst) {}
