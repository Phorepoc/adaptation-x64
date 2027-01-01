/* Copyright The Phorepoc Authors
 * SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later */

/* phe_iwm.c -- the OpenBSD iwm driver in one piece with the functions of phe_iwm.h. The driver is compiled unmodified: it is included here because the
 * glue needs its softc. */
#include "phe_iwm_bsd.h"
#include "phe_iwm_int.h"
#include <dev/pci/if_iwm.c>

static struct iwm_softc *gSc;
static volatile uint8_t *gRegs;
static size_t gSize;
static int gDead, gProbed;

/* --- what phe_iwm_bsd.c asks of the driver */

int
pci_mapreg_map(struct pci_attach_args *pa, int reg, pcireg_t type, int flags, bus_space_tag_t *t, bus_space_handle_t *h, bus_addr_t *base,
    bus_size_t *size, bus_size_t max)
{
	*t = 0;
	*h = gRegs;
	*size = gSize;
	return 0;
}

static void (*gHook)(struct device *);
void
config_mountroot(struct device *self, void (*fn)(struct device *))
{
	gHook = fn;						/* phe_iwm_probe() does that work, when the firmware can be read */
}

const char *
phe_iwm_firmware_name(const char *name)
{
	static char file[40];

	/* The 7265 of hardware type 0x210 is the "7265D": it has firmware of its own, the same as the 3165 */
	if (gSc != NULL && gSc->sc_device_family == IWM_DEVICE_FAMILY_7000 &&
	    (gSc->sc_hw_rev & IWM_CSR_HW_REV_TYPE_MSK) == IWM_CSR_HW_REV_TYPE_7265D)
		name = "iwm-7265D-29";
	snprintf(file, sizeof(file), "iwlwifi-%s.ucode", name + 4);
	return file;
}

int
phe_iwm_intr_wanted(void)
{
	return !gDead && gSc != NULL && gSc->sc_intmask != 0;
}

int
phe_iwm_waits_for_task(const volatile void *ident)
{
	return ident == &gSc->sc_ic.ic_state;			/* iwm_init() waits for its first scan */
}

void
phe_iwm_silence(void)
{
	gDead = 1;
	if (gSc != NULL) {
		IWM_WRITE(gSc, IWM_CSR_INT_MASK, 0);
		IWM_SETBITS(gSc, IWM_CSR_RESET, IWM_CSR_RESET_REG_FLAG_SW_RESET);
	}
	phe_iwm_pci_write(PCI_COMMAND_STATUS_REG, phe_iwm_pci_read(PCI_COMMAND_STATUS_REG) & 0xffff & ~0x4);
}

/* --- phe_iwm.h */

/* The system has crashed: the chip stops writing into memory. Registers only, no lock, no wait for an interrupt; the loops are bounded, and a processor that
 * still runs the driver finds the chip reset. The caller then takes the bus from it (PCI bus master off), which nothing here turns on again. */
void
phe_iwm_crash(void)
{
	int n;

	gDead = 1;
	if (gRegs == NULL)
		return;
	*(volatile uint32_t *)(gRegs + IWM_CSR_INT_MASK) = 0;
	bus_space_write_4(0, gRegs, IWM_CSR_RESET, bus_space_read_4(0, gRegs, IWM_CSR_RESET) | IWM_CSR_RESET_REG_FLAG_STOP_MASTER);
	for (n = 0; n < 1000 && !(bus_space_read_4(0, gRegs, IWM_CSR_RESET) & IWM_CSR_RESET_REG_FLAG_MASTER_DISABLED); n++)
		;							/* a read takes about a microsecond */
	bus_space_write_4(0, gRegs, IWM_CSR_RESET, bus_space_read_4(0, gRegs, IWM_CSR_RESET) | IWM_CSR_RESET_REG_FLAG_SW_RESET);
}

int
phe_iwm_attach(uint32_t aId, volatile void *aRegs, size_t aSize)
{
	struct pci_attach_args pa = { 0, 0, 0, aId };

	if (gSc != NULL)
		return EBUSY;
	if (!iwm_match(NULL, NULL, &pa))
		return ENODEV;
	gRegs = aRegs;
	gSize = aSize;
	gSc = malloc(sizeof(*gSc), M_DEVBUF, M_ZERO);
	if (gSc == NULL)
		return ENOMEM;
	memcpy(gSc->sc_dev.dv_xname, "iwm0", 5);
	printf("%s", "iwm0: attach");
	iwm_attach(NULL, &gSc->sc_dev, &pa);			/* it ends the line; at its end it asks for the hook */
	return gHook != NULL ? 0 : ENXIO;
}

static uint64_t gProbeUs;

/* The first message of a load is still in the first receive buffer, also after the chip was stopped */
static int
alive_message(struct iwm_alive_resp_v1 *out)
{
	const struct iwm_rx_packet *pkt;

	if (gSc->rxq.data[0].m == NULL)
		return 0;
	pkt = mtod(gSc->rxq.data[0].m, struct iwm_rx_packet *);
	if (pkt->hdr.code != IWM_ALIVE || iwm_rx_packet_payload_len(pkt) < sizeof(*out))
		return 0;
	memcpy(out, pkt->data, sizeof(*out));
	return iwm_rx_packet_payload_len(pkt);
}

int
phe_iwm_probe(void)
{
	struct iwm_alive_resp_v1 a;
	const uint64_t t0 = phe_iwm_time_us();
	int err, n;

	if (gSc == NULL || gDead)
		return ENXIO;
	err = iwm_preinit(gSc);
	gProbeUs = phe_iwm_time_us() - t0;
	n = alive_message(&a);
	if (n > 0)
		printf("iwm0: the firmware's message: status 0x%x, flags 0x%x, %d bytes; start, settings and stop took %llu ms\n", le16toh(a.status),
		    le16toh(a.flags), n, (unsigned long long)gProbeUs / 1000);
	else
		printf("iwm0: no message from the firmware\n");
	gProbed = err == 0;
	return err;
}

int
phe_iwm_up(void)
{
	struct ifnet *ifp;
	int err;

	if (gSc == NULL || gDead)
		return ENXIO;
	ifp = IC2IFP(&gSc->sc_ic);
	if (ifp->if_flags & IFF_RUNNING)
		return 0;
	ifp->if_flags |= IFF_UP;
	err = iwm_init(ifp);
	if (err)
		ifp->if_flags &= ~IFF_UP;
	return err;
}

int
phe_iwm_scan(void)
{
	struct ieee80211com *ic;

	if (gSc == NULL || gDead)
		return ENXIO;
	ic = &gSc->sc_ic;
	if (!(ic->ic_if.if_flags & IFF_RUNNING))
		return ENXIO;
	if (gSc->sc_flags & IWM_FLAG_SCANNING)
		return EBUSY;
	return ieee80211_new_state(ic, IEEE80211_S_SCAN, -1);
}

void
phe_iwm_down(void)
{
	struct ifnet *ifp;

	if (gSc == NULL || gDead)
		return;
	ifp = IC2IFP(&gSc->sc_ic);
	ifp->if_flags &= ~IFF_UP;
	if (ifp->if_flags & IFF_RUNNING)
		iwm_stop(ifp);
}

void
phe_iwm_status(struct phe_iwm_status *s)
{
	memset(s, 0, sizeof(*s));
	phe_iwm_mem(&s->mem_used, &s->mem_size);
	s->interrupts = phe_iwm_intr_count;
	s->no_buffer = phe_iwm_no_buffer;
	s->scans = phe_iwm_scans;
	if (gSc == NULL)
		return;
	memcpy(s->fw, gSc->sc_fwver, sizeof(s->fw) - 1);
	s->hw_rev = gSc->sc_hw_rev;
	memcpy(s->mac, gSc->sc_nvm.hw_addr, sizeof(s->mac));
	s->ok = gSc->sc_uc.uc_ok;
	s->probe_us = gProbeUs;
	s->band5 = !!gSc->sc_nvm.sku_cap_band_52GHz_enable;
	s->ht = !!gSc->sc_nvm.sku_cap_11n_enable;
	s->vht = !!gSc->sc_nvm.sku_cap_11ac_enable;
	s->tx_ant = iwm_fw_valid_tx_ant(gSc);
	s->rx_ant = iwm_fw_valid_rx_ant(gSc);
	s->scanning = (gSc->sc_flags & IWM_FLAG_SCANNING) != 0;
	s->running = (gSc->sc_ic.ic_if.if_flags & IFF_RUNNING) != 0;
	s->rx_frames = gSc->sc_ic.ic_if.if_ipackets;
}

#include "phe_iwm_sta.c"
