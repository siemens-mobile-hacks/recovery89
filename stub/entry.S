.arm
.section .stub.entry, "ax"

.global emergency_hook
.type emergency_hook, %function
emergency_hook:
	push	{r4, lr}
	bl	stub_is_menu_requested
	cmp	r0, #0
	movne	r0, sp
	ldrne	r1, [sp, #4]
	ldrne	r12, =stub_start_menu
	bxne	r12
	pop	{r4, lr}
	ldr	r12, =boot_find_firmware
	bx	r12

.global stub_enter_sdram
.type stub_enter_sdram, %function
stub_enter_sdram:
	ldr	sp, =_stub_stack_top
	ldr	r12, =stub_run_loader
	bx	r12

.equ EBU_BASE, 0xF0000000
.equ EBU_SDRMCON0, 0x50
.equ EBU_ADDRSEL1, 0x88

.global stub_return_to_bootcore
.type stub_return_to_bootcore, %function
stub_return_to_bootcore:
	ldr	r2, [r1, #0]
	ldr	r3, [r1, #4]
	mov	sp, r0
	mov	r0, #EBU_BASE
	str	r3, [r0, #EBU_SDRMCON0]
	str	r2, [r0, #EBU_ADDRSEL1]
	pop	{r4, lr}
	ldr	r12, =boot_find_firmware
	bx	r12

.ltorg
