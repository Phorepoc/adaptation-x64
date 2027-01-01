#!/usr/bin/env bash
# Copyright The Phorepoc Authors
# SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

# recipes/kernel.sh -- build the x86-64 LP64 kernel and the bootable GRUB ISO that carries the 64-bit ROM file list
# (the pdk's tools/p64rom.py output). Runs on Linux inside the toolchain container, as the 32-bit x86 recipe.
#
#   1. the kernel view: the pinned kernel source (kernel/eka), then the user-side LP64 type model (core
#      os/toolchain/shims/lp64_eka: e32def.h, the user-visible headers, common/), then the shared kernel overlays
#      (kernel-lp64 os/kernel/eka), then this repository's x86-64 overlays (os/kernel/eka) -> $KOUT/eka
#   2. the kernel include shims and the exec tables (genexec.pl over execs.txt, as the 32-bit recipe)
#   3. ekern + the flexible memory model + nkernSMP + the amd64 back end (os/kernel/x86/port), one relocatable object
#   4. the board (os/kernel/x86/board), the bootstrap (os/kernel/x64/xboot.cpp + kernel-lp64's ROM builder and
#      P64Image loader), the link at the LP64 layout (os/kernel/x64/ekern.lds) and the GRUB ISO
#
# Paths: PHOREPOC_PDK, PHOREPOC_CORE, PHOREPOC_SYMBIAN, PHOREPOC_BUILD as the 32-bit recipe; PHOREPOC_KERNEL_LP64 = the
# kernel-lp64 checkout (default: beside the pdk). Input: $PHOREPOC_BUILD/rom/romfiles64.bin. Output: $KOUT/ekern.
# Settings: SCREEN=WxH (default 360x640), SCALE=n (default 2), TRACE=<hex>, CPUS is the VM's.
# USB_HOST=1: USB keyboards, mice, gamepads and RTL8152/8153 network adapters (needs the pheusb repository, PHEUSB = its checkout).
# WLAN=1: an Intel WiFi chip of the 7000 and 8000 families (os/kernel/x86/wlan), with the firmware file in the ROM; WLAN=scan also scans once, a test.
# WLAN=pretend: no chip, a pretended one with a base station of its own (tests/iwm/ekern), for a virtual machine. WLAN_AP=sulks: that base
#   station answers nothing any more once it has refused a password; the reason the user sees has to be the password all the same.
# CRASH_RESTART=N (with TIER): N seconds after the report of a kernel crash the machine restarts; 0 or unset = it stops there.
# TIER=kernel|files|network: a headless kernel -- no display, input, sound, camera or graphics driver -- for the ROM of
# that tier: kernel = serial port, clock, power; files = + the local media stack (ATA, AHCI, the RAM drive); network = +
# the Ethernet drivers. KHEAP_MIN / KHEAP_MAX (bytes) = the kernel heap at boot and its reserved size, ROM_SLACK (bytes) =
# the ROM bank beyond twice the files, BUILD_ID = the text the monitor's "ver" shows. Unset = the full kernel.
# KPROTECT=0 = without the protection of the kernel's memory (os/kernel/x86/board/xk_protect.cpp), to compare.
# KSPEED=0 = the processor keeps the clock rate the firmware asked for (os/kernel/x86/board/xk_speed.cpp), to compare.
# KIDLE=n = an idle processor may use a deeper state that takes n microseconds at most to leave (os/kernel/x86/board/xk_idle.cpp; 400 allows C8
# on a Core m3-7Y30). Unset or 0 = it only halts.
# EXPORTS_ONLY=1: stops after the kernel's export list ($KOUT/ekern.lp64.def, driver.env), which recipes/driver.sh builds drivers
# that are files against; no ROM file list is needed for it.
set -eu
PDK="${PHOREPOC_PDK:?run it with phe image recipe kernel -b <board>}"
HERE="$(cd "$(dirname "$0")/.." && pwd)"
export PHOREPOC_CORE="${PHOREPOC_CORE:-$PDK/../core}"
export PHOREPOC_SYMBIAN="${PHOREPOC_SYMBIAN:-$PHOREPOC_CORE/symbian}"
export PHOREPOC_BUILD="${PHOREPOC_BUILD:-$PHOREPOC_CORE/build}"
KLP="${PHOREPOC_KERNEL_LP64:-$PDK/../kernel-lp64}"
SYM10="$PHOREPOC_SYMBIAN/symbian-2010"
KHS="${KHS:-$SYM10/oss.FCL.sf.os.kernelhwsrv}"
SY="$SYM10/oss.FCL.sf.adapt.Qemu/baseport/syborg"
LPE="$PHOREPOC_CORE/os/toolchain/shims/lp64_eka"
KOUT="${KOUT:-$PHOREPOC_BUILD/x64}"
ROMF="${ROMFILES:-$PHOREPOC_BUILD/rom/romfiles64.bin}"
TIER="${TIER:-}"; TL=0
case "$TIER" in "") ;; kernel) TL=1 ;; files) TL=2 ;; network) TL=3 ;; *) echo "kernel.sh: TIER=$TIER (kernel, files or network)" >&2; exit 1 ;; esac
for d in "$KHS/kernel/eka" "$LPE/include" "$KLP/os/kernel/eka" "$KLP/os/kernel/lp64"; do
  [ -d "$d" ] || { echo "kernel.sh: missing $d" >&2; exit 1; }
done
[ -f "$ROMF" ] || [ "${EXPORTS_ONLY:-0}" = 1 ] || { echo "kernel.sh: no 64-bit ROM file list at $ROMF (pdk tools/p64rom.py)" >&2; exit 1; }
X86="$HERE/os/kernel/x86"; BRD="$X86/board"; PORT="$X86/port"; X64="$HERE/os/kernel/x64"; LPK="$KLP/os/kernel/lp64"
mkdir -p "$KOUT"; t0=$(date +%s)

echo "[view] kernel source + LP64 type model + kernel-lp64 + x86-64 overlays"
EKA="$KOUT/eka"; rm -rf "$EKA"; mkdir -p "$EKA"
cp -r "$KHS/kernel/eka/." "$EKA/"
for d in include common; do cp -r "$LPE/$d/." "$EKA/$d/"; done
cp -r "$KLP/os/kernel/eka/." "$EKA/"
cp -r "$HERE/os/kernel/eka/." "$EKA/"

echo "[kinc] kernel include shims + exec tables"
KINC="$KOUT/kinc"; rm -rf "$KINC"; mkdir -p "$KINC/kernel"
echo "#include \"$EKA/include/heap_hybrid.h\"" > "$KINC/kernel/heap_hybrid.h"
echo "#include \"$KHS/halservices/hal/inc/hal_int.h\"" > "$KINC/kernel/hal_int.h"
SHIM="$(mktemp -d)"; trap 'rm -rf "$SHIM"' EXIT
printf '#!/bin/sh\nargs=""\nfor a in "$@"; do case "$a" in -I-|-lang-c++) ;; *) args="$args $a";; esac; done\nexec g++ -E -x c++ $args\n' > "$SHIM/cpp"
chmod +x "$SHIM/cpp"
( cd "$EKA/kernel" && PATH="$SHIM:$PATH" perl genexec.pl -i execs.txt \
    -e "$KINC/kernel/exec_enum.h" -u "$KINC/kernel/exec_user.h" -k "$KINC/kernel/exec_kernel.h" )

CXX="g++ -m64 -mno-red-zone -masm=intel -ffreestanding -fno-pic -fno-pie -fno-stack-protector -nostdinc -std=gnu++03 \
     -fno-exceptions -fno-rtti -fno-lifetime-dse -fstack-reuse=named_vars -fno-strict-aliasing -fno-delete-null-pointer-checks \
     -w -mgeneral-regs-only -O2 -fno-builtin -fno-tree-loop-distribute-patterns -mcmodel=large"
SC="${SCREEN:-360x640}"
DEFS="-D__CPU_X86 -D__GCC32__ -D__EPOC32__ -D__SYMBIAN32__ -D__KERNEL_MODE__ -D__IN_KERNEL__ -D_UNICODE \
      -DXBOOT_TRACE_MASK=${TRACE:-0x80000002} -DXK_DEBUG_NMI=0 -DXK_FB_SHADOW=-1 -DXK_DUMP_AT=0 -DXK_SLIDE_CLOSED=0 \
      -DXK_DISK_AS_D=0 -DXK_VSCREENS=0 -D__SMP__ -DMONITOR_THREAD_CPU_TIME -D__MEMMODEL_FLEXIBLE__ -DMM_FLEXIBLE -D__DEMAND_PAGING__"
[ -z "$TIER" ] || DEFS="$DEFS -DXK_HEADLESS=$TL"
[ -z "${CRASH_RESTART:-}" ] || DEFS="$DEFS -DXK_CRASH_RESTART=$CRASH_RESTART"
[ -z "${KHEAP_MIN:-}" ] || DEFS="$DEFS -DXK_KHEAP_MIN=$KHEAP_MIN"
[ "${USB_HOST:-0}" != 1 ] || DEFS="$DEFS -DXK_USB_HOST=1"
[ "${WLAN:-0}" = 0 ] || DEFS="$DEFS -DXK_WLAN=1"
[ "${WLAN:-0}" != scan ] || DEFS="$DEFS -DXK_IWM_SCAN=1"
[ "${WLAN:-0}" != pretend ] || DEFS="$DEFS -DXK_WLAN_PRETEND=1"
[ "${WLAN_AP:-}" != sulks ] || DEFS="$DEFS -DXK_WLAN_AP_SULKS=1"
[ -z "${SMAP_AUDIT:-}" ] || DEFS="$DEFS -DXK_SMAP_AUDIT"
[ -z "${KPROTECT:-}" ] || DEFS="$DEFS -DXK_PROTECT=$KPROTECT"
[ -z "${KSPEED:-}" ] || DEFS="$DEFS -DXK_SPEED=$KSPEED"
[ -z "${KIDLE:-}" ] || DEFS="$DEFS -DXK_IDLE_US=$KIDLE"
[ -z "${KHEAP_MAX:-}" ] || DEFS="$DEFS -DXK_KHEAP_MAX=$KHEAP_MAX"
MM="-I $X64/mm -I $EKA/include/memmodel/epoc/flexible -I $EKA/memmodel/epoc/flexible -I $EKA/memmodel/epoc/flexible/mmu \
    -I $EKA/include/memmodel/epoc/mmubase -I $EKA/memmodel/epoc/mmubase"
INCS="-I $PORT/x64smp -I $EKA/include/nkernsmp -I $EKA/include/nkernsmp/x86 -I $EKA/include -I $EKA/include/kernel \
      -I $EKA/include/kernel/x86 -I $EKA/include/memmodel/epoc $MM -I $EKA/include/memmodel/epoc/flexible/x86 \
      -I $EKA/memmodel/epoc/flexible/mmu/x86 -I $EKA/memmodel/epoc -I $EKA/klib -I $EKA/common \
      -I $KHS/halservices/hal/inc -I $KINC -I $KINC/kernel -I $PORT -I $PORT/x64ekern -I $BRD -I $LPK"
PRE="-include $PORT/port_prelude.h -include e32def.h"
OBJ="$KOUT/obj"; rm -rf "$OBJ"; mkdir -p "$OBJ/k" "$OBJ/b"
fails=0
cc() {	# cc <obj dir> <extra flags> <source>
  local o="$1/$(echo "${3#$EKA/}" | tr '/' '_' | sed 's/\.[^.]*$//').o"
  $CXX $DEFS $INCS $PRE $2 -c "$3" -o "$o" 2>"$o.log" || { echo "FAIL ${3#$EKA/}: $(grep -m1 'error:' "$o.log" | cut -c1-200)"; fails=$((fails+1)); }
}

echo "[ekern] kernel, klib, memory model, nkernSMP, amd64 back end"
TUS="$(cd "$EKA" && ls kernel/*.cpp klib/*.cpp kernel/x86/*.cpp klib/x86/*.cpp memmodel/epoc/flexible/mmu/x86/*.cpp \
        memmodel/epoc/flexible/x86/*.cpp 2>/dev/null)
common/alloc.cpp common/array.cpp common/des8.cpp common/mem.cpp common/heap_hybrid.cpp common/debugfunction.cpp common/secure.cpp
$(cd "$EKA" && ls memmodel/epoc/*.cpp memmodel/epoc/flexible/*.cpp memmodel/epoc/flexible/mmu/*.cpp \
  memmodel/epoc/mmubase/kblockmap.cpp memmodel/epoc/mmubase/ramalloc.cpp memmodel/epoc/mmubase/defragbase.cpp)"
for tu in $TUS; do
  case "$tu" in kernel/x86/cmon*|kernel/x86/*_entry*.cpp|kernel/crash*|kernel/smon*|kernel/kdebug.cpp|kernel/array_eabi.cpp|kernel/exstart.cpp|*monitor.cpp) continue;; esac
  cc "$OBJ/k" "" "$EKA/$tu"
done
for spec in nklib.cpp:nkern nkern.cpp:nkernsmp nkerns.cpp:nkernsmp sched.cpp:nkernsmp dfcs.cpp:nkernsmp \
            nk_timer.cpp:nkernsmp nk_irq.cpp:nkernsmp; do
  cc "$OBJ/k" "" "$EKA/${spec##*:}/${spec%%:*}"
done
# the load balancer: core's fixed copy, as the 32-bit boards compile it (ReBalance's heavy-thread share clamped to 0..n;
# the stock file runs its queue empty into __crash() once a CPU is overloaded)
cp "$PHOREPOC_CORE/os/toolchain/shims/nkernsmp_board/nk_bal.cpp" "$EKA/nkernsmp/nk_bal.cpp"
cc "$OBJ/k" "" "$EKA/nkernsmp/nk_bal.cpp"
BCXX=$(echo "$CXX" | sed 's/-masm=intel//')
for b in x64s_atomics x64s_ncutils x64s_ncsched; do
  [ -f "$PORT/x64smp/$b.cpp" ] || continue
  $BCXX $DEFS $INCS $PRE -c "$PORT/x64smp/$b.cpp" -o "$OBJ/k/$b.o" 2>"$OBJ/k/$b.log" || { echo "FAIL $b"; fails=$((fails+1)); }
done
gcc -m64 -c "$PORT/x64_ctxsw.S" -o "$OBJ/k/x64_ctxsw.o"
for b in "$PORT"/x64ekern/*.cpp; do cc "$OBJ/k" "" "$b"; done
[ "$fails" = 0 ] || { echo "kernel.sh: $fails kernel files failed (logs in $OBJ/k)"; exit 1; }
ld -r -o "$KOUT/kernel.o" "$OBJ"/k/*.o

echo "[board] bootstrap, ROM builder, drivers"
gcc -m64 -fno-pic -c "$X86/boot.S" -o "$OBJ/b/boot.o"
gcc -m64 -fno-pic -c "$BRD/xk_vectors.S" -o "$OBJ/b/xk_vectors.o"
gcc -m64 -fno-pic -c "$BRD/xk_aptramp.S" -o "$OBJ/b/xk_aptramp.o"
[ "${EXPORTS_ONLY:-0}" = 1 ] || gcc -m64 -fno-pic -DUIMAGE_SECTION_ROMFILES -DUIMAGE_BIN="\"$ROMF\"" -c "$BRD/xk_uimage.S" -o "$OBJ/b/xk_uimage.o"
cc "$OBJ/b" "" "$LPK/p64loader.cpp"
cc "$OBJ/b" "" "$X64/xboot.cpp"
for f in xk_entry xk_serial xk_irq xk_smp xk_interrupt xk_protect xk_speed xk_idle; do cc "$OBJ/b" "" "$BRD/$f.cpp"; done
cc "$OBJ/b" "-DDbgMemDump=DbgMemDump_ncirq" "$EKA/nkernsmp/x86/ncirq.cpp"
cc "$OBJ/b" "-fno-access-control" "$BRD/xk_threaddump.cpp"
cc "$OBJ/b" "-DKernelModuleEntry=X64ExstartEntry -DInitExtension=X64ExstartInit" "$EKA/kernel/exstart.cpp"
# __DEMAND_PAGING__ (DEFS) is for the kernel itself: with it the media drivers would be built for paging from a disk, which no image does (and locmedia.cpp cuts an address)
MED="-U__DEMAND_PAGING__ -I $EKA/drivers/locmedia -I $EKA/drivers/locmedia/traces -I $EKA/include/drivers"
if [ "$TL" != 1 ]; then
cc "$OBJ/b" "$MED -DInitExtension=InitExtension_locmedia -DKernelModuleEntry=KernelModuleEntry_locmedia -DCreateLogicalDevice=CreateLogicalDevice_locmedia" "$EKA/drivers/locmedia/locmedia.cpp"
cc "$OBJ/b" "$MED" "$EKA/drivers/locmedia/dmasupport.cpp"
# With no disk the RAM drive is C:, and S60's start-up refuses a RAM user drive: SSM's pre-UI list runs customcmds'
# CheckUserDrive (ordinal 13, critical), which completes KErrNotFound for EMediaRam -> the Fail policy -> a boot that
# idles with no window server. As on the 32-bit PC and the ARM boards: a copy of iram.cpp reports a fixed-size disk --
# EMediaHardDisk, C: grown to RAMC_MB (default 128) at creation, no variable-size attribute, no erase-block size (FAT
# aligned its data area to MaxSize and left no free clusters). RAMC_DISK=0 = the unmodified RAM drive.
IRAM="$EKA/drivers/medint/iram.cpp"
if [ "${RAMC_DISK:-1}" = 1 ]; then
  RC=$(( ${RAMC_MB:-128} << 20 ))
  sed -e "s/caps.iType=EMediaRam;/caps.iType=EMediaHardDisk;/" \
      -e "s/TInt size=TInternalRamDrive::Size();/TInternalRamDrive::Wait(); if (TInternalRamDrive::Size() < $RC) TInternalRamDrive::Adjust($RC); TInternalRamDrive::Signal(); TInt size=TInternalRamDrive::Size();/" \
      -e "s/caps.iEraseBlockSize=TInternalRamDrive::MaxSize();/caps.iEraseBlockSize=0;/" \
      -e "s/caps.iMediaAtt=KMediaAttVariableSize|KMediaAttFormattable;/caps.iMediaAtt=KMediaAttFormattable;/" \
      "$IRAM" > "$OBJ/b/iram_disk.cpp"
  for k in "caps.iType=EMediaHardDisk;" "Adjust($RC)" "caps.iEraseBlockSize=0;" "caps.iMediaAtt=KMediaAttFormattable;"; do
    grep -qF "$k" "$OBJ/b/iram_disk.cpp" || { echo "kernel.sh: iram.cpp copy: '$k' not applied" >&2; exit 1; }
  done
  IRAM="$OBJ/b/iram_disk.cpp"
fi
cc "$OBJ/b" "$MED -I $EKA/drivers/medint -DInitExtension=InitExtension_medint -DKernelModuleEntry=KernelModuleEntry_medint -DCreatePhysicalDevice=CreatePhysicalDevice_medint" "$IRAM"
cc "$OBJ/b" "$MED" "$BRD/xk_media.cpp"; cc "$OBJ/b" "$MED" "$BRD/xk_ata.cpp"; cc "$OBJ/b" "" "$BRD/xk_ahci.cpp"
fi
cc "$OBJ/b" "$MED -DKernelModuleEntry=KernelModuleEntry_ecomm -DCreateLogicalDevice=CreateLogicalDevice_ecomm" "$EKA/drivers/ecomm/d_comm.cpp"
cc "$OBJ/b" "$MED -I $BRD/media -I $SY/serial -DKernelModuleEntry=KernelModuleEntry_uart -DCreatePhysicalDevice=CreatePhysicalDevice_uart" "$BRD/xk_comm.cpp"
cc "$OBJ/b" "" "$BRD/xk_power.cpp"
if [ "$TL" -gt 0 ]; then
PHM="$PHOREPOC_CORE/os/src/phemon"
cc "$OBJ/b" "-I $PHM -fno-access-control -DPHMON_BUILD=\"${BUILD_ID:-unnamed}\"" "$PHM/kernel/phmon_kernel.cpp"
cc "$OBJ/b" "-I $PHM" "$BRD/xk_phmon.cpp"
LPF=""; [ "$TL" -lt 2 ] || LPF="-DXK_LP64_MEDIA=1"; [ "$TL" -lt 3 ] || LPF="$LPF -DXK_LP64_NET=1"
cc "$OBJ/b" "-DXK_LP64_POWER=1 $LPF" "$X64/xk_lp64.cpp"
else
SD="-DXK_SCREEN_W=${SC%x*} -DXK_SCREEN_H=${SC#*x} -DXK_SCALE=${SCALE:-2}"
cc "$OBJ/b" "$SD" "$BRD/xk_display.cpp"; cc "$OBJ/b" "$SD" "$BRD/xk_vmwsvga.cpp"
awk '/KConvertCode\[\] *=/{on=1;next} on&&/^ *};/{print "}";exit} on{print}' "$SY/keyboard/syborg_keyboard.h" > "$OBJ/b/xk_kbdtable.inc"
[ "$(grep -c "EStdKey" "$OBJ/b/xk_kbdtable.inc")" -gt 50 ] || { echo "kernel.sh: keyboard table extraction failed"; exit 1; }
cc "$OBJ/b" "-I $OBJ/b $SD -DX64StartKeyboard=X64StartKeyboardI8042" "$BRD/xk_keyboard.cpp"
cc "$OBJ/b" "" "$BRD/xk_timesync.cpp"; cc "$OBJ/b" "" "$BRD/xk_absmouse.cpp"
cc "$OBJ/b" "" "$BRD/xk_bdchannel.cpp"; cc "$OBJ/b" "" "$BRD/xk_vmmchannel.cpp"
cc "$OBJ/b" "-DCreateLogicalDevice=CreateLogicalDevice_soundsc -DKernelModuleEntry=KernelModuleEntry_soundsc" "$EKA/drivers/soundsc/soundldd.cpp"
cc "$OBJ/b" "" "$BRD/xk_ac97.cpp"; cc "$OBJ/b" "" "$BRD/xk_hda.cpp"; cc "$OBJ/b" "" "$BRD/xk_sound.cpp"
fi
# the e1000 NIC (PDD) + the real Ethernet LDD: built-in devices 1 and 2
if [ "$TL" = 0 ] || [ "$TL" -ge 3 ]; then
cc "$OBJ/b" "$MED -DCreateLogicalDevice=CreateLogicalDevice_enet" "$EKA/drivers/ethernet/d_ethernet.cpp"; cc "$OBJ/b" "$MED" "$BRD/xk_e1000.cpp"
# Open C pipe(): the 2010 pipe LDD (unmodified; entry points renamed) = built-in device 8, pipelib.ldd
cc "$OBJ/b" "$MED -I $EKA/drivers/pipe -DCreateLogicalDevice=CreateLogicalDevice_pipe -DKernelModuleEntry=KernelModuleEntry_pipe" "$EKA/drivers/pipe/dpipe.cpp"
cc "$OBJ/b" "" "$BRD/xk_pipe.cpp"
fi
if [ "$TL" = 0 ]; then
cc "$OBJ/b" "" "$PHOREPOC_CORE/os/src/pheklog/pheklog.cpp"		# the messages for dmesg
# Graphics Resource (RSgImage) + the NGA surface manager: the 2010 sg extension, sgdevice LDD (built-in device 7) and the
# reference surface manager driver (extension + LDD, built-in device 9), unmodified, entry points renamed; started by
# xk_sgresource.cpp. Their <sgresource/...> and <graphics/...> includes are the packages' exported headers, linked under those names.
KSG="$SYM10/oss.FCL.sf.os.graphics/graphicsresourceservices"; KGR="${KSG%/graphicsresourceservices}"
KSM="$SYM10/oss.FCL.sf.adapt.NokiaGraphics/graphicscompositionref/surfacemgrcommon"
# kernel-lp64's whole-file overlays of other packages' kernel-side files (os/symbian-2010/<package>/...): the LP64 copy of a
# source when it has one
ov() { if [ -f "$KLP/os/symbian-2010/${1#$SYM10/}" ]; then echo "$KLP/os/symbian-2010/${1#$SYM10/}"; else echo "$1"; fi; }
rm -rf "$OBJ/sginc" "$OBJ/sminc"; mkdir -p "$OBJ/sginc/sgresource" "$OBJ/sminc/graphics"
for h in "$KSG"/graphicsresourceimplementation/inc/* "$KSG"/graphicsresourceinterface/inc/*; do ln -sf "$h" "$OBJ/sginc/sgresource/"; done
for h in "$KGR"/graphicsutils/commongraphicsheaders/inc/surface*.h "$KGR"/graphicshwdrivers/surfacemgr/inc/surfacemanager.h; do ln -sf "$h" "$OBJ/sminc/graphics/"; done
SGI="-I $KSG/graphicsresourceimplementation/inc -I $OBJ/sginc"; SMI="-I $KSM/inc -I $OBJ/sminc"
cc "$OBJ/b" "$SGI -DInitExtension=InitExtension_sgext -DKernelModuleEntry=KernelModuleEntry_sgext" "$(ov "$KSG/graphicsresourceimplementation/src/sgextension.cpp")"
cc "$OBJ/b" "$SGI" "$(ov "$KSG/graphicsresourceimplementation/src/sgresource.cpp")"
cc "$OBJ/b" "$SGI -DCreateLogicalDevice=CreateLogicalDevice_sgdev -DKernelModuleEntry=KernelModuleEntry_sgdev" "$(ov "$KSG/graphicsresourceimplementation/src/sgdevice.cpp")"
cc "$OBJ/b" "$SGI" "$(ov "$KSG/graphicsresourceimplementation/src/sgchannel.cpp")"
cc "$OBJ/b" "$SMI -DInitExtension=InitExtension_surfmgr -DKernelModuleEntry=KernelModuleEntry_surfmgr -DCreateLogicalDevice=CreateLogicalDevice_surfmgr" "$(ov "$KSM/src/surfacemanagerdriver.cpp")"
cc "$OBJ/b" "$SMI" "$(ov "$KSM/src/extension.cpp")"
cc "$OBJ/b" "" "$BRD/xk_sgresource.cpp"
# the camera (built-in devices 5 and 6): the 2010 shared-chunk camera LDD and the 2010 template PDD (a timer-driven fake
# sensor), unmodified, entry points renamed. Their source is the board's (X64_CAMERASC, which the board recipe sets)
CAMD="${X64_CAMERASC:?X64_CAMERASC = the 2010 camerasc source of the board (its recipes/image-x64.sh sets it)}"
CAMP="$CAMD/bsptemplate/asspandvariant/template_variant/camerasc"; CAMI="-I $CAMD/kernel/eka/include"
# the LDD's LP64 copy (kernel-lp64 os/kernel/eka/drivers/camerasc, the same path as in the kernel source) when there is one
CAML="$CAMD/kernel/eka/drivers/camerasc/cameraldd.cpp"; [ -f "$KLP/os/kernel/eka/drivers/camerasc/cameraldd.cpp" ] && CAML="$KLP/os/kernel/eka/drivers/camerasc/cameraldd.cpp"
cc "$OBJ/b" "$CAMI $MED -DCreateLogicalDevice=CreateLogicalDevice_camerasc -DKernelModuleEntry=KernelModuleEntry_camerasc -DDBufferManager=DCamBufferManager" "$CAML"
cc "$OBJ/b" "$CAMI $MED -I $CAMP -DCreatePhysicalDevice=CreatePhysicalDevice_camerasc -DKernelModuleEntry=KernelModuleEntry_camerasc_pdd" "$CAMP/camerasc.cpp"
cc "$OBJ/b" "$CAMI $MED -I $CAMP" "$CAMP/camerasc_sensor.cpp"
cc "$OBJ/b" "$CAMI $MED" "$BRD/xk_camerasc.cpp"
cc "$OBJ/b" "-DXK_LP64_MEDIA=1 -DXK_LP64_DISPLAY=1 -DXK_LP64_POWER=1 -DXK_LP64_KEYBOARD=1 -DXK_LP64_SOUND=1 -DXK_LP64_NET=1 -DXK_LP64_SGRESOURCE=1" "$X64/xk_lp64.cpp"
cc "$OBJ/b" "$SD -DXK_TOUCH_ROTATE=${TOUCH_ROTATE:-0}" "$BRD/xk_i2ctouch.cpp"
cc "$OBJ/b" "" "$BRD/xk_acpiec.cpp"
if [ "${WLAN:-0}" != 0 ]; then
  [ "$WLAN" != pretend ] || export IWM_DEFS="-DPHE_IWM_REG_HOOK -DCHIP_IN_KERNEL" IWM_MORE="$HERE/tests/iwm/chip.c $HERE/tests/iwm/crypt.c"
  bash "$X86/wlan/build_iwm.sh" "$OBJ/iwm" > "$OBJ/iwm.log" 2>&1 || { tail -20 "$OBJ/iwm.log"; exit 1; }
  cp "$OBJ/iwm/iwm_bsd.o" "$OBJ/b/"; cc "$OBJ/b" "-I $X86/wlan" "$X86/wlan/phe_iwm_ekern.cpp"
  [ "$WLAN" != pretend ] || cc "$OBJ/b" "-I $X86/wlan" "$HERE/tests/iwm/ekern/pretend.cpp"
  if [ "$WLAN" != scan ]; then
    # the 2010 WLAN logical device (RCL_3, the tree the user side is built from) with kernel-lp64's copies of what LP64 changes, and the physical device
    WPK=oss.FCL.sf.os.wlan; WB="$PHOREPOC_SYMBIAN/symbian-rcl3/$WPK"; WN="$KLP/os/symbian-rcl3/$WPK"; WT="$KOUT/wlan"
    rm -rf "$WT"; mkdir -p "$WT"; mkdir "$WT/wlan_bearer"; cp -r "$WB/wlan_bearer/wlanldd" "$WT/wlan_bearer/"; cp -r "$WB/wlan_plat" "$WT/"; cp -r "$WN"/* "$WT/"
    WD="$WT/wlan_bearer/wlanldd"
    WI="-DRD_WLAN_DDK -DNDEBUG -fno-access-control -fno-threadsafe-statics -I $X86/wlan -I $WT/wlan_plat/wlan_hal_api/inc -I $WT/wlan_plat/wlan_osa_api/inc \
        -I $WT/wlan_plat/wlan_hpa_api/inc -I $WT/wlan_plat/wlan_busaccess_api/inc"
    cc "$OBJ/b" "$MED $WI" "$X86/wlan/a64wlanpdd.cpp"; cc "$OBJ/b" "$MED $WI" "$X86/wlan/a64wlansec.cpp"
    python3 "$HERE/recipes/wlanldd_sources.py" "$WD/wlan_symbian/wlanldd_symbian/group" > "$OBJ/wlanldd.txt" || exit 1
    while IFS='|' read -r src defs; do
      cc "$OBJ/b" "$MED $WI -I $WD/wlan_symbian/wlanldd_symbian/inc -I $WD/wlan_common/umac_common/inc -I $WD/wlan_common/osa_common/inc \
        -I $WB/wlan_bearer/wlanengine/wlan_symbian/wlanengine_symbian_3.1/inc $defs" "$src"
    done < "$OBJ/wlanldd.txt"
  fi
fi
# USB_HOST=1: USB keyboards, mice and gamepads: the FreeBSD USB stack with its xHCI driver from pheusb (PHEUSB = its checkout,
# default: beside this repository), its kernel side and its HID client; no USB logical devices.
if [ "${USB_HOST:-0}" = 1 ]; then
  PHEUSB="${PHEUSB:-$HERE/../pheusb}"; UH="$PHEUSB/os/src/usbhost"; UF="$PHEUSB/os/third_party/freebsd-usb"
  [ -f "$UH/build_bsd.sh" ] && [ -d "$UF" ] || { echo "kernel.sh: USB_HOST=1 needs pheusb at $PHEUSB"; exit 1; }
  ARCH=x64 HC=xhci URE=1 FB="$UF" bash "$UH/build_bsd.sh" "$OBJ/usbhost" > "$OBJ/usbhost.log" 2>&1 || { tail -20 "$OBJ/usbhost.log"; exit 1; }
  cp "$OBJ/usbhost/usbhost_bsd.o" "$OBJ/b/"
  USBI="$MED $SD -I $UH -I $BRD -DXK_USB_NO_LDD"
  cc "$OBJ/b" "$USBI" "$BRD/xk_usbhost.cpp"; cc "$OBJ/b" "$USBI" "$BRD/xk_usbnet.cpp"; cc "$OBJ/b" "$USBI" "$UH/ekern/phe_usb_ekern.cpp"; cc "$OBJ/b" "$USBI" "$UH/ekern/phe_usb_hid_ekern.cpp"
fi
fi
[ "$fails" = 0 ] || { echo "kernel.sh: $fails board files failed (logs in $OBJ/b)"; exit 1; }
echo "compiled in $(( $(date +%s) - t0 )) s"

# what ekern.exe exports to the drivers that are files (.ldd, .pdd): the frozen ordinals of the 2010 kernel, then this
# architecture's additions (append-only, the reasons in the file) -> ekern.lp64.def for the drivers' build (recipes/driver.sh) and
# the export directory the loader reads (xboot.cpp, the primary image's header)
grep -v '^#\|^[[:space:]]*$' "$X64/ekern_additions.txt" > "$KOUT/ekern.add"
EXPDEFINED="$KOUT/ekern.defined"
nm --defined-only -g "$OBJ"/k/*.o "$OBJ"/b/*.o | awk 'NF == 3 {print $3}' | sort -u > "$KOUT/ekern.syms"
{ sed 's/^[[:space:]]*\([^[:space:]]*\).*/\1/' "$EKA/eabi/ekernsmp.def"; } | tr -d '\r' | sort -u | comm -12 - "$KOUT/ekern.syms" > "$EXPDEFINED"
sort -u "$KOUT/ekern.add" | comm -23 - "$KOUT/ekern.syms" > "$KOUT/ekern.missing"
[ ! -s "$KOUT/ekern.missing" ] || { echo "kernel.sh: the kernel does not define these names of ekern_additions.txt:" $(cat "$KOUT/ekern.missing"); exit 1; }
cat "$KOUT/ekern.add" >> "$EXPDEFINED"
python3 "$PDK/tools/emitter/lp64_def.py" "$EKA/eabi/ekernsmp.def" "$EXPDEFINED" "$KOUT/ekern.lp64.def" "$KOUT/ekern.add"
{ printf '\t.section .rodata\n\t.balign 8\n\t.global EkernExportDir, EkernExportDirEnd\nEkernExportDir:\n'
  sed 's/^-$/0/; s/^/\t.quad /' "$KOUT/ekern.lp64.def"
  printf 'EkernExportDirEnd:\n\t.section .note.GNU-stack,"",@progbits\n'; } > "$KOUT/ekern_exports.S"
gcc -m64 -c "$KOUT/ekern_exports.S" -o "$OBJ/b/ekern_exports.o"
declare -p CXX DEFS INCS PRE MED > "$KOUT/driver.env"
[ "${EXPORTS_ONLY:-0}" = 0 ] || { echo "the kernel's export list ok: $(wc -l < "$KOUT/ekern.lp64.def") ordinals ($(( $(date +%s) - t0 )) s)"; exit 0; }

echo "[link] ekern.elf + GRUB ISO"
# the area for the placed files: a sixteenth more than the packed ones + 16 MB (they take as much as the list itself; an image that outgrows the
# area stops at its first start with "ROM full"). What it takes too much is lost to the programs.
RF=$(stat -c %s "$ROMF"); RA=$(( (RF + RF / 16 + ${ROM_SLACK:-0x1000000} + 0x1FFFFF) & ~0x1FFFFF ))
ld --defsym=__romarea_size=$RA -n -z max-page-size=0x1000 -T "$X64/ekern.lds" -Map "$KOUT/ekern.map" -o "$KOUT/ekern.elf" \
   "$OBJ"/b/*.o "$KOUT/kernel.o" 2>"$KOUT/ld.log" \
  || { grep -v "RWX\|GNU-stack\|deprecated" "$KOUT/ld.log" | c++filt | sed 's/.*undefined reference to //' | sort -u | head -60; exit 1; }
grub-file --is-x86-multiboot2 "$KOUT/ekern.elf" || { echo "kernel.sh: not a multiboot2 image"; exit 1; }
rm -rf "$KOUT/iso"; mkdir -p "$KOUT/iso/boot/grub"; cp "$KOUT/ekern.elf" "$KOUT/iso/boot/phorepoc.elf"; cp "$X86/grub.cfg" "$KOUT/iso/boot/grub/"
grub-mkrescue -o "$KOUT/phorepoc-ekern-x64.iso" "$KOUT/iso" 2>/dev/null
echo "kernel ok: $(stat -c %s "$KOUT/phorepoc-ekern-x64.iso") $KOUT/phorepoc-ekern-x64.iso ($(( $(date +%s) - t0 )) s)"
