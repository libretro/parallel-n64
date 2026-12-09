/* Super Mario 64: MIO0 unpacked with fewer instructions (Code
 * Optimizations). The game's decompress jumps here from its first word;
 * the word after it, run in the jump's delay slot, is one of its loads
 * from the header, which this does again.
 *
 * MIO0: a 16-byte header ("MIO0", the size unpacked, the offset of the
 * references, the offset of the bytes stored as they are), then words of
 * flags, the first bit first: 1 a byte as it is, 0 a reference, a
 * halfword whose top 4 bits are the length less 3 and whose low 12 the
 * distance back less 1. It ends when the size is made, looked at after
 * each byte or reference, as the game does.
 *
 * The same bytes as the game's, written to the same places and no others:
 * a reference of 4 bytes or more from at least 4 back is copied 4 at a
 * time (unaligned loads and stores), what it reads already made, its last
 * 4 bytes once more over what is made already; a reference of 3 bytes
 * by three loads and stores in turn, each read after the one before is
 * made; a longer one closer than 4 bytes, a byte at a time. A byte as it is loads the
 * next one while it looks at the flags, in a branch's delay slot (it may
 * be one past the bytes stored, which is RDRAM still). The game's lb and
 * its trapping adds become lbu and addu: no address here overflows.
 *
 * At 0x80000190 (sm64_mio0.ld): what the boot left after the exception
 * vectors, which nothing reads or writes after it. Position-independent:
 * branches only. */
    .set noreorder
    .set noat
    .section .text.mio0, "ax"
    .globl sm64_mio0
    .globl sm64_mio0_end
sm64_mio0:
    lw      $t8, 4($a0)             /* the size */
    lw      $a3, 8($a0)
    lw      $t9, 12($a0)
    addu    $t8, $t8, $a1           /* the end of what is made */
    addu    $a3, $a3, $a0           /* the references */
    addu    $t9, $t9, $a0           /* the bytes as they are */
    addiu   $a0, $a0, 16            /* the flags */
    lw      $t0, 0($a0)
sm64_mio0_word:                     /* the flags' word loaded */
    addiu   $a2, $zero, 32
    addiu   $a0, $a0, 4
sm64_mio0_bit:
    bgez    $t0, sm64_mio0_ref
    addiu   $a2, $a2, -1
    lbu     $t2, 0($t9)             /* a byte as it is */
sm64_mio0_byte:                     /* ...loaded */
    addiu   $t9, $t9, 1
    sb      $t2, 0($a1)
    addiu   $a1, $a1, 1
    beq     $a1, $t8, sm64_mio0_done
    sll     $t0, $t0, 1
    beqz    $a2, sm64_mio0_load
    lbu     $t2, 0($t9)             /* the next byte as it is, if it is one */
    bltz    $t0, sm64_mio0_byte
    addiu   $a2, $a2, -1
sm64_mio0_ref:
    lhu     $t2, 0($a3)
    addiu   $a3, $a3, 2
    srl     $t3, $t2, 12            /* the length less 3 */
    andi    $t2, $t2, 0xfff         /* the distance less 1 */
    beqz    $t3, sm64_mio0_three
    subu    $t1, $a1, $t2           /* one past where it reads from */
    addiu   $t3, $t3, 3             /* the length */
    addu    $t5, $a1, $t3           /* the end of the copy */
    sltiu   $t4, $t2, 3             /* closer than 4 bytes */
    bnez    $t4, sm64_mio0_bytes
    addiu   $t6, $t5, -4            /* where the last 4 bytes go */
    sltu    $t4, $a1, $t6
    beqz    $t4, sm64_mio0_last
    subu    $t3, $t6, $t2           /* one past where the last 4 are read */
sm64_mio0_four:                     /* 4 at a time up to the last 4 */
    lwl     $t7, -1($t1)
    lwr     $t7, 2($t1)
    swl     $t7, 0($a1)
    swr     $t7, 3($a1)
    addiu   $a1, $a1, 4
    sltu    $t4, $a1, $t6
    bnez    $t4, sm64_mio0_four
    addiu   $t1, $t1, 4
sm64_mio0_last:                     /* again over what is made, as it was */
    lwl     $t7, -1($t3)
    lwr     $t7, 2($t3)
    swl     $t7, 0($t6)
    swr     $t7, 3($t6)
    b       sm64_mio0_next
    move    $a1, $t5
sm64_mio0_three:                    /* 3 bytes, each read after the one before is made */
    lbu     $t7, -1($t1)
    sb      $t7, 0($a1)
    lbu     $t7, 0($t1)
    sb      $t7, 1($a1)
    lbu     $t7, 1($t1)
    sb      $t7, 2($a1)
    b       sm64_mio0_next
    addiu   $a1, $a1, 3
sm64_mio0_bytes:                    /* a byte at a time: 4 or more */
    lbu     $t7, -1($t1)
    addiu   $t1, $t1, 1
    addiu   $a1, $a1, 1
    bne     $a1, $t5, sm64_mio0_bytes
    sb      $t7, -1($a1)
sm64_mio0_next:
    beq     $a1, $t8, sm64_mio0_done
    sll     $t0, $t0, 1
    bnez    $a2, sm64_mio0_bit
    nop
sm64_mio0_load:
    b       sm64_mio0_word
    lw      $t0, 0($a0)
sm64_mio0_done:
    jr      $ra
    nop
sm64_mio0_end:
