// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0
// vmx_ctx.h -- what a virtual processor keeps outside its VMCS, shared by hv_vmx.cpp and vmx_run.S. One page each.
// Provenance: derived: new code (Phorepoc).
#ifndef __PHE_HV_VMX_CTX_H__
#define __PHE_HV_VMX_CTX_H__

#define KVmxCr2			0x80
#define KVmxHostRsp		0x88

#ifndef __ASSEMBLER__
struct SVmxCtx
	{
	TUint64 iRegs[16];				// rax rcx rdx rbx rsp rbp rsi rdi r8 .. r15 (rsp goes through the VMCS)
	TUint64 iCr2, iHostRsp;
	TUint8 iFx[512];				// the FP and SSE registers, on a 16-byte boundary
	TUint8 iHostFx[512];
	};
__ASSERT_COMPILE(_FOFF(SVmxCtx, iCr2) == KVmxCr2);
__ASSERT_COMPILE(_FOFF(SVmxCtx, iHostRsp) == KVmxHostRsp);
__ASSERT_COMPILE((_FOFF(SVmxCtx, iFx) & 15) == 0 && sizeof(SVmxCtx) <= 4096);

extern "C" TInt VmxRun(SVmxCtx* aCtx, TInt aLaunched);
extern "C" void VmxExitPoint();
#endif
#endif
