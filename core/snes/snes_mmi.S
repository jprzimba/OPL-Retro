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
