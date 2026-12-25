ENTRY(_start)
SECTIONS { . = 0; .text : { build/head.o(.text) *(.text .text.*) *(.rodata .rodata.*) *(.data .data.*) . = ALIGN(4); *(.blob) . = ALIGN(512); } .bss : { *(.bss COMMON) } /DISCARD/ : { *(.comment) *(.eh_frame*) *(.note*) } }
ASSERT(SIZEOF(.bss) == 0, "no global variables")
