.section .multiboot,"a"
.balign 8
header:
.long 0xe85250d6,0,header_end-header,-(0xe85250d6+header_end-header)
.short 5,1
.long 20,0,0,32
.balign 8
.short 0,0
.long 8
header_end:

.section .text.start,"ax"
.code32
.global _start
_start:
	cli
	cld
	cmpl $0x36d76289,%eax
	jne halt
	mov %ebx,%esi
	mov $boot_cpu+65536,%esp
	mov $0x80000000,%eax
	cpuid
	cmp $0x80000001,%eax
	jb halt
	mov $0x80000001,%eax
	cpuid
	bt $29,%edx
	jnc halt
	mov $0x100,%edi
	bt $20,%edx
	jnc 1f
	or $0x800,%edi
1:

	mov $directories,%ebx
	mov $0x83,%eax
	mov $2048,%ecx
2:
	mov %eax,(%ebx)
	add $8,%ebx
	add $0x200000,%eax
	loop 2b
	mov $directories+3,%eax
	mov $pdpt,%ebx
	mov $4,%ecx
3:
	mov %eax,(%ebx)
	add $8,%ebx
	add $4096,%eax
	loop 3b
	movl $window_pd+3,pdpt+32
	movl $window_pt+3,window_pd
	movl $pdpt+7,pml4
	mov %cr4,%eax
	or $0x20,%eax
	mov %eax,%cr4
	mov $pml4,%eax
	mov %eax,%cr3
	mov $0xc0000080,%ecx
	rdmsr
	or %edi,%eax
	wrmsr
	lgdt gdt_ptr
	mov %cr0,%eax
	or $0x80010000,%eax
	mov %eax,%cr0
	ljmp $8,$long_entry
halt:
	hlt
	jmp halt
.code64
long_entry:
	mov $16,%ax
	mov %ax,%ds
	mov %ax,%es
	mov %ax,%ss
	mov $boot_cpu+65536,%esp
	xor %ebp,%ebp
	mov %esi,%edi
	call amd64_boot
4:	cli
	hlt
	jmp 4b

.global ap_start, ap_flags, ap_end, ap_stack
.code16
ap_start:
	cli
	cld
	mov %cs,%ax
	mov %ax,%ds
	mov $0x20,%eax
	mov %eax,%cr4
	mov $pml4,%eax
	mov %eax,%cr3
	mov $0xc0000080,%ecx
	rdmsr
	or ap_flags-ap_start,%eax
	wrmsr
	lgdtl ap_gdt-ap_start
	mov $0x80010011,%eax
	mov %eax,%cr0
	ljmpl $8,$ap_long
.balign 4
ap_flags: .long 0
ap_gdt:
.short 55
.long gdt
ap_end:
.code64
ap_long:
	mov $16,%ax
	mov %ax,%ds
	mov %ax,%es
	mov %ax,%ss
	mov ap_stack(%rip),%rsp
	xor %ebp,%ebp
	call ap_main

.section .data
.balign 8
ap_stack: .quad 0
.global gdt
gdt:
.quad 0,0x00af9a000000ffff,0x00cf92000000ffff
.quad 0x00cff2000000ffff,0x00affa000000ffff,0,0
gdt_ptr:
.short .-gdt-1
.long gdt
.section .bss
.balign 4096
.global pml4
pml4: .skip 4096
.global pdpt
pdpt: .skip 4096
.global directories
directories: .skip 16384
window_pd: .skip 4096
.global window_pt
window_pt: .skip 4096
.section .note.GNU-stack,"",@progbits
