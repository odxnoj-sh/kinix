ENTRY(_start)
PHDRS { text PT_LOAD FLAGS(5); data PT_LOAD FLAGS(6); }
SECTIONS {
 . = 0x100000;
 .text : { KEEP(*(.multiboot)) *(.text.start) *(.text*) } :text
 .rodata : { *(.rodata*) } :text
 . = ALIGN(4096);
 kernel_readonly_end = .;
 .data : { *(.data*) } :data
 .bss (NOLOAD) : { *(.bss*) *(COMMON) } :data
 kernel_end = ALIGN(4096);
 ASSERT(kernel_readonly_end < 0x400000, "kernel code exceeds bootstrap RX mapping")
 /DISCARD/ : { *(.comment) *(.eh_frame*) *(.note*) }
}
