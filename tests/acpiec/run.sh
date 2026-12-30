#!/usr/bin/env bash
# Copyright The Phorepoc Authors
# SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later
# tests/acpiec/run.sh -- host test of the embedded controller's transport and of the search for the battery (any g++); an argument = a DSDT to search
set -eu
cd "$(dirname "$0")"
T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT
g++ -std=c++17 -Wall -Wextra -Wno-unused-function -Wno-parentheses -fsanitize=address,undefined -g -o "$T/t" acpiec_test.cpp
"$T/t" "$@"
