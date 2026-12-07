/* Harness-only #379 persistent-frame cost model.
 *
 * Both entry points execute six synthetic semantic dispatches with identical
 * spcflags polls, real block-cache lookups, memory-base reloads, and ALU work.
 * The legacy model opens/closes the JIT's six-pair (96-byte) frame around every
 * dispatch; the persistent model opens it once.  A small outer bookkeeping
 * frame is deliberately identical in both functions and cancels in the delta.
 *
 * ABI:
 *   x0 = PPCRegs *regs
 *   x1 = const uint32_t pcs[6]
 *   x2 = ppc_jit_aarch64_lookup_fast function pointer
 *   x3 = inject_after (0 = disabled; N = set spcflags after body N)
 * returns x0 = number of synthetic bodies completed
 */

#if defined(__APPLE__)
#define CNAME(name) _##name
#else
#define CNAME(name) name
#endif

.text
.p2align 2

.globl CNAME(disp_model_legacy)
CNAME(disp_model_legacy):
	/* Common bookkeeping frame: [regs, pcs, lookup, inject, index, bodies]. */
	stp	x29, x30, [sp, #-16]!
	mov	x29, sp
	sub	sp, sp, #64
	stp	x0, x1, [sp, #0]
	stp	x2, x3, [sp, #16]
	str	xzr, [sp, #32]
	str	xzr, [sp, #40]

1:
	ldr	x9, [sp, #32]
	cmp	x9, #6
	b.hs	5f
	ldp	x10, x11, [sp, #0]
	ldp	x12, x13, [sp, #16]

	/* Exact current JIT public-entry frame: six saved register pairs. */
	stp	x29, x30, [sp, #-16]!
	stp	x19, x20, [sp, #-16]!
	stp	x21, x22, [sp, #-16]!
	stp	x23, x24, [sp, #-16]!
	stp	x25, x26, [sp, #-16]!
	stp	x27, x28, [sp, #-16]!
	mov	x20, x10
	mov	x21, x11
	mov	x22, x12
	mov	x23, x13
	mov	x24, x9
	mov	x19, xzr              /* per-block RMEMBASE reload model */

	ldr	w9, [x20, #1056]
	tst	w9, #0x0f
	b.ne	4f
	ldr	w0, [x21, x24, lsl #2]
	blr	x22                    /* real ppc_jit_aarch64_lookup_fast */
	cbz	x0, 4f

	/* Six common synthetic body operations. */
	add	x9, x24, #1
	eor	x10, x9, x24
	add	x11, x10, x9
	orr	x12, x11, x24
	eor	x13, x12, x10
	add	x14, x13, x11
	add	x25, x24, #1
	str	x25, [sp, #128]       /* common-frame index at current sp + 96 + 32 */
	str	x25, [sp, #136]       /* common-frame bodies at current sp + 96 + 40 */
	cbz	x23, 3f
	cmp	x25, x23
	b.ne	3f
	mov	w9, #1
	str	w9, [x20, #1056]      /* positive-control injection */
3:
	ldp	x27, x28, [sp], #16
	ldp	x25, x26, [sp], #16
	ldp	x23, x24, [sp], #16
	ldp	x21, x22, [sp], #16
	ldp	x19, x20, [sp], #16
	ldp	x29, x30, [sp], #16
	b	1b

4:
	/* Poll/lookup stopped this dispatch before its synthetic body. */
	ldp	x27, x28, [sp], #16
	ldp	x25, x26, [sp], #16
	ldp	x23, x24, [sp], #16
	ldp	x21, x22, [sp], #16
	ldp	x19, x20, [sp], #16
	ldp	x29, x30, [sp], #16
5:
	ldr	x0, [sp, #40]
	add	sp, sp, #64
	ldp	x29, x30, [sp], #16
	ret

.p2align 2
.globl CNAME(disp_model_persistent)
CNAME(disp_model_persistent):
	/* Same common bookkeeping frame as the legacy model. */
	stp	x29, x30, [sp, #-16]!
	mov	x29, sp
	sub	sp, sp, #64
	stp	x0, x1, [sp, #0]
	stp	x2, x3, [sp, #16]
	str	xzr, [sp, #32]
	str	xzr, [sp, #40]

	/* One persistent JIT frame for all six semantic dispatches. */
	stp	x29, x30, [sp, #-16]!
	stp	x19, x20, [sp, #-16]!
	stp	x21, x22, [sp, #-16]!
	stp	x23, x24, [sp, #-16]!
	stp	x25, x26, [sp, #-16]!
	stp	x27, x28, [sp, #-16]!
	ldp	x20, x21, [sp, #96]
	ldp	x22, x23, [sp, #112]
	mov	x24, xzr
	mov	x25, xzr

6:
	cmp	x24, #6
	b.hs	9f
	mov	x19, xzr              /* dispatch_code must still reload RMEMBASE */
	ldr	w9, [x20, #1056]
	tst	w9, #0x0f
	b.ne	9f
	ldr	w0, [x21, x24, lsl #2]
	blr	x22                    /* same real lookup as legacy */
	cbz	x0, 9f

	add	x9, x24, #1
	eor	x10, x9, x24
	add	x11, x10, x9
	orr	x12, x11, x24
	eor	x13, x12, x10
	add	x14, x13, x11
	add	x24, x24, #1
	add	x25, x25, #1
	cbz	x23, 6b
	cmp	x25, x23
	b.ne	6b
	mov	w9, #1
	str	w9, [x20, #1056]      /* next iteration must stop at its poll */
	b	6b

9:
	mov	x0, x25
	ldp	x27, x28, [sp], #16
	ldp	x25, x26, [sp], #16
	ldp	x23, x24, [sp], #16
	ldp	x21, x22, [sp], #16
	ldp	x19, x20, [sp], #16
	ldp	x29, x30, [sp], #16
	add	sp, sp, #64
	ldp	x29, x30, [sp], #16
	ret

#if !defined(__APPLE__)
.section .note.GNU-stack,"",%progbits
#endif
