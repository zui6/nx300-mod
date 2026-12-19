/* Layout of the freestanding QView RAM blob. All 16 header words are ARM32
 * target values; build_qview_blob.py patches word 9 (build_tag). */
ENTRY(qview_publish_hook)
SECTIONS {
  . = 0;
  .header : {
    LONG(0x51425631) LONG(1) LONG(__blob_end) LONG(__data_start)
    LONG(__data_start) LONG(__blob_end - __data_start)
    LONG(qview_publish_hook) LONG(qview_config) LONG(300)
    LONG(0) LONG(0) LONG(0) LONG(0) LONG(0) LONG(0) LONG(0)
  }
  .text : { *(.text .text.*) }
  .rodata : { *(.rodata .rodata.*) }
  . = ALIGN(4096);
  __data_start = .;
  .config : { KEEP(*(.config)) }
  .data : { *(.data .data.*) *(.got .got.*) }
  .bss : { *(.bss .bss.*) *(COMMON) }
  . = ALIGN(4096);
  __blob_end = .;
  /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.comment) *(.note*) *(.debug*) *(.ARM.attributes*) }
}
