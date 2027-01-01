#!/usr/bin/env bash
# Copyright The Phorepoc Authors
# SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later
# run.sh <out-dir> [firmware file] -- builds the WiFi driver as the kernel does and runs it against the pretended chip of chip.c (x86-64 Linux): by itself
# (iwm_test.c), and with WLAN=<the 2010 package's folder, oss.FCL.sf.os.wlan> under the physical device for the system's WLAN stack (sta_test.cpp).
# WLAN_LP64=<the same folder of kernel-lp64>: its headers come first, as in the kernel.
set -eu
HERE="$(cd "$(dirname "$0")" && pwd)"; W="$HERE/../../os/kernel/x86/wlan"; O="$1"; shift
IWM_DEFS="${IWM_DEFS:-} -DPHE_IWM_REG_HOOK" bash "$W/build_iwm.sh" "$O"
F=(-O1 -g -Wall -Wno-unused -Wno-address-of-packed-member -Wno-format -D_GNU_SOURCE -fno-pie -no-pie -mcmodel=large -I"$HERE" -I"$W" -I"$HERE/../../os/third_party/openbsd-iwm")
for c in chip crypt iwm_test; do gcc "${F[@]}" -c "$HERE/$c.c" -o "$O/$c.o"; done
gcc "${F[@]}" -o "$O/iwm_test" "$O"/{iwm_test,chip,crypt,iwm_bsd}.o
# a test that hangs is a failure with a name
run() { local s=$1 t=$2 r=0; shift 2; timeout $s stdbuf -oL "$O/$t" "$@" || r=$?; [ $r != 124 ] || echo "FAIL: $t $* did not end in $s s"; return $r; }
run 60 iwm_test "$@"
[ -n "${WLAN:-}" ] || exit 0
P="$WLAN/wlan_plat"
X=("${F[@]}" -fno-strict-aliasing -Wno-reorder -Wno-class-memaccess -DRD_WLAN_DDK -I"$HERE/host" ${WLAN_LP64:+-I"$WLAN_LP64/wlan_plat/wlan_hal_api/inc"} -I"$P/wlan_hal_api/inc" -I"$P/wlan_osa_api/inc" -I"$P/wlan_hpa_api/inc")
for c in "$W/a64wlanpdd" "$W/a64wlansec" "$HERE/host/host" "$HERE/sta_test" "$HERE/step_test"; do g++ "${X[@]}" -c "$c.cpp" -o "$O/$(basename "$c").o"; done
g++ "${F[@]}" -o "$O/sta_test" "$O"/{sta_test,a64wlanpdd,a64wlansec,host,chip,crypt,iwm_bsd}.o
g++ "${F[@]}" -o "$O/step_test" "$O"/{step_test,a64wlanpdd,a64wlansec,host}.o
r=0
run 20 step_test || r=1
run 100 sta_test || r=1
run 100 sta_test mic || r=1
run 100 sta_test crash || r=1
exit $r
