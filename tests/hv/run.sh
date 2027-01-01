#!/usr/bin/env bash
# Copyright The Phorepoc Authors
# SPDX-License-Identifier: EPL-2.0
# tests/hv/run.sh -- host test of the virtual machine driver's plain logic (any g++)
set -eu
cd "$(dirname "$0")"
T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT
g++ -std=c++17 -O1 -g -Wall -Wextra -Wno-unused-function -Wno-sign-compare -fsanitize=address,undefined -I ../../os/drivers/hv -o "$T/t" hv_test.cpp
"$T/t"
