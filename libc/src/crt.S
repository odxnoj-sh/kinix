.text
.global _start
_start:
	xor %ebp,%ebp
	mov (%rsp),%rdi
	lea 8(%rsp),%rsi
	lea 16(%rsp,%rdi,8),%rdx
	call mx_start
	ud2
.section .note.GNU-stack,"",@progbits
