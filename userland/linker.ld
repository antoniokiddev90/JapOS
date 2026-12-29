ENTRY(_start)
SECTIONS
{
    . = 0x8000000000;
    .text : { *(.text*) }
    .rodata : { *(.rodata*) }
    .data : { *(.data*) }
    .bss : {
        __bss_start = .;
        *(COMMON)
        *(.bss*)
        __bss_end = .;
    }
    /DISCARD/ : { *(.note*) *(.eh_frame*) *(.comment*) }
}
