/* R5900 MMI helpers for the SNES core.
 *
 * ppu_emit_tokens8_ee(dst, cvb, tbase): expands the eight packed palette
 * indices in *cvb (one byte per pixel, 0 = transparent) into eight 16-bit
 * PPU tokens at dst (16-byte aligned): token = cv ? (tbase | cv) : 0.
 *
 *   PEXTLB  interleaves the 8 index bytes with zeros -> 8 halfword lanes
 *   PCGTH   mask 0xFFFF in lanes where cv > 0 (indices are 0..255)
 *   PCPYLD+PCPYH  broadcast tbase to all 8 halfword lanes
 *   POR/PAND  token = (tbase | cv) & mask
 *   SQ      stores the 128-bit result
 */
	.set	noreorder
	.set	noat
	.section .text
	.align	4
	.globl	ppu_emit_tokens8_ee
	.type	ppu_emit_tokens8_ee, @function
	.ent	ppu_emit_tokens8_ee
ppu_emit_tokens8_ee:
	ld	$t0, 0($a1)
	pextlb	$t1, $zero, $t0
	pcgth	$t2, $t1, $zero
	pcpyld	$t3, $a2, $a2
	pcpyh	$t3, $t3
	por	$t1, $t1, $t3
	pand	$t1, $t1, $t2
	sq	$t1, 0($a0)
	jr	$ra
	nop
	.end	ppu_emit_tokens8_ee
	.size	ppu_emit_tokens8_ee, .-ppu_emit_tokens8_ee

/* ---------------------------------------------------------------------- */
/* ppu_clear_row_ee(uint16_t* row): zero 256 tokens (512 bytes).           */
/* row must be 16-byte aligned.                                            */
/* ---------------------------------------------------------------------- */
	.align	4
	.globl	ppu_clear_row_ee
	.type	ppu_clear_row_ee, @function
	.ent	ppu_clear_row_ee
ppu_clear_row_ee:
	sq	$zero, 0($a0)
	sq	$zero, 16($a0)
	sq	$zero, 32($a0)
	sq	$zero, 48($a0)
	sq	$zero, 64($a0)
	sq	$zero, 80($a0)
	sq	$zero, 96($a0)
	sq	$zero, 112($a0)
	sq	$zero, 128($a0)
	sq	$zero, 144($a0)
	sq	$zero, 160($a0)
	sq	$zero, 176($a0)
	sq	$zero, 192($a0)
	sq	$zero, 208($a0)
	sq	$zero, 224($a0)
	sq	$zero, 240($a0)
	sq	$zero, 256($a0)
	sq	$zero, 272($a0)
	sq	$zero, 288($a0)
	sq	$zero, 304($a0)
	sq	$zero, 320($a0)
	sq	$zero, 336($a0)
	sq	$zero, 352($a0)
	sq	$zero, 368($a0)
	sq	$zero, 384($a0)
	sq	$zero, 400($a0)
	sq	$zero, 416($a0)
	sq	$zero, 432($a0)
	sq	$zero, 448($a0)
	sq	$zero, 464($a0)
	sq	$zero, 480($a0)
	sq	$zero, 496($a0)
	jr	$ra
	nop
	.end	ppu_clear_row_ee
	.size	ppu_clear_row_ee, .-ppu_clear_row_ee

/* ---------------------------------------------------------------------- */
/* ppu_build_sub_blend_ee(out, cgram_out, cg0)                             */
/* out[i] = 0x8000 | sat_add(cg0, cgram_out[i] & 0x7fff) for i=0..255.     */
/* cgram_out and out are 16-byte aligned. Entry 0 is overwritten with the  */
/* per-line fixed-colour value by the caller.                              */
/* ---------------------------------------------------------------------- */
	.align	4
	.globl	ppu_build_sub_blend_ee
	.type	ppu_build_sub_blend_ee, @function
	.ent	ppu_build_sub_blend_ee
ppu_build_sub_blend_ee:
	li	$t0, 0x0421
	pcpyld	$t0, $t0, $t0
	pcpyh	$t0, $t0
	li	$t1, 0x8420
	pcpyld	$t1, $t1, $t1
	pcpyh	$t1, $t1
	li	$t2, 0x7fff
	pcpyld	$t2, $t2, $t2
	pcpyh	$t2, $t2
	li	$t3, 0x8000
	pcpyld	$t3, $t3, $t3
	pcpyh	$t3, $t3
	pcpyld	$a4, $a2, $a2
	pcpyh	$a4, $a4
	li	$a5, 32
$L_subb_loop:
	lq	$a6, 0($a1)
	pand	$a6, $a6, $t2
	pxor	$t8, $a6, $a4
	pand	$t8, $t8, $t0
	paddh	$t9, $a6, $a4
	psubh	$t8, $t9, $t8
	pand	$a7, $t8, $t1
	psubh	$t9, $t9, $a7
	psrlh	$t8, $a7, 5
	psubh	$t8, $a7, $t8
	por	$t9, $t9, $t8
	por	$t9, $t9, $t3
	sq	$t9, 0($a0)
	addiu	$a0, $a0, 16
	addiu	$a1, $a1, 16
	addiu	$a5, $a5, -1
	bne	$a5, $zero, $L_subb_loop
	nop
	jr	$ra
	nop
	.end	ppu_build_sub_blend_ee
	.size	ppu_build_sub_blend_ee, .-ppu_build_sub_blend_ee

/* ---------------------------------------------------------------------- */
/* ppu_render_bg_ee(const PpuBgParamsEe* p)                                */
/*                                                                         */
/* Fast background line renderer for tile_size=0, 256-pixel lines without  */
/* hires / offset-per-tile / mosaic.  Emits 8-pixel token chunks directly  */
/* at screen-aligned offsets (the row has 16 tokens of left padding so     */
/* s_lay[l]+16-r stays inside the row).                                    */
/* p (12 words): 0 out, 4 vram, 8 map_row, 12 char_base, 16 hstart,        */
/* 20 wrap_mask, 24 chunks, 28 row2_norm, 32 prio0, 36 prio1, 40 pal_base, */
/* 44 tab_msb, 48 bpp (2/4/8).                                             */
/* ---------------------------------------------------------------------- */
	.align	4
	.globl	ppu_render_bg_ee
	.type	ppu_render_bg_ee, @function
	.ent	ppu_render_bg_ee
ppu_render_bg_ee:
	addiu	$sp, $sp, -96
	sd	$ra, 80($sp)
	sd	$s0, 0($sp)
	sd	$s1, 8($sp)
	sd	$s2, 16($sp)
	sd	$s3, 24($sp)
	sd	$s4, 32($sp)
	sd	$s5, 40($sp)
	sd	$s6, 48($sp)
	sd	$s7, 56($sp)
	move	$a1, $a0
	lw	$s0, 0($a1)
	lw	$s1, 4($a1)
	lw	$s2, 8($a1)
	lw	$s3, 12($a1)
	lw	$s4, 16($a1)
	lw	$s6, 20($a1)
	lw	$s5, 24($a1)
	lw	$s7, 28($a1)
	srl	$t0, $s0, 4
	sll	$t0, $t0, 4
	sq	$zero, 0($t0)
	sq	$zero, 16($t0)
	sq	$zero, 32($t0)
	sq	$zero, 48($t0)
	sq	$zero, 64($t0)
	sq	$zero, 80($t0)
	sq	$zero, 96($t0)
	sq	$zero, 112($t0)
	sq	$zero, 128($t0)
	sq	$zero, 144($t0)
	sq	$zero, 160($t0)
	sq	$zero, 176($t0)
	sq	$zero, 192($t0)
	sq	$zero, 208($t0)
	sq	$zero, 224($t0)
	sq	$zero, 240($t0)
	sq	$zero, 256($t0)
	sq	$zero, 272($t0)
	sq	$zero, 288($t0)
	sq	$zero, 304($t0)
	sq	$zero, 320($t0)
	sq	$zero, 336($t0)
	sq	$zero, 352($t0)
	sq	$zero, 368($t0)
	sq	$zero, 384($t0)
	sq	$zero, 400($t0)
	sq	$zero, 416($t0)
	sq	$zero, 432($t0)
	sq	$zero, 448($t0)
	sq	$zero, 464($t0)
	sq	$zero, 480($t0)
	sq	$zero, 496($t0)
	sq	$zero, 512($t0)
	sq	$zero, 528($t0)
	lw	$t0, 48($a1)
	li	$t1, 4
	beq	$t0, $t1, $L_bg4
	nop
	li	$t1, 2
	beq	$t0, $t1, $L_bg2
	nop
	b	$L_bg8
	nop

/* ---- 4bpp: skip transparent tile rows before table/MMI work ---- */
$L_bg4:
	sll	$t0, $s4, 1
	andi	$t0, $t0, 62
	sll	$t1, $s4, 6
	andi	$t1, $t1, 0x800
	or	$t0, $t0, $t1
	addu	$a2, $s2, $t0
	andi	$a2, $a2, 0xffff
	andi	$t0, $s4, 31
	li	$a3, 32
	subu	$a3, $a3, $t0
	li	$t0, -64
	li	$t1, 31
	beq	$s6, $t1, $L_bg4_delta_done
	nop
	andi	$t1, $s4, 32
	beqz	$t1, $L_bg4_delta_plus
	nop
	li	$t0, -2112
	b	$L_bg4_delta_done
	nop
$L_bg4_delta_plus:
	li	$t0, 0x7c0
$L_bg4_delta_done:
	sw	$t0, 64($sp)
	lw	$s4, 52($a1)
	andi	$t0, $a2, 0xffff
	addu	$t0, $s1, $t0
	lhu	$a0, 0($t0)
$L_bg4_loop:
	move	$t1, $a0
	addiu	$a2, $a2, 2
	addiu	$a3, $a3, -1
	bne	$a3, $zero, $L_bg4_nowrap
	nop
	lw	$t0, 64($sp)
	addu	$a2, $a2, $t0
$L_bg4_nowrap:
	andi	$t0, $a2, 0xffff
	addu	$t0, $s1, $t0
	lhu	$a0, 0($t0)
	srl	$t2, $t1, 15
	negu	$t2, $t2
	andi	$t2, $t2, 14
	xor	$t2, $s7, $t2
	sll	$a4, $t1, 5
	andi	$a4, $a4, 0x7fe0
	addu	$a4, $a4, $t2
	addu	$a4, $a4, $s3
	andi	$a4, $a4, 0xffff
	andi	$t0, $t1, 0x2000
	lw	$a7, 32($a1)
	lw	$a5, 36($a1)
	movn	$a7, $a5, $t0
	srl	$t0, $t1, 6
	andi	$t0, $t0, 0x70
	or	$a7, $a7, $t0
	srl	$t0, $a4, 1
	ori	$t0, $t0, 0x8000
	srl	$v0, $t1, 14
	andi	$v0, $v0, 1
	xor	$t2, $t0, $a7
	xor	$t2, $t2, $v0
	srl	$t2, $t2, 1
	andi	$t2, $t2, 0xff
	sll	$t3, $t2, 3
	addu	$t3, $s4, $t3
	lw	$t9, 0($t3)
	bne	$t9, $t0, $L_bg4_miss
	nop
	lw	$v1, 4($t3)
	lw	$t9, 64($a1)
	sll	$t9, $t9, 16
	or	$t9, $t9, $a7
	or	$t9, $t9, $v0
	bne	$v1, $t9, $L_bg4_miss
	nop
	lw	$t9, 60($a1)
	addu	$t9, $t9, $t2
	lbu	$t9, 0($t9)
	bne	$t9, $zero, $L_next4
	nop
	lw	$t9, 56($a1)
	sll	$t3, $t2, 4
	addu	$t9, $t9, $t3
	lq	$t8, 0($t9)
	pcpyud	$t0, $t8, $t8
	sdl	$t8, 7($s0)
	sdr	$t8, 0($s0)
	sdl	$t0, 15($s0)
	sdr	$t0, 8($s0)
	b	$L_next4
	nop
$L_bg4_miss:
	sw	$t0, 72($sp)
	addu	$a4, $s1, $a4
	lhu	$a5, 0($a4)
	lhu	$a6, 16($a4)
	or	$t0, $a5, $a6
	bnez	$t0, $L_bg4_nz
	nop
	lw	$t0, 72($sp)
	xor	$t2, $t0, $a7
	srl	$v0, $t1, 14
	andi	$v0, $v0, 1
	xor	$t2, $t2, $v0
	srl	$t2, $t2, 1
	andi	$t2, $t2, 0xff
	sll	$t3, $t2, 3
	addu	$t3, $s4, $t3
	sw	$t0, 0($t3)
	lw	$t9, 64($a1)
	sll	$t9, $t9, 16
	or	$t9, $t9, $a7
	or	$t9, $t9, $v0
	sw	$t9, 4($t3)
	lw	$t9, 60($a1)
	addu	$t9, $t9, $t2
	li	$t0, 1
	sb	$t0, 0($t9)
	b	$L_next4
	nop
$L_bg4_nz:
	srl	$t3, $t1, 3
	andi	$t3, $t3, 0x800
	lw	$a4, 44($a1)
	addu	$t3, $a4, $t3
	sll	$t0, $a5, 3
	andi	$t0, $t0, 0x7f8
	addu	$t0, $t3, $t0
	ld	$v0, 0($t0)
	srl	$t0, $a5, 5
	andi	$t0, $t0, 0x7f8
	addu	$t0, $t3, $t0
	ld	$v1, 0($t0)
	dsll	$v1, $v1, 1
	or	$v0, $v0, $v1
	sll	$t0, $a6, 3
	andi	$t0, $t0, 0x7f8
	addu	$t0, $t3, $t0
	ld	$v1, 0($t0)
	dsll	$v1, $v1, 2
	or	$v0, $v0, $v1
	srl	$t0, $a6, 5
	andi	$t0, $t0, 0x7f8
	addu	$t0, $t3, $t0
	ld	$t0, 0($t0)
	dsll	$t0, $t0, 3
	or	$v0, $v0, $t0
	pextlb	$t8, $zero, $v0
	pcgth	$t9, $t8, $zero
	pcpyld	$t0, $a7, $a7
	pcpyh	$t0, $t0
	por	$t8, $t8, $t0
	pand	$t8, $t8, $t9
	pcpyud	$t0, $t8, $t8
	sdl	$t8, 7($s0)
	sdr	$t8, 0($s0)
	sdl	$t0, 15($s0)
	sdr	$t0, 8($s0)
	lw	$t2, 72($sp)
	xor	$t3, $t2, $a7
	srl	$v0, $t1, 14
	andi	$v0, $v0, 1
	xor	$t3, $t3, $v0
	srl	$t3, $t3, 1
	andi	$t3, $t3, 0xff
	sll	$a4, $t3, 3
	addu	$a4, $s4, $a4
	sw	$t2, 0($a4)
	lw	$t0, 64($a1)
	sll	$t0, $t0, 16
	or	$t0, $t0, $a7
	or	$t0, $t0, $v0
	sw	$t0, 4($a4)
	lw	$a4, 56($a1)
	sll	$t0, $t3, 4
	addu	$a4, $a4, $t0
	sq	$t8, 0($a4)
	lw	$a4, 60($a1)
	addu	$a4, $a4, $t3
	sb	$zero, 0($a4)
	b	$L_next4
	nop
$L_next4:
	addiu	$s0, $s0, 16
	addiu	$s5, $s5, -1
	bne	$s5, $zero, $L_bg4_loop
	nop
	b	$L_bg_done
	nop

/* ---- 2bpp ---- */
$L_bg2:
	sll	$t0, $s4, 1
	andi	$t0, $t0, 62
	sll	$t1, $s4, 6
	andi	$t1, $t1, 0x800
	or	$t0, $t0, $t1
	addu	$a2, $s2, $t0
	andi	$a2, $a2, 0xffff
	andi	$t0, $s4, 31
	li	$a3, 32
	subu	$a3, $a3, $t0
	li	$t0, -64
	li	$t1, 31
	beq	$s6, $t1, $L_bg2_delta_done
	nop
	andi	$t1, $s4, 32
	beqz	$t1, $L_bg2_delta_plus
	nop
	li	$t0, -2112
	b	$L_bg2_delta_done
	nop
$L_bg2_delta_plus:
	li	$t0, 0x7c0
$L_bg2_delta_done:
	sw	$t0, 64($sp)
	lw	$s4, 52($a1)
	andi	$t0, $a2, 0xffff
	addu	$t0, $s1, $t0
	lhu	$a0, 0($t0)
$L_bg2_loop:
	move	$t1, $a0
	addiu	$a2, $a2, 2
	addiu	$a3, $a3, -1
	bne	$a3, $zero, $L_bg2_nowrap
	nop
	lw	$t0, 64($sp)
	addu	$a2, $a2, $t0
$L_bg2_nowrap:
	andi	$t0, $a2, 0xffff
	addu	$t0, $s1, $t0
	lhu	$a0, 0($t0)
	srl	$t2, $t1, 15
	negu	$t2, $t2
	andi	$t2, $t2, 14
	xor	$t2, $s7, $t2
	sll	$a4, $t1, 4
	andi	$a4, $a4, 0x3ff0
	addu	$a4, $a4, $t2
	addu	$a4, $a4, $s3
	andi	$a4, $a4, 0xffff
	andi	$t0, $t1, 0x2000
	lw	$a7, 32($a1)
	lw	$a5, 36($a1)
	movn	$a7, $a5, $t0
	srl	$t0, $t1, 8
	andi	$t0, $t0, 0x1c
	lw	$a5, 40($a1)
	or	$t0, $t0, $a5
	or	$a7, $a7, $t0
	srl	$t0, $a4, 1
	srl	$v0, $t1, 14
	andi	$v0, $v0, 1
	xor	$t2, $t0, $a7
	xor	$t2, $t2, $v0
	srl	$t2, $t2, 1
	andi	$t2, $t2, 0xff
	sll	$t3, $t2, 3
	addu	$t3, $s4, $t3
	lw	$t9, 0($t3)
	bne	$t9, $t0, $L_bg2_miss
	nop
	lw	$v1, 4($t3)
	lw	$t9, 64($a1)
	sll	$t9, $t9, 16
	or	$t9, $t9, $a7
	or	$t9, $t9, $v0
	bne	$v1, $t9, $L_bg2_miss
	nop
	lw	$t9, 60($a1)
	addu	$t9, $t9, $t2
	lbu	$t9, 0($t9)
	bne	$t9, $zero, $L_next2
	nop
	lw	$t9, 56($a1)
	sll	$t3, $t2, 4
	addu	$t9, $t9, $t3
	lq	$t8, 0($t9)
	pcpyud	$t0, $t8, $t8
	sdl	$t8, 7($s0)
	sdr	$t8, 0($s0)
	sdl	$t0, 15($s0)
	sdr	$t0, 8($s0)
	b	$L_next2
	nop
$L_bg2_miss:
	sw	$t0, 72($sp)
	addu	$a4, $s1, $a4
	lhu	$a5, 0($a4)
	bnez	$a5, $L_bg2_nz
	nop
	lw	$t0, 72($sp)
	xor	$t2, $t0, $a7
	srl	$v0, $t1, 14
	andi	$v0, $v0, 1
	xor	$t2, $t2, $v0
	srl	$t2, $t2, 1
	andi	$t2, $t2, 0xff
	sll	$t3, $t2, 3
	addu	$t3, $s4, $t3
	sw	$t0, 0($t3)
	lw	$t9, 64($a1)
	sll	$t9, $t9, 16
	or	$t9, $t9, $a7
	or	$t9, $t9, $v0
	sw	$t9, 4($t3)
	lw	$t9, 60($a1)
	addu	$t9, $t9, $t2
	li	$t0, 1
	sb	$t0, 0($t9)
	b	$L_next2
	nop
$L_bg2_nz:
	srl	$t3, $t1, 3
	andi	$t3, $t3, 0x800
	lw	$a4, 44($a1)
	addu	$t3, $a4, $t3
	sll	$t0, $a5, 3
	andi	$t0, $t0, 0x7f8
	addu	$t0, $t3, $t0
	ld	$v0, 0($t0)
	srl	$t0, $a5, 5
	andi	$t0, $t0, 0x7f8
	addu	$t0, $t3, $t0
	ld	$t0, 0($t0)
	dsll	$t0, $t0, 1
	or	$v0, $v0, $t0
	pextlb	$t8, $zero, $v0
	pcgth	$t9, $t8, $zero
	pcpyld	$t0, $a7, $a7
	pcpyh	$t0, $t0
	por	$t8, $t8, $t0
	pand	$t8, $t8, $t9
	pcpyud	$t0, $t8, $t8
	sdl	$t8, 7($s0)
	sdr	$t8, 0($s0)
	sdl	$t0, 15($s0)
	sdr	$t0, 8($s0)
	lw	$t2, 72($sp)
	xor	$t3, $t2, $a7
	srl	$v0, $t1, 14
	andi	$v0, $v0, 1
	xor	$t3, $t3, $v0
	srl	$t3, $t3, 1
	andi	$t3, $t3, 0xff
	sll	$a4, $t3, 3
	addu	$a4, $s4, $a4
	sw	$t2, 0($a4)
	lw	$t0, 64($a1)
	sll	$t0, $t0, 16
	or	$t0, $t0, $a7
	or	$t0, $t0, $v0
	sw	$t0, 4($a4)
	lw	$a4, 56($a1)
	sll	$t0, $t3, 4
	addu	$a4, $a4, $t0
	sq	$t8, 0($a4)
	lw	$a4, 60($a1)
	addu	$a4, $a4, $t3
	sb	$zero, 0($a4)
	b	$L_next2
	nop
$L_next2:
	addiu	$s0, $s0, 16
	addiu	$s5, $s5, -1
	bne	$s5, $zero, $L_bg2_loop
	nop
	b	$L_bg_done
	nop

/* ---- 8bpp ---- */
$L_bg8:
	sll	$t0, $s4, 1
	andi	$t0, $t0, 62
	sll	$t1, $s4, 6
	andi	$t1, $t1, 0x800
	or	$t0, $t0, $t1
	addu	$t0, $s2, $t0
	andi	$t0, $t0, 0xffff
	addu	$t0, $s1, $t0
	lhu	$t1, 0($t0)
	srl	$t2, $t1, 15
	negu	$t2, $t2
	andi	$t2, $t2, 14
	xor	$t2, $s7, $t2
	sll	$a4, $t1, 6
	andi	$a4, $a4, 0xffc0
	addu	$a4, $a4, $t2
	addu	$a4, $a4, $s3
	andi	$a4, $a4, 0xffff
	addu	$a4, $s1, $a4
	lhu	$a5, 0($a4)
	lhu	$a6, 16($a4)
	lhu	$a0, 32($a4)
	lhu	$a2, 48($a4)
	or	$t0, $a5, $a6
	or	$t0, $t0, $a0
	or	$t0, $t0, $a2
	beqz	$t0, $L_next8
	nop
	srl	$t3, $t1, 3
	andi	$t3, $t3, 0x800
	lw	$a4, 44($a1)
	addu	$t3, $a4, $t3
	andi	$t0, $t1, 0x2000
	lw	$a7, 32($a1)
	lw	$a4, 36($a1)
	movn	$a7, $a4, $t0
	srl	$t0, $t1, 2
	andi	$t0, $t0, 0x700
	ori	$t0, $t0, 0x800
	or	$a7, $a7, $t0
	sll	$t0, $a5, 3
	andi	$t0, $t0, 0x7f8
	addu	$t0, $t3, $t0
	ld	$v0, 0($t0)
	srl	$t0, $a5, 5
	andi	$t0, $t0, 0x7f8
	addu	$t0, $t3, $t0
	ld	$v1, 0($t0)
	dsll	$v1, $v1, 1
	or	$v0, $v0, $v1
	sll	$t0, $a6, 3
	andi	$t0, $t0, 0x7f8
	addu	$t0, $t3, $t0
	ld	$v1, 0($t0)
	dsll	$v1, $v1, 2
	or	$v0, $v0, $v1
	srl	$t0, $a6, 5
	andi	$t0, $t0, 0x7f8
	addu	$t0, $t3, $t0
	ld	$v1, 0($t0)
	dsll	$v1, $v1, 3
	or	$v0, $v0, $v1
	sll	$t0, $a0, 3
	andi	$t0, $t0, 0x7f8
	addu	$t0, $t3, $t0
	ld	$v1, 0($t0)
	dsll	$v1, $v1, 4
	or	$v0, $v0, $v1
	srl	$t0, $a0, 5
	andi	$t0, $t0, 0x7f8
	addu	$t0, $t3, $t0
	ld	$v1, 0($t0)
	dsll	$v1, $v1, 5
	or	$v0, $v0, $v1
	sll	$t0, $a2, 3
	andi	$t0, $t0, 0x7f8
	addu	$t0, $t3, $t0
	ld	$v1, 0($t0)
	dsll	$v1, $v1, 6
	or	$v0, $v0, $v1
	srl	$t0, $a2, 5
	andi	$t0, $t0, 0x7f8
	addu	$t0, $t3, $t0
	ld	$t0, 0($t0)
	dsll	$t0, $t0, 7
	or	$v0, $v0, $t0
	pextlb	$t8, $zero, $v0
	pcgth	$t9, $t8, $zero
	pcpyld	$t0, $a7, $a7
	pcpyh	$t0, $t0
	por	$t8, $t8, $t0
	pand	$t8, $t8, $t9
	pcpyud	$t0, $t8, $t8
	sdl	$t8, 7($s0)
	sdr	$t8, 0($s0)
	sdl	$t0, 15($s0)
	sdr	$t0, 8($s0)
$L_next8:
	addiu	$s0, $s0, 16
	addiu	$s4, $s4, 1
	and	$s4, $s4, $s6
	addiu	$s5, $s5, -1
	bne	$s5, $zero, $L_bg8
	nop

$L_bg_done:
	ld	$ra, 80($sp)
	ld	$s0, 0($sp)
	ld	$s1, 8($sp)
	ld	$s2, 16($sp)
	ld	$s3, 24($sp)
	ld	$s4, 32($sp)
	ld	$s5, 40($sp)
	ld	$s6, 48($sp)
	ld	$s7, 56($sp)
	jr	$ra
	addiu	$sp, $sp, 96
	.end	ppu_render_bg_ee
	.size	ppu_render_bg_ee, .-ppu_render_bg_ee

/* ---------------------------------------------------------------------- */
/* ppu_composite_fast_ee(const PpuCompParamsEe* p)                         */
/*                                                                         */
/* Specialised compositor (3 main layers, 1 sub layer, no layer colour     */
/* math, brightness 15): main tokens are maxed with PMAXH in 8-pixel       */
/* chunks; transparent pixels take the subscreen index.  A single combined */
/* table cgram_out[0..255] + sub_blend[0..255] (stored right after) maps    */
/* the selected index to the final BGR555 pixel.                           */
/* p (7 words): 0 dst, 4 m0, 8 m1, 12 m2, 16 s0, 20 cgbase, 24 best.       */
/* ---------------------------------------------------------------------- */
	.macro	PPU_COMP_CHUNK off
	lq	$t0, \off($s1)
	lq	$t1, \off($s2)
	lq	$t2, \off($s3)
	pxor	$t0, $t0, $a2
	pxor	$t1, $t1, $a2
	pxor	$t2, $t2, $a2
	pmaxh	$t0, $t0, $t1
	pmaxh	$t0, $t0, $t2
	pxor	$t0, $t0, $a2
	pand	$t3, $t0, $a3
	pcgth	$a4, $t3, $zero
	lq	$a6, \off($s4)
	pand	$a6, $a6, $a3
	pnor	$a7, $a4, $a4
	pand	$a6, $a6, $a7
	pand	$a5, $a7, $v0
	por	$a6, $a6, $a5
	por	$t3, $t3, $a6
	pcpyud	$a6, $t3, $t3
	andi	$t0, $t3, 0x1ff
	dsrl	$t1, $t3, 16
	andi	$t1, $t1, 0x1ff
	dsrl	$t2, $t3, 32
	andi	$t2, $t2, 0x1ff
	dsrl	$t8, $t3, 48
	andi	$t8, $t8, 0x1ff
	andi	$t9, $a6, 0x1ff
	dsrl	$a4, $a6, 16
	andi	$a4, $a4, 0x1ff
	dsrl	$a5, $a6, 32
	andi	$a5, $a5, 0x1ff
	dsrl	$a7, $a6, 48
	andi	$a7, $a7, 0x1ff
	sll	$t0, $t0, 1
	sll	$t1, $t1, 1
	sll	$t2, $t2, 1
	sll	$t8, $t8, 1
	sll	$t9, $t9, 1
	sll	$a4, $a4, 1
	sll	$a5, $a5, 1
	sll	$a7, $a7, 1
	addu	$t0, $s5, $t0
	addu	$t1, $s5, $t1
	addu	$t2, $s5, $t2
	addu	$t8, $s5, $t8
	addu	$t9, $s5, $t9
	addu	$a4, $s5, $a4
	addu	$a5, $s5, $a5
	addu	$a7, $s5, $a7
	lhu	$t0, 0($t0)
	lhu	$t1, 0($t1)
	lhu	$t2, 0($t2)
	lhu	$t8, 0($t8)
	lhu	$t9, 0($t9)
	lhu	$a4, 0($a4)
	lhu	$a5, 0($a5)
	lhu	$a7, 0($a7)
	sh	$t0, \off+0($s0)
	sh	$t1, \off+2($s0)
	sh	$t2, \off+4($s0)
	sh	$t8, \off+6($s0)
	sh	$t9, \off+8($s0)
	sh	$a4, \off+10($s0)
	sh	$a5, \off+12($s0)
	sh	$a7, \off+14($s0)
	.endm

	.align	4
	.globl	ppu_composite_fast_ee
	.type	ppu_composite_fast_ee, @function
	.ent	ppu_composite_fast_ee
ppu_composite_fast_ee:
	addiu	$sp, $sp, -96
	sd	$ra, 80($sp)
	sd	$s0, 0($sp)
	sd	$s1, 8($sp)
	sd	$s2, 16($sp)
	sd	$s3, 24($sp)
	sd	$s4, 32($sp)
	sd	$s5, 40($sp)
	sd	$s6, 48($sp)
	sd	$s7, 56($sp)
	move	$a1, $a0
	lw	$s0, 0($a1)		/* dst */
	lw	$s1, 4($a1)		/* m0 */
	lw	$s2, 8($a1)		/* m1 */
	lw	$s3, 12($a1)		/* m2 */
	lw	$s4, 16($a1)		/* s0 */
	lw	$s5, 20($a1)		/* cgbase */
	lw	$s6, 24($a1)		/* best */
	li	$t0, 0x8000
	pcpyld	$a2, $t0, $t0
	pcpyh	$a2, $a2
	li	$t0, 0x00ff
	pcpyld	$a3, $t0, $t0
	pcpyh	$a3, $a3
	li	$t0, 0x0100
	pcpyld	$v0, $t0, $t0
	pcpyh	$v0, $v0
	li	$s7, 8
$L_comp_loop:
	PPU_COMP_CHUNK 0
	PPU_COMP_CHUNK 16
	PPU_COMP_CHUNK 32
	PPU_COMP_CHUNK 48
	addiu	$s0, $s0, 64
	addiu	$s1, $s1, 64
	addiu	$s2, $s2, 64
	addiu	$s3, $s3, 64
	addiu	$s4, $s4, 64
	addiu	$s7, $s7, -1
	bne	$s7, $zero, $L_comp_loop
	nop
	ld	$ra, 80($sp)
	ld	$s0, 0($sp)
	ld	$s1, 8($sp)
	ld	$s2, 16($sp)
	ld	$s3, 24($sp)
	ld	$s4, 32($sp)
	ld	$s5, 40($sp)
	ld	$s6, 48($sp)
	ld	$s7, 56($sp)
	jr	$ra
	addiu	$sp, $sp, 96
	.end	ppu_composite_fast_ee
	.size	ppu_composite_fast_ee, .-ppu_composite_fast_ee
