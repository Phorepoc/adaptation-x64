/* Copyright The Phorepoc Authors
 * SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later */

/* if_iwmreg.h -- the driver's own if_iwmreg.h, and the section types of newer firmware files. The driver refuses a file with a section it does not
 * know; version 29.2666559981 of the 7265D file carries three records of types 66 and 67 (8 bytes each), which the driver has no use for. They join
 * the types it passes over: its "case IWM_UCODE_TLV_HW_TYPE: break;" stands for all three. */
#include_next <dev/pci/if_iwmreg.h>
#undef IWM_UCODE_TLV_HW_TYPE
#define IWM_UCODE_TLV_HW_TYPE	58: case 66: case 67
