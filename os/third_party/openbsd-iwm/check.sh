#!/bin/sh
# Copyright The Phorepoc Authors
# SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later
# Re-download every file at the pin and compare.
cd "$(dirname "$0")"; rc=0
while read f s; do t=$(curl -sSfL https://raw.githubusercontent.com/openbsd/src/0efabb066d34187a404f31d303b3b97103df1117/$f | sha256sum | cut -c1-64); [ "$t" = "$s" ] || { echo "DIFF $f"; rc=1; }; done < SHA256SUMS; exit $rc
