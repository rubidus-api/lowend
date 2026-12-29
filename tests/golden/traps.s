	.file 1 "t.low"
	.file 2 "u.low"
	.section .debug_line,"",@progbits
.Lline:
	.text
.Ltext:
	.text
	.p2align 4, 0xcc
	.globl traps
	.type traps,@function
traps:
.Lfb0:
	.cfi_startproc
	.loc 1 10
.L0_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	movq $1, %rax
	cmpq %rax, %rdi
	sete %al
	movzbl %al, %eax
	.loc 1 10
	testl %eax, %eax
	jne .L0_2
.L0_1:
	.loc 1 0
	movq $3, %rax
	cmpq %rax, %rdi
	sete %al
	movzbl %al, %eax
	.loc 1 11
	testl %eax, %eax
	jne .L0_4
.L0_3:
	.loc 1 0
	movq $4, %rax
	cmpq %rax, %rdi
	sete %al
	movzbl %al, %eax
	.loc 1 11
	testl %eax, %eax
	jne .L0_6
.L0_5:
	.loc 1 0
	movq $5, %rax
	cmpq %rax, %rdi
	sete %al
	movzbl %al, %eax
	.loc 2 10
	testl %eax, %eax
	jne .L0_8
.L0_7:
	.loc 1 0
	movq $6, %rax
	cmpq %rax, %rdi
	sete %al
	movzbl %al, %eax
	testl %eax, %eax
	jne .L0_10
.L0_9:
	movq $8, %rax
	cmpq %rax, %rdi
	sete %al
	movzbl %al, %eax
	.loc 1 10
	testl %eax, %eax
	jne .L0_2
.L0_11:
	.loc 1 20
	testq %rdi, %rdi
	je .L0_13
.L0_12:
	movabsq $-9223372036854775808, %rcx
	.loc 1 0
	movq %rsi, %rax
	.loc 1 20
	xorq %rcx, %rax
	movq $-1, %rdx
	.loc 1 0
	movq %rdi, %rcx
	.loc 1 20
	xorq %rdx, %rcx
	orq %rcx, %rax
	je .L0_13
.L0_14:
	.loc 1 0
	movq %rsi, %rax
	.loc 1 20
	cqto
	.loc 1 0
	movq %rsi, %rax
	.loc 1 20
	idivq %rdi
	.loc 1 0
	movq %rax, %rcx
	movq $9, %rax
	subq %rax, %rdi
	.loc 1 20
	testq %rdi, %rdi
	je .L0_16
.L0_15:
	movl $0, %edx
	.loc 1 0
	movq %rsi, %rax
	.loc 1 20
	divq %rdi
	.loc 1 0
	addq %rax, %rcx
	movq %rcx, %rax
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
.L0_2:
	.loc 1 10
	leaq .Llw_trap.3(%rip), %rdi
	call __lw_trap@PLT
	ud2
.L0_4:
	.loc 1 11
	leaq .Llw_trap.4(%rip), %rdi
	call __lw_trap@PLT
	ud2
.L0_6:
	leaq .Llw_trap.6(%rip), %rdi
	call __lw_trap@PLT
	ud2
.L0_8:
	.loc 2 10
	leaq .Llw_trap.9(%rip), %rdi
	call __lw_trap@PLT
	ud2
.L0_10:
	.loc 1 0
	leaq .Llw_trap.10(%rip), %rdi
	call __lw_trap@PLT
	ud2
.L0_13:
	.loc 1 20
	leaq .Llw_trap.12(%rip), %rdi
	call __lw_trap@PLT
	ud2
.L0_16:
	leaq .Llw_trap.14(%rip), %rdi
	call __lw_trap@PLT
	ud2
	.cfi_endproc
.Lfe0:
	.size traps, .-traps

	.text
.Ltext_end:
	.section .debug_abbrev,"",@progbits
.Labbrev:
	.byte 1, 0x11, 1, 0x10, 0x17, 0x11, 0x01, 0x12, 0x07, 0x03, 0x08, 0x25, 0x08, 0x13, 0x05, 0, 0
	.byte 2, 0x2e, 0, 0x03, 0x08, 0x11, 0x01, 0x12, 0x07, 0, 0
	.byte 3, 0x2e, 0, 0x03, 0x08, 0x3f, 0x19, 0x11, 0x01, 0x12, 0x07, 0, 0
	.byte 0
	.section .debug_info,"",@progbits
	.4byte .Linfo_end-.Linfo
.Linfo:
	.2byte 4
	.4byte .Labbrev
	.byte 8
	.byte 1
	.4byte .Lline
	.8byte .Ltext
	.8byte .Ltext_end-.Ltext
	.asciz "t.low"
	.asciz "lowend"
	.2byte 0x8001
	.byte 3
	.asciz "traps"
	.8byte .Lfb0
	.8byte .Lfe0-.Lfb0
	.byte 0
.Linfo_end:

	.section .rodata
	.p2align 2
.Llw_why.0:
	.byte 0x07, 0x00, 0x00, 0x00, 0x11, 0x00, 0x00, 0x00, 0x0d, 0x00, 0x00, 0x00, 0x74, 0x72, 0x61, 0x70
	.byte 0x20, 0x37, 0x3a, 0x20, 0x73, 0x65, 0x76, 0x65, 0x6e

	.section .rodata
	.p2align 2
.Llw_name.1:
	.byte 0x05, 0x00, 0x00, 0x00, 0x74, 0x2e, 0x6c, 0x6f, 0x77

	.section .rodata
	.p2align 2
.Llw_name.2:
	.byte 0x05, 0x00, 0x00, 0x00, 0x74, 0x72, 0x61, 0x70, 0x73

	.section .rodata
	.p2align 2
.Llw_trap.3:
	.long .Llw_why.0 - .Llw_trap.3
	.long .Llw_name.1 - .Llw_trap.3
	.byte 0x0a, 0x00, 0x00, 0x00
	.long .Llw_name.2 - .Llw_trap.3

	.section .rodata
	.p2align 2
.Llw_trap.4:
	.long .Llw_why.0 - .Llw_trap.4
	.long .Llw_name.1 - .Llw_trap.4
	.byte 0x0b, 0x00, 0x00, 0x00
	.long .Llw_name.2 - .Llw_trap.4

	.section .rodata
	.p2align 2
.Llw_why.5:
	.byte 0x08, 0x00, 0x00, 0x00, 0x12, 0x00, 0x00, 0x00, 0x0d, 0x00, 0x00, 0x00, 0x74, 0x72, 0x61, 0x70
	.byte 0x20, 0x38, 0x3a, 0x20, 0x65, 0x69, 0x67, 0x68, 0x74

	.section .rodata
	.p2align 2
.Llw_trap.6:
	.long .Llw_why.5 - .Llw_trap.6
	.long .Llw_name.1 - .Llw_trap.6
	.byte 0x0b, 0x00, 0x00, 0x00
	.long .Llw_name.2 - .Llw_trap.6

	.section .rodata
	.p2align 2
.Llw_name.7:
	.byte 0x05, 0x00, 0x00, 0x00, 0x75, 0x2e, 0x6c, 0x6f, 0x77

	.section .rodata
	.p2align 2
.Llw_name.8:
	.byte 0x05, 0x00, 0x00, 0x00, 0x69, 0x6e, 0x6e, 0x65, 0x72

	.section .rodata
	.p2align 2
.Llw_trap.9:
	.long .Llw_why.0 - .Llw_trap.9
	.long .Llw_name.7 - .Llw_trap.9
	.byte 0x0a, 0x00, 0x00, 0x00
	.long .Llw_name.8 - .Llw_trap.9

	.section .rodata
	.p2align 2
.Llw_trap.10:
	.long .Llw_why.0 - .Llw_trap.10
	.byte 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00

	.section .rodata
	.p2align 2
.Llw_why.11:
	.byte 0xff, 0xff, 0xff, 0xff, 0x03, 0x00, 0x00, 0x00, 0x1e, 0x00, 0x00, 0x00, 0x27, 0x64, 0x69, 0x76
	.byte 0x2e, 0x73, 0x27, 0x20, 0x74, 0x72, 0x61, 0x70, 0x70, 0x65, 0x64, 0x20, 0x28, 0x6e, 0x6f, 0x20
	.byte 0x74, 0x72, 0x61, 0x70, 0x20, 0x63, 0x6f, 0x64, 0x65, 0x29

	.section .rodata
	.p2align 2
.Llw_trap.12:
	.long .Llw_why.11 - .Llw_trap.12
	.long .Llw_name.1 - .Llw_trap.12
	.byte 0x14, 0x00, 0x00, 0x00
	.long .Llw_name.2 - .Llw_trap.12

	.section .rodata
	.p2align 2
.Llw_why.13:
	.byte 0xff, 0xff, 0xff, 0xff, 0x03, 0x00, 0x00, 0x00, 0x1e, 0x00, 0x00, 0x00, 0x27, 0x64, 0x69, 0x76
	.byte 0x2e, 0x75, 0x27, 0x20, 0x74, 0x72, 0x61, 0x70, 0x70, 0x65, 0x64, 0x20, 0x28, 0x6e, 0x6f, 0x20
	.byte 0x74, 0x72, 0x61, 0x70, 0x20, 0x63, 0x6f, 0x64, 0x65, 0x29

	.section .rodata
	.p2align 2
.Llw_trap.14:
	.long .Llw_why.13 - .Llw_trap.14
	.long .Llw_name.1 - .Llw_trap.14
	.byte 0x14, 0x00, 0x00, 0x00
	.long .Llw_name.2 - .Llw_trap.14

	.section .note.GNU-stack,"",@progbits
