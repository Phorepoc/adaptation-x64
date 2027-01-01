// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0
// nk_cpu.h -- the release's header, and after it EKA2's own guard of user memory switched on. The neutral code marks every place where the kernel
// touches a program's memory (kern_priv.h, UNLOCK_USER_MEMORY); the release has the guard for debug builds on ARM only, as a domain in the page
// directory, and its header takes the macro away everywhere else. Here the guard is CR4.SMAP (x64_useraccess.h), for which a directory entry
// needs nothing.
#include_next <nk_cpu.h>
#ifndef __USER_MEMORY_GUARDS_ENABLED__
#define __USER_MEMORY_GUARDS_ENABLED__
#define PDE_IN_DOMAIN(aPde, aDomain)	(aPde)
#endif
