/*
 * Sections for both images (based on libopencm3's cortex-m-generic.ld). The vector table is at the start;
 * a 32-byte info block (.image_desc) sits at offset 0x200: the image descriptor in the app
 * (PROTOCOL_V2.md section 7), the bootloader info block in the bootloader. The last 16 B of SRAM are the
 * handoff block: the ram region given by the including script already excludes them.
 */
EXTERN (vector_table)
ENTRY(reset_handler)
SECTIONS
{
	.text : {
		KEEP(*(.vectors))
		. = 0x200;
		KEEP(*(.image_desc))
		. = 0x220;
		*(.text*)
		. = ALIGN(4);
		*(.rodata*)
		. = ALIGN(4);
	} >rom
	.preinit_array : { . = ALIGN(4); __preinit_array_start = .; KEEP (*(.preinit_array)) __preinit_array_end = .; } >rom
	.init_array : { . = ALIGN(4); __init_array_start = .; KEEP (*(SORT(.init_array.*))) KEEP (*(.init_array)) __init_array_end = .; } >rom
	.fini_array : { . = ALIGN(4); __fini_array_start = .; KEEP (*(.fini_array)) KEEP (*(SORT(.fini_array.*))) __fini_array_end = .; } >rom
	.ARM.extab : { *(.ARM.extab*) } >rom
	.ARM.exidx : { __exidx_start = .; *(.ARM.exidx*) __exidx_end = .; } >rom
	. = ALIGN(4);
	_etext = .;
	.noinit (NOLOAD) : { *(.noinit*) } >ram
	. = ALIGN(4);
	.data : { _data = .; *(.data*) *(.ramtext*) . = ALIGN(4); _edata = .; } >ram AT >rom
	_data_loadaddr = LOADADDR(.data);
	.bss : { *(.bss*) *(COMMON) . = ALIGN(4); _ebss = .; } >ram
	/DISCARD/ : { *(.eh_frame) }
	. = ALIGN(4);
	end = .;
}
PROVIDE(_stack = ORIGIN(ram) + LENGTH(ram));
