#!/usr/bin/env bash
# Copyright The Phorepoc Authors
# SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later
# run.sh <out-dir> [firmware file] -- builds the WiFi driver as the kernel does and runs it against the pretended chip of iwm_test.c (x86-64 Linux)
set -eu
HERE="$(cd "$(dirname "$0")" && pwd)"; W="$HERE/../../os/kernel/x86/wlan"; O="$1"; shift
bash "$W/build_iwm.sh" "$O"
gcc -O1 -g -Wall -Wno-unused -Wno-address-of-packed-member -Wno-format -D_GNU_SOURCE -fno-pie -no-pie -mcmodel=large -I"$W" -I"$HERE/../../os/third_party/openbsd-iwm" \
	-o "$O/iwm_test" "$HERE/iwm_test.c" "$O/iwm_bsd.o"
timeout 60 "$O/iwm_test" "$@"
