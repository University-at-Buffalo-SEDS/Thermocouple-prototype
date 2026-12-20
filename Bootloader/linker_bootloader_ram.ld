/* LaunchCore bootloader for two copies (LaunchCore docs/two_bootloader_copies.md):
 * the first stage loads the whole image to RAM at 0x20004000 and it runs
 * there, .data in place. The same file works in either copy. IMAGE is one
 * 32 KiB copy less the bundle header and the two marks. RAM below 0x20004000
 * (boot info, hand-off, crash record, hardware test report, SWD link and the
 * first stage's stack: board_config.h) is left alone. FROZEN with the first
 * stage: ORIGIN(IMAGE) is LAUNCHCORE_BOOTLOADER_RAM_BASE. */
ENTRY(Reset_Handler)
MEMORY
{
 IMAGE (rwx) : ORIGIN = 0x20004000, LENGTH = 32K - 320
 RAM (rwx) : ORIGIN = 0x2000C000, LENGTH = 256K - 0xC000
}
_estack = ORIGIN(RAM) + LENGTH(RAM);
_Min_Heap_Size = 0;
/* Ed25519 verification (Monocypher, ~2 KiB) on top of the validation chunk. */
_Min_Stack_Size = 0x2000;
SECTIONS {
 .isr_vector : { . = ALIGN(4); KEEP(*(.isr_vector)); . = ALIGN(4); } > IMAGE
 .text : { . = ALIGN(4); *(.text .text*) *(.glue_7 .glue_7t) *(.eh_frame) KEEP(*(.init)) KEEP(*(.fini)) . = ALIGN(4); _etext = .; } > IMAGE
 .rodata : { . = ALIGN(4); *(.rodata .rodata*) . = ALIGN(4); } > IMAGE
 .ARM.extab : { *(.ARM.extab* .gnu.linkonce.armextab.*) } > IMAGE
 .ARM : { __exidx_start = .; *(.ARM.exidx*) __exidx_end = .; } > IMAGE
 .preinit_array : { PROVIDE_HIDDEN(__preinit_array_start = .); KEEP(*(.preinit_array*)) PROVIDE_HIDDEN(__preinit_array_end = .); } > IMAGE
 .init_array : { PROVIDE_HIDDEN(__init_array_start = .); KEEP(*(SORT(.init_array.*))) KEEP(*(.init_array*)) PROVIDE_HIDDEN(__init_array_end = .); } > IMAGE
 .fini_array : { PROVIDE_HIDDEN(__fini_array_start = .); KEEP(*(SORT(.fini_array.*))) KEEP(*(.fini_array*)) PROVIDE_HIDDEN(__fini_array_end = .); } > IMAGE
 .data : { . = ALIGN(4); _sdata = .; *(.data .data*) *(.RamFunc .RamFunc*) . = ALIGN(4); _edata = .; } > IMAGE
 _sidata = _sdata; /* the start-up code copies .data onto itself */
 .bss (NOLOAD) : { . = ALIGN(4); _sbss = .; __bss_start__ = _sbss; *(.bss .bss*) *(COMMON) . = ALIGN(4); _ebss = .; __bss_end__ = _ebss; } > RAM
 ._user_heap_stack (NOLOAD) : { . = ALIGN(8); PROVIDE(end = .); PROVIDE(_end = .); . = . + _Min_Heap_Size + _Min_Stack_Size; . = ALIGN(8); } > RAM
 /DISCARD/ : { *(.note.GNU-stack) }
}
