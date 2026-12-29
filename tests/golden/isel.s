	.text
	.p2align 4, 0xcc
	.globl index
	.type index,@function
index:
	.cfi_startproc
.L0_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	cmpq $100, %rsi
	jae .L0_2
.L0_1:
	movq 16(%rdi,%rsi,8), %rax
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
.L0_2:
	leaq .Llw_trap.1(%rip), %rdi
	call __lw_trap@PLT
	ud2
	.cfi_endproc
	.size index, .-index

	.text
	.p2align 4, 0xcc
	.globl field
	.type field,@function
field:
	.cfi_startproc
.L1_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	movl 12(%rdi), %eax
	movl $-1, 8(%rdi)
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
	.cfi_endproc
	.size field, .-field

	.text
	.p2align 4, 0xcc
	.globl frame
	.type frame,@function
frame:
	.cfi_startproc
.L2_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	subq $32, %rsp
	movq $0, -32(%rbp)
	movq $0, -24(%rbp)
	movq $0, -16(%rbp)
	movq $0, -8(%rbp)
	andq $3, %rdi
	movq %rsi, -32(%rbp,%rdi,8)
	andq $3, %rsi
	movq -32(%rbp,%rsi,8), %rax
	addq $1, %rax
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
	.cfi_endproc
	.size frame, .-frame

	.text
	.p2align 4, 0xcc
	.globl pick
	.type pick,@function
pick:
	.cfi_startproc
.L3_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	cmpq $10, %rdi
	movq %rdx, %rax
	cmovgq %rsi, %rax
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
	.cfi_endproc
	.size pick, .-pick

	.text
	.p2align 4, 0xcc
	.globl sum
	.type sum,@function
sum:
	.cfi_startproc
.L4_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	addq %rsi, %rdi
	jo .L4_2
.L4_1:
	leaq (%rdi,%rdi,4), %rax
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
.L4_2:
	leaq .Llw_trap.3(%rip), %rdi
	call __lw_trap@PLT
	ud2
	.cfi_endproc
	.size sum, .-sum

	.text
	.p2align 4, 0xcc
	.globl both
	.type both,@function
both:
	.cfi_startproc
.L5_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	testq %rdi, %rdi
	movq %rdi, %rax
	cmoveq %rsi, %rax
	cmpq $1, %rdi
	adcq $0, %rax
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
	.cfi_endproc
	.size both, .-both

	.text
	.p2align 4, 0xcc
	.globl byte
	.type byte,@function
byte:
	.cfi_startproc
.L6_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	movl $200, %eax
	cmpb $-56, %dil
	cmovll %esi, %eax
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
	.cfi_endproc
	.size byte, .-byte

	.text
	.p2align 4, 0xcc
	.globl divk
	.type divk,@function
divk:
	.cfi_startproc
.L7_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	movl $10, %ecx
	movq %rdi, %rax
	cltd
	movq %rdi, %rax
	idivl %ecx
	movq %rax, %r8
	movl $-1, %r9d
	movl $-2147483648, %eax
	xorl %edi, %eax
	movl $-1, %ecx
	xorl %r9d, %ecx
	orl %ecx, %eax
	je .L7_2
.L7_1:
	movq %rdi, %rax
	cltd
	movq %rdi, %rax
	idivl %r9d
	movq %rdx, %rdi
	movq $0, %rcx
	testq %rcx, %rcx
	je .L7_4
.L7_3:
	movl $0, %edx
	movq %rsi, %rax
	divq %rcx
	movq %rax, %rcx
	movq %r8, %rax
	movq %rdi, %rdx
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
.L7_2:
	leaq .Llw_trap.5(%rip), %rdi
	call __lw_trap@PLT
	ud2
.L7_4:
	leaq .Llw_trap.7(%rip), %rdi
	call __lw_trap@PLT
	ud2
	.cfi_endproc
	.size divk, .-divk

	.text
	.p2align 4, 0xcc
	.globl divm
	.type divm,@function
divm:
	.cfi_startproc
.L8_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	movl $-1, %r8d
	movl $-2147483648, %eax
	xorl %edi, %eax
	movl $-1, %ecx
	xorl %r8d, %ecx
	orl %ecx, %eax
	je .L8_2
.L8_1:
	movq %rdi, %rax
	cltd
	movq %rdi, %rax
	idivl %r8d
	movq %rax, %rcx
	movq $10, %rdi
	movl $0, %edx
	movq %rsi, %rax
	divq %rdi
	movq %rcx, %rax
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
.L8_2:
	leaq .Llw_trap.9(%rip), %rdi
	call __lw_trap@PLT
	ud2
	.cfi_endproc
	.size divm, .-divm

	.text
	.p2align 4, 0xcc
	.globl divw
	.type divw,@function
divw:
	.cfi_startproc
.L9_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	subq $48, %rsp
	movq %rbx, -8(%rbp)
	.cfi_offset %rbx, -24
	movq %r12, -16(%rbp)
	.cfi_offset %r12, -32
	movq %r13, -24(%rbp)
	.cfi_offset %r13, -40
	movq %r14, -32(%rbp)
	.cfi_offset %r14, -48
	movq %r15, -40(%rbp)
	.cfi_offset %r15, -56
	movq %rdi, %rbx
	movq %rsi, %r10
	movq $0, %r12
	movq $10, %r13
	movq $-1, %r15
	movq $-1, %rax
	testq %r12, %r12
	jne .L9_2
.L9_1:
	movq $0, %rdx
	movq %r10, %rax
	divq %r13
	movq %rax, %rcx
	movq %rbx, %rax
	divq %r13
	movq $0, %rsi
	movq %rax, %r13
	movq %rcx, %r14
	jmp .L9_6
.L9_2:
	movq $0, %rcx
	movq $0, %rsi
	movq $64, %rdi
	movq %r10, %rax
	movq %rbx, %rdx
.L9_3:
	addq %rdx, %rdx
	adcq %rax, %rax
	adcq %rcx, %rcx
	movq %rax, %r8
	subq %r13, %r8
	movq %rcx, %r9
	sbbq %r12, %r9
	cmovaeq %r8, %rax
	cmovaeq %r9, %rcx
	setae %r8b
	movzbl %r8b, %r8d
	movzbl %r8b, %r8d
	addq %rsi, %rsi
	addq %r8, %rsi
	movq $1, %r8
	subq %r8, %rdi
	jne .L9_4
	jmp .L9_5
.L9_4:
	jmp .L9_3
.L9_5:
	movq $0, %r14
	movq %rsi, %r13
	movq %rcx, %rsi
	movq %rax, %rdx
.L9_6:
	movq $-1, %rdx
	movabsq $-9223372036854775808, %rax
	xorq %r10, %rax
	orq %rbx, %rax
	movq %r15, %rcx
	xorq %rdx, %rcx
	movq $-1, %rsi
	xorq %rsi, %rdx
	orq %rcx, %rdx
	orq %rdx, %rax
	je .L9_8
.L9_7:
	movq %r10, %rax
	sarq $63, %rax
	movq %r15, %rcx
	sarq $63, %rcx
	movq %rax, %r12
	xorq %rcx, %r12
	xorq %rax, %rbx
	xorq %rax, %r10
	movq %rbx, %rsi
	subq %rax, %rsi
	movq %r10, %rdi
	sbbq %rax, %rdi
	movq $-1, %r10
	xorq %rcx, %r10
	movq %r15, %rbx
	xorq %rcx, %rbx
	subq %rcx, %r10
	sbbq %rcx, %rbx
	testq %rbx, %rbx
	jne .L9_10
.L9_9:
	movq $0, %rdx
	movq %rdi, %rax
	divq %r10
	movq %rax, %rcx
	movq %rsi, %rax
	divq %r10
	movq $0, %rsi
	jmp .L9_14
.L9_10:
	movq $0, %rcx
	movq $0, %rax
	movq $64, %rdx
	xchgq %rdi, %rax
	xchgq %rdx, %rdi
	xchgq %rdx, %rsi
.L9_11:
	addq %rdx, %rdx
	adcq %rax, %rax
	adcq %rcx, %rcx
	movq %rax, %r8
	subq %r10, %r8
	movq %rcx, %r9
	sbbq %rbx, %r9
	cmovaeq %r8, %rax
	cmovaeq %r9, %rcx
	setae %r8b
	movzbl %r8b, %r8d
	movzbl %r8b, %r8d
	addq %rsi, %rsi
	addq %r8, %rsi
	movq $1, %r8
	subq %r8, %rdi
	jne .L9_12
	jmp .L9_13
.L9_12:
	jmp .L9_11
.L9_13:
	movq $0, %rdx
	xchgq %rsi, %rax
	xchgq %rcx, %rsi
	xchgq %rcx, %rdx
.L9_14:
	xorq %r12, %rax
	xorq %r12, %rcx
	movq %rax, %rdi
	subq %r12, %rdi
	movq %rcx, %rsi
	sbbq %r12, %rsi
	movq %r13, %rax
	movq %rdi, %rcx
	movq %r14, %rdx
	.cfi_remember_state
	movq -8(%rbp), %rbx
	movq -16(%rbp), %r12
	movq -24(%rbp), %r13
	movq -32(%rbp), %r14
	movq -40(%rbp), %r15
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
.L9_8:
	leaq .Llw_trap.9(%rip), %rdi
	call __lw_trap@PLT
	ud2
	.cfi_endproc
	.size divw, .-divw

	.text
	.p2align 4, 0xcc
	.globl fcond64
	.type fcond64,@function
fcond64:
	.cfi_startproc
.L10_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	movq $0, %rax
	addq $0, %rax
	leaq 1(%rax), %rdx
	ucomisd %xmm1, %xmm0
	sete %cl
	movzbl %cl, %ecx
	setnp %sil
	movzbl %sil, %esi
	andl %esi, %ecx
	testl %ecx, %ecx
	jne .L10_1
	jmp .L10_2
.L10_1:
	movq %rdx, %rax
	jmp .L10_3
.L10_2:
.L10_3:
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomisd %xmm1, %xmm0
	cmovneq %rcx, %rax
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomisd %xmm0, %xmm1
	ja .L10_4
	jmp .L10_5
.L10_4:
	movq %rcx, %rax
	jmp .L10_6
.L10_5:
.L10_6:
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomisd %xmm0, %xmm1
	cmovaeq %rcx, %rax
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomisd %xmm1, %xmm0
	ja .L10_7
	jmp .L10_8
.L10_7:
	movq %rcx, %rax
	jmp .L10_9
.L10_8:
.L10_9:
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomisd %xmm1, %xmm0
	cmovaeq %rcx, %rax
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomisd %xmm1, %xmm0
	jnp .L10_10
	jmp .L10_11
.L10_10:
	movq %rcx, %rax
	jmp .L10_12
.L10_11:
.L10_12:
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomisd %xmm1, %xmm0
	cmoveq %rcx, %rax
	addq %rax, %rax
	leaq 1(%rax), %rdx
	ucomisd %xmm1, %xmm0
	setne %cl
	movzbl %cl, %ecx
	setp %sil
	movzbl %sil, %esi
	orl %esi, %ecx
	testl %ecx, %ecx
	jne .L10_13
	jmp .L10_14
.L10_13:
	movq %rdx, %rax
	jmp .L10_15
.L10_14:
.L10_15:
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomisd %xmm1, %xmm0
	cmovbq %rcx, %rax
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomisd %xmm1, %xmm0
	jbe .L10_16
	jmp .L10_17
.L10_16:
	movq %rcx, %rax
	jmp .L10_18
.L10_17:
.L10_18:
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomisd %xmm0, %xmm1
	cmovbq %rcx, %rax
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomisd %xmm0, %xmm1
	jbe .L10_19
	jmp .L10_20
.L10_19:
	movq %rcx, %rax
	jmp .L10_21
.L10_20:
.L10_21:
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomisd %xmm1, %xmm0
	cmovpq %rcx, %rax
	addq %rax, %rax
	leaq 1(%rax), %rdx
	ucomisd %xmm0, %xmm1
	sete %cl
	movzbl %cl, %ecx
	setnp %sil
	movzbl %sil, %esi
	andl %esi, %ecx
	testl %ecx, %ecx
	cmovneq %rdx, %rax
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomisd %xmm0, %xmm1
	jne .L10_22
	jmp .L10_23
.L10_22:
	movq %rcx, %rax
	jmp .L10_24
.L10_23:
.L10_24:
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomisd %xmm1, %xmm0
	cmovaq %rcx, %rax
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomisd %xmm1, %xmm0
	jae .L10_25
	jmp .L10_26
.L10_25:
	movq %rcx, %rax
	jmp .L10_27
.L10_26:
.L10_27:
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomisd %xmm0, %xmm1
	cmovaq %rcx, %rax
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomisd %xmm0, %xmm1
	jae .L10_28
	jmp .L10_29
.L10_28:
	movq %rcx, %rax
	jmp .L10_30
.L10_29:
.L10_30:
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomisd %xmm0, %xmm1
	cmovnpq %rcx, %rax
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomisd %xmm0, %xmm1
	je .L10_31
	jmp .L10_32
.L10_31:
	movq %rcx, %rax
	jmp .L10_33
.L10_32:
.L10_33:
	addq %rax, %rax
	leaq 1(%rax), %rdx
	ucomisd %xmm0, %xmm1
	setne %cl
	movzbl %cl, %ecx
	setp %sil
	movzbl %sil, %esi
	orl %esi, %ecx
	testl %ecx, %ecx
	cmovneq %rdx, %rax
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomisd %xmm0, %xmm1
	jb .L10_34
	jmp .L10_35
.L10_34:
	movq %rcx, %rax
	jmp .L10_36
.L10_35:
.L10_36:
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomisd %xmm0, %xmm1
	cmovbeq %rcx, %rax
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomisd %xmm1, %xmm0
	jb .L10_37
	jmp .L10_38
.L10_37:
	movq %rcx, %rax
	jmp .L10_39
.L10_38:
.L10_39:
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomisd %xmm1, %xmm0
	cmovbeq %rcx, %rax
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomisd %xmm0, %xmm1
	jp .L10_40
	jmp .L10_41
.L10_40:
	movq %rcx, %rax
	jmp .L10_42
.L10_41:
.L10_42:
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
	.cfi_endproc
	.size fcond64, .-fcond64

	.text
	.p2align 4, 0xcc
	.globl fcond32
	.type fcond32,@function
fcond32:
	.cfi_startproc
.L11_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	movq $0, %rax
	addq $0, %rax
	leaq 1(%rax), %rdx
	ucomiss %xmm1, %xmm0
	sete %cl
	movzbl %cl, %ecx
	setnp %sil
	movzbl %sil, %esi
	andl %esi, %ecx
	testl %ecx, %ecx
	jne .L11_1
	jmp .L11_2
.L11_1:
	movq %rdx, %rax
	jmp .L11_3
.L11_2:
.L11_3:
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomiss %xmm1, %xmm0
	cmovneq %rcx, %rax
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomiss %xmm0, %xmm1
	ja .L11_4
	jmp .L11_5
.L11_4:
	movq %rcx, %rax
	jmp .L11_6
.L11_5:
.L11_6:
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomiss %xmm0, %xmm1
	cmovaeq %rcx, %rax
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomiss %xmm1, %xmm0
	ja .L11_7
	jmp .L11_8
.L11_7:
	movq %rcx, %rax
	jmp .L11_9
.L11_8:
.L11_9:
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomiss %xmm1, %xmm0
	cmovaeq %rcx, %rax
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomiss %xmm1, %xmm0
	jnp .L11_10
	jmp .L11_11
.L11_10:
	movq %rcx, %rax
	jmp .L11_12
.L11_11:
.L11_12:
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomiss %xmm1, %xmm0
	cmoveq %rcx, %rax
	addq %rax, %rax
	leaq 1(%rax), %rdx
	ucomiss %xmm1, %xmm0
	setne %cl
	movzbl %cl, %ecx
	setp %sil
	movzbl %sil, %esi
	orl %esi, %ecx
	testl %ecx, %ecx
	jne .L11_13
	jmp .L11_14
.L11_13:
	movq %rdx, %rax
	jmp .L11_15
.L11_14:
.L11_15:
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomiss %xmm1, %xmm0
	cmovbq %rcx, %rax
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomiss %xmm1, %xmm0
	jbe .L11_16
	jmp .L11_17
.L11_16:
	movq %rcx, %rax
	jmp .L11_18
.L11_17:
.L11_18:
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomiss %xmm0, %xmm1
	cmovbq %rcx, %rax
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomiss %xmm0, %xmm1
	jbe .L11_19
	jmp .L11_20
.L11_19:
	movq %rcx, %rax
	jmp .L11_21
.L11_20:
.L11_21:
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomiss %xmm1, %xmm0
	cmovpq %rcx, %rax
	addq %rax, %rax
	leaq 1(%rax), %rdx
	ucomiss %xmm0, %xmm1
	sete %cl
	movzbl %cl, %ecx
	setnp %sil
	movzbl %sil, %esi
	andl %esi, %ecx
	testl %ecx, %ecx
	cmovneq %rdx, %rax
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomiss %xmm0, %xmm1
	jne .L11_22
	jmp .L11_23
.L11_22:
	movq %rcx, %rax
	jmp .L11_24
.L11_23:
.L11_24:
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomiss %xmm1, %xmm0
	cmovaq %rcx, %rax
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomiss %xmm1, %xmm0
	jae .L11_25
	jmp .L11_26
.L11_25:
	movq %rcx, %rax
	jmp .L11_27
.L11_26:
.L11_27:
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomiss %xmm0, %xmm1
	cmovaq %rcx, %rax
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomiss %xmm0, %xmm1
	jae .L11_28
	jmp .L11_29
.L11_28:
	movq %rcx, %rax
	jmp .L11_30
.L11_29:
.L11_30:
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomiss %xmm0, %xmm1
	cmovnpq %rcx, %rax
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomiss %xmm0, %xmm1
	je .L11_31
	jmp .L11_32
.L11_31:
	movq %rcx, %rax
	jmp .L11_33
.L11_32:
.L11_33:
	addq %rax, %rax
	leaq 1(%rax), %rdx
	ucomiss %xmm0, %xmm1
	setne %cl
	movzbl %cl, %ecx
	setp %sil
	movzbl %sil, %esi
	orl %esi, %ecx
	testl %ecx, %ecx
	cmovneq %rdx, %rax
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomiss %xmm0, %xmm1
	jb .L11_34
	jmp .L11_35
.L11_34:
	movq %rcx, %rax
	jmp .L11_36
.L11_35:
.L11_36:
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomiss %xmm0, %xmm1
	cmovbeq %rcx, %rax
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomiss %xmm1, %xmm0
	jb .L11_37
	jmp .L11_38
.L11_37:
	movq %rcx, %rax
	jmp .L11_39
.L11_38:
.L11_39:
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomiss %xmm1, %xmm0
	cmovbeq %rcx, %rax
	addq %rax, %rax
	leaq 1(%rax), %rcx
	ucomiss %xmm0, %xmm1
	jp .L11_40
	jmp .L11_41
.L11_40:
	movq %rcx, %rax
	jmp .L11_42
.L11_41:
.L11_42:
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
	.cfi_endproc
	.size fcond32, .-fcond32

	.text
	.p2align 4, 0xcc
	.globl ftrap_oeq
	.type ftrap_oeq,@function
ftrap_oeq:
	.cfi_startproc
.L12_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	ucomisd %xmm1, %xmm0
	sete %al
	movzbl %al, %eax
	setnp %cl
	movzbl %cl, %ecx
	andl %ecx, %eax
	testl %eax, %eax
	jne .L12_2
.L12_1:
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
.L12_2:
	leaq .Llw_trap.1(%rip), %rdi
	call __lw_trap@PLT
	ud2
	.cfi_endproc
	.size ftrap_oeq, .-ftrap_oeq

	.text
	.p2align 4, 0xcc
	.globl ftrap_one
	.type ftrap_one,@function
ftrap_one:
	.cfi_startproc
.L13_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	ucomisd %xmm1, %xmm0
	jne .L13_2
.L13_1:
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
.L13_2:
	leaq .Llw_trap.1(%rip), %rdi
	call __lw_trap@PLT
	ud2
	.cfi_endproc
	.size ftrap_one, .-ftrap_one

	.text
	.p2align 4, 0xcc
	.globl ftrap_olt
	.type ftrap_olt,@function
ftrap_olt:
	.cfi_startproc
.L14_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	ucomisd %xmm0, %xmm1
	ja .L14_2
.L14_1:
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
.L14_2:
	leaq .Llw_trap.1(%rip), %rdi
	call __lw_trap@PLT
	ud2
	.cfi_endproc
	.size ftrap_olt, .-ftrap_olt

	.text
	.p2align 4, 0xcc
	.globl ftrap_ole
	.type ftrap_ole,@function
ftrap_ole:
	.cfi_startproc
.L15_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	ucomisd %xmm0, %xmm1
	jae .L15_2
.L15_1:
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
.L15_2:
	leaq .Llw_trap.1(%rip), %rdi
	call __lw_trap@PLT
	ud2
	.cfi_endproc
	.size ftrap_ole, .-ftrap_ole

	.text
	.p2align 4, 0xcc
	.globl ftrap_ogt
	.type ftrap_ogt,@function
ftrap_ogt:
	.cfi_startproc
.L16_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	ucomisd %xmm1, %xmm0
	ja .L16_2
.L16_1:
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
.L16_2:
	leaq .Llw_trap.1(%rip), %rdi
	call __lw_trap@PLT
	ud2
	.cfi_endproc
	.size ftrap_ogt, .-ftrap_ogt

	.text
	.p2align 4, 0xcc
	.globl ftrap_oge
	.type ftrap_oge,@function
ftrap_oge:
	.cfi_startproc
.L17_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	ucomisd %xmm1, %xmm0
	jae .L17_2
.L17_1:
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
.L17_2:
	leaq .Llw_trap.1(%rip), %rdi
	call __lw_trap@PLT
	ud2
	.cfi_endproc
	.size ftrap_oge, .-ftrap_oge

	.text
	.p2align 4, 0xcc
	.globl ftrap_ord
	.type ftrap_ord,@function
ftrap_ord:
	.cfi_startproc
.L18_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	ucomisd %xmm1, %xmm0
	jnp .L18_2
.L18_1:
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
.L18_2:
	leaq .Llw_trap.1(%rip), %rdi
	call __lw_trap@PLT
	ud2
	.cfi_endproc
	.size ftrap_ord, .-ftrap_ord

	.text
	.p2align 4, 0xcc
	.globl ftrap_ueq
	.type ftrap_ueq,@function
ftrap_ueq:
	.cfi_startproc
.L19_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	ucomisd %xmm1, %xmm0
	je .L19_2
.L19_1:
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
.L19_2:
	leaq .Llw_trap.1(%rip), %rdi
	call __lw_trap@PLT
	ud2
	.cfi_endproc
	.size ftrap_ueq, .-ftrap_ueq

	.text
	.p2align 4, 0xcc
	.globl ftrap_une
	.type ftrap_une,@function
ftrap_une:
	.cfi_startproc
.L20_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	ucomisd %xmm1, %xmm0
	setne %al
	movzbl %al, %eax
	setp %cl
	movzbl %cl, %ecx
	orl %ecx, %eax
	testl %eax, %eax
	jne .L20_2
.L20_1:
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
.L20_2:
	leaq .Llw_trap.1(%rip), %rdi
	call __lw_trap@PLT
	ud2
	.cfi_endproc
	.size ftrap_une, .-ftrap_une

	.text
	.p2align 4, 0xcc
	.globl ftrap_ult
	.type ftrap_ult,@function
ftrap_ult:
	.cfi_startproc
.L21_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	ucomisd %xmm1, %xmm0
	jb .L21_2
.L21_1:
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
.L21_2:
	leaq .Llw_trap.1(%rip), %rdi
	call __lw_trap@PLT
	ud2
	.cfi_endproc
	.size ftrap_ult, .-ftrap_ult

	.text
	.p2align 4, 0xcc
	.globl ftrap_ule
	.type ftrap_ule,@function
ftrap_ule:
	.cfi_startproc
.L22_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	ucomisd %xmm1, %xmm0
	jbe .L22_2
.L22_1:
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
.L22_2:
	leaq .Llw_trap.1(%rip), %rdi
	call __lw_trap@PLT
	ud2
	.cfi_endproc
	.size ftrap_ule, .-ftrap_ule

	.text
	.p2align 4, 0xcc
	.globl ftrap_ugt
	.type ftrap_ugt,@function
ftrap_ugt:
	.cfi_startproc
.L23_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	ucomisd %xmm0, %xmm1
	jb .L23_2
.L23_1:
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
.L23_2:
	leaq .Llw_trap.1(%rip), %rdi
	call __lw_trap@PLT
	ud2
	.cfi_endproc
	.size ftrap_ugt, .-ftrap_ugt

	.text
	.p2align 4, 0xcc
	.globl ftrap_uge
	.type ftrap_uge,@function
ftrap_uge:
	.cfi_startproc
.L24_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	ucomisd %xmm0, %xmm1
	jbe .L24_2
.L24_1:
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
.L24_2:
	leaq .Llw_trap.1(%rip), %rdi
	call __lw_trap@PLT
	ud2
	.cfi_endproc
	.size ftrap_uge, .-ftrap_uge

	.text
	.p2align 4, 0xcc
	.globl ftrap_uno
	.type ftrap_uno,@function
ftrap_uno:
	.cfi_startproc
.L25_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	ucomisd %xmm1, %xmm0
	jp .L25_2
.L25_1:
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
.L25_2:
	leaq .Llw_trap.1(%rip), %rdi
	call __lw_trap@PLT
	ud2
	.cfi_endproc
	.size ftrap_uno, .-ftrap_uno

	.text
	.p2align 4, 0xcc
	.globl tst
	.type tst,@function
tst:
	.cfi_startproc
.L26_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	movq $1, %r9
	testl $6, %edi
	movq %rcx, %rax
	cmoveq %r9, %rax
	movq $6, %r8
	testq $-8, %rdi
	cmovneq %rax, %r8
	movq $-8, %rax
	testl $-2147483648, %esi
	cmoveq %r8, %rax
	testl $128, %edx
	movq %rdi, %rdx
	cmovneq %rax, %rdx
	movq $0, %rax
	testq %rcx, %rdi
	cmoveq %rdx, %rax
	andq $6, %rcx
	cmpq $6, %rcx
	movq %r9, %rcx
	cmoveq %rax, %rcx
	movq %rcx, %rax
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
	.cfi_endproc
	.size tst, .-tst

	.text
	.p2align 4, 0xcc
	.globl neg
	.type neg,@function
neg:
	.cfi_startproc
.L27_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	movq %rdi, %rax
	negq %rax
	movq %rsi, %r8
	negl %r8d
	negl %edx
	movzbl %dl, %ecx
	movq $5, %rsi
	subq %rdi, %rsi
	movq %r8, %rdx
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
	.cfi_endproc
	.size neg, .-neg

	.text
	.p2align 4, 0xcc
	.globl twice
	.type twice,@function
twice:
	.cfi_startproc
.L28_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	cmpq %rsi, %rdi
	jl .L28_1
	jmp .L28_2
.L28_1:
	leaq 1(%rdi), %rax
	jmp .L28_3
.L28_2:
	movq %rsi, %rax
.L28_3:
	cmpq %rsi, %rdi
	jl .L28_4
	jmp .L28_5
.L28_4:
	jmp .L28_6
.L28_5:
	imulq %rdi, %rax
.L28_6:
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
	.cfi_endproc
	.size twice, .-twice

	.text
	.p2align 4, 0xcc
	.globl tst_high
	.type tst_high,@function
tst_high:
	.cfi_startproc
.L29_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	testq $-8, %rdi
	movq %rdx, %rax
	cmoveq %rsi, %rax
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
	.cfi_endproc
	.size tst_high, .-tst_high

	.text
	.p2align 4, 0xcc
	.globl bit_eq
	.type bit_eq,@function
bit_eq:
	.cfi_startproc
.L30_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	xorq %rsi, %rdi
	cmpq $1, %rdi
	movq %rdx, %rax
	adcq $0, %rax
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
	.cfi_endproc
	.size bit_eq, .-bit_eq

	.text
	.p2align 4, 0xcc
	.globl bit_ne0
	.type bit_ne0,@function
bit_ne0:
	.cfi_startproc
.L31_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	cmpl $1, %edi
	movq %rdx, %rax
	sbbq $-1, %rax
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
	.cfi_endproc
	.size bit_ne0, .-bit_ne0

	.text
	.p2align 4, 0xcc
	.globl bit_eqk
	.type bit_eqk,@function
bit_eqk:
	.cfi_startproc
.L32_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	xorl $200, %edi
	cmpl $1, %edi
	movq %rdx, %rax
	sbbl $0, %eax
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
	.cfi_endproc
	.size bit_eqk, .-bit_eqk

	.text
	.p2align 4, 0xcc
	.globl bit_nek
	.type bit_nek,@function
bit_nek:
	.cfi_startproc
.L33_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	xorl $9, %edi
	cmpl $1, %edi
	movq %rdx, %rax
	adcq $-1, %rax
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
	.cfi_endproc
	.size bit_nek, .-bit_nek

	.text
	.p2align 4, 0xcc
	.globl bit_ult
	.type bit_ult,@function
bit_ult:
	.cfi_startproc
.L34_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	cmpq %rsi, %rdi
	movq %rdx, %rax
	adcl $0, %eax
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
	.cfi_endproc
	.size bit_ult, .-bit_ult

	.text
	.p2align 4, 0xcc
	.globl bit_uge
	.type bit_uge,@function
bit_uge:
	.cfi_startproc
.L35_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	cmpl $7, %edi
	movq %rdx, %rax
	sbbq $-1, %rax
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
	.cfi_endproc
	.size bit_uge, .-bit_uge

	.text
	.p2align 4, 0xcc
	.globl bit_ugt
	.type bit_ugt,@function
bit_ugt:
	.cfi_startproc
.L36_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	cmpq %rdi, %rsi
	movq %rdx, %rax
	sbbq $0, %rax
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
	.cfi_endproc
	.size bit_ugt, .-bit_ugt

	.text
	.p2align 4, 0xcc
	.globl bit_ugtk
	.type bit_ugtk,@function
bit_ugtk:
	.cfi_startproc
.L37_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	cmpl $256, %edi
	movq %rdx, %rax
	sbbq $-1, %rax
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
	.cfi_endproc
	.size bit_ugtk, .-bit_ugtk

	.text
	.p2align 4, 0xcc
	.globl bit_ulek
	.type bit_ulek,@function
bit_ulek:
	.cfi_startproc
.L38_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	cmpl $2147483647, %edi
	movq %rdx, %rax
	sbbq $0, %rax
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
	.cfi_endproc
	.size bit_ulek, .-bit_ulek

	.text
	.p2align 4, 0xcc
	.globl bit_ugtm
	.type bit_ugtm,@function
bit_ugtm:
	.cfi_startproc
.L39_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	cmpl $2147483647, %edi
	seta %al
	movzbl %al, %eax
	addq %rax, %rdx
	movq %rdx, %rax
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
	.cfi_endproc
	.size bit_ugtm, .-bit_ugtm

	.text
	.p2align 4, 0xcc
	.globl bit_slt
	.type bit_slt,@function
bit_slt:
	.cfi_startproc
.L40_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	cmpq %rsi, %rdi
	setl %al
	movzbl %al, %eax
	addq %rax, %rdx
	movq %rdx, %rax
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
	.cfi_endproc
	.size bit_slt, .-bit_slt

	.text
	.p2align 4, 0xcc
	.globl two
	.type two,@function
two:
	.cfi_startproc
.L41_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	leaq (%rdi,%rsi,1), %rax
	imulq %rdi, %rax
	leaq -40(%rsi), %rcx
	xorq %rax, %rcx
	andq %rsi, %rcx
	leal -5(%rdx), %eax
	imull %edx, %eax
	addq %rax, %rcx
	movq %rcx, %rax
	addq %rsi, %rax
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
	.cfi_endproc
	.size two, .-two

	.text
	.p2align 4, 0xcc
	.globl bit_ugtl
	.type bit_ugtl,@function
bit_ugtl:
	.cfi_startproc
.L42_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	cmpq $2147483647, %rdi
	seta %al
	movzbl %al, %eax
	addq %rax, %rdx
	movq %rdx, %rax
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
	.cfi_endproc
	.size bit_ugtl, .-bit_ugtl

	.section .rodata
	.p2align 2
.Llw_why.0:
	.byte 0x01, 0x00, 0x00, 0x00, 0x09, 0x00, 0x00, 0x00, 0x14, 0x00, 0x00, 0x00, 0x74, 0x72, 0x61, 0x70
	.byte 0x20, 0x31, 0x3a, 0x20, 0x6f, 0x75, 0x74, 0x20, 0x6f, 0x66, 0x20, 0x72, 0x61, 0x6e, 0x67, 0x65

	.section .rodata
	.p2align 2
.Llw_trap.1:
	.long .Llw_why.0 - .Llw_trap.1
	.byte 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00

	.section .rodata
	.p2align 2
.Llw_why.2:
	.byte 0x02, 0x00, 0x00, 0x00, 0x65, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00, 0x74, 0x72, 0x61, 0x70
	.byte 0x20, 0x32, 0x3a, 0x20, 0x6f, 0x76, 0x65, 0x72, 0x66, 0x6c, 0x6f, 0x77

	.section .rodata
	.p2align 2
.Llw_trap.3:
	.long .Llw_why.2 - .Llw_trap.3
	.byte 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00

	.section .rodata
	.p2align 2
.Llw_why.4:
	.byte 0xff, 0xff, 0xff, 0xff, 0x03, 0x00, 0x00, 0x00, 0x1e, 0x00, 0x00, 0x00, 0x27, 0x72, 0x65, 0x6d
	.byte 0x2e, 0x73, 0x27, 0x20, 0x74, 0x72, 0x61, 0x70, 0x70, 0x65, 0x64, 0x20, 0x28, 0x6e, 0x6f, 0x20
	.byte 0x74, 0x72, 0x61, 0x70, 0x20, 0x63, 0x6f, 0x64, 0x65, 0x29

	.section .rodata
	.p2align 2
.Llw_trap.5:
	.long .Llw_why.4 - .Llw_trap.5
	.byte 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00

	.section .rodata
	.p2align 2
.Llw_why.6:
	.byte 0xff, 0xff, 0xff, 0xff, 0x03, 0x00, 0x00, 0x00, 0x1e, 0x00, 0x00, 0x00, 0x27, 0x64, 0x69, 0x76
	.byte 0x2e, 0x75, 0x27, 0x20, 0x74, 0x72, 0x61, 0x70, 0x70, 0x65, 0x64, 0x20, 0x28, 0x6e, 0x6f, 0x20
	.byte 0x74, 0x72, 0x61, 0x70, 0x20, 0x63, 0x6f, 0x64, 0x65, 0x29

	.section .rodata
	.p2align 2
.Llw_trap.7:
	.long .Llw_why.6 - .Llw_trap.7
	.byte 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00

	.section .rodata
	.p2align 2
.Llw_why.8:
	.byte 0xff, 0xff, 0xff, 0xff, 0x03, 0x00, 0x00, 0x00, 0x1e, 0x00, 0x00, 0x00, 0x27, 0x64, 0x69, 0x76
	.byte 0x2e, 0x73, 0x27, 0x20, 0x74, 0x72, 0x61, 0x70, 0x70, 0x65, 0x64, 0x20, 0x28, 0x6e, 0x6f, 0x20
	.byte 0x74, 0x72, 0x61, 0x70, 0x20, 0x63, 0x6f, 0x64, 0x65, 0x29

	.section .rodata
	.p2align 2
.Llw_trap.9:
	.long .Llw_why.8 - .Llw_trap.9
	.byte 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00

	.section .note.GNU-stack,"",@progbits
