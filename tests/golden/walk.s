	.text
	.p2align 4, 0xcc
	.globl sum
	.type sum,@function
sum:
	.cfi_startproc
.L1_0:
	pushq %rbp
	.cfi_def_cfa_offset 16
	.cfi_offset %rbp, -16
	movq %rsp, %rbp
	.cfi_def_cfa_register %rbp
	movq $0, %rax
	movq %rax, %rdx
	jmp .L1_1
.L1_5:
	movq (%rdi,%rax,8), %rcx
	imulq %rcx, %rcx
	addq %rcx, %rdx
	addq $1, %rax
.L1_1:
	cmpq %rsi, %rax
	jl .L1_5
.L1_2:
	movq %rdx, %rax
.L1_4:
	.cfi_remember_state
	movq %rbp, %rsp
	popq %rbp
	.cfi_def_cfa %rsp, 8
	ret
	.cfi_restore_state
	.cfi_endproc
	.size sum, .-sum

	.section .note.GNU-stack,"",@progbits
