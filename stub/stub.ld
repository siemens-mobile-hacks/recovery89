ENTRY(emergency_hook)

MEMORY {
	flash (rx) : ORIGIN = 0xA001A000, LENGTH = 0xA003A000 - 0xA001A000
	sdram (rwx) : ORIGIN = 0xA8000000, LENGTH = 0x00100000
}

NOCROSSREFS_TO(.text .ramcode)

SECTIONS {
	.text : {
		KEEP(*(.stub.entry))
		*(EXCLUDE_FILE(*flash-windows.c.obj *libnor.a:* *libgcc.a:* *libc_nano.a:*mem*) .text*)
		*(EXCLUDE_FILE(*flash-windows.c.obj *libnor.a:* *libgcc.a:* *libc_nano.a:*mem*) .rodata*)
		. = ALIGN(4);
	} >flash

	.ramcode : {
		_stub_data_start = .;
		*flash-windows.c.obj(.text* .rodata*)
		*libnor.a:*(.text* .rodata*)
		*libgcc.a:*(.text* .rodata*)
		*libc_nano.a:*mem*(.text* .rodata*)
		. = ALIGN(4);
	} >sdram AT>flash
	_stub_data_load = LOADADDR(.ramcode);

	.data : {
		*(.data*)
		. = ALIGN(4);
		_stub_data_end = .;
	} >sdram AT>flash

	.bss (NOLOAD) : {
		*(.bss*)
		*(COMMON)
		. = ALIGN(4);
		_stub_bss_end = .;
	} >sdram

	_stub_stack_top = ORIGIN(sdram) + LENGTH(sdram);

	/DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.eh_frame) *(.comment) }
}
