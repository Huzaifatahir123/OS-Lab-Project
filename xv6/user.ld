/* One flat, page-aligned mapping, as expected by exec.c. */
OUTPUT_FORMAT("elf32-i386")
OUTPUT_ARCH(i386)
ENTRY(main)
PHDRS { image PT_LOAD FLAGS(7); }
SECTIONS
{
  . = 0;
  .text : { *(.text .text.*) } :image
  .rodata : { *(.rodata .rodata.*) }
  .data : { *(.data .data.*) }
  .bss : { *(.bss .bss.* COMMON) }
  /DISCARD/ : { *(.note* .eh_frame* .comment) }
}
