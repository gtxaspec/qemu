OUTPUT_ARCH(mips)
ENTRY(_start)
SECTIONS {
 . = 0x80010000;
 .text : { *(.text.start) *(.text*) *(.rodata*) }
 .data : { *(.data*) *(.sdata*) }
 _bss = .;
 .bss : { *(.bss*) *(.sbss*) *(COMMON) . = ALIGN(4); }
 _ebss = . + 4;
 . = . + 0x10000;
 _stack = .;
 /DISCARD/ : { *(.reginfo) *(.MIPS.abiflags) *(.pdr) *(.comment) *(.note*) *(.gnu*) }
}
