.arm
.section .launcher.entry, "ax"

.global launcher_start
.type launcher_start, %function
launcher_start:
	ldr	sp, =_launcher_stack_top
	ldr	r12, =launcher_main
	bx	r12

.ltorg
