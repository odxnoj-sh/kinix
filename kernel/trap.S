.text
.macro save
	cld
	push %r15
	push %r14
	push %r13
	push %r12
	push %r10
	push %r9
	push %r8
	push %rdi
	push %rsi
	push %rbp
	push %rbx
	push %rdx
	push %rcx
	push %rax
.endm

.global syscall_entry, resume
syscall_entry:
	swapgs
	mov %rsp,%gs:16
	mov %gs:8,%rsp
	pushq $27
	pushq %gs:16
	swapgs
	push %r11
	pushq $35
	push %rcx
	xor %r11d,%r11d
	jmp save_context
.global timer_entry, tick_entry, kick_entry, alarm_entry, key_entry, mouse_entry, spurious_entry, nmi_entry
nmi_entry:
spurious_entry:
	iretq
tick_entry:
	push %r11
	pushq $33
	jmp interrupt_entry
kick_entry:
	push %r11
	pushq $34
	jmp interrupt_entry
alarm_entry:
	push %r11
	pushq $35
	jmp interrupt_entry
key_entry:
	push %r11
	pushq $36
	jmp interrupt_entry
mouse_entry:
	push %r11
	pushq $37
	jmp interrupt_entry
timer_entry:
	push %r11
	pushq $32
interrupt_entry:
	testb $3,24(%rsp)
	jnz save_common
	push %rax
	push %rcx
	push %rdx
	push %rsi
	push %rdi
	push %r8
	push %r9
	push %r10
	push %rbp
	mov 72(%rsp),%edi
	mov %rsp,%rbp
	and $-16,%rsp
	call interrupt
	mov %rbp,%rsp
	pop %rbp
	pop %r10
	pop %r9
	pop %r8
	pop %rdi
	pop %rsi
	pop %rdx
	pop %rcx
	pop %rax
	add $8,%rsp
	pop %r11
	iretq
save_context:
	push %r11
	pushq $0
save_common:
	save
	mov %rsp,%rdi
	sub $8,%rsp
	call handle_context
.global restore_context
restore_context:
	mov %rax,%rsp
	pop %rax
	pop %rcx
	pop %rdx
	pop %rbx
	pop %rbp
	pop %rsi
	pop %rdi
	pop %r8
	pop %r9
	pop %r10
	pop %r12
	pop %r13
	pop %r14
	pop %r15
	add $8,%rsp
	pop %r11
	iretq
resume:
	mov %rdi,%rax
	jmp restore_context

.global bsd_switch
bsd_switch:
	push %rbp
	push %rbx
	push %r12
	push %r13
	push %r14
	push %r15
	mov %rsp,(%rdi)
	mov %rsi,%rsp
	pop %r15
	pop %r14
	pop %r13
	pop %r12
	pop %rbx
	pop %rbp
	ret

.altmacro
.macro line n
line_\n:
	push %r11
	pushq $48+\n
	jmp interrupt_entry
.endm
.set n,0
.rept 20
line %n
.set n,n+1
.endr
.macro vector n
vector_\n:
.if !(\n==8 || \n==10 || \n==11 || \n==12 || \n==13 || \n==14 || \n==17 || \n==21 || \n==29 || \n==30)
	pushq $0
.endif
	pushq $\n
	jmp trap
.endm
.set n,0
.rept 32
vector %n
.set n,n+1
.endr
trap:
	xchg %r11,8(%rsp)
	save
	mov %rsp,%rdi
	mov %r11,%rsi
	sub $8,%rsp
	call exception
	jmp restore_context
.section .rodata
.global vectors
vectors:
.macro slot n
.quad vector_\n
.endm
.set n,0
.rept 32
slot %n
.set n,n+1
.endr
.global lines
lines:
.macro lineslot n
.quad line_\n
.endm
.set n,0
.rept 20
lineslot %n
.set n,n+1
.endr
.section .note.GNU-stack,"",@progbits
