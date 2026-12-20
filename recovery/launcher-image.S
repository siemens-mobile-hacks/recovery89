.section .rodata
.balign 4
.global launcher_image_start
.global launcher_image_end
launcher_image_start:
	.incbin LAUNCHER_BIN
launcher_image_end:
