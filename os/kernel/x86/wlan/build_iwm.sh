#!/usr/bin/env bash
# Copyright The Phorepoc Authors
# SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later
#
# build_iwm.sh <out-dir> -- the C side of the Intel WiFi driver: OpenBSD's iwm (os/third_party/openbsd-iwm, unmodified) on phe_iwm_bsd.h, one
# relocatable object, <out-dir>/iwm_bsd.o. Its kernel side is phe_iwm_ekern.cpp (recipes/kernel.sh, WLAN=1). IWM_MORE=<files>: the pretended chip of the tests,
# in the same object (WLAN=pretend)
set -eu
HERE="$(cd "$(dirname "$0")" && pwd)"
O="$1"; mkdir -p "$O/inc"
OB="$HERE/../../../third_party/openbsd-iwm/sys"
GCC="${GCC:-gcc}"; LD="${LD:-ld}"
# every header of the OpenBSD kernel that is not in the import is phe_iwm_bsd.h
for h in bpfilter.h sys/param.h sys/systm.h sys/malloc.h sys/mbuf.h sys/rwlock.h sys/socket.h sys/sockio.h sys/endian.h sys/refcnt.h sys/task.h sys/timeout.h \
	sys/kernel.h sys/_null.h sys/errno.h sys/sysctl.h sys/types.h sys/stdint.h machine/bus.h machine/intr.h dev/pci/pcireg.h dev/pci/pcivar.h dev/pci/pcidevs.h net/if.h net/if_dl.h \
	netinet/in.h netinet/if_ether.h; do
	mkdir -p "$O/inc/$(dirname $h)"; echo '#include "phe_iwm_bsd.h"' > "$O/inc/$h"
done
F=( -m64 -mcmodel=large -mno-red-zone -mgeneral-regs-only -ffreestanding -fno-strict-aliasing -fno-stack-protector -fno-tree-loop-distribute-patterns
	-O2 -fno-pic -fno-pie -fno-common -std=gnu11 -nostdinc -isystem "$("$GCC" -print-file-name=include)"
	-Wall -Wno-unused -Wno-pointer-sign -Wno-address-of-packed-member -Wno-format -I"$HERE" -I"$O/inc" -I"$OB" ${IWM_MORE:+-I"$OB/.."} ${IWM_DEFS:-} )
objs=()
for s in "$HERE/phe_iwm.c" "$HERE/phe_iwm_bsd.c" "$HERE/phe_iwm_80211.c" "$HERE/phe_iwm_ie.c" "$HERE/phe_iwm_ccmp.c" "$OB/crypto/aes.c" "$OB/net80211/ieee80211.c" "$OB/net80211/ieee80211_ra.c" \
	"$OB/net80211/ieee80211_ra_vht.c" "$OB/net80211/ieee80211_amrr.c" ${IWM_MORE:-}; do
	o="$O/$(basename "${s%.c}").o"; "$GCC" "${F[@]}" -c "$s" -o "$o"; objs+=("$o")
done
"$LD" -m elf_x86_64 -r -o "$O/iwm_bsd.o" "${objs[@]}"
# the USB stack has functions of the same BSD names: only phe_iwm_* and the station's functions (a64wlan_api.h) are seen from outside
"${OBJCOPY:-objcopy}" --wildcard --keep-global-symbol='phe_iwm_*' --keep-global-symbol='phe_ccmp_*' --keep-global-symbol='a64wlan_*' ${IWM_MORE:+--keep-global-symbol='chip*' --keep-global-symbol='t_*' --keep-global-symbol=now --keep-global-symbol=checks --keep-global-symbol=failures --keep-global-symbol=check} "$O/iwm_bsd.o"
# nothing may be left that the kernel does not have: only the board's functions and the C library's memory functions
nm -u "$O/iwm_bsd.o" | awk '{print $2}' | grep -v '^phe_iwm_\|^shim_log$\|^chip_stop$\|^chip_rand$\|^chip_memmem$\|^a64wlan_kick_tx$\|^mem\(cpy\|move\|set\|cmp\)$\|^strlen$' > "$O/open.txt" && { echo "build_iwm.sh: open names:" $(cat "$O/open.txt"); exit 1; }
echo "iwm: $O/iwm_bsd.o"
