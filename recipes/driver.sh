#!/usr/bin/env bash
# Copyright The Phorepoc Authors
# SPDX-License-Identifier: EPL-2.0

# recipes/driver.sh OUT UID3 SOURCE... -- builds one kernel driver as a file: OUT = <name>.ldd or <name>.pdd, a 64-bit image that
# imports ekern.exe by ordinal and that the loader puts into RAM (User::LoadLogicalDevice, User::LoadPhysicalDevice) from
# any drive. Runs after recipes/kernel.sh (EXPORTS_ONLY=1 is enough), in the same container: KOUT holds the kernel view, the flags
# and the kernel's export list. SOURCE = .cpp or .S; DRIVER_FLAGS = more compiler flags (-I...).
# A driver may have static data; it may not have objects with constructors outside functions (nothing runs them).
# The arm64 repository has the same recipe for its kernel.
set -eu
PDK="${PHOREPOC_PDK:?}"; KOUT="${KOUT:?}"
OUT="$1"; UID3="$2"; shift 2
. "$KOUT/driver.env"
case "$OUT" in *.ldd) UID2=0x100000AF;; *.pdd) UID2=0x100039D0;; *) echo "driver.sh: $OUT is neither .ldd nor .pdd" >&2; exit 1;; esac
O="$KOUT/drv/$(basename "$OUT")"; rm -rf "$O"; mkdir -p "$O" "$(dirname "$OUT")"
objs=""
for s in "$@"; do
  o="$O/$(basename "$s" | tr . _).o"
  case "$s" in
    *.S) gcc -m64 -fno-pic ${DRIVER_FLAGS:-} -c "$s" -o "$o" ;;
    *) $CXX $DEFS $INCS ${DRIVER_FLAGS:-} $PRE -c "$s" -o "$o" 2>"$o.log" || { grep -m5 "error" "$o.log" | cut -c1-240; exit 1; } ;;
  esac
  objs="$objs $o"
done
printf '#include <kernel/kern_priv.h>\nTInt KernelModuleEntry(TInt);\nextern "C" TInt _E32Dll(TInt aReason) { return KernelModuleEntry(aReason); }\n' > "$O/entry.cpp"
$CXX $DEFS $INCS $PRE -c "$O/entry.cpp" -o "$O/entry.o"
if objdump -h $objs | grep -qE "\.init_array|\.ctors"; then echo "driver.sh: a static object with a constructor" >&2; exit 1; fi
ld -shared -Bsymbolic -z noseparate-code -z max-page-size=4096 -z norelro -z notext --hash-style=sysv -e _E32Dll \
  -o "$O/driver.elf" "$O/entry.o" $objs
sym="$(nm --defined-only "$O/driver.elf" | awk '$3 ~ /^_Z[0-9]+Create(Logical|Physical)Devicev$/ {print $3}')"
[ -n "$sym" ] || { echo "driver.sh: no DECLARE_STANDARD_LDD / DECLARE_STANDARD_PDD" >&2; exit 1; }
python3 "$PDK/tools/emitter/p64image.py" build "$O/driver.elf" "$OUT" --entry _E32Dll --export "$sym" --uid2 $UID2 --uid3 "$UID3" \
  --caps 0xFFFFF `: every capability of e32capability.h, as the kernel has` \
  --import "ekern.exe=$KOUT/ekern.lp64.def"
echo "driver ok: $(stat -c %s "$OUT") $OUT"
