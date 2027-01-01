# openbsd-iwm (unmodified import)

OpenBSD's driver for the Intel WiFi chips of the 7000, 8000 and 9000 families, with the headers of OpenBSD's 802.11 layer and the four of its source files that the driver cannot do without. Each file keeps its own licence header: the driver is under the ISC licence with parts from Intel under a BSD/GPLv2 dual licence, of which Phorepoc uses the BSD one; the 802.11 files are BSD-2-Clause, BSD-3-Clause and ISC; the AES files are under the MIT licence.

Pin: https://github.com/openbsd/src commit 0efabb066d34187a404f31d303b3b97103df1117.

| File (path as upstream) | Revision |
|---|---|
| sys/dev/pci/if_iwm.c, if_iwmreg.h, if_iwmvar.h | 1.419, 1.70, 1.79 |
| sys/net80211/ieee80211.c, ieee80211.h, ieee80211_var.h | 1.91, 1.64, 1.112 |
| sys/net80211/ieee80211_amrr.c, ieee80211_amrr.h | 1.12, 1.4 |
| sys/net80211/ieee80211_ra.c, ieee80211_ra.h, ieee80211_ra_vht.c, ieee80211_ra_vht.h | 1.5, 1.2, 1.3, 1.1 |
| sys/net80211/ieee80211_crypto.h, _ioctl.h, _node.h, _priv.h, _proto.h, _radiotap.h, _rssadapt.h | 1.28, 1.44, 1.97, 1.5, 1.50, 1.17, 1.5 |
| sys/crypto/aes.c, aes.h (MIT licence) | 1.2, 1.4 |
| sys/net/if_media.h, sys/sys/queue.h, sys/sys/tree.h | 1.46, 1.46, 1.31 |

The glue is separate: `os/kernel/x86/wlan`. There, `phe_iwm_ie.c` holds functions taken out of `sys/net80211/ieee80211_output.c` 1.143 of the same commit, under that file's licence header. The files here stay byte-identical to upstream (check: `sh check.sh`, every file listed in SHA256SUMS).

The chip needs firmware from Intel, which is not part of this repository: a file such as `iwlwifi-7265D-29.ucode`, under Intel's own licence for redistribution.
