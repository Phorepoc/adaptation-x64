/* Copyright The Phorepoc Authors
 * SPDX-License-Identifier: EPL-2.0 */
/* selftest_guest.S -- the guest of the virtual machine driver's own test (selftest.cpp), for VT-x: 64-bit code at 10000h with the page
 * tables selftest.cpp made, prints one line per step through a device (a byte written to 09000000h), checks what it can itself and ends
 * with a hypercall. The second processor comes through real mode at 8000h, as on a PC.
 * Provenance: basis: Intel SDM volume 3 (chapters 6, 9, 10, 11). derived: new code (Phorepoc). */
#define DEV		0x09000000
#define APIC	0xFEE00000
#define IDT		0x7000
#define IDTR	0x6FF0
#define TRAMP	0x8000
#define CS64	0x10
#define DS64	0x18
	.intel_syntax noprefix
	.section .rodata
	.balign 4096
	.global hv_guest1_start, hv_guest1_end
hv_guest1_start:
	jmp start

/* r12 = timer interrupts, r13 = interrupts from processors, r11 = the APIC is an x2APIC, r15 = the xAPIC's registers, r9 = the timer's count,
 * r10 = where an expected exception goes on; they belong to the handlers */
	.balign 16
exceptions:
	.set i, 0
	.rept 32
	.balign 16
	push i
	jmp bad
	.set i, i + 1
	.endr
	.balign 16
timer:
	inc r12
	test r11, r11
	jnz eoi2
	mov [r15 + 0x380], r9d
	mov dword ptr [r15 + 0xB0], 0
	iretq
eoi2:
	push rax
	push rcx
	push rdx
	xor eax, eax
	xor edx, edx
	mov ecx, 0x80B
	wrmsr
	pop rdx
	pop rcx
	pop rax
	iretq
ipi:
	inc r13
	test r11, r11
	jnz eoi2
	mov dword ptr [r15 + 0xB0], 0
	iretq
bad:
	test r10, r10
	jz 1f
	/* expected: a general protection fault (error code on the stack) */
	cmp qword ptr [rsp], 13
	jne 1f
	add rsp, 16
	mov [rsp], r10
	xor r10d, r10d
	iretq
1:	lea rsi, [rip + m_bad]
	call puts
	pop rax
	call puthex
	pop rax
	call puthex
	pop rax
	call puthex
	mov rax, cr2
	call puthex
off:
	mov eax, 1
	vmcall
	hlt
	jmp off

puts:									/* rsi; clobbers rax, rdi */
	mov edi, DEV
1:	mov al, [rsi]
	inc rsi
	test al, al
	jz 2f
	mov [rdi], al
	jmp 1b
2:	ret
puthex:									/* rax, 16 digits and a newline; clobbers rax, rcx, rdx, rdi */
	mov edi, DEV
	mov ecx, 16
1:	rol rax, 4
	mov edx, eax
	and edx, 15
	add edx, 48
	cmp edx, 58
	jb 2f
	add edx, 39
2:	mov [rdi], dl
	dec ecx
	jnz 1b
	mov byte ptr [rdi], 10
	ret

gate:									/* rdi = the gate, rax = the handler */
	mov [rdi], ax
	mov word ptr [rdi + 2], CS64
	mov word ptr [rdi + 4], 0x8E00
	shr rax, 16
	mov [rdi + 6], ax
	shr rax, 16
	mov [rdi + 8], rax
	ret

start:
	lea rsi, [rip + m_hello]
	call puts
	/* device reads: the monitor answers CAFEh at 18h and 80h at 20h */
	mov ebx, DEV
	mov eax, [rbx + 0x18]
	cmp eax, 0xCAFE
	jne fail_mmio
	movsx rax, byte ptr [rbx + 0x20]
	cmp rax, -128
	jne fail_mmio
	mov rax, -1
	movzx eax, word ptr [rbx + 0x18]
	cmp rax, 0xCAFE
	jne fail_mmio
	mov eax, 1
	or eax, [rbx + 0x18]
	cmp eax, 0xCAFF
	jne fail_mmio
	test dword ptr [rbx + 0x18], 1
	jnz fail_mmio
	mov r14d, 0x5500
	mov [rbx + 0x30], r14w
	lea rsi, [rip + m_mmio]
	call puts
	/* ports: the line goes out through 3F8h, 5005h answers 5Ah */
	mov rax, -1
	mov dx, 0x5005
	in al, dx
	cmp rax, -166
	jne fail_mmio
	in eax, dx
	cmp rax, 0x5A
	jne fail_mmio
	out 0x80, al
	lea rsi, [rip + m_port]
	mov dx, 0x3F8
1:	mov al, [rsi]
	inc rsi
	test al, al
	jz 2f
	out dx, al
	jmp 1b
2:
	/* the tables of its own */
	lea rax, [rip + gdt]
	sub rsp, 16
	mov word ptr [rsp + 6], 31
	mov [rsp + 8], rax
	lgdt [rsp + 6]
	add rsp, 16
	xor ebx, ebx
1:	mov edi, ebx
	shl edi, 4
	add edi, IDT
	lea rax, [rip + exceptions]
	mov ecx, ebx
	shl ecx, 4
	add rax, rcx
	call gate
	inc ebx
	cmp ebx, 32
	jb 1b
	mov edi, IDT + 0x40 * 16
	lea rax, [rip + timer]
	call gate
	mov edi, IDT + 0x41 * 16
	lea rax, [rip + ipi]
	call gate
	mov ebx, IDTR
	mov word ptr [rbx], 0x42 * 16 - 1
	mov qword ptr [rbx + 2], IDT
	lidt [rbx]
	/* CPUID: a hypervisor, no VT-x inside, this is processor 0; an unknown MSR gives a general protection fault */
	mov eax, 1
	cpuid
	test ecx, ecx
	jns fail_cpu
	test ecx, 32
	jnz fail_cpu
	shr ebx, 24
	jnz fail_cpu
	lea r10, [rip + 1f]
	mov ecx, 0x1234567
	rdmsr
	jmp fail_cpu
1:	mov eax, 2
	mov ebx, 0x1000
	vmcall
	cmp eax, 0x1234
	jne fail_cpu
	lea rsi, [rip + m_cpu]
	call puts
	mov r14d, 4096						/* what an exit that the driver answers takes */
	lfence
	rdtsc
	shl rdx, 32
	or rax, rdx
	mov r13, rax
1:	xor eax, eax
	xor ecx, ecx
	cpuid
	dec r14d
	jnz 1b
	lfence
	rdtsc
	shl rdx, 32
	or rax, rdx
	sub rax, r13
	shr rax, 12
	push rax
	lea rsi, [rip + m_exit]
	call puts
	pop rax
	call puthex

	/* the local APIC's timer: 50 interrupts of about 1 ms, half slept for and half spun for */
	xor r11d, r11d
	xor r12d, r12d
	xor r13d, r13d
	mov r15d, APIC
	mov dword ptr [r15 + 0xF0], 0x1FF
	mov dword ptr [r15 + 0x3E0], 11
	mov dword ptr [r15 + 0x320], 0x40
	mov eax, 0x15
	xor ecx, ecx
	cpuid
	shr ecx, 10
	mov r9d, ecx
	mov [r15 + 0x380], r9d
	sti
1:	hlt
	cmp r12, 25
	jb 1b
2:	pause
	cmp r12, 50
	jb 2b
	lea rsi, [rip + m_timer]
	call puts
	mov dword ptr [r15 + 0x320], 0x10000
	mov dword ptr [r15 + 0x380], 0

	/* a second processor, if there is one: INIT, start-up, then 200 round trips */
	mov eax, 1
	cpuid
	shr ebx, 16
	cmp bl, 2
	jb 9f
	lea rsi, [rip + tramp]
	mov edi, TRAMP
	mov ecx, tramp_end - tramp
	cld
	rep movsb
	mov dword ptr [r15 + 0x310], 1 << 24
	mov dword ptr [r15 + 0x300], 0x4500
	mov dword ptr [r15 + 0x300], 0x4600 | TRAMP >> 12
3:	pause								/* it says hello with its first interrupt */
	cmp r13, 1
	jb 3b
	xor r13d, r13d
	xor ebx, ebx
4:	inc rbx
	mov dword ptr [r15 + 0x310], 1 << 24
	mov dword ptr [r15 + 0x300], 0x4041
5:	cli
	cmp r13, rbx
	jae 6f
	sti
	hlt
	jmp 5b
6:	sti
	cmp rbx, 200
	jb 4b
	lea rsi, [rip + m_ipi]
	call puts
9:
	/* x2APIC: the MSRs, an interrupt to itself, ten TSC deadlines */
	cli
	mov ecx, 0x1B
	rdmsr
	or eax, 0x400
	wrmsr
	mov r11d, 1
	mov ecx, 0x802
	rdmsr
	test eax, eax
	jnz fail_x2
	xor r12d, r12d
	xor r13d, r13d
	xor edx, edx
	mov eax, 0x41
	mov ecx, 0x83F
	wrmsr
	sti
	nop
	cmp r13, 1
	jne fail_x2
	mov eax, 0x40040
	mov ecx, 0x832
	wrmsr
	xor ebx, ebx
7:	inc rbx
	rdtsc
	shl rdx, 32
	or rax, rdx
	mov ecx, r9d
	shl rcx, 6
	add rax, rcx
	mov rdx, rax
	shr rdx, 32
	mov ecx, 0x6E0
	wrmsr
8:	cli
	cmp r12, rbx
	jae 10f
	sti
	hlt
	jmp 8b
10:	sti
	cmp rbx, 10
	jb 7b
	lea rsi, [rip + m_x2]
	call puts

	/* from processor to processor, and a SWAPGS before each: the two values stay where they belong */
	mov ecx, 0xC0000101
	mov eax, 0x1111
	xor edx, edx
	wrmsr
	inc ecx
	mov eax, 0x2222
	wrmsr
	xor ebx, ebx
11:	swapgs
	mov eax, 3
	vmcall
	mov ecx, 0xC0000102
	rdmsr
	mov r14d, eax
	dec ecx
	rdmsr
	mov ecx, 0x1111
	mov edx, 0x2222
	test bl, 1
	jz 12f
	xchg ecx, edx
12:	cmp r14d, ecx
	jne fail_gs
	cmp eax, edx
	jne fail_gs
	inc ebx
	cmp ebx, 400
	jb 11b
	mov eax, 3
	mov ebx, 0xFFFF
	vmcall
	lea rsi, [rip + m_move]
	call puts

	/* the SSE registers get a pattern that has to survive exits and other threads */
	mov rax, 0x5a5a
	.irp n, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15
	inc rax
	movq xmm\n, rax
	punpcklqdq xmm\n, xmm\n
	.endr
	call spin							/* 250 ms */
	mov rax, 0x5a5a
	.irp n, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15
	inc rax
	movq rcx, xmm\n
	cmp rcx, rax
	jne fail_fp
	psrldq xmm\n, 8
	movq rcx, xmm\n
	cmp rcx, rax
	jne fail_fp
	.endr
	lea rsi, [rip + m_fp]
	call puts
	/* no exit of its own for a while: only the host's interrupts can take the processor away */
	call spin
	lea rsi, [rip + m_done]
	call puts
	jmp off

spin:									/* clobbers rcx, rdx, rdi, rsi */
	push rax
	rdtsc
	shl rdx, 32
	lea rsi, [rax + rdx]
	mov ecx, r9d
	shl rcx, 14
	add rsi, rcx
1:	rdtsc
	shl rdx, 32
	or rax, rdx
	cmp rax, rsi
	jb 1b
	pop rax
	ret

fail_mmio:
	lea rsi, [rip + m_fmmio]
	jmp 1f
fail_cpu:
	lea rsi, [rip + m_fcpu]
	jmp 1f
fail_x2:
	lea rsi, [rip + m_fx2]
	jmp 1f
fail_gs:
	mov eax, ebx
	lea rsi, [rip + m_fgs]
	jmp 1f
fail_fp:
	lea rsi, [rip + m_ffp]
1:	push rax
	call puts
	pop rax
	call puthex
	jmp off

/* the second processor: from real mode to 64-bit mode */
	.balign 16
tramp:
	.code16
	cli
	mov ax, cs
	mov ds, ax
	lgdt [tramp_gdtr - tramp]
	mov eax, cr4
	or eax, 0x620						/* PAE, SSE */
	mov cr4, eax
	mov eax, 0x1000
	mov cr3, eax
	mov ecx, 0xC0000080
	rdmsr
	or eax, 0x100
	wrmsr
	mov eax, 0x80000031
	mov cr0, eax
	.byte 0x66, 0xEA
	.long TRAMP + (tramp64 - tramp)
	.word CS64
	.balign 4
tramp_gdtr:
	.word 31
	.long TRAMP + (tramp_gdt - tramp)
	.balign 8
tramp_gdt:
	.quad 0, 0, 0x00AF9B000000FFFF, 0x00CF93000000FFFF
	.code64
tramp64:
	mov ax, DS64
	mov ds, ax
	mov es, ax
	mov ss, ax
	mov esp, 0x98000
	lidt [IDTR]
	xor r10d, r10d
	xor r11d, r11d
	xor r12d, r12d
	xor r13d, r13d
	xor ebx, ebx
	mov r15d, APIC
	mov dword ptr [r15 + 0xF0], 0x1FF
	mov eax, [r15 + 0x20]
	cmp eax, 1 << 24
	jne 3f
1:	mov dword ptr [r15 + 0x310], 0		/* to processor 0 */
	mov dword ptr [r15 + 0x300], 0x4041
2:	cli
	cmp r13, rbx
	ja 4f
	sti
	hlt
	jmp 2b
4:	sti
	inc rbx
	jmp 1b
3:	hlt
	jmp 3b
tramp_end:

	.balign 8
gdt:	.quad 0, 0, 0x00AF9B000000FFFF, 0x00CF93000000FFFF
m_hello:	.asciz "G1 hello from 64-bit mode\n"
m_mmio:		.asciz "G1 MMIO OK\n"
m_port:		.asciz "G1 PORT OK\n"
m_cpu:		.asciz "G1 CPUID OK, MSR fault and hypercall too\n"
m_exit:		.asciz "G1 one exit takes, in cycles (hexadecimal) "
m_timer:	.asciz "G1 TIMER OK: 50 APIC timer interrupts\n"
m_ipi:		.asciz "G1 IPI OK: 200 round trips between 2 vCPUs\n"
m_x2:		.asciz "G1 X2APIC OK: 10 TSC deadlines\n"
m_move:		.asciz "G1 MOVE OK: 400 times to another processor\n"
m_fp:		.asciz "G1 FP OK: 16 registers kept\n"
m_done:		.asciz "G1 DONE\n"
m_bad:		.asciz "G1 FAIL: exception; vector, 2 words, CR2\n"
m_fmmio:	.asciz "G1 FAIL: a device read gave "
m_fcpu:		.asciz "G1 FAIL: CPUID, MSR or hypercall, rax "
m_fx2:		.asciz "G1 FAIL: x2APIC, rax "
m_fgs:		.asciz "G1 FAIL: the GS bases after a move, number "
m_ffp:		.asciz "G1 FAIL: FP register, pattern "
	.balign 8
hv_guest1_end:
	.section .note.GNU-stack, "", @progbits
