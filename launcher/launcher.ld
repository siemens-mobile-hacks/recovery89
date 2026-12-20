ENTRY(launcher_start)

LAUNCHER_STACK_SIZE = 0x1000;

MEMORY {
	sram (rwx) : ORIGIN = 0x00082000, LENGTH = 0x00096000 - 0x00082000
}

SECTIONS {
	.text : {
		KEEP(*(.launcher.entry))
		. = ALIGN(4);
		_reset_text_start = .;
		KEEP(*(.reset_text))
		. = ALIGN(4);
		_reset_text_end = .;
		*(.text*)
		*(.rodata*)
		. = ALIGN(4);
	} >sram

	.data : {
		*(.data*)
		. = ALIGN(4);
	} >sram

	.bss (NOLOAD) : {
		_launcher_bss_start = .;
		*(.bss*)
		*(COMMON)
		. = ALIGN(4);
		_launcher_bss_end = .;
	} >sram

	_launcher_stack_top = ORIGIN(sram) + LENGTH(sram);

	/DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.eh_frame) *(.comment) }
}

ASSERT(_launcher_bss_end + LAUNCHER_STACK_SIZE <= _launcher_stack_top, "The launcher and its stack must fit into SRAM")
