/* Minimal AArch64 _start for freestanding static binary. */
.section .text
.global _start
.type _start, %function
_start:
	mov x29, xzr
	ldr x0, [sp]
	add x1, sp, #8
	bl v4l2_querycap_main
	mov x8, #93
	svc #0
.size _start, .-_start
.section .note.GNU-stack,"",%progbits
