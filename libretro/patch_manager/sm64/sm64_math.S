/* Super Mario 64 (USA, Japan): six of math_util.c's matrix routines with
 * fewer instructions (Code Optimizations). These two cartridges were built
 * without optimisation: every value goes through the stack, every index
 * is worked out again, and mtxf_mul makes its matrix on the stack and
 * calls mtxf_copy for it. Drawing a frame calls them for every object and
 * every piece of a level.
 *
 * Each routine's second word becomes a jump here; its first, which lowers
 * $sp, is the game's still, and so is the third, run in the jump's delay
 * slot (a move, a set, a lui or a store into the game's own frame). So a
 * thread stopped anywhere in the game's routine goes on in it, and each of
 * these gives the frame back as it returns. mtxf_billboard has no
 * frame: its first word shifts $a3 up, and its version shifts it back.
 *
 * The same results in the same places: the same floating-point operations
 * on the same operands, in the same order, each rounded as the game's
 * are. mtxf_mul writes its matrix straight out instead of through the
 * stack; what it reads of b is in registers before any of it is written
 * and each row of a is read before that row is written, so a destination
 * that is a or b comes out as the game's does.
 *
 * At 0x80378000 (sm64_math.ld): below math_util.c, in memory the game
 * leaves empty (from 0x803673CC in the USA cartridge, 0x8036605C in
 * Japan's), which nothing reads or writes. */
    .set noreorder
    .set noat
    .section .text.math, "ax"
    .globl sm64_math
    .globl sm64_math_copy
    .globl sm64_math_mul
    .globl sm64_math_scale
    .globl sm64_math_to_mtx
    .globl sm64_math_rotate_xyz
    .globl sm64_math_billboard
    .globl sm64_math_end
sm64_math:

/* mtxf_copy(dest, src): 16 words, from a $sp lowered by 16 */
sm64_math_copy:
    .irp o, 0, 16, 32, 48
    lw      $t0, \o+0($a1)
    lw      $t1, \o+4($a1)
    lw      $t2, \o+8($a1)
    lw      $t3, \o+12($a1)
    sw      $t0, \o+0($a0)
    sw      $t1, \o+4($a0)
    sw      $t2, \o+8($a0)
    sw      $t3, \o+12($a0)
    .endr
    jr      $ra
    addiu   $sp, $sp, 16

/* mtxf_mul(dest, a, b), from a $sp lowered by 136 and $a0 stored at 136.
 * Rows 0 to 2: e0*b0j + e1*b1j, then b2j*e2 + that; row 3: e0*b0j +
 * e1*b1j, + e2*b2j, then b3j + that; the last column 0, 0, 0, 1.
 * b's first three rows in $f0 to $f16, e in $f18, a product in $f20, the
 * row in $f22, $f24, $f26 (saved where the game saves them). */
sm64_math_mul:
    sdc1    $f20, 16($sp)
    sdc1    $f22, 24($sp)
    sdc1    $f24, 32($sp)
    sdc1    $f26, 40($sp)
    lwc1    $f0, 0($a2)
    lwc1    $f2, 4($a2)
    lwc1    $f4, 8($a2)
    lwc1    $f6, 16($a2)
    lwc1    $f8, 20($a2)
    lwc1    $f10, 24($a2)
    lwc1    $f12, 32($a2)
    lwc1    $f14, 36($a2)
    lwc1    $f16, 40($a2)
    .irp r, 0, 16, 32, 48
    lwc1    $f18, \r+0($a1)
    mul.s   $f22, $f18, $f0
    mul.s   $f24, $f18, $f2
    mul.s   $f26, $f18, $f4
    lwc1    $f18, \r+4($a1)
    mul.s   $f20, $f18, $f6
    add.s   $f22, $f22, $f20
    mul.s   $f20, $f18, $f8
    add.s   $f24, $f24, $f20
    mul.s   $f20, $f18, $f10
    add.s   $f26, $f26, $f20
    lwc1    $f18, \r+8($a1)
    .if \r < 48
    mul.s   $f20, $f12, $f18
    add.s   $f22, $f20, $f22
    mul.s   $f20, $f14, $f18
    add.s   $f24, $f20, $f24
    mul.s   $f20, $f16, $f18
    add.s   $f26, $f20, $f26
    swc1    $f22, \r+0($a0)
    swc1    $f24, \r+4($a0)
    swc1    $f26, \r+8($a0)
    sw      $zero, \r+12($a0)
    .else
    mul.s   $f20, $f18, $f12
    add.s   $f22, $f22, $f20
    mul.s   $f20, $f18, $f14
    add.s   $f24, $f24, $f20
    mul.s   $f20, $f18, $f16
    add.s   $f26, $f26, $f20
    lwc1    $f20, 48($a2)
    add.s   $f22, $f20, $f22
    lwc1    $f20, 52($a2)
    add.s   $f24, $f20, $f24
    lwc1    $f20, 56($a2)
    add.s   $f26, $f20, $f26
    lui     $at, 0x3F80             /* 1.0 */
    swc1    $f22, 48($a0)
    swc1    $f24, 52($a0)
    swc1    $f26, 56($a0)
    sw      $at, 60($a0)
    .endif
    .endr
    ldc1    $f20, 16($sp)
    ldc1    $f22, 24($sp)
    ldc1    $f24, 32($sp)
    ldc1    $f26, 40($sp)
    jr      $ra
    addiu   $sp, $sp, 136

/* mtxf_scale_vec3f(dest, mtx, s), from a $sp lowered by 8: row r of the
 * first three s[r]*mtx[r][i], the last row as it is */
sm64_math_scale:
    lwc1    $f0, 0($a2)
    lwc1    $f2, 4($a2)
    lwc1    $f4, 8($a2)
    .irp i, 0, 4, 8, 12
    lwc1    $f6, \i+0($a1)
    lwc1    $f8, \i+16($a1)
    lwc1    $f10, \i+32($a1)
    lw      $t0, \i+48($a1)
    mul.s   $f6, $f0, $f6
    mul.s   $f8, $f2, $f8
    mul.s   $f10, $f4, $f10
    swc1    $f6, \i+0($a0)
    swc1    $f8, \i+16($a0)
    swc1    $f10, \i+32($a0)
    sw      $t0, \i+48($a0)
    .endr
    jr      $ra
    addiu   $sp, $sp, 8

/* mtxf_to_mtx(dest, src), from a $sp lowered by 24: each float * 65536
 * truncated, the top halves in the first 32 bytes, the bottom halves in
 * the next 32, two elements to a word */
sm64_math_to_mtx:
    lui     $at, 0x4780             /* 65536.0 */
    mtc1    $at, $f6
    lui     $t8, 0xFFFF
    .irp k, 0, 4, 8, 12, 16, 20, 24, 28
    lwc1    $f0, \k*2($a1)
    lwc1    $f2, \k*2+4($a1)
    mul.s   $f0, $f0, $f6
    mul.s   $f2, $f2, $f6
    trunc.w.s $f0, $f0
    trunc.w.s $f2, $f2
    mfc1    $t0, $f0
    mfc1    $t1, $f2
    and     $t2, $t0, $t8
    srl     $t3, $t1, 16
    or      $t2, $t2, $t3
    sll     $t4, $t0, 16
    andi    $t5, $t1, 0xFFFF
    or      $t4, $t4, $t5
    sw      $t2, \k($a0)
    sw      $t4, \k+32($a0)
    .endr
    jr      $ra
    addiu   $sp, $sp, 24
/* mtxf_rotate_xyz_and_translate(dest, b, c), from a $sp lowered by 24:
 * the rotation by the angles c, then b, as the game makes them */
sm64_math_rotate_xyz:
    lhu     $t0, 0($a2)
    lhu     $t1, 2($a2)
    lhu     $t2, 4($a2)
    lui     $t7, 0x8038             /* gSineTable 0x80386000, cosines 0x1000 on */
    andi    $t0, $t0, 0xFFF0
    andi    $t1, $t1, 0xFFF0
    andi    $t2, $t2, 0xFFF0
    srl     $t0, $t0, 2
    srl     $t1, $t1, 2
    srl     $t2, $t2, 2
    addu    $t0, $t0, $t7
    addu    $t1, $t1, $t7
    addu    $t2, $t2, $t7
    lwc1    $f12, 0x6000($t0)       /* sx */
    lwc1    $f14, 0x7000($t0)       /* cx */
    lwc1    $f16, 0x6000($t1)       /* sy */
    lwc1    $f18, 0x7000($t1)       /* cy */
    lwc1    $f2, 0x6000($t2)        /* sz */
    lwc1    $f0, 0x7000($t2)        /* cz */
    mul.s   $f4, $f18, $f0
    mul.s   $f6, $f18, $f2
    neg.s   $f8, $f16
    swc1    $f4, 0($a0)             /* cy*cz */
    swc1    $f6, 4($a0)             /* cy*sz */
    swc1    $f8, 8($a0)             /* -sy */
    sw      $zero, 12($a0)
    mul.s   $f10, $f12, $f16        /* sx*sy */
    mul.s   $f4, $f10, $f0
    mul.s   $f6, $f14, $f2
    sub.s   $f4, $f4, $f6
    mul.s   $f6, $f10, $f2
    mul.s   $f8, $f14, $f0
    add.s   $f6, $f6, $f8
    mul.s   $f8, $f12, $f18
    swc1    $f4, 16($a0)            /* sx*sy*cz - cx*sz */
    swc1    $f6, 20($a0)            /* sx*sy*sz + cx*cz */
    swc1    $f8, 24($a0)            /* sx*cy */
    sw      $zero, 28($a0)
    mul.s   $f10, $f14, $f16        /* cx*sy */
    mul.s   $f4, $f10, $f0
    mul.s   $f6, $f12, $f2
    add.s   $f4, $f4, $f6
    mul.s   $f6, $f10, $f2
    mul.s   $f8, $f12, $f0
    sub.s   $f6, $f6, $f8
    mul.s   $f8, $f14, $f18
    swc1    $f4, 32($a0)            /* cx*sy*cz + sx*sz */
    swc1    $f6, 36($a0)            /* cx*sy*sz - sx*cz */
    swc1    $f8, 40($a0)            /* cx*cy */
    sw      $zero, 44($a0)
    lw      $t0, 0($a1)
    lw      $t1, 4($a1)
    lw      $t2, 8($a1)
    lui     $at, 0x3F80             /* 1.0 */
    sw      $t0, 48($a0)
    sw      $t1, 52($a0)
    sw      $t2, 56($a0)
    sw      $at, 60($a0)
    jr      $ra
    addiu   $sp, $sp, 24

/* mtxf_billboard(dest, mtx, position, angle), which has no frame:
 * entered after its first word, a3 << 16. Rows 0 to 2 the rotation by
 * angle, written first; then row 3, mtx by position, read after them as
 * the game reads it: (m0*p0 + m1*p1) + m2*p2, then m3 + that */
sm64_math_billboard:
    sra     $a3, $a3, 16
    andi    $t0, $a3, 0xFFF0
    srl     $t0, $t0, 2
    lui     $at, 0x8038
    addu    $at, $at, $t0
    lwc1    $f4, 0x7000($at)        /* cos */
    lwc1    $f6, 0x6000($at)        /* sin */
    lui     $t1, 0x3F80             /* 1.0 */
    neg.s   $f8, $f6
    swc1    $f4, 0($a0)
    swc1    $f6, 4($a0)
    sw      $zero, 8($a0)
    sw      $zero, 12($a0)
    swc1    $f8, 16($a0)
    swc1    $f4, 20($a0)
    sw      $zero, 24($a0)
    sw      $zero, 28($a0)
    sw      $zero, 32($a0)
    sw      $zero, 36($a0)
    sw      $t1, 40($a0)
    sw      $zero, 44($a0)
    lwc1    $f0, 0($a2)
    lwc1    $f2, 4($a2)
    lwc1    $f12, 8($a2)
    .irp j, 0, 4, 8
    lwc1    $f4, \j+0($a1)
    lwc1    $f6, \j+16($a1)
    lwc1    $f8, \j+32($a1)
    lwc1    $f10, \j+48($a1)
    mul.s   $f4, $f4, $f0
    mul.s   $f6, $f6, $f2
    mul.s   $f8, $f8, $f12
    add.s   $f4, $f4, $f6
    add.s   $f4, $f4, $f8
    add.s   $f4, $f10, $f4
    swc1    $f4, \j+48($a0)
    .endr
    jr      $ra
    sw      $t1, 60($a0)
sm64_math_end:
