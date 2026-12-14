.intel_syntax noprefix
.globl triple
triple:
	mov rax, rdi
	add rax, rax
	add rax, rdi
	ret
.section .note.GNU-stack,"",@progbits
