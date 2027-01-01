#!/usr/bin/env python3
# Copyright The Phorepoc Authors
# SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later
"""wlanldd_sources.py <wlanldd_symbian/group> -- the sources of the 2010 WLAN logical device, out of the five mmps that make it up, one "file|flags" a line.

The flags are the MACRO lines of the mmp and of the .mmh files it includes; the entry points get names of their own, as the device is built into the kernel."""
import os
import re
import sys

MMPS = ("umac", "wlanosa", "wlanosadebug", "wlantrace", "wlanldd")
RENAMED = "-DCreateLogicalDevice=CreateLogicalDevice_wlanldd -DKernelModuleEntry=KernelModuleEntry_wlanldd"


def read(path):
    with open(path, encoding="utf-8", errors="replace") as f:
        return f.read().replace("\r", "")


def real(path):
    """The file on a disk that tells capitals from small letters (the mmps do not)."""
    folder, name = os.path.split(path)
    for n in os.listdir(folder):
        if n.lower() == name.lower():
            return os.path.join(folder, n)
    sys.exit("wlanldd_sources.py: no %s" % path)


group = sys.argv[1]
seen = set()
for mmp in MMPS:
    text = read(real(os.path.join(group, mmp + ".mmp")))
    parts = [text] + [read(real(os.path.join(group, f))) for f in re.findall(r'#include *"([^"]*\.mmh)"', text)]
    flags = " ".join("-D" + m for p in parts for m in re.findall(r"^[ \t]*MACRO[ \t]+([^\s/]+)", p, re.M))
    at = ""
    for line in text.splitlines():
        m = re.match(r"\s*(SOURCEPATH|SOURCE)\s+(.*)", line)
        if not m:
            continue
        names = m.group(2).split("//")[0].split()
        if m.group(1) == "SOURCEPATH":
            at = names[0]
            continue
        for name in names:
            src = real(os.path.normpath(os.path.join(group, at, name).replace("\\", "/")))
            if src not in seen:
                seen.add(src)
                print("%s|%s%s" % (src, flags, " " + RENAMED if name.lower() == "wlanlogicaldevice.cpp" else ""))
