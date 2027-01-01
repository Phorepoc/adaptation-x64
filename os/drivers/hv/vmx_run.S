// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0
// vmx_run.S -- the world switch of the VT-x back end: int VmxRun(SVmxCtx* aCtx, int aLaunched), interrupts off. Everything VT-x does
// not switch itself is exchanged here and in DVmxVcpu::Enter: the general registers and CR2 here, the FP registers there.
// Returns 0 after an exit, 1 or 2 when the guest was not entered (VMfailInvalid, VMfailValid).
// Provenance: basis: Intel SDM volume 3, chapters 27 and 28 (VM entries and exits), volume 2 (VMLAUNCH, VMRESUME). derived: new code
//   (Phorepoc). not-read: KVM (GPL).
#include "vmx_ctx.h"
	.intel_syntax noprefix
	.text
	.globl VmxRun
	.globl VmxExitPoint
VmxRun:
	push rbp
	push rbx
	push r12
	push r13
	push r14
	push r15
	push rdi
	cmp rsp, [rdi + KVmxHostRsp]		/* the same stack as last time, nearly always */
	je 1f
	mov [rdi + KVmxHostRsp], rsp
	mov eax, 0x6C14						/* EVmHostRsp */
	vmwrite rax, rsp
1:	mov rax, [rdi + KVmxCr2]
	mov cr2, rax
	test esi, esi						/* (the moves below leave the flags) */
	mov rax, [rdi + 0]
	mov rcx, [rdi + 8]
	mov rdx, [rdi + 16]
	mov rbx, [rdi + 24]
	mov rbp, [rdi + 40]
	mov rsi, [rdi + 48]
	mov r8, [rdi + 64]
	mov r9, [rdi + 72]
	mov r10, [rdi + 80]
	mov r11, [rdi + 88]
	mov r12, [rdi + 96]
	mov r13, [rdi + 104]
	mov r14, [rdi + 112]
	mov r15, [rdi + 120]
	mov rdi, [rdi + 56]
	jz 2f
	vmresume
	jmp 3f
2:	vmlaunch
3:	mov eax, 1							/* not entered: CF = no current VMCS, ZF = its error field says why */
	jc 4f
	mov eax, 2
4:	pop rdi
	jmp 5f

	.balign 16
VmxExitPoint:							/* RSP = the host's, all other registers the guest's */
	push rdi
	mov rdi, [rsp + 8]
	mov [rdi + 0], rax
	mov [rdi + 8], rcx
	mov [rdi + 16], rdx
	mov [rdi + 24], rbx
	mov [rdi + 40], rbp
	mov [rdi + 48], rsi
	pop rax
	mov [rdi + 56], rax
	mov [rdi + 64], r8
	mov [rdi + 72], r9
	mov [rdi + 80], r10
	mov [rdi + 88], r11
	mov [rdi + 96], r12
	mov [rdi + 104], r13
	mov [rdi + 112], r14
	mov [rdi + 120], r15
	mov rax, cr2
	mov [rdi + KVmxCr2], rax
	.rept 16							/* 32 returns predicted into these loops, not where the guest wants them */
	call 6f
7:	pause
	lfence
	jmp 7b
6:	call 6f
7:	pause
	lfence
	jmp 7b
6:
	.endr
	add rsp, 32 * 8
	pop rdi
	xor eax, eax						/* nothing of the guest's stays in a register */
	xor ecx, ecx
	xor edx, edx
	xor esi, esi
	xor r8d, r8d
	xor r9d, r9d
	xor r10d, r10d
	xor r11d, r11d
5:	pop r15
	pop r14
	pop r13
	pop r12
	pop rbx
	pop rbp
	ret
	.section .note.GNU-stack, "", @progbits
