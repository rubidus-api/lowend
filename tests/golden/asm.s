	.file 1 "down.gir"
	.section .debug_line,"",@progbits
.Lline:
	.text
.Ltext:
	.text
	.p2align 4, 0xcc
	.globl sum
	.type sum,@function
sum:
.Lfb0:
	.cfi_startproc
.L0_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	movq %rdi, %r8
	movq $0, %rax
	movq $1, %r9
	movq %rax, %rdx
.L0_1:
	cmpq %rsi, %rax
	setae %cl
	movzbl %cl, %ecx
	testl %ecx, %ecx
	jne .L0_2
	jmp .L0_3
.L0_2:
	movq %rdx, %rax
	jmp .L0_4
.L0_3:
	jmp .L0_5
.L0_4:
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
.L0_5:
	movq %r8, %rdi
	addq %rax, %rdi
	movzbl (%rdi), %ecx
	addq %rcx, %rdx
	setb %cl
	movzbl %cl, %ecx
	testl %ecx, %ecx
	jne .L0_7
.L0_6:
	addq %r9, %rax
	jmp .L0_1
.L0_7:
	leaq .Llw_trap.1(%rip), %rdi
	call __lw_trap@PLT
	ud2
	.cfi_endproc
.Lfe0:
	.size sum, .-sum

	.text
	.p2align 4, 0xcc
	.globl arith
	.type arith,@function
arith:
.Lfb1:
	.cfi_startproc
.L1_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	movl $40, %eax
	movl $2, %ecx
	addl %ecx, %eax
	shll %cl, %eax
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
	.cfi_endproc
.Lfe1:
	.size arith, .-arith

	.text
	.p2align 4, 0xcc
	.globl div
	.type div,@function
div:
.Lfb2:
	.cfi_startproc
.L2_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	testq %rsi, %rsi
	je .L2_2
.L2_1:
	movabsq $-9223372036854775808, %rcx
	movq %rdi, %rax
	xorq %rcx, %rax
	movq $-1, %rdx
	movq %rsi, %rcx
	xorq %rdx, %rcx
	orq %rcx, %rax
	je .L2_2
.L2_3:
	movq %rdi, %rax
	cqto
	movq %rdi, %rax
	idivq %rsi
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
.L2_2:
	leaq .Llw_trap.3(%rip), %rdi
	call __lw_trap@PLT
	ud2
	.cfi_endproc
.Lfe2:
	.size div, .-div

	.text
	.p2align 4, 0xcc
	.globl half
	.type half,@function
half:
.Lfb3:
	.cfi_startproc
.L3_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	movq $2, %rcx
	movl $0, %edx
	movq %rdi, %rax
	divq %rcx
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
	.cfi_endproc
.Lfe3:
	.size half, .-half

	.text
	.p2align 4, 0xcc
	.globl max
	.type max,@function
max:
.Lfb4:
	.cfi_startproc
.L4_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	cmpl %esi, %edi
	setg %al
	movzbl %al, %eax
	testl %eax, %eax
	jne .L4_1
	jmp .L4_2
.L4_1:
	movq %rdi, %rax
	jmp .L4_3
.L4_2:
	movq %rsi, %rax
.L4_3:
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
	.cfi_endproc
.Lfe4:
	.size max, .-max

	.text
	.p2align 4, 0xcc
	.globl pick
	.type pick,@function
pick:
.Lfb5:
	.cfi_startproc
.L5_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	movl $1, %eax
	cmpl %eax, %edi
	je .L5_1
	jmp .L5_5
.L5_1:
	movl $10, %eax
	jmp .L5_8
.L5_2:
	movl $20, %eax
	jmp .L5_8
.L5_3:
	movl $30, %eax
	jmp .L5_8
.L5_4:
	movl $40, %eax
	jmp .L5_8
.L5_5:
	movl $2, %eax
	cmpl %eax, %edi
	je .L5_2
.L5_6:
	movl $7, %eax
	cmpl %eax, %edi
	je .L5_3
.L5_7:
	jmp .L5_4
.L5_8:
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
	.cfi_endproc
.Lfe5:
	.size pick, .-pick

	.text
	.p2align 4, 0xcc
	.globl meet
	.type meet,@function
meet:
.Lfb6:
	.cfi_startproc
.L6_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	testl %edi, %edi
	jne .L6_1
	jmp .L6_2
.L6_1:
	movq $1, %rax
	jmp .L6_3
.L6_2:
	jmp .L6_4
.L6_3:
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
.L6_4:
	movq $2, %rax
	jmp .L6_3
	.cfi_endproc
.Lfe6:
	.size meet, .-meet

	.text
	.p2align 4, 0xcc
	.globl via_slot
	.type via_slot,@function
via_slot:
.Lfb7:
	.cfi_startproc
.L7_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	subq $16, %rsp
	leaq -16(%rbp), %rax
	movq $0, -16(%rbp)
	movq $0, -8(%rbp)
	movq %rdi, (%rax)
	movq (%rax), %rax
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
	.cfi_endproc
.Lfe7:
	.size via_slot, .-via_slot

	.text
	.p2align 4, 0xcc
	.globl atomics
	.type atomics,@function
atomics:
.Lfb10:
	.cfi_startproc
.L10_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	movq %rdx, %r8
	movq %rsi, %rax
	xchgl %eax, (%rdi)
	movl %esi, (%rdi)
	movl (%rdi), %r9d
	negl %esi
	movq %rsi, %r10
	lock xaddl %r10d, (%rdi)
	movzbl (%rdi), %ecx
.L10_1:
	movq %rcx, %rdx
	orb %r8b, %dl
	movq %rcx, %rax
	lock cmpxchgb %dl, (%rdi)
	movzbl %al, %eax
	jne .L10_2
	jmp .L10_3
.L10_2:
	movq %rax, %rcx
	jmp .L10_1
.L10_3:
	movq %r8, %rdx
	xchgb %dl, (%rdi)
	movq %r8, %rax
	lock cmpxchgb %dl, (%rdi)
	movzbl %al, %esi
	sete %al
	movzbl %al, %edi
	mfence
	movq %r9, %rax
	movq %r10, %rdx
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
	.cfi_endproc
.Lfe10:
	.size atomics, .-atomics

	.text
	.p2align 4, 0xcc
	.globl calls
	.type calls,@function
calls:
.Lfb13:
	.cfi_startproc
.L13_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	call abs@PLT
	movl %eax, %edi
	movq abs@GOTPCREL(%rip), %rax
	call *%rax
	movl %eax, %eax
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
	.cfi_endproc
.Lfe13:
	.size calls, .-calls

	.text
	.p2align 4, 0xcc
	.globl down
	.type down,@function
down:
.Lfb14:
	.cfi_startproc
	.loc 1 3
.L14_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	.loc 1 3
	movq $0, %rcx
	movq $1, %rdx
	cmpq %rcx, %rdi
	setl %al
	movzbl %al, %eax
	testl %eax, %eax
	jne .L14_1
	jmp .L14_2
.L14_1:
	leaq .Llw_trap.7(%rip), %rdi
	call __lw_trap@PLT
	ud2
.L14_2:
.L14_3:
	cmpq %rcx, %rdi
	sete %al
	movzbl %al, %eax
	testl %eax, %eax
	jne .L14_4
	jmp .L14_5
.L14_4:
	.loc 1 0
	movq %rcx, %rax
	.cfi_remember_state
	.loc 1 3
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
.L14_5:
.L14_6:
	subq %rdx, %rdi
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	jmp down@PLT
	.cfi_restore_state
	.cfi_endproc
.Lfe14:
	.size down, .-down

	.text
	.p2align 4, 0xcc
	.globl "addr of"
	.type "addr of",@function
"addr of":
.Lfb15:
	.cfi_startproc
.L15_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	subq $16, %rsp
	movq %rbx, -8(%rbp)
	.cfi_offset %rbx, -24
	movq %r12, -16(%rbp)
	.cfi_offset %r12, -32
	movq abs@GOTPCREL(%rip), %rbx
	leaq tbl(%rip), %r12
	movl $7, %edi
	call abs@PLT
	movl %eax, %eax
	leaq "odd 한"(%rip), %rcx
	movq %rbx, %rax
	movq %r12, %rdx
	.cfi_remember_state
	movq -8(%rbp), %rbx
	movq -16(%rbp), %r12
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
	.cfi_endproc
.Lfe15:
	.size "addr of", .-"addr of"

	.text
	.p2align 4, 0xcc
	.globl "$d"
	.type "$d",@function
"$d":
.Lfb16:
	.cfi_startproc
.L16_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	call "ext name"@PLT
	movl %eax, %eax
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
	.cfi_endproc
.Lfe16:
	.size "$d", .-"$d"

	.text
	.p2align 4, 0xcc
	.globl quoted
	.type quoted,@function
quoted:
.Lfb17:
	.cfi_startproc
.L17_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	subq $16, %rsp
	movq %rbx, -8(%rbp)
	.cfi_offset %rbx, -24
	movq "ext name"@GOTPCREL(%rip), %rbx
	movl $7, %edi
	call "$d"
	movq %rax, %rcx
	movq %rbx, %rax
	movq %rcx, %rdx
	.cfi_remember_state
	movq -8(%rbp), %rbx
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
	.cfi_endproc
.Lfe17:
	.size quoted, .-quoted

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
	.asciz "down.gir"
	.asciz "lowend"
	.2byte 0x8001
	.byte 3
	.asciz "sum"
	.8byte .Lfb0
	.8byte .Lfe0-.Lfb0
	.byte 3
	.asciz "arith"
	.8byte .Lfb1
	.8byte .Lfe1-.Lfb1
	.byte 3
	.asciz "div"
	.8byte .Lfb2
	.8byte .Lfe2-.Lfb2
	.byte 3
	.asciz "half"
	.8byte .Lfb3
	.8byte .Lfe3-.Lfb3
	.byte 3
	.asciz "max"
	.8byte .Lfb4
	.8byte .Lfe4-.Lfb4
	.byte 3
	.asciz "pick"
	.8byte .Lfb5
	.8byte .Lfe5-.Lfb5
	.byte 3
	.asciz "meet"
	.8byte .Lfb6
	.8byte .Lfe6-.Lfb6
	.byte 3
	.asciz "via_slot"
	.8byte .Lfb7
	.8byte .Lfe7-.Lfb7
	.byte 3
	.asciz "atomics"
	.8byte .Lfb10
	.8byte .Lfe10-.Lfb10
	.byte 3
	.asciz "calls"
	.8byte .Lfb13
	.8byte .Lfe13-.Lfb13
	.byte 3
	.asciz "down"
	.8byte .Lfb14
	.8byte .Lfe14-.Lfb14
	.byte 3
	.asciz "addr of"
	.8byte .Lfb15
	.8byte .Lfe15-.Lfb15
	.byte 3
	.asciz "$d"
	.8byte .Lfb16
	.8byte .Lfe16-.Lfb16
	.byte 3
	.asciz "quoted"
	.8byte .Lfb17
	.8byte .Lfe17-.Lfb17
	.byte 0
.Linfo_end:

	.data
	.p2align 3
	.globl tbl
	.type tbl,@object
tbl:
	.byte 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f, 0x10
	.byte 0x11, 0x7f, 0x80, 0xff, 0x00
	.size tbl, 21

	.data
	.p2align 2
	.globl "odd 한"
	.type "odd 한",@object
"odd 한":
	.byte 0x2a, 0x00, 0x00, 0x00
	.size "odd 한", 4

	.section .rodata
	.p2align 2
.Llw_why.0:
	.byte 0x01, 0x00, 0x00, 0x00, 0x65, 0x00, 0x00, 0x00, 0x18, 0x00, 0x00, 0x00, 0x74, 0x72, 0x61, 0x70
	.byte 0x20, 0x31, 0x3a, 0x20, 0x69, 0x6e, 0x74, 0x65, 0x67, 0x65, 0x72, 0x20, 0x6f, 0x76, 0x65, 0x72
	.byte 0x66, 0x6c, 0x6f, 0x77

	.section .rodata
	.p2align 2
.Llw_trap.1:
	.long .Llw_why.0 - .Llw_trap.1
	.byte 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00

	.section .rodata
	.p2align 2
.Llw_why.2:
	.byte 0xff, 0xff, 0xff, 0xff, 0x03, 0x00, 0x00, 0x00, 0x1e, 0x00, 0x00, 0x00, 0x27, 0x64, 0x69, 0x76
	.byte 0x2e, 0x73, 0x27, 0x20, 0x74, 0x72, 0x61, 0x70, 0x70, 0x65, 0x64, 0x20, 0x28, 0x6e, 0x6f, 0x20
	.byte 0x74, 0x72, 0x61, 0x70, 0x20, 0x63, 0x6f, 0x64, 0x65, 0x29

	.section .rodata
	.p2align 2
.Llw_trap.3:
	.long .Llw_why.2 - .Llw_trap.3
	.byte 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00

	.section .rodata
	.p2align 2
.Llw_why.4:
	.byte 0x02, 0x00, 0x00, 0x00, 0x66, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00, 0x74, 0x72, 0x61, 0x70
	.byte 0x20, 0x32, 0x3a, 0x20, 0x6e, 0x65, 0x67, 0x61, 0x74, 0x69, 0x76, 0x65

	.section .rodata
	.p2align 2
.Llw_name.5:
	.byte 0x08, 0x00, 0x00, 0x00, 0x64, 0x6f, 0x77, 0x6e, 0x2e, 0x67, 0x69, 0x72

	.section .rodata
	.p2align 2
.Llw_name.6:
	.byte 0x04, 0x00, 0x00, 0x00, 0x64, 0x6f, 0x77, 0x6e

	.section .rodata
	.p2align 2
.Llw_trap.7:
	.long .Llw_why.4 - .Llw_trap.7
	.long .Llw_name.5 - .Llw_trap.7
	.byte 0x03, 0x00, 0x00, 0x00
	.long .Llw_name.6 - .Llw_trap.7

	.section .note.GNU-stack,"",@progbits
