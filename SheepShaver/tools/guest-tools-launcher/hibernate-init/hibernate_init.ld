ENTRY(hibernate_init_entry)
SECTIONS
{
  . = 0;
  _init_blob_start = .;
  .text : {
    *(.text.entry)
    *(.text .text.*)
    *(.rodata .rodata.*)
    *(.data .data.*)
  }
  . = ALIGN(4);
  _init_blob_end = .;
  /DISCARD/ : {
    *(.comment)
    *(.note*)
    *(.gnu*)
  }
}
