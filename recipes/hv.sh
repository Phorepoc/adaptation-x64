#!/usr/bin/env bash
# Copyright The Phorepoc Authors
# SPDX-License-Identifier: EPL-2.0

# recipes/hv.sh OUT -- what an image for Intel processors carries for virtual machines: the drivers phehv.ldd (kernel-lp64) and
# phehv_vmx.pdd (os/drivers/hv) as files, core's monitor program phevmm and its network part phevmnet. An image recipe runs it before it
# makes the ROM file list and adds the lines of OUT/rom.args to it. Same container and environment as recipes/kernel.sh; IMAGES = the
# directory of the x64 images. HV_TEST=1 = also phehvtest.ldd, the self test (`phevmm --selftest`), not for normal images.
# The drivers import ekern.exe by ordinal, so the kernel's export list comes first: kernel.sh stops after it (EXPORTS_ONLY=1).
set -eu
PDK="${PHOREPOC_PDK:?}"; OUT="${1:?hv.sh OUT}"; IMAGES="${IMAGES:?the directory of the x64 images}"
A="$(cd "$(dirname "$0")/.." && pwd)"; KLP="${PHOREPOC_KERNEL_LP64:-$PDK/../kernel-lp64}"
mkdir -p "$OUT/drivers"
export KOUT="$OUT/kernel"
TIER=files EXPORTS_ONLY=1 ROMFILES=/nonexistent bash "$A/recipes/kernel.sh" > "$OUT/kernel.log" 2>&1 || { tail -5 "$OUT/kernel.log" >&2; exit 1; }
K="$KLP/os/drivers/hv"; H="$A/os/drivers/hv"
export DRIVER_FLAGS="-I$K -I$H"
bash "$A/recipes/driver.sh" "$OUT/drivers/phehv.ldd" 0xE7017203 "$K/phehv_ldd.cpp"
bash "$A/recipes/driver.sh" "$OUT/drivers/phehv_vmx.pdd" 0xE7017208 "$H/hv_vmx.cpp" "$H/vmx_run.S"
test=""
if [ "${HV_TEST:-0}" != 0 ]; then
	bash "$A/recipes/driver.sh" "$OUT/drivers/phehvtest.ldd" 0xE7017205 "$H/selftest.cpp" "$H/selftest_guest.S"; test=phehvtest.ldd
fi
for m in phevmm phevmnet; do
	python3 "$PDK/tools/emitter/build_mmp_x32.py" --arch x64 $m > "$OUT/$m.log" 2>&1 || { tail -5 "$OUT/$m.log" >&2; exit 1; }
done
for f in "$IMAGES/phevmm.exe" "$IMAGES/phevmnet.dll" "$PHOREPOC_CORE/os/third_party/libslirp/COPYRIGHT"; do
	[ -s "$f" ] || { echo "hv.sh: no $f" >&2; exit 1; }
done
{ printf -- '--xip\nSys\\Bin\\phevmm.exe=%s\n' "$IMAGES/phevmm.exe"
  printf -- '--xip\nSys\\Bin\\phevmnet.dll=%s\n' "$IMAGES/phevmnet.dll"
  for f in phehv.ldd phehv_vmx.pdd $test; do printf -- '--data\nSys\\Bin\\%s=%s\n' "$f" "$OUT/drivers/$f"; done
  printf -- '--data\nResource\\phevmm\\licences\\libslirp.txt=%s\n' "$PHOREPOC_CORE/os/third_party/libslirp/COPYRIGHT"; } > "$OUT/rom.args"
echo "virtual machines: phehv.ldd phehv_vmx.pdd $test phevmm.exe phevmnet.dll"
