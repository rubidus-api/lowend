	.text
	.p2align 4, 0xcc
	.globl sum
	.type sum,@function
sum:
	.cfi_startproc
.L0_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	movq $0, %rax
	movq %rax, %rcx
	jmp .L0_1
.L0_5:
	addq %rax, %rcx
	addq $1, %rax
.L0_1:
	cmpq %rdi, %rax
	jb .L0_5
.L0_2:
	movq %rcx, %rax
.L0_4:
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
	.cfi_endproc
	.size sum, .-sum

	.text
	.p2align 4, 0xcc
	.globl nest
	.type nest,@function
nest:
	.cfi_startproc
.L1_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	movq $0, %rdx
	movq %rdx, %rcx
	jmp .L1_1
.L1_9:
	addq $1, %rdx
.L1_1:
	cmpq %rdi, %rdx
	jae .L1_2
.L1_5:
	movq $0, %rax
	jmp .L1_6
.L1_2:
	movq %rcx, %rax
.L1_4:
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
.L1_11:
	addq %rax, %rcx
.L1_13:
	addq $1, %rax
.L1_6:
	cmpq %rdx, %rax
	jae .L1_9
.L1_10:
	testl $1, %eax
	je .L1_11
.L1_12:
	xorq %rdx, %rcx
	jmp .L1_13
	.cfi_endproc
	.size nest, .-nest

	.text
	.p2align 4, 0xcc
	.globl spin
	.type spin,@function
spin:
	.cfi_startproc
.L2_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	testq %rdi, %rdi
	jne .L2_4
.L2_3:
	jmp .L2_3
.L2_4:
	movq %rdi, %rax
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
	.cfi_endproc
	.size spin, .-spin

	.text
	.p2align 4, 0xcc
	.globl early
	.type early,@function
early:
	.cfi_startproc
.L3_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	cmpq $7, %rsi
	jb .L3_1
.L3_3:
	movq (%rdi), %rax
	cmpq $7, %rax
	je .L3_4
.L3_5:
	addq %rsi, %rax
	jmp .L3_6
.L3_1:
	movq $0, %rax
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
.L3_4:
	imulq %rsi, %rax
.L3_6:
	cmpq %rsi, %rax
	jbe .L3_9
.L3_7:
	movq %rax, (%rdi)
.L3_9:
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
	.cfi_endproc
	.size early, .-early

	.section .note.GNU-stack,"",@progbits
