#!/usr/bin/env bash
# Copyright The Phorepoc Authors
# SPDX-License-Identifier: EPL-2.0
# tests/diskvol/run.sh -- host test of the rule which disks may become drive C: (any g++)
set -eu
cd "$(dirname "$0")"
T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT
g++ -std=c++17 -Wall -Wextra -Wno-unused-function -Wno-parentheses -fsanitize=address,undefined -g -o "$T/t" diskvol_test.cpp
"$T/t"
