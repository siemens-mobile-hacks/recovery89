ENTRY(emergency_hook)

MEMORY {
	flash (rx) : ORIGIN = 0xA001A000, LENGTH = 0xA003A000 - 0xA001A000
	sdram (rwx) : ORIGIN = 0xA8000000, LENGTH = 0x00100000
}

SECTIONS {
	.text : {
		KEEP(*(.stub.entry))
		*(EXCLUDE_FILE(*flash-windows.c.obj *common/flash/*.c.obj) .text*)
		*(EXCLUDE_FILE(*flash-windows.c.obj *common/flash/*.c.obj) .rodata*)
		. = ALIGN(4);
	} >flash

	.data : {
		_stub_data_start = .;
		*flash-windows.c.obj(.text* .rodata*)
		*common/flash/*.c.obj(.text* .rodata*)
		*(.data*)
		. = ALIGN(4);
		_stub_data_end = .;
	} >sdram AT>flash
	_stub_data_load = LOADADDR(.data);

	.bss (NOLOAD) : {
		_stub_bss_start = .;
		*(.bss*)
		*(COMMON)
		. = ALIGN(4);
		_stub_bss_end = .;
	} >sdram

	_stub_stack_top = ORIGIN(sdram) + LENGTH(sdram);

	/DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.eh_frame) *(.comment) }
}
