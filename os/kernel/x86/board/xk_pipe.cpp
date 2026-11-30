// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// xk_pipe.cpp -- the built-in-device factory of the pipe driver (built-in device 8, Sys\Bin\pipelib.ldd: Lp64BuiltinDevice in os/kernel/x64/xk_lp64.cpp),
// as the Ethernet LDD's (xk_e1000.cpp). The LDD is the 2010 kernel/eka/drivers/pipe/dpipe.cpp, compiled unmodified with only its entry points
// renamed (recipes/kernel.sh). RPipe::Create (euser) does User::LoadLogicalDevice("PIPELIB"); without this file Open C pipe() fails with ENOENT,
// with it pipe(), popen() and everything built on them work.
#include <kernel/kern_priv.h>

DLogicalDevice* CreateLogicalDevice_pipe();		// dpipe.cpp (DECLARE_STANDARD_LDD, renamed)

extern "C" DLogicalDevice* X64CreateLdd_pipe()
	{
	return CreateLogicalDevice_pipe();
	}
