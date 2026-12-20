/* Hardware test firmware: the first 128 KiB of flash, so it replaces the
 * first stage and the start of slot A until ./build.py flash puts them back.
 * Bootloader copy A, the boot records and the settings survive. RAM as in
 * Bootloader/board_config.h: 0x20000100 the crash record, 0x20000200 the
 * SparkCore report (both kept over a reset), 0x20000400 the SWD link
 * (board.json swd_link_base, 8 KiB), free from 0x20003000. */
ENTRY(Reset_Handler)
MEMORY
{
  FLASH  (rx)  : ORIGIN = 0x08000000, LENGTH = 128K
  REPORT (rw)  : ORIGIN = 0x20000200, LENGTH = 512
  RAM    (rwx) : ORIGIN = 0x20003000, LENGTH = 244K
}
_estack = ORIGIN(RAM) + LENGTH(RAM);
_Min_Heap_Size = 0x1000;
_Min_Stack_Size = 0x4000;
SECTIONS
{
  .isr_vector : { . = ALIGN(4); KEEP(*(.isr_vector)) . = ALIGN(4); } >FLASH
  .text : { . = ALIGN(4); *(.text) *(.text*) *(.glue_7) *(.glue_7t) *(.eh_frame) KEEP(*(.init)) KEEP(*(.fini)) . = ALIGN(4); _etext = .; } >FLASH
  .rodata : { . = ALIGN(4); *(.rodata) *(.rodata*) . = ALIGN(4); } >FLASH
  .ARM.extab : { *(.ARM.extab* .gnu.linkonce.armextab.*) } >FLASH
  .ARM : { __exidx_start = .; *(.ARM.exidx*) __exidx_end = .; } >FLASH
  .preinit_array : { PROVIDE_HIDDEN(__preinit_array_start = .); KEEP(*(.preinit_array*)) PROVIDE_HIDDEN(__preinit_array_end = .); } >FLASH
  .init_array : { PROVIDE_HIDDEN(__init_array_start = .); KEEP(*(SORT(.init_array.*))) KEEP(*(.init_array*)) PROVIDE_HIDDEN(__init_array_end = .); } >FLASH
  .fini_array : { PROVIDE_HIDDEN(__fini_array_start = .); KEEP(*(SORT(.fini_array.*))) KEEP(*(.fini_array*)) PROVIDE_HIDDEN(__fini_array_end = .); } >FLASH
  .report (NOLOAD) : { KEEP(*(.spk_report)) } >REPORT
  _sidata = LOADADDR(.data);
  .data : { . = ALIGN(4); _sdata = .; *(.data) *(.data*) *(.RamFunc) *(.RamFunc*) . = ALIGN(4); _edata = .; } >RAM AT> FLASH
  .bss (NOLOAD) : { . = ALIGN(4); _sbss = .; __bss_start__ = _sbss; *(.bss) *(.bss*) *(COMMON) . = ALIGN(4); _ebss = .; __bss_end__ = _ebss; } >RAM
  ._heap (NOLOAD) : { . = ALIGN(32); PROVIDE(end = .); PROVIDE(_end = .); . = . + _Min_Heap_Size; . = ALIGN(32); __spk_free_ram = .; } >RAM
  ._stack (NOLOAD) : { . = . + _Min_Stack_Size; . = ALIGN(8); } >RAM
  ASSERT(ORIGIN(FLASH) + LENGTH(FLASH) <= 0x08038000, "the test image must leave bootloader copy A alone")
  .ARM.attributes 0 : { *(.ARM.attributes) }
}
