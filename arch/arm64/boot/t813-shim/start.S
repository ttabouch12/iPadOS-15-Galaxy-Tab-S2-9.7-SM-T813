/* t813 shim entry. Samsung LK jumps here: arm64 Image at 0x20080000, EL1, MMU and caches off, x0 = its DTB. */
	.section .text.start, "ax"
	.global _start
_start:
	b	entry
	.long	0
	.quad	0x80000				/* text_offset */
	.quad	_image_end - _start		/* image_size, bss included */
	.quad	0x2				/* flags: 4K pages, little endian */
	.quad	0, 0, 0
	.ascii	"ARM\x64"
	.long	0
entry:
	mov	x19, x0				/* LK's DTB */
	msr	daifset, #0xf
	mov	x1, #(3 << 20)			/* CPACR_EL1.FPEN: FP/SIMD do not trap */
	msr	cpacr_el1, x1
	adr	x1, vectors
	msr	vbar_el1, x1
	isb
	ldr	x1, =__bss_start
	ldr	x2, =__bss_end
1:	cmp	x1, x2
	b.hs	2f
	str	xzr, [x1], #8
	b	1b
2:	ldr	x1, =stack_top
	mov	sp, x1
	mov	x0, x19
	adr	x1, _start			/* where LK really put us: shim_main checks it against the link address */
	bl	shim_main
3:	wfi
	b	3b

/* Exceptions before XNU installs its own vectors: report on the framebuffer console and stop. */
	.macro	vec n
	.balign	0x80
	ldr	x5, =exc_stack_top
	mov	sp, x5
	mov	x0, #\n
	mrs	x1, esr_el1
	mrs	x2, elr_el1
	mrs	x3, far_el1
	mrs	x4, spsr_el1
	b	exception_report
	.endm
	.balign	0x800
vectors:
	vec 0
	vec 1
	vec 2
	vec 3
	vec 4
	vec 5
	vec 6
	vec 7
	vec 8
	vec 9
	vec 10
	vec 11
	vec 12
	vec 13
	vec 14
	vec 15

/* The display refresher, on core MPIDR 0x3 (PSCI CPU_ON): the dual-DSI command-mode panel shows memory only when
 * both CTLs are kicked; this core kicks CTL0 and CTL1 every 16.7 ms, forever, with MMU off and interrupts masked.
 * XNU is told of one core only and never touches this one or the memory it runs from. */
	.global	kick_entry
kick_entry:
	msr	daifset, #0xf
	ldr	x5, =0x01a02000			/* CTL0 (CTL1 = +0x200) */
	ldr	x6, =kick_frames
1:	mov	w2, #1
	str	w2, [x5, #0x1c]
	str	w2, [x5, #0x21c]
	dsb	sy
	ldr	w2, [x6]
	add	w2, w2, #1
	str	w2, [x6]
	ldr	w7, [x6, #4]			/* kick_frames_limit: 0 = forever */
	cbz	w7, 3f
	cmp	w2, w7
	b.lo	3f
	ldr	x1, =kick_stack_top
	mov	sp, x1
	bl	kick_return			/* the run is over: back to TWRP (does not return) */
3:
	mrs	x4, cntpct_el0
	ldr	x3, =320000			/* 16.67 ms at 19.2 MHz */
	add	x3, x4, x3
2:	mrs	x4, cntpct_el0
	cmp	x4, x3
	b.lo	2b
	b	1b
	.ltorg

	.data
	.balign	8
	.global	kick_frames
kick_frames:
	.long	0
	.global	kick_frames_limit
kick_frames_limit:
	.long	0

	.bss
	.balign	16
	.space	0x100000
	.global	stack_top
stack_top:
	.space	0x4000
exc_stack_top:
	.space	0x4000
kick_stack_top: